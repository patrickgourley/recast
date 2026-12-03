#include <SDL3/SDL.h>

#include "win32.h"

#define MAX_SURFACES 1024
#define MAX_PALETTES 64

static Surface surfaces[MAX_SURFACES];
static Palette palettes[MAX_PALETTES];
static int n_surfaces = 1, n_palettes = 1;
static uint32_t primary_obj;
static uint32_t vt_dd, vt_dd2, vt_surf, vt_pal, vt_clip;
static uint32_t dd_obj, dd2_obj;

int display_w = 800, display_h = 600;
extern SDL_Window *sdl_window;
static SDL_Renderer *renderer;
static SDL_Texture *texture;
static bool dirty;
static uint32_t last_present;
static uint32_t frame_rgba[1600 * 1200];

uint32_t com_vtable(const char *iface, const char *fallback, const char *const *methods, int n) {
    uint32_t v = gmalloc(4u * (uint32_t)n);
    for (int i = 0; i < n; i++) {
        uint32_t a = shim_lookup(iface, methods[i]);
        if (!a && fallback) a = shim_lookup(fallback, methods[i]);
        if (!a) a = shim_placeholder(iface, methods[i]);
        MEM32(v + 4 * i) = a;
    }
    return v;
}

uint32_t com_object(uint32_t vtbl, uint32_t extra_size) {
    uint32_t o = gcalloc(16 + extra_size);
    MEM32(o) = vtbl;
    MEM32(o + 4) = 1;
    return o;
}

Surface *surface_from_obj(uint32_t obj) {
    if (!obj) return NULL;
    uint32_t i = MEM32(obj + 8);
    return i > 0 && i < MAX_SURFACES && surfaces[i].obj == obj ? &surfaces[i] : NULL;
}

Palette *palette_from_obj(uint32_t obj) {
    if (!obj) return NULL;
    uint32_t i = MEM32(obj + 8);
    return i > 0 && i < MAX_PALETTES && palettes[i].obj == obj ? &palettes[i] : NULL;
}

Surface *primary_surface(void) { return surface_from_obj(primary_obj); }

const uint8_t (*display_palette(void))[4] {
    static const uint8_t gray[256][4];
    Surface *p = primary_surface();
    Palette *pal = p ? palette_from_obj(p->palette) : NULL;
    return pal ? (const uint8_t (*)[4])pal->rgb : gray;
}

uint8_t nearest_index(const uint8_t (*pal)[4], uint32_t cr) {
    if ((cr >> 24) == 1) return (uint8_t)cr;
    int r = cr & 0xFF, g = (cr >> 8) & 0xFF, b = (cr >> 16) & 0xFF;
    int best = 0, bd = 1 << 30;
    for (int i = 0; i < 256; i++) {
        int dr = pal[i][0] - r, dg = pal[i][1] - g, db = pal[i][2] - b;
        int d = dr * dr * 3 + dg * dg * 4 + db * db * 2;
        if (d < bd) {
            bd = d;
            best = i;
        }
    }
    return (uint8_t)best;
}

void video_create_window(const char *title, int w, int h) {
    if (sdl_window) return;
    SDL_WindowFlags flags = SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_RESIZABLE;
    if (platform_fullscreen()) flags |= SDL_WINDOW_FULLSCREEN;
    sdl_window = SDL_CreateWindow("Age of Empires II (recompiled)", w, h, flags);
    renderer = SDL_CreateRenderer(sdl_window, NULL);
    SDL_SetRenderVSync(renderer, 0);
    platform_window_created(sdl_window);
    video_set_mode(w, h);
    LOG("video window %dx%d (%s)", w, h, title);
}

void video_set_mode(int w, int h) {
    display_w = w;
    display_h = h;
    if (!renderer) return;
    if (texture) SDL_DestroyTexture(texture);
    texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
    SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_PIXELART);
    SDL_SetRenderLogicalPresentation(renderer, w, h, SDL_LOGICAL_PRESENTATION_LETTERBOX);
    if (!platform_fullscreen()) SDL_SetWindowSize(sdl_window, w, h);
}

void video_mark_dirty(void) { dirty = true; }

