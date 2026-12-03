// Included only by generated code: memory and stack access through the function-local guest
// memory base `m` (declared __restrict, as is the CPU pointer), so the compiler can keep emulated
// registers in host registers across guest memory accesses.
#pragma once

static inline uint8_t gR8(const uint8_t* m, uint32_t a) { return m[a]; }
static inline uint16_t gR16(const uint8_t* m, uint32_t a) { uint16_t v; memcpy(&v, m + a, 2); return v; }
static inline uint32_t gR32(const uint8_t* m, uint32_t a) { uint32_t v; memcpy(&v, m + a, 4); return v; }
static inline uint64_t gR64(const uint8_t* m, uint32_t a) { uint64_t v; memcpy(&v, m + a, 8); return v; }
static inline void gW8(uint8_t* m, uint32_t a, uint32_t v) { m[a] = (uint8_t)v; }
static inline void gW16(uint8_t* m, uint32_t a, uint32_t v) { uint16_t t = (uint16_t)v; memcpy(m + a, &t, 2); }
static inline void gW32(uint8_t* m, uint32_t a, uint32_t v) { memcpy(m + a, &v, 4); }
static inline void gW64(uint8_t* m, uint32_t a, uint64_t v) { memcpy(m + a, &v, 8); }
static inline double gRF32(const uint8_t* m, uint32_t a) { float v; memcpy(&v, m + a, 4); return v; }
static inline double gRF64(const uint8_t* m, uint32_t a) { double v; memcpy(&v, m + a, 8); return v; }
static inline void gWF32(uint8_t* m, uint32_t a, double v) { float t = (float)v; memcpy(m + a, &t, 4); }
static inline void gWF64(uint8_t* m, uint32_t a, double v) { memcpy(m + a, &v, 8); }
static inline void gPUSH32(uint8_t* m, CPU* c, uint32_t v) { c->r[4].e -= 4; gW32(m, c->r[4].e, v); }
static inline uint32_t gPOP32(const uint8_t* m, CPU* c) { uint32_t v = gR32(m, c->r[4].e); c->r[4].e += 4; return v; }

#define R8(a) gR8(m, a)
#define R16(a) gR16(m, a)
#define R32(a) gR32(m, a)
#define R64(a) gR64(m, a)
#define W8(a, v) gW8(m, a, v)
#define W16(a, v) gW16(m, a, v)
#define W32(a, v) gW32(m, a, v)
#define W64(a, v) gW64(m, a, v)
#define RF32(a) gRF32(m, a)
#define RF64(a) gRF64(m, a)
#define WF32(a, v) gWF32(m, a, v)
#define WF64(a, v) gWF64(m, a, v)
#define PUSH32(c, v) gPUSH32(m, c, v)
#define POP32(c) gPOP32(m, c)
