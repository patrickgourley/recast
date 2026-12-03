#include <execinfo.h>
#include <mach/mach_time.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "runtime.h"

void user32_init(void);

const char *game_root = "game";
const char *user_root;
/* Arguments after the game directory, passed on in the guest command line
   (e.g. NOSTARTUP to skip the intro movies). */
char game_args[256];
int trace_calls;
CPU g_main_cpu;
static GuestFn *fn_table;

typedef struct {
    const char *dll, *name;
    GuestFn fn;
} Shim;
static Shim shims[SHIM_MAX];
static unsigned shim_count;

CPU *main_cpu(void) { return &g_main_cpu; }

void logf_(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs(GENIE_TAG, stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static uint32_t shim_alloc(const char *dll, const char *name, GuestFn fn) {
    if (shim_count >= SHIM_MAX) {
        fprintf(stderr, "too many shims\n");
        abort();
    }
    shims[shim_count] = (Shim){dll, name, fn};
    return SHIM_BASE + 4 * shim_count++;
}

void shim_register(const char *dll, const char *name, GuestFn fn) { shim_alloc(dll, name, fn); }

uint32_t shim_placeholder(const char *dll, const char *name) { return shim_alloc(dll, name, NULL); }

uint32_t shim_lookup(const char *dll, const char *name) {
    for (unsigned i = 0; i < shim_count; i++)
        if (shims[i].fn && !strcasecmp(shims[i].dll, dll) && !strcmp(shims[i].name, name))
            return SHIM_BASE + 4 * i;
    return 0;
}

uint32_t shim_lookup_any(const char *name) {
    for (unsigned i = 0; i < shim_count; i++)
        if (shims[i].fn && !strcmp(shims[i].name, name)) return SHIM_BASE + 4 * i;
    return 0;
}

const char *shim_name(uint32_t addr) {
    uint32_t i = (addr - SHIM_BASE) / 4;
    return i < shim_count ? shims[i].name : "?";
}

void dump_guest_stack(CPU *c) {
    fprintf(stderr, "  eax=%08x ecx=%08x edx=%08x ebx=%08x esp=%08x ebp=%08x esi=%08x edi=%08x\n", c->eax,
            c->ecx, c->edx, c->ebx, c->esp, c->ebp, c->esi, c->edi);
    fprintf(stderr, "  probable return addresses on guest stack:");
    int shown = 0;
    for (uint32_t a = c->esp; a < STACK_TOP && shown < 16; a += 4) {
        uint32_t v = MEM32(a);
        if (v >= guest_code_lo && v < guest_code_hi) {
            fprintf(stderr, " %08x", v);
            shown++;
        }
    }
    fputc('\n', stderr);
}

void host_backtrace(void) {
    void *bt[48];
    int n = backtrace(bt, 48);
    backtrace_symbols_fd(bt, n, 2);
}

void trap(CPU *c, uint32_t addr, const char *what) {
    uint32_t code = !strcmp(what, "div0") || !strcmp(what, "idiv") ? 0xC0000094u
                    : !strncmp(what, "div overflow", 12) || !strncmp(what, "idiv overflow", 13) ? 0xC0000095u
                                                                                               : 0;
    if (code) {
        seh_raise(c, code, 0, addr, 0, NULL);
        crash_report(c, code, addr, what);
        _exit(3);
    }
    fprintf(stderr, GENIE_TAG "TRAP at %08x: %s\n", addr, what);
    dump_guest_stack(c);
    host_backtrace();
    _exit(3);
}

static uint8_t *resume_flag;

/* AOE_STACK_ON=<shim>[:argidx=hexval] dumps the guest stack when that API is called. */
static char stack_on[128];
static int stack_arg = -1;
static uint32_t stack_val;

static void stack_on_init(void) {
    if (!getenv("AOE_STACK_ON")) return;
    snprintf(stack_on, sizeof stack_on, "%s", getenv("AOE_STACK_ON"));
    char *colon = strchr(stack_on, ':');
    if (colon) {
        *colon = 0;
        sscanf(colon + 1, "%d=%x", &stack_arg, &stack_val);
    }
}

/* AOE_FAULT_TEST=<shim>:<n>:av|div makes the n-th call of that API fault the
   way guest code would, to exercise the exception path end to end. */
static char fault_test_name[64], fault_test_kind[8];
static int fault_test_left;

static void fault_test(CPU *c, const char *name) {
    if (strcmp(name, fault_test_name) || --fault_test_left > 0) return;
    fault_test_name[0] = 0;
    LOG("fault test: injecting %s in %s", fault_test_kind, name);
    if (!strcmp(fault_test_kind, "div")) trap(c, MEM32(c->esp), "div0");
    else (void)*(volatile uint32_t *)(M + 0x10);
}

void dispatch(CPU *c, uint32_t target) {
    if (target >= guest_code_lo && target < guest_code_hi) {
        if (resume_flag[target - guest_code_lo] && resume_into(c, target)) return;
        GuestFn f = fn_table[target - guest_code_lo];
        if (f) {
            f(c);
            return;
        }
    } else if (target >= SHIM_BASE && target < SHIM_BASE + 4 * shim_count) {
        Shim *s = &shims[(target - SHIM_BASE) / 4];
        if (fault_test_name[0]) fault_test(c, s->name);
        if (s->fn) {
            if (stack_on[0] && !strcmp(stack_on, s->name) &&
                (stack_arg < 0 || MEM32(c->esp + 4 + 4 * stack_arg) == stack_val)) {
                fprintf(stderr, GENIE_TAG "%s called; guest stack:\n", s->name);
                dump_guest_stack(c);
                host_backtrace();
            }
            uint32_t a0 = MEM32(c->esp + 4), a1 = MEM32(c->esp + 8), a2 = MEM32(c->esp + 12),
                     ret = MEM32(c->esp);
            s->fn(c);
            if (trace_calls)
                LOG("call %s!%s(%08x, %08x, %08x) = %08x  [from %08x]", s->dll, s->name, a0, a1, a2, c->eax, ret);
            return;
        }
        fprintf(stderr, GENIE_TAG "UNIMPLEMENTED import %s!%s\n", s->dll, s->name);
        dump_guest_stack(c);
        _exit(4);
    }
    fprintf(stderr, GENIE_TAG "dispatch to unknown address %08x (add it to seeds.txt)\n", target);
    dump_guest_stack(c);
    host_backtrace();
    _exit(5);
}

/* Target of a guest jmp, in c->jump_target; a tail call so jump chains stay flat. */
void dispatch_jump(CPU *c) {
    uint32_t target = c->jump_target;
    if (target >= guest_code_lo && target < guest_code_hi && !resume_flag[target - guest_code_lo]) {
        GuestFn f = fn_table[target - guest_code_lo];
        if (f) TAILCALL f(c);
    }
    dispatch(c, target);
}

uint32_t guest_call(CPU *c, uint32_t fn, int nargs, ...) {
    uint32_t saved = c->esp;
    uint32_t args[16];
    va_list ap;
    va_start(ap, nargs);
    for (int i = 0; i < nargs; i++) args[i] = va_arg(ap, uint32_t);
    va_end(ap);
    for (int i = nargs - 1; i >= 0; i--) PUSH32(args[i]);
    PUSH32(RET_MAGIC);
    dispatch(c, fn);
    c->esp = saved;
    return c->eax;
}

uint64_t host_rdtsc(void) { return mach_absolute_time(); }

uint32_t fn_trace_root;
static int fn_trace_depth, fn_trace_max_depth = 3, fn_trace_dump_arg = -1;
static long fn_trace_lines;

/* AOE_FNTIME=<hex>[,<hex>...] times the outermost call of each listed guest
   function and logs calls, mean and worst duration, and share of wall time
   once a second. Every guest call pays for the check while it is on. */
#define FN_TIME_MAX 8
static struct {
    uint32_t addr;
    int depth;
    uint64_t start, total, worst;
    uint32_t calls;
} fn_time[FN_TIME_MAX];
static int fn_time_count;
static uint64_t fn_time_window;
static double ticks_per_us;

static void fn_time_init(const char *list) {
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    ticks_per_us = 1000.0 * tb.denom / tb.numer;
    for (const char *p = list; *p && fn_time_count < FN_TIME_MAX;) {
        char *end;
        fn_time[fn_time_count++].addr = (uint32_t)strtoul(p, &end, 16);
        p = *end == ',' ? end + 1 : end + strlen(end);
    }
    fn_trace_root = fn_time[0].addr;
    fn_time_window = mach_absolute_time();
}

static void fn_time_report(uint64_t now) {
    double window_us = (double)(now - fn_time_window) / ticks_per_us;
    for (int i = 0; i < fn_time_count; i++) {
        double total_us = (double)fn_time[i].total / ticks_per_us;
        LOG("fntime %08x: %u calls, mean %.0f us, worst %.0f us, %.1f%% of wall time", fn_time[i].addr,
            fn_time[i].calls, fn_time[i].calls ? total_us / fn_time[i].calls : 0,
            (double)fn_time[i].worst / ticks_per_us, 100.0 * total_us / window_us);
        fn_time[i].total = fn_time[i].worst = 0;
        fn_time[i].calls = 0;
    }
    fn_time_window = now;
}

static bool fn_time_enter(FnFrame *f) {
    if (!fn_time_count) return false;
    for (int i = 0; i < fn_time_count; i++) {
        if (fn_time[i].addr != f->addr) continue;
        if (fn_time[i].depth++ == 0) fn_time[i].start = mach_absolute_time();
        f->active = 1;
    }
    return true;
}

static void fn_time_leave(FnFrame *f) {
    uint64_t now = mach_absolute_time();
    for (int i = 0; i < fn_time_count; i++) {
        if (fn_time[i].addr != f->addr || --fn_time[i].depth) continue;
        uint64_t d = now - fn_time[i].start;
        fn_time[i].total += d;
        fn_time[i].calls++;
        if (d > fn_time[i].worst) fn_time[i].worst = d;
    }
    if ((double)(now - fn_time_window) >= 1e6 * ticks_per_us) fn_time_report(now);
}

void fn_trace_enter(FnFrame *f) {
    if (fn_time_enter(f)) return;
    if (!fn_trace_depth && f->addr != fn_trace_root) return;
    f->active = 1;
    for (int i = 0; i < 4; i++) f->args[i] = MEM32(f->c->esp + 4 + 4 * i);
    if (fn_trace_depth <= fn_trace_max_depth && fn_trace_lines++ < 200000)
        fprintf(stderr, "%*s-> %08x ecx=%08x args=%08x %08x %08x\n", 2 * fn_trace_depth, "", f->addr, f->c->ecx,
                MEM32(f->c->esp + 4), MEM32(f->c->esp + 8), MEM32(f->c->esp + 12));
    fn_trace_depth++;
}

void fn_trace_leave(FnFrame *f) {
    if (fn_time_count) {
        fn_time_leave(f);
        return;
    }
    fn_trace_depth--;
    if (fn_trace_depth <= fn_trace_max_depth && fn_trace_lines++ < 200000)
        fprintf(stderr, "%*s<- %08x eax=%08x\n", 2 * fn_trace_depth, "", f->addr, f->c->eax);
    if (fn_trace_dump_arg >= 0 && f->addr == fn_trace_root) {
        uint32_t p = f->args[fn_trace_dump_arg];
        fprintf(stderr, "   arg%d %08x:", fn_trace_dump_arg, p);
        for (int i = 0; p >= 0x10000 && i < 32; i++) fprintf(stderr, " %02x", MEM8(p + i));
        fprintf(stderr, "\n");
    }
}

void rep_movs(CPU *c, int size) {
    uint32_t n = c->ecx;
    if (!n) return;
    uint32_t bytes = n * size;
    if (!c->df && (c->edi <= c->esi || c->edi >= c->esi + bytes)) {
        memmove(M + c->edi, M + c->esi, bytes);
        c->esi += bytes;
        c->edi += bytes;
    } else {
        int32_t st = c->df ? -size : size;
        for (; n; n--) {
            memmove(M + c->edi, M + c->esi, size);
            c->esi += st;
            c->edi += st;
        }
    }
    c->ecx = 0;
}

void rep_stos(CPU *c, int size) {
    uint32_t n = c->ecx;
    if (!n) return;
    if (!c->df && size == 1) {
        memset(M + c->edi, (uint8_t)c->eax, n);
        c->edi += n;
    } else {
        int32_t st = c->df ? -size : size;
        for (; n; n--) {
            memcpy(M + c->edi, &c->eax, size);
            c->edi += st;
        }
    }
    c->ecx = 0;
}

void fpu_init(CPU *c) {
    c->fpu_cw = 0x027F;
    c->fpu_sw = 0;
    c->top = 0;
}

void fpu_ldenv(CPU *c, uint32_t a) {
    c->fpu_cw = MEM16(a);
    c->fpu_sw = MEM16(a + 4);
    c->top = (c->fpu_sw >> 11) & 7;
}

void fpu_stenv(CPU *c, uint32_t a) {
    memset(M + a, 0, 28);
    MEM16(a) = c->fpu_cw;
    MEM16(a + 4) = FPU_SW(c);
    MEM16(a + 8) = 0xFFFF;
}

void fpu_fnsave(CPU *c, uint32_t a) {
    fpu_stenv(c, a);
    for (int i = 0; i < 8; i++) STF80(a + 28 + 10 * i, ST(i));
    fpu_init(c);
}

void fpu_frstor(CPU *c, uint32_t a) {
    fpu_ldenv(c, a);
    for (int i = 0; i < 8; i++) ST(i) = LDF80(a + 28 + 10 * i);
}

double LDF80(uint32_t a) {
    uint64_t mant = MEM64(a);
    uint16_t se = MEM16(a + 8);
    int exp = se & 0x7FFF;
    double v;
    if (exp == 0 && mant == 0) v = 0;
    else if (exp == 0x7FFF) v = (mant << 1) ? NAN : INFINITY;
    else v = ldexp((double)mant, exp - 16383 - 63);
    return (se & 0x8000) ? -v : v;
}

void STF80(uint32_t a, double v) {
    uint16_t sign = signbit(v) ? 0x8000 : 0;
    v = fabs(v);
    uint64_t mant = 0;
    int exp = 0;
    if (isnan(v)) {
        exp = 0x7FFF;
        mant = 0xC000000000000000ULL;
    } else if (isinf(v)) {
        exp = 0x7FFF;
        mant = 0x8000000000000000ULL;
    } else if (v != 0) {
        int e;
        double f = frexp(v, &e);
        mant = (uint64_t)ldexp(f, 64);
        exp = e - 1 + 16383;
    }
    MEM64(a) = mant;
    MEM16(a + 8) = sign | (uint16_t)exp;
}

static uint32_t rd32(const uint8_t *d, uint32_t o) { return *(const uint32_t *)(d + o); }
static uint16_t rd16(const uint8_t *d, uint32_t o) { return *(const uint16_t *)(d + o); }

static const struct {
    const char *dll;
    int ord;
    const char *name;
} ordinals[] = {
    {"DSOUND.dll", 1, "DirectSoundCreate"},     {"DPLAYX.dll", 1, "DirectPlayCreate"},
    {"DPLAYX.dll", 2, "DirectPlayEnumerateA"},  {"DPLAYX.dll", 4, "DirectPlayLobbyCreateA"},
    {"WSOCK32.dll", 52, "gethostbyname"},       {"WSOCK32.dll", 57, "gethostname"},
    {"WSOCK32.dll", 115, "WSAStartup"},         {"WSOCK32.dll", 116, "WSACleanup"},
};

static char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *len = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc(*len);
    if (fread(buf, 1, *len, f) != *len) {
        free(buf);
        buf = NULL;
    }
    fclose(f);
    return buf;
}

static void load_exe(const char *path) {
    size_t len;
    uint8_t *d = (uint8_t *)read_file(path, &len);
    if (!d) {
        fprintf(stderr, "cannot read %s\n", path);
        exit(1);
    }
    uint32_t pe = rd32(d, 0x3c), opt = pe + 24;
    uint32_t base = rd32(d, opt + 28);
    if (base != IMAGE_BASE) {
        fprintf(stderr, "unexpected image base %08x\n", base);
        exit(1);
    }
    memcpy(M + base, d, rd32(d, opt + 60));
    uint16_t nsec = rd16(d, pe + 6), osz = rd16(d, pe + 20);
    for (int i = 0; i < nsec; i++) {
        uint32_t s = opt + osz + 40 * i;
        uint32_t va = rd32(d, s + 12), rsize = rd32(d, s + 16), raw = rd32(d, s + 20);
        memcpy(M + base + va, d + raw, rsize);
    }
    uint32_t imp = rd32(d, opt + 104);
    int missing = 0;
    for (uint32_t desc = base + imp; MEM32(desc + 12); desc += 20) {
        const char *dll = gstr(base + MEM32(desc + 12));
        uint32_t oft = MEM32(desc) ? base + MEM32(desc) : base + MEM32(desc + 16);
        uint32_t iat = base + MEM32(desc + 16);
        for (; MEM32(oft); oft += 4, iat += 4) {
            uint32_t e = MEM32(oft);
            const char *name = NULL;
            char buf[64];
            if (e & 0x80000000u) {
                for (size_t k = 0; k < sizeof ordinals / sizeof *ordinals; k++)
                    if (!strcasecmp(ordinals[k].dll, dll) && ordinals[k].ord == (int)(e & 0xffff))
                        name = ordinals[k].name;
                if (!name) {
                    snprintf(buf, sizeof buf, "#%u", e & 0xffff);
                    name = strdup(buf);
                }
            } else {
                name = gstr(base + e + 2);
            }
            char dllname[64];
            snprintf(dllname, sizeof dllname, "%s", dll);
            char *dot = strchr(dllname, '.');
            if (dot) *dot = 0;
            uint32_t addr = shim_lookup(dllname, name);
            if (!addr) {
                addr = shim_alloc(strdup(dllname), name, NULL);
                missing++;
            }
            MEM32(iat) = addr;
        }
    }
    LOG("loaded %s: %d imports not yet implemented", path, missing);
    free(d);
}

static void build_fn_table(void) {
    fn_table = calloc(guest_code_hi - guest_code_lo, sizeof(GuestFn));
    for (unsigned i = 0; i < guest_func_count; i++)
        fn_table[guest_funcs[i].addr - guest_code_lo] = guest_funcs[i].fn;
    resume_flag = calloc(guest_code_hi - guest_code_lo, 1);
    for (unsigned i = 0; i < guest_resume_count; i++) resume_flag[guest_resume[i].target - guest_code_lo] = 1;
}

/* A guest memory fault becomes an EXCEPTION_ACCESS_VIOLATION delivered through
   the guest's SEH chain. Handlers run on this stack inside the signal handler;
   SA_NODEFER keeps the signal unblocked because a handled exception leaves by
   longjmp and never returns through the kernel's signal frame. */
static void on_fault(int sig, siginfo_t *si, void *uc) {
    (void)uc;
    static int depth;
    uintptr_t a = (uintptr_t)si->si_addr;
    bool guest = a >= GUEST_BASE && a < GUEST_BASE + 0x100000000ULL;
    if (guest && depth == 0) {
        depth++;
        uint32_t params[2] = {1, (uint32_t)(a - GUEST_BASE)};
        LOG("access violation at guest address %08x; dispatching to SEH", params[1]);
        seh_raise(&g_main_cpu, 0xC0000005u, 0, 0, 2, params);
        depth--;
        crash_report(&g_main_cpu, 0xC0000005u, 0, "access violation was not handled");
        _exit(6);
    }
    if (guest)
        fprintf(stderr, GENIE_TAG "signal %d: guest memory fault at %08lx while handling an exception\n", sig,
                (unsigned long)(a - GUEST_BASE));
    else
        fprintf(stderr, GENIE_TAG "signal %d: host fault at %p\n", sig, si->si_addr);
    dump_guest_stack(&g_main_cpu);
    host_backtrace();
    _exit(6);
}

static void init_tib(CPU *c) {
    c->fs_base = TIB_ADDR;
    MEM32(TIB_ADDR + 0x00) = 0xFFFFFFFFu;
    MEM32(TIB_ADDR + 0x04) = STACK_TOP;
    MEM32(TIB_ADDR + 0x08) = STACK_TOP - STACK_SIZE;
    MEM32(TIB_ADDR + 0x18) = TIB_ADDR;
    MEM32(TIB_ADDR + 0x20) = 0x1000;
    MEM32(TIB_ADDR + 0x24) = 0x1004;
    MEM32(TIB_ADDR + 0x2C) = TIB_ADDR + 0x800;
    MEM32(TIB_ADDR + 0x30) = TIB_ADDR + 0x1000;
}

int aoe_main(int argc, char **argv) {
    if (argc > 1) game_root = argv[1];
    if (!user_root) user_root = getenv("AOE_USER_DIR") ? getenv("AOE_USER_DIR") : game_root;
    mkdir(user_root, 0755);
    for (int i = 2; i < argc; i++) {
        size_t used = strlen(game_args);
        snprintf(game_args + used, sizeof game_args - used, " %s", argv[i]);
    }
    trace_calls = getenv("AOE_TRACE") != NULL;
    stack_on_init();
    if (getenv("AOE_FNTRACE")) fn_trace_root = (uint32_t)strtoul(getenv("AOE_FNTRACE"), NULL, 16);
    if (getenv("AOE_FNTRACE_DEPTH")) fn_trace_max_depth = atoi(getenv("AOE_FNTRACE_DEPTH"));
    if (getenv("AOE_FNTIME")) fn_time_init(getenv("AOE_FNTIME"));
    if (getenv("AOE_FNTRACE_DUMP")) fn_trace_dump_arg = atoi(getenv("AOE_FNTRACE_DUMP"));
    if (getenv("AOE_FAULT_TEST"))
        sscanf(getenv("AOE_FAULT_TEST"), "%63[^:]:%d:%7s", fault_test_name, &fault_test_left, fault_test_kind);

    void *arena = mmap(NULL, 0x100000000ULL + 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE,
                       -1, 0);
    if (arena == MAP_FAILED) {
        fprintf(stderr, "could not map the 4 GB guest arena\n");
        return 1;
    }
    guest_mem_set(arena);
    mprotect(arena, 0x10000, PROT_NONE);

    struct sigaction sa = {0};
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);

    user32_init();

    char exe[1024];
    snprintf(exe, sizeof exe, "%s/" GENIE_EXE, game_root);
    load_exe(exe);
    build_fn_table();
    resources_init();

    CPU *c = &g_main_cpu;
    fpu_init(c);
    init_tib(c);
    c->esp = STACK_TOP - 64;
    LOG("starting guest at %08x (%u functions)", guest_entry, guest_func_count);
    guest_call(c, guest_entry, 0);
    LOG("guest entry returned eax=%08x", c->eax);
    return (int)c->eax;
}