/* Window coordinates of mouse and touch events -> the game's 800x600 screen. */
void video_convert_event(SDL_Event *ev) {
    if (renderer) SDL_ConvertEventToRenderCoordinates(renderer, ev);
}

/* A synthetic touch at a game point, entering through SDL like a real one (for
   scripted tests; SDL reports fingers in normalised window coordinates). */
void video_push_finger(uint32_t type, int finger, int x, int y) {
    static float last_x[8], last_y[8];
    float wx, wy;
    int ww, wh;
    if (!renderer || !SDL_RenderCoordinatesToWindow(renderer, (float)x, (float)y, &wx, &wy)) return;
    SDL_GetWindowSize(sdl_window, &ww, &wh);
    SDL_Event ev = {0};
    ev.tfinger.type = type;
    ev.tfinger.touchID = 1;
    ev.tfinger.fingerID = (SDL_FingerID)finger;
    ev.tfinger.x = wx / (float)ww;
    ev.tfinger.y = wy / (float)wh;
    int i = finger & 7;
    if (type == SDL_EVENT_FINGER_MOTION) {
        ev.tfinger.dx = ev.tfinger.x - last_x[i];
        ev.tfinger.dy = ev.tfinger.y - last_y[i];
    }
    last_x[i] = ev.tfinger.x;
    last_y[i] = ev.tfinger.y;
    ev.tfinger.pressure = type == SDL_EVENT_FINGER_UP ? 0.0f : 1.0f;
    ev.tfinger.windowID = SDL_GetWindowID(sdl_window);
    SDL_PushEvent(&ev);
}

bool video_game_rect_to_window(int x, int y, int w, int h, SDL_Rect *out) {
    float x0, y0, x1, y1;
    if (!renderer || !SDL_RenderCoordinatesToWindow(renderer, (float)x, (float)y, &x0, &y0) ||
        !SDL_RenderCoordinatesToWindow(renderer, (float)(x + w), (float)(y + h), &x1, &y1))
        return false;
    *out = (SDL_Rect){(int)x0, (int)y0, (int)(x1 - x0), (int)(y1 - y0)};
    return true;
}

bool video_window_to_game(float wx, float wy, int *x, int *y) {
    float gx, gy;
    if (!renderer || !SDL_RenderCoordinatesFromWindow(renderer, wx, wy, &gx, &gy)) return false;
    *x = (int)gx;
    *y = (int)gy;
    return true;
}

static void fps_count(bool shown);

static void present(void) {
    Surface *p = primary_surface();
    if (!p || !renderer) return;
    const uint8_t (*pal)[4] = display_palette();
    int w = p->w < display_w ? p->w : display_w, h = p->h < display_h ? p->h : display_h;
    for (int y = 0; y < h; y++) {
        const uint8_t *row = M + p->pixels + (uint32_t)(y * p->pitch);
        uint32_t *out = frame_rgba + y * display_w;
        for (int x = 0; x < w; x++) {
            const uint8_t *e = pal[row[x]];
            out[x] = 0xFF000000u | ((uint32_t)e[0] << 16) | ((uint32_t)e[1] << 8) | e[2];
        }
    }
    user32_overlay(frame_rgba, display_w, display_w, display_h);
    SDL_UpdateTexture(texture, NULL, frame_rgba, display_w * 4);
    SDL_RenderClear(renderer);
    SDL_RenderTexture(renderer, texture, NULL, NULL);
    SDL_RenderPresent(renderer);
    dirty = false;
    last_present = (uint32_t)SDL_GetTicks();
    fps_count(true);
    static const char *shot;
    static bool shot_checked;
    if (!shot_checked) shot = getenv("AOE_SCREENSHOT"), shot_checked = true;
    static unsigned frames;
    if (shot && ++frames % 30 == 0) {
        SDL_Surface *s = SDL_CreateSurfaceFrom(display_w, display_h, SDL_PIXELFORMAT_XRGB8888, frame_rgba, display_w * 4);
        char path[1024];
        snprintf(path, sizeof path, "%s_%05u.bmp", shot, frames);
        SDL_SaveBMP(s, path);
        SDL_DestroySurface(s);
    }
}

