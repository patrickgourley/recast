#include <SDL3/SDL.h>

#include "../win32/win32.h"

/* Android phones and tablets: full screen, with the on-screen keyboard up only while one of the game's
   text fields (player name, chat) has focus. recast's runtime starts the game (recast_entry.c). */

static SDL_Window *window;
static bool text_input_on;

bool platform_fullscreen(void) { return true; }

void platform_window_created(SDL_Window *w) { window = w; }

void platform_pump(const SDL_Rect *text_field) {
    if (!window) return;
    if (text_field) SDL_SetTextInputArea(window, text_field, 0);
    if ((text_field != NULL) == text_input_on) return;
    text_input_on = text_field != NULL;
    if (text_input_on) SDL_StartTextInput(window);
    else SDL_StopTextInput(window);
}
