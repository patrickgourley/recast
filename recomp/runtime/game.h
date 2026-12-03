// A recompiled game's settings and modules, generated for each game by recomp/build.sh
// (build/<game>/recomp/game_info.cpp from games/<game>/game.conf), and the games built into this
// binary: one for a game's own app, several for the combined app, which asks which to play.
#pragma once
#include "x86rt.h"

struct RecompModule
{
	const char* file;
	const GuestFunction* functions;
	const unsigned* count;
	uint32_t base;  // 0: the DLL's own
	const CopiedCode* copies;
	const unsigned* copyCount;
};

struct IniSetting { const char* key; const char* value; };

// Windows virtual-key codes the touch and controller controls press (0: the game has no such key).
struct GameKeys { int forward, back, left, right, jump, cast, potion, map, menu, skip; };

struct GameInfo
{
	const char* id;
	const char* title;
	const char* shortTitle;
	const char* exe;        // the retail executable the launcher stands in for
	const char* configDir;  // under My Documents
	const char* ini;
	const IniSetting* iniFirstRun;  // both end with { nullptr, nullptr }
	const IniSetting* iniAlways;
	GameKeys keys;
	float menuW, menuH, menuScale;  // the menu cursor's space, and its movement per mouse pixel
	bool skipInPlay;                // the skip key is also a gameplay key (HP3's "use")
	const RecompModule* modules;
	unsigned moduleCount;
	// A game with its own runtime (engines/<engine>/) starts here instead: with its data folder, the
	// folder for what it writes, and the extra command-line arguments.
	int (*run)(const char* gameDir, const char* userDir, int argc, char** argv);
};

extern "C" const GameInfo* const RecompGames[];
extern "C" const unsigned RecompGameCount;