void video_save_screenshot(const char *name) {
    present();
    const char *dir = getenv("AOE_SHOT_DIR") ? getenv("AOE_SHOT_DIR") : ".";
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.bmp", dir, name);
    SDL_Surface *s = SDL_CreateSurfaceFrom(display_w, display_h, SDL_PIXELFORMAT_XRGB8888, frame_rgba, display_w * 4);
    SDL_SaveBMP(s, path);
    SDL_DestroySurface(s);
    LOG("saved screenshot %s", path);
}

void win_idle_present(void) {
    if (dirty && SDL_GetTicks() - last_present >= 15) present();
}

/* AOE_FPS=1 logs, once a second, how many frames the game pushed to the
   primary surface and how many reached the window. */
static void fps_count(bool shown) {
    static int enabled = -1;
    static uint32_t window_start, pushed, presented;
    if (enabled < 0) enabled = getenv("AOE_FPS") != NULL;
    if (!enabled) return;
    if (shown) presented++;
    else pushed++;
    uint32_t now = SDL_GetTicks();
    if (now - window_start >= 1000) {
        if (window_start) LOG("fps %u game, %u shown (t=%.1fs)", pushed, presented, win_time() / 1000.0);
        window_start = now;
        pushed = presented = 0;
    }
}

static void present_now(void) {
    fps_count(false);
    dirty = true;
    if (SDL_GetTicks() - last_present >= 8) present();
}

/* Performance-counter ticks per display refresh, or 0 when AOE_FPS_CAP=0. */
uint64_t video_frame_interval(void) {
    static int64_t interval = -1;
    if (interval >= 0) return (uint64_t)interval;
    int hz = 60;
    const SDL_DisplayMode *mode = sdl_window ? SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(sdl_window)) : NULL;
    if (mode && mode->refresh_rate > 0) hz = (int)(mode->refresh_rate + 0.5f);
    if (getenv("AOE_FPS_CAP")) hz = atoi(getenv("AOE_FPS_CAP"));
    interval = hz > 0 ? (int64_t)(SDL_GetPerformanceFrequency() / (uint64_t)hz) : 0;
    LOG(hz > 0 ? "frame pacing at %d Hz" : "frame pacing off", hz);
    return (uint64_t)interval;
}

static Surface *new_surface(int w, int h, uint32_t caps) {
    if (n_surfaces >= MAX_SURFACES) {
        LOG("out of surfaces");
        return NULL;
    }
    int i = n_surfaces++;
    Surface *s = &surfaces[i];
    memset(s, 0, sizeof *s);
    s->obj = com_object(vt_surf, 0);
    MEM32(s->obj + 8) = (uint32_t)i;
    s->w = w;
    s->h = h;
    s->pitch = (w + 3) & ~3;
    s->pixels = gcalloc((uint32_t)(s->pitch * h) + 64);
    s->caps = caps;
    s->refs = 1;
    return s;
}

static void fill_pixel_format(uint32_t pf) {
    memset(M + pf, 0, 32);
    MEM32(pf) = 32;
    MEM32(pf + 4) = 0x60;
    MEM32(pf + 12) = 8;
}

static void fill_desc(Surface *s, uint32_t d) {
    uint32_t size = MEM32(d) ? MEM32(d) : 108;
    memset(M + d, 0, size);
    MEM32(d) = size;
    MEM32(d + 4) = 0x1 | 0x2 | 0x4 | 0x8 | 0x1000;
    MEM32(d + 8) = (uint32_t)s->h;
    MEM32(d + 12) = (uint32_t)s->w;
    MEM32(d + 16) = (uint32_t)s->pitch;
    MEM32(d + 36) = s->pixels;
    if (s->has_ck) {
        MEM32(d + 4) |= 0x10000;
        MEM32(d + 64) = s->ck_lo;
        MEM32(d + 68) = s->ck_hi;
    }
    fill_pixel_format(d + 72);
    MEM32(d + (size == 124 ? 104 : 104)) = s->caps;
}

