#include "host_compat.h"
#include <fcntl.h>
#include <unistd.h>

#include "runtime.h"

/* Win32 structured exception handling over the guest's fs:[0] chain.
   Handlers are guest code (the CRT's _except_handler3 and the C++ frame
   handler) and are called exactly as Windows would; the only host-specific
   part is how control re-enters an __except body, see resume_into(). */

#define EXCEPTION_NONCONTINUABLE 0x1u
#define EXCEPTION_UNWINDING 0x2u
#define EXCEPTION_EXIT_UNWIND 0x4u
#define ExceptionContinueExecution 0u
#define CHAIN_END 0xFFFFFFFFu
#define EXCEPTION_RECORD_SIZE 80u
#define CONTEXT_SIZE 0x2CCu

ResumeFrame *resume_top;
static uint32_t top_level_filter;

static uint32_t chain_head(void) { return MEM32(TIB_ADDR); }
static void set_chain_head(uint32_t rec) { MEM32(TIB_ADDR) = rec; }

static bool valid_frame(uint32_t rec) {
    return rec != CHAIN_END && rec >= STACK_TOP - STACK_SIZE && rec < STACK_TOP && !(rec & 3);
}

static uint32_t write_record(uint32_t at, uint32_t code, uint32_t flags, uint32_t eip, uint32_t nparams,
                             const uint32_t *params) {
    memset(M + at, 0, EXCEPTION_RECORD_SIZE);
    MEM32(at) = code;
    MEM32(at + 4) = flags;
    MEM32(at + 12) = eip;
    if (nparams > 15) nparams = 15;
    MEM32(at + 16) = nparams;
    for (uint32_t i = 0; i < nparams; i++) MEM32(at + 20 + 4 * i) = params[i];
    return at;
}

static uint32_t write_context(uint32_t at, const CPU *c, uint32_t eip, uint32_t esp) {
    memset(M + at, 0, CONTEXT_SIZE);
    MEM32(at) = 0x10007;
    MEM32(at + 0x9c) = c->edi;
    MEM32(at + 0xa0) = c->esi;
    MEM32(at + 0xa4) = c->ebx;
    MEM32(at + 0xa8) = c->edx;
    MEM32(at + 0xac) = c->ecx;
    MEM32(at + 0xb0) = c->eax;
    MEM32(at + 0xb4) = c->ebp;
    MEM32(at + 0xb8) = eip;
    MEM32(at + 0xbc) = 0x1b;
    MEM32(at + 0xc0) = 0x202;
    MEM32(at + 0xc4) = esp;
    MEM32(at + 0xc8) = 0x23;
    return at;
}

/* Runs each registered handler, innermost first, the way ntdll's
   RtlDispatchException does. A handler that accepts the exception never
   returns here: it unwinds and resumes in its __except body. */
void seh_raise(CPU *c, uint32_t code, uint32_t flags, uint32_t eip, uint32_t nparams, const uint32_t *params) {
    CPU saved = *c;
    uint32_t esp = c->esp;
    c->esp = (c->esp - 0x400) & ~0xFu;
    uint32_t rec = write_record(c->esp + 0x10, code, flags, eip, nparams, params);
    uint32_t ctx = write_context(rec + EXCEPTION_RECORD_SIZE, &saved, eip, esp);
    uint32_t dispatcher_ctx = ctx + CONTEXT_SIZE;
    MEM32(dispatcher_ctx) = 0;
    LOG("exception %08x at %08x: dispatching through SEH chain", code, eip);
    for (uint32_t frame = chain_head(); valid_frame(frame); frame = MEM32(frame)) {
        uint32_t handler = MEM32(frame + 4);
        uint32_t r = guest_call(c, handler, 4, rec, frame, ctx, dispatcher_ctx);
        if (r == ExceptionContinueExecution && !(flags & EXCEPTION_NONCONTINUABLE)) {
            uint32_t keep_esp = saved.esp;
            *c = saved;
            c->esp = keep_esp;
            return;
        }
    }
    *c = saved;
}

/* Called from an __except dispatch in place of entering the body as a new
   function: finds the owner's live frame and longjmps into it. */
bool resume_into(CPU *c, uint32_t target) {
    for (ResumeFrame *f = resume_top; f; f = f->prev) {
        if (f->ebp != c->ebp) continue;
        for (unsigned i = 0; i < guest_resume_count; i++) {
            if (guest_resume[i].target == target && guest_resume[i].owner == f->owner) {
                f->target = target;
                resume_top = f;
                _longjmp(f->jb, 1);
            }
        }
    }
    return false;
}

