/* How recast starts the game: with the game's folder (read-only on iOS), the folder for everything
   it writes (profiles, saves, settings, crash.txt), and any extra arguments (e.g. NOSTARTUP). In an
   app with several games this is the only symbol the engine exports (engines/genie/build.sh), so its
   runtime and recast's sit side by side in one binary. */
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>

#include "game_config.h"

int aoe_main(int argc, char **argv);

int GENIE_ENTRY(const char *game_dir, const char *user_dir, int argc, char **argv) {
    setenv("AOE_USER_DIR", user_dir, 1);
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    SDL_SetHint(SDL_HINT_PEN_MOUSE_EVENTS, "0");
    SDL_SetHint(SDL_HINT_PEN_TOUCH_EVENTS, "0");
    SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, "2");
    char *args[16] = {GENIE_GAME_ID, (char *)game_dir};
    int n = 2;
    for (int i = 1; i < argc && n < 15; i++) args[n++] = argv[i];
    return aoe_main(n, args);
}