static const char *const dd_methods[] = {
    "QueryInterface", "AddRef", "Release", "Compact", "CreateClipper", "CreatePalette", "CreateSurface",
    "DuplicateSurface", "EnumDisplayModes", "EnumSurfaces", "FlipToGDISurface", "GetCaps", "GetDisplayMode",
    "GetFourCCCodes", "GetGDISurface", "GetMonitorFrequency", "GetScanLine", "GetVerticalBlankStatus", "Initialize",
    "RestoreDisplayMode", "SetCooperativeLevel", "SetDisplayMode", "WaitForVerticalBlank", "GetAvailableVidMem"};
static const char *const surf_methods[] = {
    "QueryInterface", "AddRef", "Release", "AddAttachedSurface", "AddOverlayDirtyRect", "Blt", "BltBatch",
    "BltFast", "DeleteAttachedSurface", "EnumAttachedSurfaces", "EnumOverlayZOrders", "Flip", "GetAttachedSurface",
    "GetBltStatus", "GetCaps", "GetClipper", "GetColorKey", "GetDC", "GetFlipStatus", "GetOverlayPosition",
    "GetPalette", "GetPixelFormat", "GetSurfaceDesc", "Initialize", "IsLost", "Lock", "ReleaseDC", "Restore",
    "SetClipper", "SetColorKey", "SetOverlayPosition", "SetPalette", "Unlock", "UpdateOverlay",
    "UpdateOverlayDisplay", "UpdateOverlayZOrder", "GetDDInterface", "PageLock", "PageUnlock"};
static const char *const pal_methods[] = {"QueryInterface", "AddRef", "Release", "GetCaps", "GetEntries",
                                          "Initialize", "SetEntries"};
static const char *const clip_methods[] = {"QueryInterface", "AddRef", "Release", "GetClipList", "GetHWnd",
                                           "Initialize", "IsClipListChanged", "SetClipList", "SetHWnd"};

static void init_vtables(void) {
    if (vt_dd) return;
    vt_dd = com_vtable("IDirectDraw", NULL, dd_methods, 23);
    vt_dd2 = com_vtable("IDirectDraw2", "IDirectDraw", dd_methods, 24);
    vt_surf = com_vtable("IDirectDrawSurface", NULL, surf_methods, 39);
    vt_pal = com_vtable("IDirectDrawPalette", NULL, pal_methods, 7);
    vt_clip = com_vtable("IDirectDrawClipper", NULL, clip_methods, 9);
}

WINAPI_SHIM(DDRAW, DirectDrawCreate, 3) {
    init_vtables();
    if (!dd_obj) dd_obj = com_object(vt_dd, 0);
    MEM32(ARG(1)) = dd_obj;
    LOG("DirectDrawCreate -> %08x", dd_obj);
    return DD_OK;
}

static const uint8_t IID_DD2[16] = {0xE0, 0xF3, 0xA6, 0xB3, 0x43, 0x2B, 0xCF, 0x11,
                                    0xA2, 0xDE, 0x00, 0xAA, 0x00, 0xB9, 0x33, 0x56};

WINAPI_SHIM(IDirectDraw, QueryInterface, 3) {
    if (!memcmp(M + ARG(1), IID_DD2, 16)) {
        if (!dd2_obj) dd2_obj = com_object(vt_dd2, 0);
        MEM32(ARG(2)) = dd2_obj;
        return DD_OK;
    }
    LOG("IDirectDraw::QueryInterface unknown IID %08x", MEM32(ARG(1)));
    MEM32(ARG(2)) = 0;
    return E_NOINTERFACE;
}

WINAPI_SHIM(IDirectDraw, AddRef, 1) { return ++MEM32(ARG(0) + 4); }
WINAPI_SHIM(IDirectDraw, Release, 1) { return MEM32(ARG(0) + 4) ? --MEM32(ARG(0) + 4) : 0; }
WINAPI_SHIM(IDirectDraw, Compact, 1) { return DD_OK; }
WINAPI_SHIM(IDirectDraw, SetCooperativeLevel, 3) { return DD_OK; }
WINAPI_SHIM(IDirectDraw, RestoreDisplayMode, 1) { return DD_OK; }
WINAPI_SHIM(IDirectDraw, FlipToGDISurface, 1) { return DD_OK; }
WINAPI_SHIM(IDirectDraw, WaitForVerticalBlank, 3) { return DD_OK; }

