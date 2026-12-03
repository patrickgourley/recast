// The combined app's first screen: a card for each game built in; tapping (or clicking) one plays it.
// The cards and background are drawn at build time (platform/ios/picker_art.py) and ship in the
// bundle as Games/<id>/card.bmp and picker.bmp. Included into runtime.cpp after host_sdl.inc.

struct PickerCard
{
	const GameInfo* game;
	SDL_Texture* tex;
	float x, y, w, h;  // in output pixels
};

// One row of cards, or two when that makes them bigger (rows fill in build order: a series together),
// below the background art's "Choose a game" title (the top 15%).
static void PickerLayout(std::vector<PickerCard>& cards, float outW, float outH)
{
	float aspect = 0.8f;
	if (!cards.empty() && cards[0].tex) { float tw, th; SDL_GetTextureSize(cards[0].tex, &tw, &th); aspect = tw / th; }
	int n = (int)cards.size();
	float gap = outW * 0.03f, best = 0;
	int rows = 1;
	for (int r = 1; r <= 2 && r <= n; r++)
	{
		int cols = (n + r - 1) / r;
		float h = std::min((outH * 0.78f - gap * (r - 1)) / r, (outW * 0.9f - gap * (cols - 1)) / cols / aspect);
		if (r == 1) h = std::min(h, outH * 0.62f);
		if (h > best) { best = h; rows = r; }
	}
	int cols = (n + rows - 1) / rows;
	float h = best, w = h * aspect;
	float top = outH * 0.15f + (outH * 0.82f - (h * rows + gap * (rows - 1))) * 0.5f;
	for (int i = 0; i < n; i++)
	{
		int row = i / cols, inRow = std::min(cols, n - row * cols);
		float left = (outW - (w * inRow + gap * (inRow - 1))) * 0.5f;
		cards[i].x = left + (i % cols) * (w + gap); cards[i].y = top + row * (h + gap); cards[i].w = w; cards[i].h = h;
	}
}

// The games whose files are present: on Android they're copied to the device separately
// (android.inc), so the app can hold games that aren't there yet.
static std::vector<const GameInfo*> InstalledGames()
{
	std::vector<const GameInfo*> games;
	const char* dir = getenv("RECOMP_GAMES_DIR");
	for (unsigned i = 0; i < RecompGameCount; i++)
	{
		struct stat st;
		std::string path = dir ? std::string(dir) + "/" + RecompGames[i]->id + "/Game" : "";
		if (dir && stat(path.c_str(), &st) != 0)
		{
			fprintf(stderr, "recomp: %s isn't installed (no %s)\n", RecompGames[i]->id, path.c_str());
			continue;
		}
		games.push_back(RecompGames[i]);
	}
	return games;
}

// With no games present, says where to copy them, until the app is closed.
static void ShowNoGames()
{
	HostInitWindow(1024, 768);
	SDL_Renderer* r = HostWindow ? SDL_CreateRenderer(HostWindow, nullptr) : nullptr;
	std::string where = std::string(getenv("RECOMP_GAMES_DIR") ? getenv("RECOMP_GAMES_DIR") : "Games") + "/<game>/Game";
#ifdef __ANDROID__
	const char* lines[] = { "No games yet.", "", "Copy each game's folder (gamedata/<game> on the computer you built on)",
		"to this device as", where.c_str(), "", "then open Recast again." };
#else
	const char* lines[] = { "No games found.", "", "Each game's files (its gamedata/<game> folder) should be at",
		where.c_str(), "", "Build the app again with ./build.sh to put them back,", "then open it again." };
#endif
	for (;;)
	{
		SDL_Event e;
		while (SDL_PollEvent(&e)) if (e.type == SDL_EVENT_QUIT) exit(0);
		if (!r) { SDL_Delay(100); continue; }
		int w = 0, h = 0;
		SDL_GetRenderOutputSize(r, &w, &h);
		SDL_SetRenderDrawColor(r, 14, 12, 34, 255);
		SDL_RenderClear(r);
		SDL_SetRenderScale(r, 2, 2);
		SDL_SetRenderDrawColor(r, 240, 212, 128, 255);
		for (int i = 0; i < 7; i++) SDL_RenderDebugText(r, 16, h / 6.0f + 14 * i, lines[i]);
		SDL_SetRenderScale(r, 1, 1);
		SDL_RenderPresent(r);
		SDL_Delay(100);
	}
}

