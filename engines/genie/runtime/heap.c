#include <pthread.h>

#include "runtime.h"

/* Size-class allocator over the guest heap region. Blocks carry a 16-byte
   header: [class or 0xFF for large][requested size][block bytes][magic]. */
#define HDR 16u
#define MAGIC 0xA0E2B10Cu
#define MIN_CLASS 5
#define MAX_CLASS 20

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t brk_ = HEAP_LO;
static uint32_t free_list[MAX_CLASS + 1];
static uint32_t large_free;
static uint32_t valloc_brk = VALLOC_LO;

static uint32_t bump(uint32_t bytes) {
    if (brk_ + bytes > HEAP_HI || brk_ + bytes < brk_) {
        fprintf(stderr, GENIE_TAG "guest heap exhausted\n");
        abort();
    }
    uint32_t p = brk_;
    brk_ += bytes;
    return p;
}

uint32_t gmalloc(uint32_t size) {
    uint32_t need = size + HDR;
    pthread_mutex_lock(&lock);
    uint32_t blk;
    uint32_t cls;
    uint32_t bytes;
    if (need <= (1u << MAX_CLASS)) {
        cls = MIN_CLASS;
        while ((1u << cls) < need) cls++;
        bytes = 1u << cls;
        blk = free_list[cls];
        if (blk) free_list[cls] = MEM32(blk + HDR);
        else blk = bump(bytes);
    } else {
        cls = 0xFF;
        bytes = (need + 0xFFFF) & ~0xFFFFu;
        uint32_t *prev = &large_free;
        blk = 0;
        for (uint32_t b = large_free; b; prev = (uint32_t *)&MEM32(b + HDR), b = MEM32(b + HDR)) {
            if (MEM32(b + 8) >= bytes) {
                *prev = MEM32(b + HDR);
                blk = b;
                bytes = MEM32(b + 8);
                break;
            }
        }
        if (!blk) blk = bump(bytes);
    }
    pthread_mutex_unlock(&lock);
    MEM32(blk) = cls;
    MEM32(blk + 4) = size;
    MEM32(blk + 8) = bytes;
    MEM32(blk + 12) = MAGIC;
    return blk + HDR;
}

uint32_t gcalloc(uint32_t size) {
    uint32_t p = gmalloc(size);
    memset(M + p, 0, size);
    return p;
}

void gfree(uint32_t p) {
    if (!p) return;
    uint32_t blk = p - HDR;
    if (MEM32(blk + 12) != MAGIC) {
        LOG("gfree: bad pointer %08x", p);
        return;
    }
    MEM32(blk + 12) = 0;
    uint32_t cls = MEM32(blk);
    pthread_mutex_lock(&lock);
    if (cls == 0xFF) {
        MEM32(blk + HDR) = large_free;
        large_free = blk;
    } else {
        MEM32(blk + HDR) = free_list[cls];
        free_list[cls] = blk;
    }
    MEM32(blk + 12) = 0;
    pthread_mutex_unlock(&lock);
}

uint32_t gsize(uint32_t p) {
    if (!p || MEM32(p - HDR + 12) != MAGIC) return 0;
    return MEM32(p - HDR + 4);
}

uint32_t grealloc(uint32_t p, uint32_t size) {
    if (!p) return gmalloc(size);
    uint32_t blk = p - HDR;
    if (MEM32(blk + 12) == MAGIC && size + HDR <= MEM32(blk + 8)) {
        MEM32(blk + 4) = size;
        return p;
    }
    uint32_t old = gsize(p);
    uint32_t q = gmalloc(size);
    memcpy(M + q, M + p, old < size ? old : size);
    gfree(p);
    return q;
}

/* Win32 virtual memory over [VALLOC_LO, VALLOC_HI): every 4KB page is free,
   reserved or committed, and remembers the base of the reservation it belongs
   to. The host memory is always mapped; the states only exist so VirtualQuery
   answers truthfully and so committing a page hands back zeroes, both of which
   the MSVC CRT heap depends on. */
#define VPAGE 0x1000u
#define VGRAN 0x10000u
#define VPAGES ((VALLOC_HI - VALLOC_LO) / VPAGE)

static uint8_t vstate[VPAGES];
static uint32_t vbase[VPAGES];

static uint32_t vpage(uint32_t a) { return (a - VALLOC_LO) / VPAGE; }
static bool in_valloc(uint32_t a) { return a >= VALLOC_LO && a < VALLOC_HI; }

static bool range_free(uint32_t a, uint32_t bytes) {
    for (uint32_t p = vpage(a), e = vpage(a + bytes - 1); p <= e; p++)
        if (vstate[p] != VM_FREE) return false;
    return true;
}

static void mark_reserved(uint32_t a, uint32_t bytes) {
    for (uint32_t p = vpage(a), e = vpage(a + bytes - 1); p <= e; p++) {
        vstate[p] = VM_RESERVED;
        vbase[p] = a;
    }
}