WINAPI_SHIM(IDirectDraw, GetVerticalBlankStatus, 2) {
    MEM32(ARG(1)) = 1;
    return DD_OK;
}

WINAPI_SHIM(IDirectDraw, GetMonitorFrequency, 2) {
    MEM32(ARG(1)) = 60;
    return DD_OK;
}

WINAPI_SHIM(IDirectDraw, SetDisplayMode, 4) {
    LOG("SetDisplayMode(%u, %u, %u)", ARG(1), ARG(2), ARG(3));
    video_set_mode((int)ARG(1), (int)ARG(2));
    return DD_OK;
}

WINAPI_SHIM(IDirectDraw2, SetDisplayMode, 6) {
    LOG("SetDisplayMode2(%u, %u, %u)", ARG(1), ARG(2), ARG(3));
    video_set_mode((int)ARG(1), (int)ARG(2));
    return DD_OK;
}

WINAPI_SHIM(IDirectDraw2, GetAvailableVidMem, 4) {
    if (ARG(2)) MEM32(ARG(2)) = 64u << 20;
    if (ARG(3)) MEM32(ARG(3)) = 60u << 20;
    return DD_OK;
}

static void fill_ddcaps(uint32_t caps) {
    uint32_t size = MEM32(caps) ? MEM32(caps) : 316;
    memset(M + caps, 0, size);
    MEM32(caps) = size;
    MEM32(caps + 4) = 0x40 | 0x200 | 0x400000;
    MEM32(caps + 8) = 0x1;
    MEM32(caps + 12) = 0x80;
    MEM32(caps + 60) = 64u << 20;
    MEM32(caps + 64) = 60u << 20;
    MEM32(caps + 104) = 0x40 | 0x200 | 0x4000 | 0x10;
}

WINAPI_SHIM(IDirectDraw, GetCaps, 3) {
    if (ARG(1)) fill_ddcaps(ARG(1));
    if (ARG(2)) fill_ddcaps(ARG(2));
    return DD_OK;
}

WINAPI_SHIM(IDirectDraw, GetDisplayMode, 2) {
    uint32_t d = ARG(1);
    memset(M + d + 4, 0, 104);
    MEM32(d + 4) = 0x1 | 0x2 | 0x4 | 0x8 | 0x1000;
    MEM32(d + 8) = (uint32_t)display_h;
    MEM32(d + 12) = (uint32_t)display_w;
    MEM32(d + 16) = (uint32_t)display_w;
    fill_pixel_format(d + 72);
    return DD_OK;
}

WINAPI_SHIM(IDirectDraw, EnumDisplayModes, 5) {
    static const int modes[][2] = {{640, 480}, {800, 600}, {1024, 768}, {1280, 1024}};
    uint32_t d = gcalloc(108);
    for (unsigned i = 0; i < 4; i++) {
        MEM32(d) = 108;
        MEM32(d + 4) = 0x1 | 0x2 | 0x4 | 0x8 | 0x1000;
        MEM32(d + 8) = (uint32_t)modes[i][1];
        MEM32(d + 12) = (uint32_t)modes[i][0];
        MEM32(d + 16) = (uint32_t)modes[i][0];
        fill_pixel_format(d + 72);
        if (!guest_call(c, ARG(4), 2, d, ARG(3))) break;
    }
    gfree(d);
    return DD_OK;
}

WINAPI_SHIM(IDirectDraw, CreateSurface, 4) {
    uint32_t d = ARG(1);
    uint32_t flags = MEM32(d + 4), caps = MEM32(d + 104);
    int w = (flags & 4) ? (int)MEM32(d + 12) : display_w;
    int h = (flags & 2) ? (int)MEM32(d + 8) : display_h;
    if (caps & 0x200) {
        w = display_w;
        h = display_h;
    }
    Surface *s = new_surface(w, h, caps | ((caps & 0x200) ? 0x20 : 0));
    if (!s) return DDERR_GENERIC;
    if (caps & 0x200) {
        s->primary = true;
        primary_obj = s->obj;
        if ((flags & 0x20) && MEM32(d + 20)) {
            Surface *b = new_surface(w, h, 0x4 | 0x10);
            s->back = b->obj;
        }
    }
    if (flags & 0x10000) {
        s->has_ck = true;
        s->ck_lo = (uint8_t)MEM32(d + 64);
        s->ck_hi = (uint8_t)MEM32(d + 68);
    }
    if (trace_calls) LOG("CreateSurface %dx%d caps=%08x -> %08x", w, h, caps, s->obj);
    MEM32(ARG(2)) = s->obj;
    return DD_OK;
}

