// iPad support. Included into runtime.cpp on iOS only.
// The game data ships inside the app bundle (read-only, Game/), the launcher executable next to it,
// and "My Documents" (settings, saves, the log) is the app's Documents folder, visible in Files.
#include <SDL3/SDL_main.h>
#include <fstream>
#include <sstream>

static std::string ReadText(const std::string& path)
{
	std::ifstream f(path, std::ios::binary);
	std::stringstream ss; ss << f.rdbuf(); return ss.str();
}

// Sets "Key=Value" for every occurrence of Key in an ini file's text.
static void SetIniValue(std::string& text, const std::string& key, const std::string& value)
{
	size_t pos = 0;
	while ((pos = text.find("\n" + key + "=", pos)) != std::string::npos)
	{
		size_t start = pos + 1 + key.size() + 1, end = text.find_first_of("\r\n", start);
		text.replace(start, (end == std::string::npos ? text.size() : end) - start, value);
		pos = start;
	}
}

// Mirrors tools/recomp/prepare_ini.sh: the game's own fullscreen mode at 1024x768 (the mode its
// menus and fonts were made for) and no texture precaching (it bakes masked skins in as solid).
static void IosPrepareConfig(const std::string& game, const std::string& docs)
{
	std::string dir = docs + "Harry Potter II/";
	mkdir(dir.c_str(), 0755);
	mkdir((dir + "Save").c_str(), 0755);
	mkdir((dir + "Save/cache").c_str(), 0755);
	std::string ini = dir + "Game.ini";
	bool seed = access(ini.c_str(), F_OK) != 0;
	std::string text = ReadText(seed ? game + "/System/Game.ini" : ini);
	if (seed)
	{
		std::ofstream(dir + "User.ini", std::ios::binary) << ReadText(game + "/System/User.ini");
		SetIniValue(text, "GameRenderDevice", "D3DDrv.D3DRenderDevice");
		SetIniValue(text, "StartupFullscreen", "True");
		SetIniValue(text, "FullscreenViewportX", "1024");
		SetIniValue(text, "FullscreenViewportY", "768");
		SetIniValue(text, "FullscreenColorBits", "32");
	}
	SetIniValue(text, "UsePrecache", "False");
	std::ofstream(ini, std::ios::binary) << text;
}

static void IosPrepareEnvironment()
{
	std::string bundle = SDL_GetBasePath();
	const char* documents = SDL_GetUserFolder(SDL_FOLDER_DOCUMENTS);
	std::string docs = documents ? documents : bundle;
	if (docs.back() != '/') docs += '/';
	freopen((docs + "hp2native.log").c_str(), "w", stderr);
	dup2(fileno(stderr), fileno(stdout));
	setvbuf(stderr, nullptr, _IOLBF, 0);
	setvbuf(stdout, nullptr, _IOLBF, 0);
	std::string game = bundle + "Game";
	IosPrepareConfig(game, docs);
	setenv("RECOMP_GAME", game.c_str(), 1);
	setenv("RECOMP_DOCS", docs.c_str(), 1);
	setenv("RECOMP_EXE", (bundle + "Game.exe").c_str(), 1);
	setenv("REFLAUNCH_NO_WINDOW", "1", 1);
	setenv("REFLAUNCH_SAVE0", "C:\\users\\Player\\My Documents\\Harry Potter II\\Save\\Save0.usa", 1);
	SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
	// Touches and the Pencil are handled directly (touch.inc), not as pretend mouse input.
	SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
	SDL_SetHint(SDL_HINT_PEN_MOUSE_EVENTS, "0");
	SDL_SetHint(SDL_HINT_PEN_TOUCH_EVENTS, "0");
}

// Guest recursion runs on the host stack (garbage collection needs more than 256 KB on Willow), and
// iOS fixes the main thread's stack at 1 MB. UIKit needs the main thread, so instead of moving the
// game to another thread this switches the main thread onto a larger stack for the game's lifetime.
static int LargeStackArgc, LargeStackResult;
static char** LargeStackArgv;
static int GuestMain(int argc, char** argv);
static void LargeStackEntry() { LargeStackResult = GuestMain(LargeStackArgc, LargeStackArgv); }

static int RunOnLargeStack(int argc, char** argv)
{
	const size_t size = 256u << 20;
	void* stack = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	if (stack == MAP_FAILED) return GuestMain(argc, argv);
	LargeStackArgc = argc; LargeStackArgv = argv;
	uintptr_t top = ((uintptr_t)stack + size) & ~(uintptr_t)15;
	void (*entry)() = LargeStackEntry;
	asm volatile(
		"mov x19, sp\n"
		"mov sp, %0\n"
		"blr %1\n"
		"mov sp, x19\n"
		:
		: "r"(top), "r"(entry)
		: "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17",
		  "x19", "x30", "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23",
		  "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31", "memory", "cc");
	return LargeStackResult;
}
