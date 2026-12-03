#include <SDL3/SDL.h>
#include <stdio.h>

#include "win32.h"

/* WINMM's multimedia timers and RIFF file I/O (mmio), which Age of Empires uses
   to load its sounds.

   Timers: Windows calls a timeSetEvent callback on a timer thread. The guest
   here is single-threaded, so due timers fire from the message pump
   (mm_timer_tick, called with the event pump), on the main CPU with its state
   saved around the call, as view_pan.c calls into the game. */

#define TIME_PERIODIC 1u
#define TIME_CALLBACK_TYPE_MASK 0x70u
#define MAX_TIMERS 16

static struct {
    uint32_t id, delay, proc, user;
    bool periodic;
    uint64_t due;
} timers[MAX_TIMERS];
static uint32_t next_timer_id = 1;

WINAPI_SHIM(WINMM, timeSetEvent, 5) {
    uint32_t delay = ARG(0), proc = ARG(2), user = ARG(3), flags = ARG(4);
    if (flags & TIME_CALLBACK_TYPE_MASK) {
        LOG("timeSetEvent: callback type %x not supported", flags & TIME_CALLBACK_TYPE_MASK);
        return 0;
    }
    for (int i = 0; i < MAX_TIMERS; i++) {
        if (timers[i].id) continue;
        timers[i].id = next_timer_id++;
        timers[i].delay = delay ? delay : 1;
        timers[i].proc = proc;
        timers[i].user = user;
        timers[i].periodic = (flags & TIME_PERIODIC) != 0;
        timers[i].due = SDL_GetTicks() + timers[i].delay;
        return timers[i].id;
    }
    return 0;
}

WINAPI_SHIM(WINMM, timeKillEvent, 1) {
    for (int i = 0; i < MAX_TIMERS; i++)
        if (timers[i].id && timers[i].id == ARG(0)) {
            timers[i].id = 0;
            return 0;
        }
    return 97; /* MMSYSERR_INVALPARAM */
}

void mm_timer_tick(void) {
    static bool running;
    if (running) return;
    running = true;
    uint64_t now = SDL_GetTicks();
    for (int i = 0; i < MAX_TIMERS; i++) {
        if (!timers[i].id || now < timers[i].due) continue;
        uint32_t id = timers[i].id, proc = timers[i].proc, user = timers[i].user;
        if (timers[i].periodic) timers[i].due = now + timers[i].delay;
        else timers[i].id = 0;
        CPU *c = main_cpu();
        CPU saved = *c;
        guest_call(c, proc, 5, id, 0, user, 0, 0);
        *c = saved;
    }
    running = false;
}

/* mmio: buffered reads of RIFF files. Each open file gets a guest buffer for the
   direct-access calls (mmioGetInfo, mmioAdvance, mmioSetInfo), with which the
   DirectX samples' WAV loader copies sample data straight out of it. */

#define MMIO_FINDCHUNK 0x10u
#define MMIO_FINDRIFF 0x20u
#define MMIO_FINDLIST 0x40u
#define MMIOERR_CANNOTOPEN 257u
#define MMIOERR_CANNOTSEEK 260u
#define MMIOERR_CHUNKNOTFOUND 265u
#define MMIO_BUFFER 16384u
#define FOURCC(a, b, c, d) ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))

typedef struct {
    FILE *f;
    long pos;
    uint32_t buf;
} Mmio;

/* MMIOINFO's fields used by the direct-access calls. */
enum { MI_CCH_BUFFER = 20, MI_PCH_BUFFER = 24, MI_PCH_NEXT = 28, MI_PCH_END_READ = 32, MI_PCH_END_WRITE = 36,
       MI_BUF_OFFSET = 40, MI_DISK_OFFSET = 44, MI_HMMIO = 68, MI_SIZE = 72 };

static Mmio *mmio_get(uint32_t h) { return handle_get(h, H_MMIO); }

static long mmio_read_at(Mmio *m, long pos, void *dst, long n) {
    if (fseek(m->f, pos, SEEK_SET)) return 0;
    return (long)fread(dst, 1, (size_t)n, m->f);
}

WINAPI_SHIM(WINMM, mmioOpenA, 3) {
    char path[1024];
    const char *name = gstr(ARG(0));
    FILE *f = name && host_path(name, path, sizeof path) ? fopen(path, "rb") : NULL;
    if (!f) {
        if (ARG(1)) MEM32(ARG(1) + 12) = MMIOERR_CANNOTOPEN;
        return 0;
    }
    Mmio *m = calloc(1, sizeof *m);
    m->f = f;
    m->buf = gmalloc(MMIO_BUFFER);
    return handle_new(H_MMIO, m);
}

WINAPI_SHIM(WINMM, mmioClose, 2) {
    Mmio *m = mmio_get(ARG(0));
    if (m) {
        fclose(m->f);
        gfree(m->buf);
        free(m);
    }
    handle_close(ARG(0));
    return 0;
}

WINAPI_SHIM(WINMM, mmioRead, 3) {
    Mmio *m = mmio_get(ARG(0));
    if (!m || (int32_t)ARG(2) < 0) return 0xFFFFFFFFu;
    long got = mmio_read_at(m, m->pos, M + ARG(1), (long)ARG(2));
    m->pos += got;
    return (uint32_t)got;
}

