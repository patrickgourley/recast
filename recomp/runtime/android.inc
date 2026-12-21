// Android phones and tablets. Included into runtime.cpp on Android only.
// The games are too big to ship inside the app, so each one's folder is copied to the app's folder on
// the device's shared storage (Android/data/<app>/files/Games/<id>/, reachable from a computer over
// USB); settings, saves and the log go beside it in Documents/. The picker's art and the fonts are in
// the app's assets, which SDL reads through relative paths.
#include <SDL3/SDL_main.h>
#include <errno.h>
#include <sys/stat.h>

static void AndroidPrepareEnvironment()
{
	// Without shared storage (unmounted, or an unusual device), the app's private folder: its games
	// can't be copied there from a computer, but the app still starts and says where it looked.
	const char* storage = SDL_GetAndroidExternalStoragePath();
	if (!storage) storage = SDL_GetAndroidInternalStoragePath();
	std::string files = std::string(storage ? storage : "/data/local/tmp") + "/";
	std::string docs = files + "Documents/";
	mkdir(docs.c_str(), 0755);
	mkdir((files + "Games").c_str(), 0755);
	rename((docs + "recast.log").c_str(), (docs + "recast-previous.log").c_str());
	// The log replaces stderr only if it opens; otherwise stderr stays logcat's.
	if (FILE* log = fopen((docs + "recast.log").c_str(), "w")) {
		dup2(fileno(log), fileno(stderr));
		dup2(fileno(log), fileno(stdout));
		fclose(log);
	}
	setvbuf(stderr, nullptr, _IOLBF, 0);
	setvbuf(stdout, nullptr, _IOLBF, 0);
	setenv("RECOMP_DOCS", docs.c_str(), 1);
	setenv("RECOMP_GAMES_DIR", (files + "Games").c_str(), 1);
	setenv("REFLAUNCH_NO_WINDOW", "1", 1);
	// Settings for testing (RECOMP_FPS=1 and the like), one NAME=value per line (# starts a comment),
	// in env.txt beside Games/ (where adb can write): Android apps have no command line.
	if (FILE* env = fopen((files + "env.txt").c_str(), "r"))
	{
		char* line = nullptr;
		size_t cap = 0;
		while (getline(&line, &cap, env) > 0)
		{
			line[strcspn(line, "\r\n")] = 0;
			char* eq = strchr(line, '=');
			if (line[0] != '#' && eq && eq != line) { *eq = 0; setenv(line, eq + 1, 1); }
		}
		free(line);
		fclose(env);
	}
	else if (errno != ENOENT)
		fprintf(stderr, "recomp: can't read %senv.txt (%s); a file written with adb shell needs chmod 644\n", files.c_str(), strerror(errno));
	if (const char* shots = getenv("RECOMP_SHOT_DIR")) mkdir(shots, 0755);
	SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
	// Touches and the stylus are handled directly (touch.inc), not as pretend mouse input.
	SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
	SDL_SetHint(SDL_HINT_PEN_MOUSE_EVENTS, "0");
	SDL_SetHint(SDL_HINT_PEN_TOUCH_EVENTS, "0");
	// Nor is a mouse turned into touches: it acts as a finger itself (TouchMouseEvent).
	SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
}

