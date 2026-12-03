#pragma once
#include "../runtime.h"

typedef struct Surface {
    uint32_t obj;
    int32_t w, h, pitch;
    uint32_t pixels;
    uint32_t caps;
    bool primary;
    uint32_t back;
    uint32_t palette;
    uint32_t clipper;
    bool has_ck;
    uint8_t ck_lo, ck_hi;
    uint32_t hdc;
    int refs;
} Surface;

typedef struct Palette {
    uint32_t obj;
    uint8_t rgb[256][4];
} Palette;

typedef union SDL_Event SDL_Event;
typedef struct SDL_Window SDL_Window;
typedef struct SDL_Rect SDL_Rect;

void video_create_window(const char *title, int w, int h);
void video_convert_event(SDL_Event *ev);

/* Synthetic input in game screen coordinates, for touch and the Pencil. */
void input_mouse_move(int x, int y);
void input_mouse_button(int button, bool down, bool double_click);
void input_key(uint32_t vk, bool down);
bool touch_event(const SDL_Event *ev);
void touch_tick(void);
/* A Pencil squeeze or double-tap, at a window point when it was hovering. */
void touch_pencil_action(bool has_pos, float window_x, float window_y);
bool video_window_to_game(float wx, float wy, int *x, int *y);
void video_push_finger(uint32_t type, int finger, int x, int y);
/* Scrolls the in-game map by screen pixels (runtime/view_pan.c). */
void game_view_pan(float dx, float dy);
void game_view_pan_end(void);

/* Implemented per platform: runtime/platform_macos.c, runtime/ios/platform_ios.m. */
bool platform_fullscreen(void);
void platform_window_created(SDL_Window *window);
/* Called on every input pump, with the focused text field's window rectangle,
   or NULL when no text field has focus. */
void platform_pump(const SDL_Rect *text_field);
bool video_game_rect_to_window(int x, int y, int w, int h, SDL_Rect *out);
void video_set_mode(int w, int h);
void video_mark_dirty(void);
uint64_t video_frame_interval(void);
Surface *surface_from_obj(uint32_t obj);
Surface *primary_surface(void);
Palette *palette_from_obj(uint32_t obj);
const uint8_t (*display_palette(void))[4];
uint8_t nearest_index(const uint8_t (*pal)[4], uint32_t colorref);

uint32_t gdi_surface_dc(Surface *s);
uint32_t gdi_scratch_dc(void);
void gdi_dc_colors(uint32_t hdc, uint32_t brush, uint32_t *text_rgb, uint32_t *bk_rgb, bool *opaque);
void gdi_overlay_edit(uint32_t *rgba, int stride, int fw, int fh, int x, int y, int w, int h, const char *text,
                      uint32_t font, uint32_t text_rgb, uint32_t bk_rgb, bool opaque, int caret);
void user32_overlay(uint32_t *rgba, int stride, int fw, int fh);
void gdi_release_dc(uint32_t hdc);
uint32_t send_message(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp);
void win_post_message(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp);
uint32_t win_time(void);
uint32_t guest_vformat(char *out, size_t cap, const char *fmt, uint32_t args);
void user32_init(void);
void audio_dump_finish(void);
void cdaudio_mix(float *out, int frames, float gain);
void movie_audio_mix(float *out, int frames, float gain);
bool dsound_device_open(void);
void win_register_class(const char *name, uint32_t wndproc);
void mciwnd_tick(void);
void mciwnd_draw(uint32_t hwnd, uint32_t *rgba, int stride, int fw, int fh, int x, int y, int w, int h);
extern uint32_t main_hwnd;
extern int display_w, display_h;

#define DD_OK 0u
#define DDERR_GENERIC 0x80004005u
#define DDERR_NOTFOUND 0x887600FFu
#define DDERR_UNSUPPORTED 0x80004001u
#define E_NOINTERFACE 0x80004002u