WINAPI_SHIM(IDirectDraw, CreatePalette, 5) {
    if (n_palettes >= MAX_PALETTES) return DDERR_GENERIC;
    Palette *p = &palettes[n_palettes];
    p->obj = com_object(vt_pal, 0);
    MEM32(p->obj + 8) = (uint32_t)n_palettes++;
    if (ARG(2)) memcpy(p->rgb, M + ARG(2), 1024);
    MEM32(ARG(3)) = p->obj;
    return DD_OK;
}

WINAPI_SHIM(IDirectDraw, CreateClipper, 4) {
    MEM32(ARG(2)) = com_object(vt_clip, 0);
    return DD_OK;
}

WINAPI_SHIM(IDirectDrawPalette, AddRef, 1) { return ++MEM32(ARG(0) + 4); }
WINAPI_SHIM(IDirectDrawPalette, Release, 1) { return MEM32(ARG(0) + 4) ? --MEM32(ARG(0) + 4) : 0; }

WINAPI_SHIM(IDirectDrawPalette, GetEntries, 5) {
    Palette *p = palette_from_obj(ARG(0));
    if (!p) return DDERR_GENERIC;
    memcpy(M + ARG(4), p->rgb[ARG(2) & 255], 4 * (ARG(3) > 256 ? 256 : ARG(3)));
    return DD_OK;
}

WINAPI_SHIM(IDirectDrawPalette, SetEntries, 5) {
    Palette *p = palette_from_obj(ARG(0));
    if (!p) return DDERR_GENERIC;
    uint32_t start = ARG(2) & 255, n = ARG(3);
    if (start + n > 256) n = 256 - start;
    memcpy(p->rgb[start], M + ARG(4), 4 * n);
    video_mark_dirty();
    return DD_OK;
}

WINAPI_SHIM(IDirectDrawClipper, AddRef, 1) { return ++MEM32(ARG(0) + 4); }
WINAPI_SHIM(IDirectDrawClipper, Release, 1) { return MEM32(ARG(0) + 4) ? --MEM32(ARG(0) + 4) : 0; }
WINAPI_SHIM(IDirectDrawClipper, SetHWnd, 3) { return DD_OK; }
WINAPI_SHIM(IDirectDrawClipper, SetClipList, 3) { return DD_OK; }

WINAPI_SHIM(IDirectDrawSurface, QueryInterface, 3) {
    MEM32(ARG(2)) = ARG(0);
    ++MEM32(ARG(0) + 4);
    return DD_OK;
}

WINAPI_SHIM(IDirectDrawSurface, AddRef, 1) { return ++MEM32(ARG(0) + 4); }
WINAPI_SHIM(IDirectDrawSurface, Release, 1) { return MEM32(ARG(0) + 4) ? --MEM32(ARG(0) + 4) : 0; }
WINAPI_SHIM(IDirectDrawSurface, IsLost, 1) { return DD_OK; }
WINAPI_SHIM(IDirectDrawSurface, Restore, 1) { return DD_OK; }
WINAPI_SHIM(IDirectDrawSurface, GetBltStatus, 2) { return DD_OK; }
WINAPI_SHIM(IDirectDrawSurface, GetFlipStatus, 2) { return DD_OK; }
WINAPI_SHIM(IDirectDrawSurface, PageLock, 2) { return DD_OK; }
WINAPI_SHIM(IDirectDrawSurface, PageUnlock, 2) { return DD_OK; }

WINAPI_SHIM(IDirectDrawSurface, GetSurfaceDesc, 2) {
    Surface *s = surface_from_obj(ARG(0));
    if (!s) return DDERR_GENERIC;
    fill_desc(s, ARG(1));
    return DD_OK;
}