uint32_t vm_reserve(uint32_t addr, uint32_t size) {
    if (!size) return 0;
    uint32_t bytes = (size + VGRAN - 1) & ~(VGRAN - 1);
    pthread_mutex_lock(&lock);
    uint32_t found = 0;
    if (addr) {
        addr &= ~(VGRAN - 1);
        if (in_valloc(addr) && addr + bytes <= VALLOC_HI && range_free(addr, bytes)) found = addr;
    } else {
        if (valloc_brk + bytes <= VALLOC_HI && valloc_brk + bytes > valloc_brk) {
            found = valloc_brk;
            valloc_brk += bytes;
        } else {
            for (uint32_t a = VALLOC_LO; a + bytes <= VALLOC_HI && !found; a += VGRAN)
                if (range_free(a, bytes)) found = a;
        }
    }
    if (found) mark_reserved(found, bytes);
    pthread_mutex_unlock(&lock);
    if (!found && !addr) LOG("vm_reserve: out of address space for %u bytes", size);
    return found;
}

uint32_t vm_commit(uint32_t addr, uint32_t size) {
    uint32_t lo = addr & ~(VPAGE - 1), hi = (addr + size + VPAGE - 1) & ~(VPAGE - 1);
    if (!in_valloc(lo) || hi > VALLOC_HI) return addr;
    pthread_mutex_lock(&lock);
    for (uint32_t a = lo; a < hi; a += VPAGE) {
        uint32_t p = vpage(a);
        if (vstate[p] == VM_FREE) {
            pthread_mutex_unlock(&lock);
            return 0;
        }
    }
    for (uint32_t a = lo; a < hi; a += VPAGE) {
        uint32_t p = vpage(a);
        if (vstate[p] != VM_COMMITTED) {
            memset(M + a, 0, VPAGE);
            vstate[p] = VM_COMMITTED;
        }
    }
    pthread_mutex_unlock(&lock);
    return lo;
}

uint32_t vm_alloc(uint32_t size) {
    uint32_t a = vm_reserve(0, size);
    if (a) vm_commit(a, size);
    return a;
}

bool vm_decommit(uint32_t addr, uint32_t size) {
    uint32_t lo = addr & ~(VPAGE - 1), hi = (addr + size + VPAGE - 1) & ~(VPAGE - 1);
    if (!in_valloc(lo) || hi > VALLOC_HI) return true;
    pthread_mutex_lock(&lock);
    for (uint32_t a = lo; a < hi; a += VPAGE)
        if (vstate[vpage(a)] == VM_COMMITTED) vstate[vpage(a)] = VM_RESERVED;
    pthread_mutex_unlock(&lock);
    return true;
}

uint32_t vm_release(uint32_t base) {
    if (!in_valloc(base)) return 0;
    pthread_mutex_lock(&lock);
    uint32_t n = 0;
    if (vstate[vpage(base)] != VM_FREE && vbase[vpage(base)] == base) {
        for (uint32_t p = vpage(base); p < VPAGES && vstate[p] != VM_FREE && vbase[p] == base; p++, n++) {
            vstate[p] = VM_FREE;
            vbase[p] = 0;
        }
    }
    pthread_mutex_unlock(&lock);
    return n * VPAGE;
}

void vm_query(uint32_t addr, VmInfo *out) {
    uint32_t a = addr & ~(VPAGE - 1);
    if (!in_valloc(a)) {
        *out = (VmInfo){.base = a, .alloc_base = a, .size = VPAGE, .state = VM_COMMITTED};
        return;
    }
    pthread_mutex_lock(&lock);
    uint32_t p = vpage(a);
    uint8_t st = vstate[p];
    uint32_t base = vbase[p], e = p;
    while (e < VPAGES && vstate[e] == st && vbase[e] == base) e++;
    pthread_mutex_unlock(&lock);
    *out = (VmInfo){.base = a, .alloc_base = base, .size = (e - p) * VPAGE, .state = st};
}

uint32_t gstrdup(const char *s) {
    uint32_t n = (uint32_t)strlen(s) + 1;
    uint32_t p = gmalloc(n);
    memcpy(M + p, s, n);
    return p;
}

void gstrncpy(uint32_t dst, const char *src, uint32_t n) {
    if (!n) return;
    uint32_t len = (uint32_t)strlen(src);
    if (len >= n) len = n - 1;
    memcpy(M + dst, src, len);
    MEM8(dst + len) = 0;
}

static struct {
    int type;
    void *obj;
} handles[4096];

uint32_t handle_new(int type, void *obj) {
    for (int i = 1; i < 4096; i++) {
        if (!handles[i].type) {
            handles[i].type = type;
            handles[i].obj = obj;
            return 0x1000u + 4u * (uint32_t)i;
        }
    }
    fprintf(stderr, GENIE_TAG "out of handles\n");
    abort();
}

void *handle_get(uint32_t h, int type) {
    uint32_t i = (h - 0x1000u) / 4;
    if (h < 0x1000u || i >= 4096 || handles[i].type != type) return NULL;
    return handles[i].obj;
}

void handle_close(uint32_t h) {
    uint32_t i = (h - 0x1000u) / 4;
    if (h >= 0x1000u && i < 4096) handles[i].type = 0;
}

static uint32_t last_error;
void set_last_error(uint32_t e) { last_error = e; }
uint32_t get_last_error(void) { return last_error; }
