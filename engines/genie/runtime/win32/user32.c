#include <SDL3/SDL.h>
#include <ctype.h>
#include <time.h>

#include "../runtime.h"
#include "win32.h"

#define MAX_WINDOWS 64
#define MAX_CLASSES 32
#define QUEUE_SIZE 1024

typedef struct {
    char name[64];
    uint32_t style, wndproc, cls_extra[8];
} WndClass;

typedef struct {
    bool used;
    uint32_t hwnd, parent, wndproc, style, exstyle, id, userdata;
    int32_t x, y, w, h;
    char title[256];
    char cls[64];
    uint32_t extra[16];
    uint32_t caret, limit;
    uint32_t font, text_rgb, bk_rgb;
    bool has_colors, bk_opaque;
    bool visible;
    bool needs_paint;
} Window;

static WndClass classes[MAX_CLASSES];
static Window windows[MAX_WINDOWS];
static uint32_t queue[QUEUE_SIZE][7];
static unsigned q_head, q_tail;
static uint32_t focus_hwnd, capture_hwnd, active_hwnd;
static uint8_t key_state[256];
static int32_t mouse_x, mouse_y;
static uint32_t start_ticks;

typedef struct {
    bool used;
    uint32_t hwnd, id, interval, proc, next;
} Timer;
static Timer timers[32];

SDL_Window *sdl_window;
uint32_t main_hwnd;

uint32_t win_time(void) { return (uint32_t)SDL_GetTicks() - start_ticks; }

static Window *win_get(uint32_t hwnd) {
    uint32_t i = hwnd - 0x10010u;
    if (hwnd < 0x10010u || (i & 3) || i / 4 >= MAX_WINDOWS || !windows[i / 4].used) return NULL;
    return &windows[i / 4];
}

static void post(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp) {
    if (q_tail - q_head >= QUEUE_SIZE) return;
    uint32_t *m = queue[q_tail++ % QUEUE_SIZE];
    m[0] = hwnd;
    m[1] = msg;
    m[2] = wp;
    m[3] = lp;
    m[4] = win_time();
    m[5] = (uint32_t)mouse_x;
    m[6] = (uint32_t)mouse_y;
}

uint32_t send_message(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp) {
    Window *w = win_get(hwnd);
    if (!w || !w->wndproc) return 0;
    return guest_call(main_cpu(), w->wndproc, 4, hwnd, msg, wp, lp);
}

void win_post_message(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp) { post(hwnd, msg, wp, lp); }

static uint32_t sdl_to_vk(SDL_Keycode k, SDL_Scancode sc) {
    if (k >= 'a' && k <= 'z') return (uint32_t)(k - 'a' + 'A');
    if (k >= '0' && k <= '9') return (uint32_t)k;
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) return 0x70 + (sc - SDL_SCANCODE_F1);
    if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_9) return 0x61 + (sc - SDL_SCANCODE_KP_1);
    switch (k) {
    case SDLK_BACKSPACE: return 0x08;
    case SDLK_TAB: return 0x09;
    case SDLK_RETURN: case SDLK_KP_ENTER: return 0x0D;
    case SDLK_LSHIFT: case SDLK_RSHIFT: return 0x10;
    case SDLK_LCTRL: case SDLK_RCTRL: case SDLK_LGUI: case SDLK_RGUI: return 0x11;
    case SDLK_LALT: case SDLK_RALT: return 0x12;
    case SDLK_PAUSE: return 0x13;
    case SDLK_CAPSLOCK: return 0x14;
    case SDLK_ESCAPE: return 0x1B;
    case SDLK_SPACE: return 0x20;
    case SDLK_PAGEUP: return 0x21;
    case SDLK_PAGEDOWN: return 0x22;
    case SDLK_END: return 0x23;
    case SDLK_HOME: return 0x24;
    case SDLK_LEFT: return 0x25;
    case SDLK_UP: return 0x26;
    case SDLK_RIGHT: return 0x27;
    case SDLK_DOWN: return 0x28;
    case SDLK_INSERT: return 0x2D;
    case SDLK_DELETE: return 0x2E;
    case SDLK_KP_0: return 0x60;
    case SDLK_KP_MULTIPLY: return 0x6A;
    case SDLK_KP_PLUS: return 0x6B;
    case SDLK_KP_MINUS: return 0x6D;
    case SDLK_KP_PERIOD: return 0x6E;
    case SDLK_KP_DIVIDE: return 0x6F;
    case SDLK_SEMICOLON: return 0xBA;
    case SDLK_EQUALS: return 0xBB;
    case SDLK_COMMA: return 0xBC;
    case SDLK_MINUS: return 0xBD;
    case SDLK_PERIOD: return 0xBE;
    case SDLK_SLASH: return 0xBF;
    case SDLK_GRAVE: return 0xC0;
    case SDLK_LEFTBRACKET: return 0xDB;
    case SDLK_BACKSLASH: return 0xDC;
    case SDLK_RIGHTBRACKET: return 0xDD;
    case SDLK_APOSTROPHE: return 0xDE;
    }
    return 0;
}

static uint32_t mouse_wparam(void) {
    uint32_t wp = 0;
    if (key_state[0x01] & 0x80) wp |= 1;
    if (key_state[0x02] & 0x80) wp |= 2;
    if (key_state[0x10] & 0x80) wp |= 4;
    if (key_state[0x11] & 0x80) wp |= 8;
    if (key_state[0x04] & 0x80) wp |= 16;
    return wp;
}