WINAPI_SHIM(KERNEL32, RaiseException, 4) {
    uint32_t code = ARG(0), flags = ARG(1) & EXCEPTION_NONCONTINUABLE, n = ARG(2), args = ARG(3);
    uint32_t params[15] = {0};
    for (uint32_t i = 0; i < n && i < 15 && args; i++) params[i] = MEM32(args + 4 * i);
    uint32_t ret = MEM32(c->esp);
    seh_raise(c, code, flags, ret, n, params);
    if (flags & EXCEPTION_NONCONTINUABLE) {
        crash_report(c, code, ret, "noncontinuable exception was not handled");
        _exit(7);
    }
    return 0;
}

/* Calls the handler of every frame above target_frame with the unwinding flag
   set (running __finally blocks and destructors) and unlinks them. */
WINAPI_SHIM(KERNEL32, RtlUnwind, 4) {
    uint32_t target_frame = ARG(0), exrec = ARG(2), retval = ARG(3);
    uint32_t saved_esp = c->esp;
    c->esp = (c->esp - 0x400) & ~0xFu;
    uint32_t rec = c->esp + 0x10;
    if (exrec) memcpy(M + rec, M + exrec, EXCEPTION_RECORD_SIZE);
    else write_record(rec, 0xC0000027u, 0, MEM32(saved_esp), 0, NULL);
    MEM32(rec + 4) |= EXCEPTION_UNWINDING | (target_frame ? 0 : EXCEPTION_EXIT_UNWIND);
    uint32_t ctx = write_context(rec + EXCEPTION_RECORD_SIZE, c, MEM32(saved_esp), saved_esp);
    uint32_t dispatcher_ctx = ctx + CONTEXT_SIZE;
    MEM32(dispatcher_ctx) = 0;
    uint32_t frame = chain_head();
    while (valid_frame(frame) && frame != target_frame) {
        uint32_t next = MEM32(frame);
        uint32_t ebx = c->ebx, esi = c->esi, edi = c->edi, ebp = c->ebp;
        guest_call(c, MEM32(frame + 4), 4, rec, frame, ctx, dispatcher_ctx);
        c->ebx = ebx, c->esi = esi, c->edi = edi, c->ebp = ebp;
        set_chain_head(next);
        frame = next;
    }
    c->esp = saved_esp;
    return retval;
}

WINAPI_SHIM(KERNEL32, SetUnhandledExceptionFilter, 1) {
    uint32_t prev = top_level_filter;
    top_level_filter = ARG(0);
    return prev;
}

/* The CRT's outermost __except filter ends up here for exceptions nothing
   else claimed. Write the crash report, give the game's registered filter its
   chance, then let the CRT's __except body exit the process. */
WINAPI_SHIM(KERNEL32, UnhandledExceptionFilter, 1) {
    uint32_t ep = ARG(0), rec = MEM32(ep);
    uint32_t code = MEM32(rec), addr = MEM32(rec + 12);
    crash_report(c, code, addr, "unhandled exception");
    static bool in_filter;
    if (top_level_filter && !in_filter) {
        in_filter = true;
        uint32_t r = guest_call(c, top_level_filter, 1, ep);
        in_filter = false;
        if (r) return r;
    }
    return 1;
}

static const char *exception_name(uint32_t code) {
    switch (code) {
    case 0xC0000005u: return "access violation";
    case 0xC0000094u: return "integer divide by zero";
    case 0xC0000095u: return "integer overflow";
    case 0xC00000FDu: return "stack overflow";
    case 0xE06D7363u: return "C++ exception";
    }
    return "exception";
}

/* Written to stderr and <game>/crash.txt so failures on a device without a
   console still leave something to read. */
void crash_report(CPU *c, uint32_t code, uint32_t eip, const char *what) {
    char path[1024];
    snprintf(path, sizeof path, "%s/crash.txt", user_root);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    for (int pass = 0; pass < 2; pass++) {
        int out = pass == 0 ? 2 : fd;
        if (out < 0) continue;
        dprintf(out, GENIE_TAG "CRASH: %s — %s %08x at guest %08x\n", what, exception_name(code), code, eip);
        dprintf(out, "  eax=%08x ecx=%08x edx=%08x ebx=%08x esp=%08x ebp=%08x esi=%08x edi=%08x\n", c->eax, c->ecx,
                c->edx, c->ebx, c->esp, c->ebp, c->esi, c->edi);
        dprintf(out, "  guest return addresses:");
        int shown = 0;
        for (uint32_t a = c->esp; a < STACK_TOP && shown < 24; a += 4) {
            uint32_t v = MEM32(a);
            if (v >= guest_code_lo && v < guest_code_hi) {
                dprintf(out, " %08x", v);
                shown++;
            }
        }
        dprintf(out, "\n  host backtrace (guest functions are f_<address>):\n");
        void *bt[64];
        int n = backtrace(bt, 64);
        backtrace_symbols_fd(bt, n, out);
    }
    if (fd >= 0) close(fd);
}
