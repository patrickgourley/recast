#include <SDL3/SDL.h>
#include <pthread.h>

#include "movie.h"
#include "win32.h"

/* MCIWnd (msvfw32) for the intro movies. The game opens each AVI in an MCIWnd
   child window, sends MCI_PLAY, then polls MCIWNDM_GETMODE until "stopped".
   The CD's AVIs are Indeo 5, which no Apple decoder handles, so playback reads
   the H.264 copies games/aoe2/extract.sh writes next to them (name.mp4).
   Frames are drawn over the game's screen in the window's rectangle and the
   soundtrack goes through the DirectSound mixer. */

#define MCI_PLAY 0x806
#define MCI_STOP 0x808
#define MCI_PAUSE 0x809
#define MCI_RESUME 0x855
#define MCIWNDM_GETMODEA 0x46A
#define MCIWNDM_GETPALETTE 0x47E
#define MCI_MODE_STOP 525u
#define MCI_MODE_PLAY 526u
#define MCI_MODE_PAUSE 529u
#define MIX_RATE 44100

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t movie_hwnd;
static Movie *movie;
static uint32_t mode = MCI_MODE_STOP;
static uint64_t play_start, paused_at;
static const int16_t *pcm;
static uint32_t pcm_frames, pcm_pos;

static double movie_time(void) {
    uint64_t now = mode == MCI_MODE_PAUSE ? paused_at : SDL_GetPerformanceCounter();
    return (double)(now - play_start) / (double)SDL_GetPerformanceFrequency();
}

static void close_movie(void) {
    pthread_mutex_lock(&lock);
    pcm = NULL;
    pcm_frames = pcm_pos = 0;
    mode = MCI_MODE_STOP;
    Movie *m = movie;
    movie = NULL;
    movie_hwnd = 0;
    pthread_mutex_unlock(&lock);
    movie_close(m);
    video_mark_dirty();
}

static void set_mode(uint32_t m) {
    pthread_mutex_lock(&lock);
    uint64_t now = SDL_GetPerformanceCounter();
    if (m == MCI_MODE_PLAY && mode == MCI_MODE_PAUSE) play_start += now - paused_at;
    else if (m == MCI_MODE_PLAY && mode == MCI_MODE_STOP) {
        play_start = now;
        pcm_pos = 0;
    } else if (m == MCI_MODE_PAUSE) paused_at = now;
    mode = m;
    pthread_mutex_unlock(&lock);
}

void movie_audio_mix(float *out, int frames, float gain) {
    pthread_mutex_lock(&lock);
    if (mode == MCI_MODE_PLAY && pcm) {
        for (int f = 0; f < frames && pcm_pos < pcm_frames; f++, pcm_pos++) {
            out[2 * f] += pcm[2 * pcm_pos] / 32768.0f * gain;
            out[2 * f + 1] += pcm[2 * pcm_pos + 1] / 32768.0f * gain;
        }
    }
    pthread_mutex_unlock(&lock);
}

void mciwnd_tick(void) {
    if (!movie || mode != MCI_MODE_PLAY) return;
    double t = movie_time();
    if (movie_advance(movie, t)) video_mark_dirty();
    if (t >= movie_duration(movie)) set_mode(MCI_MODE_STOP);
}

void mciwnd_draw(uint32_t hwnd, uint32_t *rgba, int stride, int fw, int fh, int x, int y, int w, int h) {
    if (hwnd != movie_hwnd || !movie || w <= 0 || h <= 0) return;
    const uint32_t *src = movie_pixels(movie);
    int mw = movie_width(movie), mh = movie_height(movie);
    for (int dy = 0; dy < h; dy++) {
        int oy = y + dy;
        if (oy < 0 || oy >= fh) continue;
        const uint32_t *row = src + (size_t)(dy * mh / h) * (size_t)mw;
        uint32_t *out = rgba + (size_t)oy * (size_t)stride;
        for (int dx = 0; dx < w; dx++) {
            int ox = x + dx;
            if (ox >= 0 && ox < fw) out[ox] = row[dx * mw / w] | 0xFF000000u;
        }
    }
}

