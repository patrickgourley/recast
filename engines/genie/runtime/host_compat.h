#pragma once
/* What macOS and iOS provide that Android (API 26) doesn't: Mach's clock, which the runtime times
   with, and backtrace(), which crash reports use (Android gained it in API 33; reports go without). */
#ifdef __APPLE__
#include <execinfo.h>
#include <mach/mach_time.h>
#else
#include <stdint.h>
#include <time.h>
static inline uint64_t mach_absolute_time(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
typedef struct {
    uint32_t numer, denom;
} mach_timebase_info_data_t;
static inline void mach_timebase_info(mach_timebase_info_data_t *tb) { tb->numer = tb->denom = 1; }
static inline int backtrace(void **frames, int n) { (void)frames, (void)n; return 0; }
static inline void backtrace_symbols_fd(void *const *frames, int n, int fd) { (void)frames, (void)n, (void)fd; }
#endif