static const GameInfo* PickGame(const std::vector<const GameInfo*>& games)
{
	HostInitWindow(1024, 768);
	if (!HostWindow) return games[0];
	SDL_Renderer* r = SDL_CreateRenderer(HostWindow, nullptr);
	if (!r) return games[0];
	std::string base = SDL_GetBasePath();
	auto load = [&](const std::string& path) -> SDL_Texture* {
		SDL_Surface* s = SDL_LoadBMP(path.c_str());
		if (!s) return nullptr;
		SDL_Texture* t = SDL_CreateTextureFromSurface(r, s);
		SDL_DestroySurface(s);
		return t; };
	SDL_Texture* background = load(base + "picker.bmp");
	std::vector<PickerCard> cards;
	for (const GameInfo* g : games)
		cards.push_back({ g, load(base + "Games/" + g->id + "/card.bmp"), 0, 0, 0, 0 });

	const GameInfo* chosen = nullptr;
	int pressed = -1;
	auto cardAt = [&](float x, float y) {
		for (size_t i = 0; i < cards.size(); i++)
			if (x >= cards[i].x && x < cards[i].x + cards[i].w && y >= cards[i].y && y < cards[i].y + cards[i].h) return (int)i;
		return -1; };
	while (!chosen)
	{
		int outW = 0, outH = 0;
		SDL_GetRenderOutputSize(r, &outW, &outH);
		PickerLayout(cards, (float)outW, (float)outH);
		SDL_SetRenderDrawColor(r, 14, 12, 34, 255);
		SDL_RenderClear(r);
		if (background)
		{
			// Fill the screen, cropping the art's edges to keep its proportions.
			float tw, th; SDL_GetTextureSize(background, &tw, &th);
			float scale = std::max(outW / tw, outH / th);
			SDL_FRect dst = { (outW - tw * scale) * 0.5f, (outH - th * scale) * 0.5f, tw * scale, th * scale };
			SDL_RenderTexture(r, background, nullptr, &dst);
		}
		for (size_t i = 0; i < cards.size(); i++)
		{
			const PickerCard& c = cards[i];
			float shrink = (int)i == pressed ? 0.04f : 0.0f;
			SDL_FRect dst = { c.x + c.w * shrink * 0.5f, c.y + c.h * shrink * 0.5f, c.w * (1 - shrink), c.h * (1 - shrink) };
			if (c.tex) SDL_RenderTexture(r, c.tex, nullptr, &dst);
			else { SDL_SetRenderDrawColor(r, 60, 50, 90, 255); SDL_RenderFillRect(r, &dst); }
		}
		SDL_RenderPresent(r);
		// RECOMP_PICK=<n>: choose the nth card (from 0) once it's on screen, to test without input.
		static const char* autoPick = getenv("RECOMP_PICK");
		if (autoPick && atoi(autoPick) >= 0 && atoi(autoPick) < (int)cards.size()) { chosen = cards[atoi(autoPick)].game; break; }

		SDL_Event e;
		if (!SDL_WaitEventTimeout(&e, 250)) continue;
		do
		{
			float px = -1, py = -1;
			bool down = false, up = false;
			if (e.type == SDL_EVENT_QUIT) exit(0);
			// A Mac trackpad also sends finger events, in trackpad coordinates: only screens count as taps.
			if ((e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_FINGER_UP)
				&& SDL_GetTouchDeviceType(e.tfinger.touchID) == SDL_TOUCH_DEVICE_DIRECT)
			{
				px = e.tfinger.x * outW; py = e.tfinger.y * outH;
				down = e.type == SDL_EVENT_FINGER_DOWN; up = !down;
			}
			else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP)
			{
				SDL_RenderCoordinatesFromWindow(r, e.button.x, e.button.y, &px, &py);
				down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN; up = !down;
			}
			if (down) pressed = cardAt(px, py);
			if (up)
			{
				if (pressed >= 0 && cardAt(px, py) == pressed) chosen = cards[pressed].game;
				pressed = -1;
			}
		} while (SDL_PollEvent(&e));
	}
	// The game draws with the GPU API, which wants a window no 2D renderer has used: it opens its own.
	SDL_DestroyRenderer(r);
	SDL_DestroyWindow(HostWindow);
	HostWindow = nullptr;
	return chosen;
}

static const GameInfo* ChooseGame()
{
	std::vector<const GameInfo*> games = InstalledGames();
	if (games.empty()) ShowNoGames();
	if (games.size() == 1) return games[0];
	if (const char* id = getenv("RECOMP_GAME_ID"))
		for (const GameInfo* g : games)
			if (!strcmp(id, g->id)) return g;
	return PickGame(games);
}