static const char *mode_name(uint32_t m) {
    return m == MCI_MODE_PLAY ? "playing" : m == MCI_MODE_PAUSE ? "paused" : "stopped";
}

RAW_SHIM(MSVFW32BUILTIN, MCIWndProc) {
    uint32_t hwnd = ARG(0), msg = ARG(1), wp = ARG(2), lp = ARG(3);
    c->eax = 0;
    switch (msg) {
    case MCI_PLAY:
        if (hwnd == movie_hwnd && movie) set_mode(MCI_MODE_PLAY);
        break;
    case MCI_STOP:
        if (hwnd == movie_hwnd) set_mode(MCI_MODE_STOP);
        break;
    case MCI_PAUSE:
        if (hwnd == movie_hwnd && mode == MCI_MODE_PLAY) set_mode(MCI_MODE_PAUSE);
        break;
    case MCI_RESUME:
        if (hwnd == movie_hwnd && mode == MCI_MODE_PAUSE) set_mode(MCI_MODE_PLAY);
        break;
    case MCIWNDM_GETMODEA: {
        uint32_t m = hwnd == movie_hwnd ? mode : MCI_MODE_STOP;
        if (lp && wp) gstrncpy(lp, mode_name(m), wp);
        c->eax = m;
        break;
    }
    case MCIWNDM_GETPALETTE:
        break;
    case 0x0010:
        guest_call(c, shim_lookup("USER32", "DestroyWindow"), 1, hwnd);
        break;
    case 0x0002:
        if (hwnd == movie_hwnd) close_movie();
        break;
    }
    c->esp += 4 + 16;
}

static bool movie_path(const char *guest, char *out, size_t n) {
    if (!host_path(guest, out, n)) return false;
    char *dot = strrchr(out, '.');
    char *slash = strrchr(out, '/');
    if (!dot || (slash && dot < slash) || (size_t)(dot - out) + 5 > n) return false;
    strcpy(dot, ".mp4");
    return true;
}

static uint32_t mciwnd_create(CPU *c) {
    uint32_t parent = ARG(0), style = ARG(2);
    const char *file = ARG(3) ? gstr(ARG(3)) : "";
    char path[1024];
    if (movie || !movie_path(file, path, sizeof path)) return 0;
    Movie *m = movie_open(path, MIX_RATE);
    if (!m) {
        LOG("MCIWnd: no playable copy of %s (games/aoe2/extract.sh converts them with ffmpeg)", file);
        return 0;
    }
    static uint32_t class_name;
    if (!class_name) {
        class_name = gstrdup("MCIWndClass");
        win_register_class("MCIWndClass", shim_lookup("MSVFW32BUILTIN", "MCIWndProc"));
    }
    dsound_device_open();
    uint32_t hwnd = guest_call(c, shim_lookup("USER32", "CreateWindowExA"), 12, 0, class_name, ARG(3), style, 0, 0,
                               (uint32_t)movie_width(m), (uint32_t)movie_height(m), parent, 0, ARG(1), 0);
    if (!hwnd) {
        movie_close(m);
        return 0;
    }
    pthread_mutex_lock(&lock);
    movie = m;
    movie_hwnd = hwnd;
    mode = MCI_MODE_STOP;
    pcm = movie_audio(m, &pcm_frames);
    pcm_pos = 0;
    pthread_mutex_unlock(&lock);
    LOG("MCIWnd: %s (%dx%d, %.1fs)", path, movie_width(m), movie_height(m), movie_duration(m));
    return hwnd;
}

/* MCIWndCreate is cdecl (VFWAPIV): the caller pops the arguments. */
RAW_SHIM(MSVFW32, MCIWndCreateA) {
    c->eax = mciwnd_create(c);
    c->esp += 4;
}

/* The game only checks that an Indeo 5 decoder is installed before trying the
   movies; MCIWndCreateA fails cleanly if no converted copy exists. */
WINAPI_SHIM(MSVFW32, ICInfo, 3) { return 1; }