static uint32_t mouse_target(void) {
    if (capture_hwnd) return capture_hwnd;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        Window *w = &windows[i];
        if (w->used && w->visible && w->parent && mouse_x >= w->x && mouse_x < w->x + w->w && mouse_y >= w->y &&
            mouse_y < w->y + w->h)
            return w->hwnd;
    }
    return main_hwnd;
}

/* AOE_INPUT drives the game for automated testing, e.g.
   "wait 3000; type Player; key 13; wait 2000; click 370 28; shot menu".
   Times are relative to the previous step; "shot NAME" saves NAME.bmp in AOE_SHOT_DIR.
   "hold VK" / "release VK" press and release a key; "pan DX DY" scrolls the map as a two-finger drag would;
   "fdown|fmove|fup ID X Y" sends a real touch event for finger ID at a game point; "dump PATH" writes every
   non-zero guest page as [u32 address][4096 bytes] records, for diffing state. */
static void dump_guest_memory(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    static const uint8_t zero[4096];
    for (uint64_t a = 0x00400000u; a < VALLOC_HI; a += 4096) {
        if (!memcmp(M + a, zero, 4096)) continue;
        uint32_t a32 = (uint32_t)a;
        fwrite(&a32, 4, 1, f);
        fwrite(M + a, 4096, 1, f);
    }
    fclose(f);
}

typedef struct {
    char op[8];
    int a, b, c;
    char text[64];
} ScriptStep;
static ScriptStep script[256];
static int script_len, script_pos;
static uint32_t script_next;

static void script_load(void) {
    const char *src = getenv("AOE_INPUT");
    if (!src) return;
    char buf[4096];
    snprintf(buf, sizeof buf, "%s", src);
    for (char *tok = strtok(buf, ";"); tok && script_len < 256; tok = strtok(NULL, ";")) {
        while (*tok == ' ') tok++;
        ScriptStep *st = &script[script_len++];
        memset(st, 0, sizeof *st);
        sscanf(tok, "%7s", st->op);
        const char *rest = tok + strlen(st->op);
        while (*rest == ' ') rest++;
        snprintf(st->text, sizeof st->text, "%s", rest);
        sscanf(rest, "%d %d %d", &st->a, &st->b, &st->c);
    }
}

void video_save_screenshot(const char *name);

static void script_step(void) {
    if (script_pos >= script_len || win_time() < script_next) return;
    ScriptStep *st = &script[script_pos++];
    uint32_t target = focus_hwnd ? focus_hwnd : main_hwnd;
    script_next = win_time() + 150;
    LOG("input script: %s %s", st->op, st->text);
    if (!strcmp(st->op, "wait")) {
        script_next = win_time() + (uint32_t)st->a;
    } else if (!strcmp(st->op, "move") || !strcmp(st->op, "click") || !strcmp(st->op, "rclick")) {
        mouse_x = st->a;
        mouse_y = st->b;
        uint32_t lp = (uint32_t)(uint16_t)mouse_x | ((uint32_t)(uint16_t)mouse_y << 16);
        post(main_hwnd, 0x0200, 0, lp);
        if (strcmp(st->op, "move")) {
            uint32_t down = st->op[0] == 'r' ? 0x204 : 0x201;
            post(mouse_target(), down, st->op[0] == 'r' ? 2 : 1, lp);
            post(mouse_target(), down + 1, 0, lp);
        }
    } else if (!strcmp(st->op, "type")) {
        for (const char *t = st->text; *t; t++) post(target, 0x0102, (uint8_t)*t, 1);
    } else if (!strcmp(st->op, "key")) {
        post(target, 0x0100, (uint32_t)st->a, 1);
        if (st->a == 13 || st->a == 27 || st->a == 8) post(target, 0x0102, (uint32_t)st->a, 1);
        post(target, 0x0101, (uint32_t)st->a, 0xC0000001u);
    } else if (!strcmp(st->op, "hold") || !strcmp(st->op, "release")) {
        input_key((uint32_t)st->a, st->op[0] == 'h');
    } else if (!strcmp(st->op, "fdown") || !strcmp(st->op, "fmove") || !strcmp(st->op, "fup")) {
        video_push_finger(st->op[1] == 'd' ? SDL_EVENT_FINGER_DOWN : st->op[1] == 'm' ? SDL_EVENT_FINGER_MOTION
                                                                                       : SDL_EVENT_FINGER_UP,
                          st->a, st->b, st->c);
    } else if (!strcmp(st->op, "pan")) {
        game_view_pan((float)st->a, (float)st->b);
    } else if (!strcmp(st->op, "dump")) {
        dump_guest_memory(st->text);
    } else if (!strcmp(st->op, "shot")) {
        video_save_screenshot(st->text);
    } else if (!strcmp(st->op, "quit")) {
        post(main_hwnd, 0x0010, 0, 0);
    }
}

static const SDL_Rect *focused_edit(void) {
    static SDL_Rect r;
    Window *w = win_get(focus_hwnd);
    if (!w || !w->visible || strcasecmp(w->cls, "edit")) return NULL;
    return video_game_rect_to_window(w->x, w->y, w->w, w->h, &r) ? &r : NULL;
}

void input_mouse_move(int x, int y) {
    if (x == mouse_x && y == mouse_y) return;
    mouse_x = x;
    mouse_y = y;
    post(main_hwnd, 0x0020, main_hwnd, 1 | (0x200u << 16));
    post(mouse_target(), 0x0200, mouse_wparam(), (uint32_t)(uint16_t)mouse_x | ((uint32_t)(uint16_t)mouse_y << 16));
}