WINAPI_SHIM(IDirectDrawSurface, GetCaps, 2) {
    Surface *s = surface_from_obj(ARG(0));
    MEM32(ARG(1)) = s ? s->caps : 0;
    return DD_OK;
}

WINAPI_SHIM(IDirectDrawSurface, GetPixelFormat, 2) {
    fill_pixel_format(ARG(1));
    return DD_OK;
}

WINAPI_SHIM(IDirectDrawSurface, GetAttachedSurface, 3) {
    Surface *s = surface_from_obj(ARG(0));
    if (!s || !s->back) return DDERR_NOTFOUND;
    MEM32(ARG(2)) = s->back;
    ++MEM32(s->back + 4);
    return DD_OK;
}

WINAPI_SHIM(IDirectDrawSurface, SetPalette, 2) {
    Surface *s = surface_from_obj(ARG(0));
    if (!s) return DDERR_GENERIC;
    s->palette = ARG(1);
    if (s->back) surface_from_obj(s->back)->palette = ARG(1);
    video_mark_dirty();
    return DD_OK;
}

WINAPI_SHIM(IDirectDrawSurface, GetPalette, 2) {
    Surface *s = surface_from_obj(ARG(0));
    if (!s || !s->palette) return 0x88760083u;
    MEM32(ARG(1)) = s->palette;
    return DD_OK;
}

WINAPI_SHIM(IDirectDrawSurface, SetClipper, 2) {
    Surface *s = surface_from_obj(ARG(0));
    if (s) s->clipper = ARG(1);
    return DD_OK;
}

WINAPI_SHIM(IDirectDrawSurface, GetClipper, 2) {
    Surface *s = surface_from_obj(ARG(0));
    MEM32(ARG(1)) = s ? s->clipper : 0;
    return s && s->clipper ? DD_OK : 0x887600F5u;
}

WINAPI_SHIM(IDirectDrawSurface, SetColorKey, 3) {
    Surface *s = surface_from_obj(ARG(0));
    if (!s) return DDERR_GENERIC;
    if (ARG(2)) {
        s->has_ck = true;
        s->ck_lo = (uint8_t)MEM32(ARG(2));
        s->ck_hi = (uint8_t)MEM32(ARG(2) + 4);
    } else {
        s->has_ck = false;
    }
    return DD_OK;
}

WINAPI_SHIM(IDirectDrawSurface, GetColorKey, 3) {
    Surface *s = surface_from_obj(ARG(0));
    if (!s || !s->has_ck) return 0x887600FAu;
    MEM32(ARG(2)) = s->ck_lo;
    MEM32(ARG(2) + 4) = s->ck_hi;
    return DD_OK;
}

WINAPI_SHIM(IDirectDrawSurface, Lock, 5) {
    Surface *s = surface_from_obj(ARG(0));
    if (!s) return DDERR_GENERIC;
    fill_desc(s, ARG(2));
    if (ARG(1)) {
        int32_t l = (int32_t)MEM32(ARG(1)), t = (int32_t)MEM32(ARG(1) + 4);
        MEM32(ARG(2) + 36) = s->pixels + (uint32_t)(t * s->pitch + l);
    }
    return DD_OK;
}

WINAPI_SHIM(IDirectDrawSurface, Unlock, 2) {
    Surface *s = surface_from_obj(ARG(0));
    if (s && s->primary) present_now();
    return DD_OK;
}

WINAPI_SHIM(IDirectDrawSurface, Flip, 3) {
    Surface *s = surface_from_obj(ARG(0));
    if (!s || !s->back) return DDERR_GENERIC;
    Surface *b = surface_from_obj(s->back);
    uint32_t t = s->pixels;
    s->pixels = b->pixels;
    b->pixels = t;
    present_now();
    return DD_OK;
}

typedef struct {
    int32_t l, t, r, b;
} Rect;

static Rect read_rect(uint32_t a, Surface *s) {
    if (!a) return (Rect){0, 0, s->w, s->h};
    return (Rect){(int32_t)MEM32(a), (int32_t)MEM32(a + 4), (int32_t)MEM32(a + 8), (int32_t)MEM32(a + 12)};
}

