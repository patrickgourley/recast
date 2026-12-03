#pragma once
#include <math.h>
#include <setjmp.h>
#include <stdint.h>
#include <string.h>

typedef struct CPU {
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;
    uint32_t df;
    uint32_t fs_base;
    double st[8];
    uint32_t top;
    uint16_t fpu_cw, fpu_sw;
    uint32_t jump_target;
} CPU;

/* The guest's 4 GB address space is one host mapping made at startup, wherever
   the OS puts it (iOS has no room at a fixed high address). The base is defined
   writable in guest_mem.c but declared const here, so compiled guest code may
   keep it in a register across guest stores; it is set once before any guest
   code runs. */
extern uint8_t *const aoe_guest_mem;
#define M aoe_guest_mem
#define GUEST_BASE ((uintptr_t)aoe_guest_mem)

typedef uint16_t u16u __attribute__((aligned(1), may_alias));
typedef uint32_t u32u __attribute__((aligned(1), may_alias));
typedef uint64_t u64u __attribute__((aligned(1), may_alias));

#define MEM8(a) (*(uint8_t *)(M + (uint32_t)(a)))
#define MEM16(a) (*(u16u *)(M + (uint32_t)(a)))
#define MEM32(a) (*(u32u *)(M + (uint32_t)(a)))
#define MEM64(a) (*(u64u *)(M + (uint32_t)(a)))
#define R16(r) (*(u16u *)&(r))
#define R8L(r) (*(uint8_t *)&(r))
#define R8H(r) (((uint8_t *)&(r))[1])

#define PUSH32(v) do { uint32_t v_ = (v); c->esp -= 4; MEM32(c->esp) = v_; } while (0)
#define POP32() (c->esp += 4, MEM32(c->esp - 4))
#define PARITY(v) (!(__builtin_popcount((uint32_t)(v) & 0xff) & 1))

#define ST(i) (c->st[(c->top + (i)) & 7])
#define FPUSH(v) do { double v_ = (v); c->top = (c->top - 1) & 7; c->st[c->top] = v_; } while (0)
#define FPOP() (c->top = (c->top + 1) & 7)
#define FPU_SW(c) ((uint16_t)(((c)->fpu_sw & ~0x3800) | (((c)->top & 7) << 11)))

void dispatch(CPU *c, uint32_t target);

/* Resume points for functions that own a __try/__except. When the CRT's
   exception handler transfers control to an __except body, dispatch() finds
   the live frame of the owning function (matched on ebp) and longjmps back
   into it, discarding the host frames of everything the guest unwound. */
typedef struct ResumeFrame {
    jmp_buf jb;
    uint32_t owner, ebp, target;
    struct ResumeFrame *prev;
} ResumeFrame;
extern ResumeFrame *resume_top;
static inline void resume_leave(ResumeFrame *f) { resume_top = f->prev; }
static inline uint32_t resume_target(const volatile ResumeFrame *f) { return f->target; }
#define RESUME_PROLOGUE(owner_)                                                         \
    ResumeFrame rf_ __attribute__((cleanup(resume_leave)));                            \
    rf_.owner = (owner_);                                                               \
    rf_.ebp = c->esp - 4;                                                               \
    rf_.prev = resume_top;                                                              \
    resume_top = &rf_;                                                                  \
    if (_setjmp(rf_.jb))

/* Optional call tracing: AOE_FNTRACE=<hex addr> logs every guest call made
   (transitively) while that function is running. */
typedef struct {
    CPU *c;
    uint32_t addr;
    int active;
    uint32_t args[4];
} FnFrame;
extern uint32_t fn_trace_root;
void fn_trace_enter(FnFrame *f);
void fn_trace_leave(FnFrame *f);
#define FN_PROLOGUE(a)                                                                  \
    FnFrame fnf_ = {c, (a), 0};                                                         \
    if (__builtin_expect(fn_trace_root != 0, 0)) fn_trace_enter(&fnf_)
#define FN_LEAVE()                                                                      \
    do {                                                                                \
        if (__builtin_expect(fnf_.active, 0)) fn_trace_leave(&fnf_);                    \
    } while (0)

/* Jumps out of a guest function compile to guaranteed tail calls: the sprite
   renderer's threaded code chains thousands of them per sprite. */
#define TAILCALL __attribute__((musttail)) return
void dispatch_jump(CPU *c);
void trap(CPU *c, uint32_t addr, const char *what) __attribute__((noreturn));
uint64_t host_rdtsc(void);
void rep_movs(CPU *c, int size);
void rep_stos(CPU *c, int size);
void fpu_init(CPU *c);
void fpu_ldenv(CPU *c, uint32_t a);
void fpu_stenv(CPU *c, uint32_t a);
void fpu_fnsave(CPU *c, uint32_t a);
void fpu_frstor(CPU *c, uint32_t a);
double LDF80(uint32_t a);
void STF80(uint32_t a, double v);

static inline float LDF32(uint32_t a) { float f; memcpy(&f, M + a, 4); return f; }
static inline double LDF64(uint32_t a) { double f; memcpy(&f, M + a, 8); return f; }
static inline void STF32(uint32_t a, float f) { memcpy(M + a, &f, 4); }
static inline void STF64(uint32_t a, double f) { memcpy(M + a, &f, 8); }

static inline uint16_t FCMP(double a, double b) {
    if (a > b) return 0;
    if (a < b) return 0x100;
    if (a == b) return 0x4000;
    return 0x4500;
}

static inline double fpu_round(CPU *c, double v) {
    switch ((c->fpu_cw >> 10) & 3) {
    case 0: return nearbyint(v);
    case 1: return floor(v);
    case 2: return ceil(v);
    default: return trunc(v);
    }
}

static inline int32_t fist32(CPU *c, double v) {
    double r = fpu_round(c, v);
    if (!(r >= -2147483648.0 && r <= 2147483647.0)) return INT32_MIN;
    return (int32_t)r;
}

static inline int16_t fist16(CPU *c, double v) {
    double r = fpu_round(c, v);
    if (!(r >= -32768.0 && r <= 32767.0)) return INT16_MIN;
    return (int16_t)r;
}

static inline int64_t fist64(CPU *c, double v) {
    double r = fpu_round(c, v);
    if (!(r >= -9223372036854775808.0 && r < 9223372036854775808.0)) return INT64_MIN;
    return (int64_t)r;
}

static inline uint16_t fxam(double v) {
    uint16_t c1 = signbit(v) ? 0x200 : 0;
    if (isnan(v)) return c1 | 0x100;
    if (isinf(v)) return c1 | 0x500;
    if (v == 0) return c1 | 0x4000;
    return c1 | 0x400;
}