/* button: 1 left, 2 right, 3 middle. */
void input_mouse_button(int button, bool down, bool double_click) {
    static const uint32_t vks[] = {0, 1, 2, 4}, msgs[] = {0, 0x201, 0x204, 0x207};
    key_state[vks[button]] = down ? 0x80 : 0;
    uint32_t msg = down ? (double_click ? msgs[button] + 2 : msgs[button]) : msgs[button] + 1;
    post(mouse_target(), msg, mouse_wparam(), (uint32_t)(uint16_t)mouse_x | ((uint32_t)(uint16_t)mouse_y << 16));
}

void input_key(uint32_t vk, bool down) {
    key_state[vk] = down ? 0x80 : 0;
    post(focus_hwnd ? focus_hwnd : main_hwnd, down ? 0x100 : 0x101, vk, down ? 1 : 0xC0000001u);
}

/* The game polls GetCursorPos/GetAsyncKeyState/PeekMessage thousands of times
   per frame; asking the OS for events costs several mach round trips each, so
   the event queue is drained at most once per millisecond. */
void mm_timer_tick(void);

static void pump_sdl(void) {
    script_step();
    mciwnd_tick();
    mm_timer_tick();
    static uint64_t last_poll;
    uint64_t now_ticks = SDL_GetTicks();
    if (now_ticks == last_poll) return;
    last_poll = now_ticks;
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        video_convert_event(&ev);
        switch (ev.type) {
        case SDL_EVENT_QUIT:
            post(main_hwnd, 0x0010, 0, 0);
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            uint32_t vk = sdl_to_vk(ev.key.key, ev.key.scancode);
            if (!vk) break;
            bool down = ev.type == SDL_EVENT_KEY_DOWN;
            key_state[vk] = down ? 0x80 : 0;
            if (vk == 0x10) key_state[ev.key.key == SDLK_LSHIFT ? 0xA0 : 0xA1] = key_state[vk];
            if (vk == 0x11) key_state[0xA2] = key_state[vk];
            uint32_t lp = 1 | ((uint32_t)ev.key.scancode << 16) | (down ? (ev.key.repeat ? 0x40000000u : 0) : 0xC0000000u);
            bool sys = (key_state[0x12] & 0x80) && vk != 0x12;
            post(focus_hwnd ? focus_hwnd : main_hwnd, (sys ? 0x104 : 0x100) + (down ? 0 : 1), vk, lp);
            if (down && (vk == 0x08 || vk == 0x0D || vk == 0x1B || vk == 0x09))
                post(focus_hwnd ? focus_hwnd : main_hwnd, 0x0102, vk, lp);
            break;
        }
        case SDL_EVENT_TEXT_INPUT:
            for (const char *s = ev.text.text; *s; s++) {
                /* On-screen keyboards (Android's) send Enter as a newline: it confirms, as Return does. */
                if (*s == '\n' || *s == '\r') {
                    input_key(0x0D, true);
                    post(focus_hwnd ? focus_hwnd : main_hwnd, 0x0102, 0x0D, 1);
                    input_key(0x0D, false);
                } else if ((unsigned char)*s < 0x80) {
                    post(focus_hwnd ? focus_hwnd : main_hwnd, 0x0102, (uint8_t)*s, 1);
                }
            }
            break;
        case SDL_EVENT_MOUSE_MOTION:
            if (ev.motion.which == SDL_TOUCH_MOUSEID || ev.motion.which == SDL_PEN_MOUSEID) break;
            input_mouse_move((int)ev.motion.x, (int)ev.motion.y);
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            if (ev.button.which == SDL_TOUCH_MOUSEID || ev.button.which == SDL_PEN_MOUSEID) break;
            int b = ev.button.button;
            input_mouse_move((int)ev.button.x, (int)ev.button.y);
            input_mouse_button(b == SDL_BUTTON_LEFT ? 1 : b == SDL_BUTTON_RIGHT ? 2 : 3,
                               ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN, ev.button.clicks == 2);
            break;
        }
        default:
            touch_event(&ev);
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            post(mouse_target(), 0x020A, mouse_wparam() | ((uint32_t)(uint16_t)(int16_t)(ev.wheel.y * 120) << 16),
                 (uint32_t)(uint16_t)mouse_x | ((uint32_t)(uint16_t)mouse_y << 16));
            break;
        }
    }
    touch_tick();
    platform_pump(focused_edit());
    uint32_t now = win_time();
    for (int i = 0; i < 32; i++) {
        if (timers[i].used && now >= timers[i].next) {
            timers[i].next = now + timers[i].interval;
            post(timers[i].hwnd, 0x0113, timers[i].id, timers[i].proc);
        }
    }
}

static uint64_t next_paint;

/* WM_PAINT is never queued: like Windows, it is synthesised for an invalidated
   window once no posted message is waiting. */
static bool take_paint(uint32_t msg_addr, uint32_t hwnd, uint32_t lo, uint32_t hi, bool remove) {
    if ((lo || hi) && (0x000F < lo || 0x000F > hi)) return false;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        Window *w = &windows[i];
        if (!w->used || !w->needs_paint || (hwnd && w->hwnd != hwnd)) continue;
        uint64_t now = SDL_GetPerformanceCounter(), interval = video_frame_interval();
        if (interval && now < next_paint) return false;
        uint32_t m[7] = {w->hwnd, 0x000F, 0, 0, win_time(), (uint32_t)mouse_x, (uint32_t)mouse_y};
        memcpy(M + msg_addr, m, 28);
        if (remove) {
            w->needs_paint = false;
            next_paint = now - next_paint < interval ? next_paint + interval : now + interval;
        }
        return true;
    }
    return false;
}

