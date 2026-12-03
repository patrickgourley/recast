#include <SDL3/SDL.h>
#include <math.h>

#include "win32/win32.h"

/* Touch and Apple Pencil as the game's mouse. Positions arrive already in the
   game's 800x600 screen space (video_convert_event).

   One finger: a tap clicks, a drag holds the left button (box select, sliders),
   and holding still right-clicks (the game's "do this here" command). Two
   fingers: dragging scrolls the map, a quick tap right-clicks where the first
   finger landed. The Pencil hovers the cursor, clicks and drags where it
   touches, and a squeeze or double-tap right-clicks under it. */

#define DRAG_START 8.0f
#define HOLD_MS 450
#define DOUBLE_TAP_MS 350
#define DOUBLE_TAP_DIST 16.0f
#define TWO_FINGER_TAP_MS 300

enum Phase { IDLE, PENDING, DRAGGING, PANNING, DONE };

static struct {
    enum Phase phase;
    SDL_FingerID first, second;
    float x0, y0, x, y;
    float pan_x, pan_y;
    uint64_t t0;
    bool pan_moved;
} touch;

static struct {
    uint64_t t;
    float x, y;
} last_click;

static bool pen_down;
static struct {
    bool pending, has_pos;
    float x, y;
} pencil_action;

static float dist(float ax, float ay, float bx, float by) { return hypotf(ax - bx, ay - by); }

static void move_to(float x, float y) { input_mouse_move((int)lroundf(x), (int)lroundf(y)); }

/* Two quick clicks in about the same place are a double click, which the game
   uses to select every unit of a kind on screen. */
static bool is_double_click(float x, float y) {
    uint64_t now = SDL_GetTicks();
    bool dbl = now - last_click.t < DOUBLE_TAP_MS && dist(x, y, last_click.x, last_click.y) < DOUBLE_TAP_DIST;
    last_click.t = dbl ? 0 : now;
    last_click.x = x;
    last_click.y = y;
    return dbl;
}

static void click(int button, float x, float y) {
    move_to(x, y);
    input_mouse_button(button, true, button == 1 && is_double_click(x, y));
    input_mouse_button(button, false, false);
}

static void finger_down(const SDL_TouchFingerEvent *f) {
    if (pen_down) return;
    if (touch.phase == IDLE || touch.phase == DONE) {
        touch.phase = PENDING;
        touch.first = f->fingerID;
        touch.second = 0;
        touch.x0 = touch.x = f->x;
        touch.y0 = touch.y = f->y;
        touch.t0 = SDL_GetTicks();
        move_to(f->x, f->y);
    } else if (touch.phase == PENDING && !touch.second) {
        touch.phase = PANNING;
        touch.second = f->fingerID;
        touch.pan_x = (touch.x + f->x) / 2;
        touch.pan_y = (touch.y + f->y) / 2;
        touch.pan_moved = false;
    }
}

static void finger_motion(const SDL_TouchFingerEvent *f) {
    if (touch.phase == PENDING && f->fingerID == touch.first) {
        touch.x = f->x;
        touch.y = f->y;
        if (dist(f->x, f->y, touch.x0, touch.y0) < DRAG_START) return;
        touch.phase = DRAGGING;
        move_to(touch.x0, touch.y0);
        input_mouse_button(1, true, false);
        move_to(f->x, f->y);
    } else if (touch.phase == DRAGGING && f->fingerID == touch.first) {
        move_to(f->x, f->y);
    } else if (touch.phase == PANNING && (f->fingerID == touch.first || f->fingerID == touch.second)) {
        /* Track the midpoint of both fingers: each finger moves it half as far. */
        float dx = f->dx / 2, dy = f->dy / 2;
        touch.pan_x += dx;
        touch.pan_y += dy;
        if (!touch.pan_moved && dist(touch.pan_x, touch.pan_y, (touch.x0 + touch.x) / 2, (touch.y0 + touch.y) / 2) > DRAG_START)
            touch.pan_moved = true;
        if (touch.pan_moved) game_view_pan(-dx, -dy);
    }
}

static void finger_up(const SDL_TouchFingerEvent *f, bool canceled) {
    if (f->fingerID != touch.first && f->fingerID != touch.second) return;
    switch (touch.phase) {
    case PENDING:
        if (!canceled) click(1, touch.x0, touch.y0);
        touch.phase = IDLE;
        break;
    case DRAGGING:
        move_to(f->x, f->y);
        input_mouse_button(1, false, false);
        touch.phase = IDLE;
        break;
    case PANNING:
        if (!touch.pan_moved && !canceled && SDL_GetTicks() - touch.t0 < TWO_FINGER_TAP_MS) click(2, touch.x0, touch.y0);
        game_view_pan_end();
        touch.phase = DONE;
        break;
    default:
        break;
    }
    if (touch.phase == DONE && f->fingerID == touch.first) touch.first = 0;
    if (touch.phase == DONE && f->fingerID == touch.second) touch.second = 0;
    if (touch.phase == DONE && !touch.first && !touch.second) touch.phase = IDLE;
}

void touch_pencil_action(bool has_pos, float window_x, float window_y) {
    pencil_action.pending = true;
    pencil_action.has_pos = has_pos;
    pencil_action.x = window_x;
    pencil_action.y = window_y;
}

void touch_tick(void) {
    if (touch.phase == PENDING && SDL_GetTicks() - touch.t0 >= HOLD_MS) {
        click(2, touch.x0, touch.y0);
        touch.phase = DONE;
        touch.second = 0;
    }
    if (pencil_action.pending) {
        pencil_action.pending = false;
        int x = 0, y = 0;
        if (pencil_action.has_pos && video_window_to_game(pencil_action.x, pencil_action.y, &x, &y)) move_to((float)x, (float)y);
        input_mouse_button(2, true, false);
        input_mouse_button(2, false, false);
    }
}

bool touch_event(const SDL_Event *ev) {
    switch (ev->type) {
    case SDL_EVENT_FINGER_DOWN:
        finger_down(&ev->tfinger);
        return true;
    case SDL_EVENT_FINGER_MOTION:
        finger_motion(&ev->tfinger);
        return true;
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED:
        finger_up(&ev->tfinger, ev->type == SDL_EVENT_FINGER_CANCELED);
        return true;
    case SDL_EVENT_PEN_MOTION:
        move_to(ev->pmotion.x, ev->pmotion.y);
        return true;
    case SDL_EVENT_PEN_DOWN:
        if (ev->ptouch.eraser) return true;
        pen_down = true;
        if (touch.phase == DRAGGING) input_mouse_button(1, false, false);
        touch.phase = IDLE;
        move_to(ev->ptouch.x, ev->ptouch.y);
        input_mouse_button(1, true, is_double_click(ev->ptouch.x, ev->ptouch.y));
        return true;
    case SDL_EVENT_PEN_UP:
        if (!pen_down) return true;
        pen_down = false;
        move_to(ev->ptouch.x, ev->ptouch.y);
        input_mouse_button(1, false, false);
        return true;
    case SDL_EVENT_PEN_BUTTON_DOWN:
        click(2, ev->pbutton.x, ev->pbutton.y);
        return true;
    }
    return false;
}
