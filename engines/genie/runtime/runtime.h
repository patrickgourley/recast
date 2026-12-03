#pragma once
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#include "cpu.h"
#include "game_config.h"

typedef void (*GuestFn)(CPU *c);
typedef struct {
    uint32_t addr;
    GuestFn fn;
} GuestFunc;

extern const GuestFunc guest_funcs[];
extern const unsigned guest_func_count;
typedef struct {
    uint32_t target, owner;
} GuestResume;
extern const GuestResume guest_resume[];
extern const unsigned guest_resume_count;
bool resume_into(CPU *c, uint32_t target);
void seh_raise(CPU *c, uint32_t code, uint32_t flags, uint32_t eip, uint32_t nparams, const uint32_t *params);
void seh_init(void);
void crash_report(CPU *c, uint32_t code, uint32_t eip, const char *what);
extern CPU g_main_cpu;
void dump_guest_stack(CPU *c);
void host_backtrace(void);
extern const uint32_t guest_entry, guest_code_lo, guest_code_hi;

/* Host-implemented functions live at fake guest addresses in this range. */
#define SHIM_BASE 0xEE000000u
#define SHIM_MAX 8192u
#define RET_MAGIC 0xEDFFFFF0u

#define IMAGE_BASE 0x00400000u
#define STACK_TOP 0x00380000u
#define STACK_SIZE 0x00200000u
#define TIB_ADDR 0x7FFD0000u
#define HEAP_LO 0x10000000u
#define HEAP_HI 0x70000000u
#define VALLOC_LO 0x80000000u
#define VALLOC_HI 0xE0000000u

void shim_register(const char *dll, const char *name, GuestFn fn);
uint32_t shim_lookup(const char *dll, const char *name);
uint32_t shim_lookup_any(const char *name);
uint32_t shim_placeholder(const char *dll, const char *name);
const char *shim_name(uint32_t addr);

#define ARG(i) MEM32(c->esp + 4 + 4 * (i))

/* Declares a stdcall Win32 function: body returns the value for EAX and the
   wrapper pops the return address plus nargs dwords, as the callee would. */
#define WINAPI_SHIM(dll, name, nargs)                                                   \
    static uint32_t impl_##dll##_##name(CPU *c);                                        \
    static void shim_##dll##_##name(CPU *c) {                                           \
        c->eax = impl_##dll##_##name(c);                                                \
        c->esp += 4 + 4 * (nargs);                                                      \
    }                                                                                   \
    __attribute__((constructor)) static void reg_##dll##_##name(void) {                 \
        shim_register(#dll, #name, shim_##dll##_##name);                                \
    }                                                                                   \
    static uint32_t impl_##dll##_##name(CPU *c)

/* Same, but the body handles the stack itself (cdecl/varargs). */
#define RAW_SHIM(dll, name)                                                             \
    static void shim_##dll##_##name(CPU *c);                                            \
    __attribute__((constructor)) static void reg_##dll##_##name(void) {                 \
        shim_register(#dll, #name, shim_##dll##_##name);                                \
    }                                                                                   \
    static void shim_##dll##_##name(CPU *c)

uint32_t guest_call(CPU *c, uint32_t fn, int nargs, ...);
CPU *main_cpu(void);

uint32_t gmalloc(uint32_t size);
uint32_t gcalloc(uint32_t size);
void gfree(uint32_t p);
uint32_t grealloc(uint32_t p, uint32_t size);
uint32_t gsize(uint32_t p);
enum { VM_FREE, VM_RESERVED, VM_COMMITTED };
typedef struct {
    uint32_t base, alloc_base, size;
    int state;
} VmInfo;
uint32_t vm_reserve(uint32_t addr, uint32_t size);
uint32_t vm_commit(uint32_t addr, uint32_t size);
uint32_t vm_alloc(uint32_t size);
bool vm_decommit(uint32_t addr, uint32_t size);
uint32_t vm_release(uint32_t base);
void vm_query(uint32_t addr, VmInfo *out);

static inline char *gstr(uint32_t a) { return a ? (char *)(M + a) : NULL; }
static inline void *gptr(uint32_t a) { return a ? (void *)(M + a) : NULL; }
uint32_t gstrdup(const char *s);
void gstrncpy(uint32_t dst, const char *src, uint32_t n);

void set_last_error(uint32_t e);
uint32_t get_last_error(void);

extern int trace_calls;
void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define LOG(...) logf_(__VA_ARGS__)
#define STUB_LOG(name) LOG("stub: %s", name)

void guest_mem_set(void *base);
extern const char *game_root;
extern const char *user_root;
bool host_path_write(const char *guest, char *out, size_t n, bool keep_contents);
extern char game_args[256];
bool host_path(const char *guest, char *out, size_t n);

uint32_t handle_new(int type, void *obj);
void *handle_get(uint32_t h, int type);
void handle_close(uint32_t h);
enum { H_FILE = 1, H_FIND, H_MUTEX, H_SEM, H_EVENT, H_KEY, H_HEAP, H_MAPPING, H_GDI, H_MODULE, H_MMIO };

uint32_t com_vtable(const char *iface, const char *fallback, const char *const *methods, int n);
uint32_t com_object(uint32_t vtbl, uint32_t extra_size);

void resources_init(void);
uint32_t module_load_resources(const char *path, uint32_t *base_out);
bool res_find(uint32_t module, uint32_t type, uint32_t name, uint32_t *data, uint32_t *size);
int res_load_string(uint32_t module, uint32_t id, char *out, int max);