static bool take_message(uint32_t msg_addr, uint32_t hwnd, uint32_t lo, uint32_t hi, bool remove) {
    for (unsigned i = q_head; i != q_tail; i++) {
        uint32_t *m = queue[i % QUEUE_SIZE];
        if (hwnd && m[0] != hwnd) continue;
        if ((lo || hi) && (m[1] < lo || m[1] > hi)) continue;
        memcpy(M + msg_addr, m, 28);
        if (remove) {
            for (unsigned j = i; j != q_head; j--) memcpy(queue[j % QUEUE_SIZE], queue[(j - 1) % QUEUE_SIZE], 28);
            q_head++;
        }
        return true;
    }
    return take_paint(msg_addr, hwnd, lo, hi, remove);
}

/* The game redraws from WM_PAINT and invalidates its window on every pass of
   its idle loop, so unpaced it renders whenever timeGetTime ticks (~1000 fps).
   Period hardware was held near the monitor's refresh, so WM_PAINT is handed
   out at most once per refresh, and a loop spinning while it waits (two empty
   polls in quick succession) sleeps until the next one is due. The loader
   polls only ~60 times a second, so it never trips the spin check. */
static void pace_idle(void) {
    static uint64_t prev_poll;
    uint64_t freq = SDL_GetPerformanceFrequency(), now = SDL_GetPerformanceCounter();
    bool spinning = now - prev_poll < freq / 4000;
    prev_poll = now;
    if (!spinning || !video_frame_interval()) return;
    uint64_t until = now + freq / 1000;
    if (next_paint > now && next_paint < until) until = next_paint;
    uint64_t ns = (until - now) * 1000000000ull / freq;
    nanosleep(&(struct timespec){.tv_sec = (time_t)(ns / 1000000000ull), .tv_nsec = (long)(ns % 1000000000ull)}, NULL);
    prev_poll = SDL_GetPerformanceCounter();
}

void win_idle_present(void);

WINAPI_SHIM(USER32, PeekMessageA, 5) {
    pump_sdl();
    win_idle_present();
    if (take_message(ARG(0), ARG(1), ARG(2), ARG(3), ARG(4) & 1)) return 1;
    pace_idle();
    return 0;
}

WINAPI_SHIM(USER32, GetMessageA, 4) {
    uint32_t msg = ARG(0), hwnd = ARG(1), lo = ARG(2), hi = ARG(3);
    for (;;) {
        pump_sdl();
        win_idle_present();
        if (take_message(msg, hwnd, lo, hi, true)) return MEM32(msg + 4) != 0x0012;
        SDL_Delay(1);
    }
}

WINAPI_SHIM(USER32, TranslateMessage, 1) { return 0; }

WINAPI_SHIM(USER32, DispatchMessageA, 1) {
    uint32_t m = ARG(0);
    if (MEM32(m + 4) == 0x0113 && MEM32(m + 12))
        return guest_call(c, MEM32(m + 12), 4, MEM32(m), 0x0113, MEM32(m + 8), win_time());
    return send_message(MEM32(m), MEM32(m + 4), MEM32(m + 8), MEM32(m + 12));
}

WINAPI_SHIM(USER32, SendMessageA, 4) { return send_message(ARG(0), ARG(1), ARG(2), ARG(3)); }

WINAPI_SHIM(USER32, PostMessageA, 4) {
    post(ARG(0), ARG(1), ARG(2), ARG(3));
    return 1;
}

WINAPI_SHIM(USER32, PostQuitMessage, 1) {
    post(0, 0x0012, ARG(0), 0);
    return 0;
}

WINAPI_SHIM(USER32, CallWindowProcA, 5) { return guest_call(c, ARG(0), 4, ARG(1), ARG(2), ARG(3), ARG(4)); }

static uint32_t window_text_message(Window *w, uint32_t msg, uint32_t wp, uint32_t lp, bool *handled) {
    *handled = true;
    switch (msg) {
    case 0x000C:
        snprintf(w->title, sizeof w->title, "%s", lp ? gstr(lp) : "");
        w->caret = (uint32_t)strlen(w->title);
        return 1;
    case 0x000D:
        if (!wp) return 0;
        gstrncpy(lp, w->title, wp);
        return (uint32_t)strnlen(w->title, wp - 1);
    case 0x000E:
        return (uint32_t)strlen(w->title);
    }
    *handled = false;
    return 0;
}

static void edit_query_colors(Window *w) {
    if (!w->parent) return;
    uint32_t hdc = gdi_scratch_dc();
    uint32_t brush = send_message(w->parent, 0x0133, hdc, w->hwnd);
    gdi_dc_colors(hdc, brush, &w->text_rgb, &w->bk_rgb, &w->bk_opaque);
    gdi_release_dc(hdc);
    w->has_colors = true;
}

void user32_overlay(uint32_t *rgba, int stride, int fw, int fh) {
    for (int i = 0; i < MAX_WINDOWS; i++) {
        Window *w = &windows[i];
        if (!w->used || !w->visible || !w->parent) continue;
        Window *p = win_get(w->parent);
        if (p && !p->visible) continue;
        if (!strcasecmp(w->cls, "MCIWndClass")) mciwnd_draw(w->hwnd, rgba, stride, fw, fh, w->x, w->y, w->w, w->h);
        if (strcasecmp(w->cls, "edit")) continue;
        if (!w->has_colors) edit_query_colors(w);
        bool focused = focus_hwnd == w->hwnd && (win_time() / 530) % 2 == 0;
        gdi_overlay_edit(rgba, stride, fw, fh, w->x, w->y, w->w, w->h, w->title, w->font, w->text_rgb, w->bk_rgb,
                         w->bk_opaque, focused ? (int)w->caret : -1);
    }
}