static void blit(Surface *dst, Rect dr, Surface *src, Rect sr, bool use_ck) {
    int dw = dr.r - dr.l, dh = dr.b - dr.t, sw = sr.r - sr.l, sh = sr.b - sr.t;
    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return;
    bool stretch = dw != sw || dh != sh;
    uint8_t lo = src->ck_lo, hi = src->ck_hi;
    for (int y = 0; y < dh; y++) {
        int dy = dr.t + y;
        if (dy < 0 || dy >= dst->h) continue;
        int sy = sr.t + (stretch ? y * sh / dh : y);
        if (sy < 0 || sy >= src->h) continue;
        uint8_t *drow = M + dst->pixels + (uint32_t)(dy * dst->pitch);
        const uint8_t *srow = M + src->pixels + (uint32_t)(sy * src->pitch);
        if (!stretch && !use_ck) {
            int x0 = dr.l, sx0 = sr.l, n = dw;
            if (x0 < 0) {
                sx0 -= x0;
                n += x0;
                x0 = 0;
            }
            if (sx0 < 0) {
                x0 -= sx0;
                n += sx0;
                sx0 = 0;
            }
            if (x0 + n > dst->w) n = dst->w - x0;
            if (sx0 + n > src->w) n = src->w - sx0;
            if (n > 0) memmove(drow + x0, srow + sx0, (size_t)n);
            continue;
        }
        for (int x = 0; x < dw; x++) {
            int dx = dr.l + x;
            if (dx < 0 || dx >= dst->w) continue;
            int sx = sr.l + (stretch ? x * sw / dw : x);
            if (sx < 0 || sx >= src->w) continue;
            uint8_t p = srow[sx];
            if (use_ck && p >= lo && p <= hi) continue;
            drow[dx] = p;
        }
    }
}

WINAPI_SHIM(IDirectDrawSurface, Blt, 6) {
    Surface *dst = surface_from_obj(ARG(0));
    if (!dst) return DDERR_GENERIC;
    Rect dr = read_rect(ARG(1), dst);
    uint32_t flags = ARG(4);
    if (flags & 0x400) {
        uint8_t color = (uint8_t)MEM32(ARG(5) + 80);
        for (int y = dr.t < 0 ? 0 : dr.t; y < dr.b && y < dst->h; y++) {
            int l = dr.l < 0 ? 0 : dr.l, r = dr.r > dst->w ? dst->w : dr.r;
            if (r > l) memset(M + dst->pixels + (uint32_t)(y * dst->pitch + l), color, (size_t)(r - l));
        }
    } else {
        Surface *src = surface_from_obj(ARG(2));
        if (!src) return DDERR_GENERIC;
        blit(dst, dr, src, read_rect(ARG(3), src), (flags & 0x8000) && src->has_ck);
    }
    if (dst->primary) present_now();
    return DD_OK;
}

WINAPI_SHIM(IDirectDrawSurface, BltFast, 6) {
    Surface *dst = surface_from_obj(ARG(0));
    Surface *src = surface_from_obj(ARG(3));
    if (!dst || !src) return DDERR_GENERIC;
    Rect sr = read_rect(ARG(4), src);
    Rect dr = {(int32_t)ARG(1), (int32_t)ARG(2), (int32_t)ARG(1) + (sr.r - sr.l), (int32_t)ARG(2) + (sr.b - sr.t)};
    blit(dst, dr, src, sr, (ARG(5) & 1) && src->has_ck);
    if (dst->primary) present_now();
    return DD_OK;
}

WINAPI_SHIM(IDirectDrawSurface, GetDC, 2) {
    Surface *s = surface_from_obj(ARG(0));
    if (!s) return DDERR_GENERIC;
    s->hdc = gdi_surface_dc(s);
    MEM32(ARG(1)) = s->hdc;
    return DD_OK;
}

WINAPI_SHIM(IDirectDrawSurface, ReleaseDC, 2) {
    Surface *s = surface_from_obj(ARG(0));
    gdi_release_dc(ARG(1));
    if (s && s->primary) present_now();
    return DD_OK;
}
