#include <SDL3/SDL.h>

#include "win32/win32.h"

bool platform_fullscreen(void) { return false; }

void platform_window_created(SDL_Window *window) { SDL_StartTextInput(window); }

void platform_pump(const SDL_Rect *text_field) { (void)text_field; }