static uint32_t edit_proc(Window *w, uint32_t msg, uint32_t wp, uint32_t lp) {
    size_t len = strlen(w->title);
    if (w->caret > len) w->caret = (uint32_t)len;
    switch (msg) {
    case 0x0102:
        if (wp == 0x08) {
            if (w->caret > 0) {
                memmove(w->title + w->caret - 1, w->title + w->caret, len - w->caret + 1);
                w->caret--;
            }
        } else if (wp >= 0x20 && len + 1 < sizeof w->title && (!w->limit || len < w->limit)) {
            memmove(w->title + w->caret + 1, w->title + w->caret, len - w->caret + 1);
            w->title[w->caret++] = (char)wp;
        }
        if (w->parent) send_message(w->parent, 0x0111, (0x0300u << 16) | (w->id & 0xFFFF), w->hwnd);
        return 0;
    case 0x0100:
        if (wp == 0x25 && w->caret > 0) w->caret--;
        else if (wp == 0x27 && w->caret < len) w->caret++;
        else if (wp == 0x24) w->caret = 0;
        else if (wp == 0x23) w->caret = (uint32_t)len;
        else if (wp == 0x2E && w->caret < len) memmove(w->title + w->caret, w->title + w->caret + 1, len - w->caret);
        return 0;
    case 0x00B0:
        if (wp) MEM32(wp) = w->caret;
        if (lp) MEM32(lp) = w->caret;
        return w->caret | (w->caret << 16);
    case 0x00B1:
        w->caret = lp == 0xFFFFFFFFu ? (uint32_t)len : lp;
        return 1;
    case 0x00C5:
        w->limit = wp;
        return 0;
    case 0x00C2: {
        const char *ins = gstr(lp);
        size_t n = strlen(ins);
        if (len + n < sizeof w->title) {
            memmove(w->title + w->caret + n, w->title + w->caret, len - w->caret + 1);
            memcpy(w->title + w->caret, ins, n);
            w->caret += (uint32_t)n;
        }
        return 0;
    }
    case 0x0087:
        return 0x81;
    case 0x0030:
        w->font = wp;
        return 0;
    case 0x0031:
        return w->font;
    case 0x000F:
        edit_query_colors(w);
        return 0;
    }
    return 0;
}

RAW_SHIM(USER32BUILTIN, ControlProc) {
    uint32_t hwnd = ARG(0), msg = ARG(1), wp = ARG(2), lp = ARG(3);
    Window *w = win_get(hwnd);
    c->eax = 0;
    if (w) {
        bool handled;
        c->eax = window_text_message(w, msg, wp, lp, &handled);
        if (!handled && !strcasecmp(w->cls, "edit")) c->eax = edit_proc(w, msg, wp, lp);
    }
    c->esp += 4 + 16;
}

WINAPI_SHIM(USER32, DefWindowProcA, 4) {
    uint32_t hwnd = ARG(0), msg = ARG(1);
    Window *tw = win_get(hwnd);
    if (tw) {
        bool handled;
        uint32_t r = window_text_message(tw, msg, ARG(2), ARG(3), &handled);
        if (handled) return r;
    }
    switch (msg) {
    case 0x0010:
        send_message(hwnd, 0x0002, 0, 0);
        return 0;
    case 0x0081:
        return 1;
    case 0x0020:
        return 0;
    }
    return 0;
}

WINAPI_SHIM(USER32, RegisterClassA, 1) {
    uint32_t wc = ARG(0);
    for (int i = 0; i < MAX_CLASSES; i++) {
        if (!classes[i].name[0]) {
            const char *name = MEM32(wc + 36) < 0x10000 ? "#atom" : gstr(MEM32(wc + 36));
            snprintf(classes[i].name, sizeof classes[i].name, "%s", name);
            classes[i].style = MEM32(wc);
            classes[i].wndproc = MEM32(wc + 4);
            LOG("RegisterClassA(%s) proc=%08x", name, classes[i].wndproc);
            return 0xC000u + (uint32_t)i;
        }
    }
    return 0;
}

void win_register_class(const char *name, uint32_t wndproc) {
    for (int i = 0; i < MAX_CLASSES; i++) {
        if (!classes[i].name[0]) {
            snprintf(classes[i].name, sizeof classes[i].name, "%s", name);
            classes[i].wndproc = wndproc;
            return;
        }
    }
}

static WndClass *find_class(const char *name) {
    for (int i = 0; i < MAX_CLASSES; i++)
        if (classes[i].name[0] && !strcasecmp(classes[i].name, name)) return &classes[i];
    return NULL;
}

