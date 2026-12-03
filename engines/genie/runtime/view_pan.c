#include "runtime.h"
#include "win32/win32.h"

/* Two-finger scrolling moves the camera the way the game's own minimap and
   "go to" commands do: get the local player (GET_PLAYER on the game object at
   GAME_OBJECT) and call its set_view_loc(x, y, 0) at SET_VIEW_LOC, which
   clamps to the map. The view centre is a pair of floats in tiles at
   player+VIEW_X/VIEW_Y. The addresses are each game's (VIEW_PAN in its
   game.conf), found by diffing guest memory across arrow-key scrolls. */

#ifdef GAME_OBJECT
static uint32_t float_bits(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

static float guest_float(uint32_t a) {
    float f;
    memcpy(&f, M + a, 4);
    return f;
}
#endif

/* Tiles are 64x32 pixel diamonds: +1 tile in x is (+32, -16) on screen, +1 in y is (+32, +16). */
void game_view_pan(float dx, float dy) {
#ifndef GAME_OBJECT
    (void)dx, (void)dy;
    return;
#else
    uint32_t game = MEM32(GAME_OBJECT);
    if (!game) return;
    CPU *c = &g_main_cpu;
    CPU saved = *c;
    c->ecx = game;
    uint32_t player = guest_call(c, GET_PLAYER, 0);
    if (player) {
        float x = guest_float(player + VIEW_X) + dx / 64 - dy / 32;
        float y = guest_float(player + VIEW_Y) + dx / 64 + dy / 32;
        c->ecx = player;
        guest_call(c, SET_VIEW_LOC, 3, float_bits(x), float_bits(y), 0);
    }
    *c = saved;
#endif
}

void game_view_pan_end(void) {}
