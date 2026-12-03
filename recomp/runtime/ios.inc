// iPhone and iPad support. Included into runtime.cpp on iOS only.
// Each game ships inside the app bundle as Games/<id>/ (read-only): its data in Game/, the launcher
// executable and the touch-control art. "My Documents" (settings, saves, the log) is the app's
// Documents folder, visible in Files and shared by the games, which keep their settings apart.
#include <SDL3/SDL_main.h>
static void IosPrepareEnvironment()
{
	std::string bundle = SDL_GetBasePath();
	const char* documents = SDL_GetUserFolder(SDL_FOLDER_DOCUMENTS);
	std::string docs = documents ? documents : bundle;
	if (docs.back() != '/') docs += '/';
	rename((docs + "recast.log").c_str(), (docs + "recast-previous.log").c_str());
	freopen((docs + "recast.log").c_str(), "w", stderr);
	dup2(fileno(stderr), fileno(stdout));
	setvbuf(stderr, nullptr, _IOLBF, 0);
	setvbuf(stdout, nullptr, _IOLBF, 0);
	setenv("RECOMP_DOCS", docs.c_str(), 1);
	setenv("REFLAUNCH_NO_WINDOW", "1", 1);
	SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
	// Touches and the Pencil are handled directly (touch.inc), not as pretend mouse input.
	SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
	SDL_SetHint(SDL_HINT_PEN_MOUSE_EVENTS, "0");
	SDL_SetHint(SDL_HINT_PEN_TOUCH_EVENTS, "0");
}

#include "large_stack.inc"