WINAPI_SHIM(USER32, CreateWindowExA, 12) {
    const char *cls = ARG(1) < 0x10000 ? "#atom" : gstr(ARG(1));
    const char *title = gstr(ARG(2));
    WndClass *wc = find_class(cls);
    int i = 0;
    while (i < MAX_WINDOWS && windows[i].used) i++;
    if (i == MAX_WINDOWS) return 0;
    Window *w = &windows[i];
    memset(w, 0, sizeof *w);
    w->used = true;
    w->hwnd = 0x10010u + 4u * (uint32_t)i;
    w->exstyle = ARG(0);
    w->style = ARG(3);
    w->x = (int32_t)ARG(4);
    w->y = (int32_t)ARG(5);
    w->w = (int32_t)ARG(6);
    w->h = (int32_t)ARG(7);
    w->parent = ARG(8);
    w->id = ARG(9);
    w->wndproc = wc ? wc->wndproc : shim_lookup("USER32BUILTIN", "ControlProc");
    snprintf(w->cls, sizeof w->cls, "%s", cls);
    snprintf(w->title, sizeof w->title, "%s", title ? title : "");
    LOG("CreateWindowExA(class=%s title=%s %dx%d style=%08x parent=%08x) -> %08x", cls, w->title, w->w, w->h,
        w->style, w->parent, w->hwnd);
    if (!w->parent && !main_hwnd) {
        main_hwnd = w->hwnd;
        focus_hwnd = active_hwnd = w->hwnd;
        if (w->w <= 0 || w->w > 4000) w->w = 800;
        if (w->h <= 0 || w->h > 4000) w->h = 600;
        video_create_window(w->title, w->w, w->h);
    }
    uint32_t cs = gcalloc(48);
    MEM32(cs) = ARG(11);
    MEM32(cs + 4) = ARG(10);
    MEM32(cs + 8) = ARG(9);
    MEM32(cs + 12) = ARG(8);
    MEM32(cs + 16) = (uint32_t)w->h;
    MEM32(cs + 20) = (uint32_t)w->w;
    MEM32(cs + 24) = (uint32_t)w->y;
    MEM32(cs + 28) = (uint32_t)w->x;
    MEM32(cs + 32) = w->style;
    MEM32(cs + 36) = ARG(2);
    MEM32(cs + 40) = ARG(1);
    MEM32(cs + 44) = w->exstyle;
    uint32_t hwnd = w->hwnd;
    if (w->wndproc) {
        send_message(hwnd, 0x0081, 0, cs);
        if ((int32_t)send_message(hwnd, 0x0001, 0, cs) == -1) {
            w->used = false;
            return 0;
        }
    }
    if (ARG(3) & 0x10000000u) w->visible = true;
    return hwnd;
}

/* As on Windows, hiding or destroying the window that has focus (or one of
   its ancestors) passes focus to that window's parent. The game only paints
   while its main window or a child of it has focus, so focus left on a
   destroyed dialog control (the New Player name box) stops all drawing. */
static void move_focus_off(Window *w) {
    for (uint32_t h = focus_hwnd; h;) {
        if (h == w->hwnd) {
            focus_hwnd = w->parent;
            return;
        }
        Window *f = win_get(h);
        h = f ? f->parent : 0;
    }
}

WINAPI_SHIM(USER32, DestroyWindow, 1) {
    Window *w = win_get(ARG(0));
    if (!w) return 0;
    move_focus_off(w);
    send_message(ARG(0), 0x0002, 0, 0);
    w->used = false;
    return 1;
}

WINAPI_SHIM(USER32, ShowWindow, 2) {
    Window *w = win_get(ARG(0));
    if (!w) return 0;
    bool was = w->visible;
    w->visible = ARG(1) != 0;
    if (!w->visible) move_focus_off(w);
    if (w->hwnd == main_hwnd && w->visible && !was) {
        send_message(w->hwnd, 0x0018, 1, 0);
        send_message(w->hwnd, 0x001C, 1, 0);
        send_message(w->hwnd, 0x0006, 1, 0);
        send_message(w->hwnd, 0x0007, 0, 0);
    }
    return was;
}

WINAPI_SHIM(USER32, UpdateWindow, 1) { return 1; }
WINAPI_SHIM(USER32, IsWindow, 1) { return win_get(ARG(0)) != NULL; }
WINAPI_SHIM(USER32, IsIconic, 1) { return 0; }
WINAPI_SHIM(USER32, BringWindowToTop, 1) { return 1; }
WINAPI_SHIM(USER32, SetForegroundWindow, 1) { return 1; }
WINAPI_SHIM(USER32, GetForegroundWindow, 0) { return main_hwnd; }
WINAPI_SHIM(USER32, GetActiveWindow, 0) { return active_hwnd; }
WINAPI_SHIM(USER32, GetLastActivePopup, 1) { return ARG(0); }
WINAPI_SHIM(USER32, FindWindowA, 2) { return 0; }

WINAPI_SHIM(USER32, GetParent, 1) {
    Window *w = win_get(ARG(0));
    return w ? w->parent : 0;
}

WINAPI_SHIM(USER32, GetFocus, 0) { return focus_hwnd; }

WINAPI_SHIM(USER32, SetFocus, 1) {
    uint32_t old = focus_hwnd;
    focus_hwnd = ARG(0);
    return old;
}

WINAPI_SHIM(USER32, GetCapture, 0) { return capture_hwnd; }

WINAPI_SHIM(USER32, SetCapture, 1) {
    uint32_t old = capture_hwnd;
    capture_hwnd = ARG(0);
    return old;
}

WINAPI_SHIM(USER32, ReleaseCapture, 0) {
    capture_hwnd = 0;
    return 1;
}

WINAPI_SHIM(USER32, GetWindowThreadProcessId, 2) {
    if (ARG(1)) MEM32(ARG(1)) = 1;
    return 1;
}

static void put_rect(uint32_t r, int32_t l, int32_t t, int32_t rr, int32_t b) {
    MEM32(r) = (uint32_t)l;
    MEM32(r + 4) = (uint32_t)t;
    MEM32(r + 8) = (uint32_t)rr;
    MEM32(r + 12) = (uint32_t)b;
}