WINAPI_SHIM(WINMM, mmioSeek, 3) {
    Mmio *m = mmio_get(ARG(0));
    if (!m) return 0xFFFFFFFFu;
    long off = (int32_t)ARG(1);
    if (ARG(2) == SEEK_CUR) off += m->pos;
    else if (ARG(2) == SEEK_END) {
        fseek(m->f, 0, SEEK_END);
        off += ftell(m->f);
    }
    if (off < 0) return 0xFFFFFFFFu;
    m->pos = off;
    return (uint32_t)off;
}

/* MMCKINFO: ckid, cksize, fccType, dwDataOffset, dwFlags. dwDataOffset is just
   past the size; a RIFF or LIST chunk's data starts with its form type, which
   mmioDescend reads into fccType and steps over. */
WINAPI_SHIM(WINMM, mmioDescend, 4) {
    Mmio *m = mmio_get(ARG(0));
    uint32_t ck = ARG(1), parent = ARG(2), flags = ARG(3);
    if (!m) return MMIOERR_CHUNKNOTFOUND;
    long end = parent ? (long)(MEM32(parent + 12) + MEM32(parent + 4)) : 0x7FFFFFFF;
    uint32_t want_id = MEM32(ck), want_type = MEM32(ck + 8);
    for (;;) {
        uint32_t head[3];
        if (m->pos + 8 > end || mmio_read_at(m, m->pos, head, 8) != 8) return MMIOERR_CHUNKNOTFOUND;
        bool list = head[0] == FOURCC('R', 'I', 'F', 'F') || head[0] == FOURCC('L', 'I', 'S', 'T');
        head[2] = 0;
        if (list && mmio_read_at(m, m->pos + 8, &head[2], 4) != 4) return MMIOERR_CHUNKNOTFOUND;
        bool match = true;
        if (flags & MMIO_FINDRIFF) match = head[0] == FOURCC('R', 'I', 'F', 'F') && head[2] == want_type;
        else if (flags & MMIO_FINDLIST) match = head[0] == FOURCC('L', 'I', 'S', 'T') && head[2] == want_type;
        else if (flags & MMIO_FINDCHUNK) match = head[0] == want_id;
        if (match) {
            MEM32(ck) = head[0];
            MEM32(ck + 4) = head[1];
            MEM32(ck + 8) = head[2];
            MEM32(ck + 12) = (uint32_t)(m->pos + 8);
            MEM32(ck + 16) = 0;
            m->pos += list ? 12 : 8;
            return 0;
        }
        m->pos += 8 + head[1] + (head[1] & 1);
    }
}

WINAPI_SHIM(WINMM, mmioAscend, 3) {
    Mmio *m = mmio_get(ARG(0));
    if (!m) return MMIOERR_CANNOTSEEK;
    uint32_t size = MEM32(ARG(1) + 4);
    m->pos = (long)(MEM32(ARG(1) + 12) + size + (size & 1));
    return 0;
}

/* Hands out an empty buffer positioned at the file position; mmioAdvance fills it. */
WINAPI_SHIM(WINMM, mmioGetInfo, 3) {
    Mmio *m = mmio_get(ARG(0));
    if (!m) return MMIOERR_CANNOTSEEK;
    uint32_t info = ARG(1);
    memset(M + info, 0, MI_SIZE);
    MEM32(info + MI_CCH_BUFFER) = MMIO_BUFFER;
    MEM32(info + MI_PCH_BUFFER) = m->buf;
    MEM32(info + MI_PCH_NEXT) = m->buf;
    MEM32(info + MI_PCH_END_READ) = m->buf;
    MEM32(info + MI_PCH_END_WRITE) = m->buf + MMIO_BUFFER;
    MEM32(info + MI_BUF_OFFSET) = (uint32_t)m->pos;
    MEM32(info + MI_DISK_OFFSET) = (uint32_t)m->pos;
    MEM32(info + MI_HMMIO) = ARG(0);
    return 0;
}

WINAPI_SHIM(WINMM, mmioAdvance, 3) {
    Mmio *m = mmio_get(ARG(0));
    uint32_t info = ARG(1);
    if (!m || !info) return MMIOERR_CANNOTSEEK;
    long at = (long)MEM32(info + MI_BUF_OFFSET) + (long)(MEM32(info + MI_PCH_NEXT) - MEM32(info + MI_PCH_BUFFER));
    long got = mmio_read_at(m, at, M + m->buf, MMIO_BUFFER);
    m->pos = at + got;
    MEM32(info + MI_PCH_NEXT) = m->buf;
    MEM32(info + MI_PCH_END_READ) = m->buf + (uint32_t)got;
    MEM32(info + MI_BUF_OFFSET) = (uint32_t)at;
    MEM32(info + MI_DISK_OFFSET) = (uint32_t)m->pos;
    return 0;
}

WINAPI_SHIM(WINMM, mmioSetInfo, 3) {
    Mmio *m = mmio_get(ARG(0));
    uint32_t info = ARG(1);
    if (!m || !info) return MMIOERR_CANNOTSEEK;
    m->pos = (long)MEM32(info + MI_BUF_OFFSET) + (long)(MEM32(info + MI_PCH_NEXT) - MEM32(info + MI_PCH_BUFFER));
    return 0;
}