WINAPI_SHIM(USER32, GetClientRect, 2) {
    Window *w = win_get(ARG(0));
    if (!w) return 0;
    put_rect(ARG(1), 0, 0, w->w, w->h);
    return 1;
}

WINAPI_SHIM(USER32, GetWindowRect, 2) {
    Window *w = win_get(ARG(0));
    if (!w) return 0;
    put_rect(ARG(1), w->x, w->y, w->x + w->w, w->y + w->h);
    return 1;
}

WINAPI_SHIM(USER32, ClientToScreen, 2) { return 1; }
WINAPI_SHIM(USER32, ScreenToClient, 2) { return 1; }

WINAPI_SHIM(USER32, SetWindowPos, 7) {
    Window *w = win_get(ARG(0));
    if (!w) return 0;
    uint32_t flags = ARG(6);
    if (!(flags & 2)) {
        w->x = (int32_t)ARG(2);
        w->y = (int32_t)ARG(3);
    }
    if (!(flags & 1)) {
        w->w = (int32_t)ARG(4);
        w->h = (int32_t)ARG(5);
    }
    return 1;
}

WINAPI_SHIM(USER32, MoveWindow, 6) {
    Window *w = win_get(ARG(0));
    if (!w) return 0;
    w->x = (int32_t)ARG(1);
    w->y = (int32_t)ARG(2);
    w->w = (int32_t)ARG(3);
    w->h = (int32_t)ARG(4);
    return 1;
}

static uint32_t *window_long(Window *w, int32_t idx) {
    switch (idx) {
    case -4: return &w->wndproc;
    case -16: return &w->style;
    case -20: return &w->exstyle;
    case -21: return &w->userdata;
    case -12: return &w->id;
    }
    if (idx >= 0 && idx / 4 < 16) return &w->extra[idx / 4];
    return NULL;
}

WINAPI_SHIM(USER32, GetWindowLongA, 2) {
    Window *w = win_get(ARG(0));
    uint32_t *p = w ? window_long(w, (int32_t)ARG(1)) : NULL;
    return p ? *p : 0;
}

WINAPI_SHIM(USER32, SetWindowLongA, 3) {
    Window *w = win_get(ARG(0));
    uint32_t *p = w ? window_long(w, (int32_t)ARG(1)) : NULL;
    if (!p) return 0;
    uint32_t old = *p;
    *p = ARG(2);
    return old;
}

WINAPI_SHIM(USER32, SetClassLongA, 3) { return 0; }

WINAPI_SHIM(USER32, SetWindowTextA, 2) {
    Window *w = win_get(ARG(0));
    if (w) snprintf(w->title, sizeof w->title, "%s", gstr(ARG(1)));
    return 1;
}

WINAPI_SHIM(USER32, GetWindowTextA, 3) {
    Window *w = win_get(ARG(0));
    gstrncpy(ARG(1), w ? w->title : "", ARG(2));
    return w ? (uint32_t)strlen(w->title) : 0;
}

WINAPI_SHIM(USER32, SetTimer, 4) {
    for (int i = 0; i < 32; i++) {
        if (!timers[i].used || (timers[i].hwnd == ARG(0) && timers[i].id == ARG(1))) {
            timers[i] = (Timer){true, ARG(0), ARG(1) ? ARG(1) : (uint32_t)i + 1, ARG(2) ? ARG(2) : 1, ARG(3),
                                win_time() + ARG(2)};
            return timers[i].id;
        }
    }
    return 0;
}

WINAPI_SHIM(USER32, KillTimer, 2) {
    for (int i = 0; i < 32; i++)
        if (timers[i].used && timers[i].hwnd == ARG(0) && timers[i].id == ARG(1)) timers[i].used = false;
    return 1;
}

WINAPI_SHIM(USER32, GetAsyncKeyState, 1) {
    pump_sdl();
    return key_state[ARG(0) & 0xFF] & 0x80 ? 0x8000u : 0;
}

WINAPI_SHIM(USER32, GetKeyState, 1) { return key_state[ARG(0) & 0xFF] & 0x80 ? 0xFF80u : 0; }

WINAPI_SHIM(USER32, GetKeyboardState, 1) {
    memcpy(M + ARG(0), key_state, 256);
    return 1;
}

WINAPI_SHIM(USER32, MapVirtualKeyA, 2) {
    if (ARG(1) == 2) return (ARG(0) >= 'A' && ARG(0) <= 'Z') || (ARG(0) >= '0' && ARG(0) <= '9') ? ARG(0) : 0;
    return ARG(0);
}

WINAPI_SHIM(USER32, GetKeyNameTextA, 3) {
    char name[32];
    snprintf(name, sizeof name, "Key%u", (ARG(0) >> 16) & 0xFF);
    gstrncpy(ARG(1), name, ARG(2));
    return (uint32_t)strlen(name);
}

WINAPI_SHIM(USER32, GetCursorPos, 1) {
    pump_sdl();
    MEM32(ARG(0)) = (uint32_t)mouse_x;
    MEM32(ARG(0) + 4) = (uint32_t)mouse_y;
    return 1;
}

WINAPI_SHIM(USER32, SetCursorPos, 2) {
    mouse_x = (int32_t)ARG(0);
    mouse_y = (int32_t)ARG(1);
    return 1;
}

WINAPI_SHIM(USER32, SetCursor, 1) { return 0; }
WINAPI_SHIM(USER32, LoadCursorA, 2) { return 0x20001u; }
WINAPI_SHIM(USER32, LoadIconA, 2) { return 0x20002u; }

WINAPI_SHIM(USER32, GetSystemMetrics, 1) {
    switch (ARG(0)) {
    case 0: return 1024;
    case 1: return 768;
    case 16: return 1024;
    case 17: return 748;
    case 19: return 1;
    case 43: return 3;
    }
    return 0;
}

WINAPI_SHIM(USER32, GetSysColor, 1) {
    static const uint32_t colors[] = {0xC8D0D4, 0x6E3A0A, 0x6A240A, 0x808080, 0xC8D0D4, 0xFFFFFF, 0x000000,
                                      0x000000, 0x000000, 0xFFFFFF, 0xC8D0D4, 0xC8D0D4, 0x808080, 0x6A240A,
                                      0xFFFFFF, 0xC8D0D4, 0x808080, 0x808080, 0x000000, 0xC8D0D4, 0xFFFFFF};
    return ARG(0) < sizeof colors / sizeof *colors ? colors[ARG(0)] : 0;
}

WINAPI_SHIM(USER32, SetSysColors, 3) { return 1; }

WINAPI_SHIM(USER32, SystemParametersInfoA, 4) {
    if (ARG(2) && ARG(1) < 0x1000 && ARG(0) != 0x0F) memset(M + ARG(2), 0, 4);
    return 1;
}

WINAPI_SHIM(USER32, GetCaretBlinkTime, 0) { return 530; }

WINAPI_SHIM(USER32, MessageBoxA, 4) {
    LOG("MessageBoxA [%s]: %s", gstr(ARG(2)) ? gstr(ARG(2)) : "", gstr(ARG(1)) ? gstr(ARG(1)) : "");
    return 1;
}

WINAPI_SHIM(USER32, MessageBeep, 1) { return 1; }
WINAPI_SHIM(USER32, WinHelpA, 4) { return 1; }
WINAPI_SHIM(USER32, OpenClipboard, 1) { return 0; }
WINAPI_SHIM(USER32, CloseClipboard, 0) { return 1; }
WINAPI_SHIM(USER32, GetClipboardData, 1) { return 0; }
WINAPI_SHIM(USER32, IsClipboardFormatAvailable, 1) { return 0; }

WINAPI_SHIM(USER32, LoadStringA, 4) {
    char buf[2048];
    int n = res_load_string(ARG(0), ARG(1), buf, ARG(3) < sizeof buf ? (int)ARG(3) : (int)sizeof buf);
    if (ARG(3)) gstrncpy(ARG(2), buf, ARG(3));
    return (uint32_t)n;
}

WINAPI_SHIM(USER32, CharUpperA, 1) {
    uint32_t a = ARG(0);
    if (a < 0x10000) return (uint32_t)toupper((int)a);
    for (uint32_t p = a; MEM8(p); p++) MEM8(p) = (uint8_t)toupper(MEM8(p));
    return a;
}

WINAPI_SHIM(USER32, SetRect, 5) {
    put_rect(ARG(0), (int32_t)ARG(1), (int32_t)ARG(2), (int32_t)ARG(3), (int32_t)ARG(4));
    return 1;
}

WINAPI_SHIM(USER32, InvalidateRect, 3) {
    Window *w = win_get(ARG(0) ? ARG(0) : main_hwnd);
    if (w) w->needs_paint = true;
    return 1;
}

WINAPI_SHIM(USER32, ValidateRect, 2) {
    Window *w = win_get(ARG(0) ? ARG(0) : main_hwnd);
    if (w && !ARG(1)) w->needs_paint = false;
    return 1;
}

WINAPI_SHIM(USER32, GetUpdateRect, 3) {
    if (ARG(1)) put_rect(ARG(1), 0, 0, 0, 0);
    return 0;
}

uint32_t guest_vformat(char *out, size_t cap, const char *fmt, uint32_t args) {
    size_t o = 0;
    for (const char *p = fmt; *p && o + 1 < cap; p++) {
        if (*p != '%') {
            out[o++] = *p;
            continue;
        }
        char spec[32];
        size_t s = 0;
        spec[s++] = '%';
        p++;
        while (*p && strchr("-+ #0", *p) && s < 20) spec[s++] = *p++;
        while (*p && (isdigit((unsigned char)*p) || *p == '.') && s < 28) spec[s++] = *p++;
        while (*p == 'l' || *p == 'h') p++;
        char conv = *p;
        char tmp[1024];
        if (conv == '%') {
            out[o++] = '%';
            continue;
        }
        if (!conv) break;
        spec[s++] = conv == 'i' ? 'd' : conv;
        spec[s] = 0;
        uint32_t v = MEM32(args);
        args += 4;
        if (conv == 's') snprintf(tmp, sizeof tmp, spec, v ? gstr(v) : "(null)");
        else if (conv == 'c' || conv == 'd' || conv == 'i') snprintf(tmp, sizeof tmp, spec, (int)v);
        else snprintf(tmp, sizeof tmp, spec, v);
        for (char *t = tmp; *t && o + 1 < cap; t++) out[o++] = *t;
    }
    out[o] = 0;
    return (uint32_t)o;
}

RAW_SHIM(USER32, wsprintfA) {
    char buf[1025];
    uint32_t n = guest_vformat(buf, sizeof buf, gstr(MEM32(c->esp + 8)), c->esp + 12);
    gstrncpy(MEM32(c->esp + 4), buf, n + 1);
    c->eax = n;
    c->esp += 4;
}

void user32_init(void) {
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        exit(1);
    }
    start_ticks = (uint32_t)SDL_GetTicks();
    script_load();
}
