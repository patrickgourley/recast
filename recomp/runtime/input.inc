// Input sources beyond keyboard and mouse: game controllers (and, on iPhone and iPad, touch and Apple
// Pencil), translated into the game's own keys (GAME_KEY_*, from games/<id>/game.conf) and mouse
// movement, which turns the camera or moves the menu cursor. Included after host_sdl.inc.

// Several sources can hold the same key (a keyboard W and a pushed stick); the key is released only
// when no source holds it.
static uint8_t VirtualHolds[256];

static void PostKey(int vk, bool down)
{
	GuiKeyDown[vk] = down;
	uint32_t keys = (GuiKeyDown[1] ? 1 : 0) | (GuiKeyDown[2] ? 2 : 0);
	if (vk == 1) PostInput(down ? 0x201 : 0x202, keys, (uint32_t)((GuiCursorY & 0xFFFF) << 16 | (GuiCursorX & 0xFFFF)));
	else if (vk == 2) PostInput(down ? 0x204 : 0x205, keys, (uint32_t)((GuiCursorY & 0xFFFF) << 16 | (GuiCursorX & 0xFFFF)));
	else if (vk == 0x12) PostInput(down ? 0x104 : 0x105, (uint32_t)vk, down ? 1u : 0xC0000001u);
	else PostInput(down ? 0x100 : 0x101, (uint32_t)vk, down ? 1u : 0xC0000001u);
}

static void HoldKey(int vk, bool hold, bool& held)
{
	if (!vk) return;
	if (hold == held) return;
	held = hold;
	if (hold) { if (VirtualHolds[vk]++ == 0 && !GuiKeyDown[vk]) PostKey(vk, true); }
	else if (VirtualHolds[vk] && --VirtualHolds[vk] == 0 && !KeyboardHeld[vk]) PostKey(vk, false);
}

static bool VirtuallyHeld(int vk) { return VirtualHolds[vk] != 0; }

// Mouse movement in screen pixels; WinDrv turns it into camera or cursor motion.
static void MoveMouse(float dx, float dy)
{
	static float fx, fy;
	fx += dx; fy += dy;
	int ix = (int)fx, iy = (int)fy;
	if (!ix && !iy) return;
	fx -= ix; fy -= iy;
	GuiCursorX += ix; GuiCursorY += iy;
	RawMouseDX += ix; RawMouseDY += iy;
	PostInput(0x0200, 0, (uint32_t)((GuiCursorY & 0xFFFF) << 16 | (GuiCursorX & 0xFFFF)));
}

struct PadState
{
	SDL_Gamepad* pad = nullptr;
	bool held[32] = {};
};
static std::vector<PadState> Pads;

// Applies one controller's state; a disconnected controller (pad == nullptr) releases everything.
static void PadApply(PadState& p, float dt)
{
	auto axis = [&](SDL_GamepadAxis a) { return p.pad ? SDL_GetGamepadAxis(p.pad, a) / 32767.0f : 0.0f; };
	auto button = [&](SDL_GamepadButton b) { return p.pad && SDL_GetGamepadButton(p.pad, b); };
	float lx = axis(SDL_GAMEPAD_AXIS_LEFTX), ly = axis(SDL_GAMEPAD_AXIS_LEFTY);
	const float dead = 0.35f;
	int slot = 0;
	bool active = false;
	auto hold = [&](int vk, bool on) { active |= on; HoldKey(vk, on, p.held[slot++]); };
	hold(GAME_KEY_FORWARD, ly < -dead);
	hold(GAME_KEY_BACK, ly > dead);
	hold(GAME_KEY_LEFT, lx < -dead);
	hold(GAME_KEY_RIGHT, lx > dead);
	hold(GAME_KEY_JUMP, button(SDL_GAMEPAD_BUTTON_SOUTH));
	hold(GAME_KEY_CAST, button(SDL_GAMEPAD_BUTTON_WEST) || axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 0.5f);
	hold(GAME_KEY_POTION, button(SDL_GAMEPAD_BUTTON_EAST));
	hold(2, axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 0.5f);
	hold(GAME_KEY_SKIP, button(SDL_GAMEPAD_BUTTON_NORTH));
	hold(GAME_KEY_MENU, button(SDL_GAMEPAD_BUTTON_START));
	hold(GAME_KEY_MAP, button(SDL_GAMEPAD_BUTTON_BACK));
	hold(0x26, button(SDL_GAMEPAD_BUTTON_DPAD_UP));
	hold(0x28, button(SDL_GAMEPAD_BUTTON_DPAD_DOWN));
	hold(0x25, button(SDL_GAMEPAD_BUTTON_DPAD_LEFT));
	hold(0x27, button(SDL_GAMEPAD_BUTTON_DPAD_RIGHT));
	auto curve = [](float v) { float a = fabsf(v); if (a < 0.12f) return 0.0f; float t = (a - 0.12f) / 0.88f; return copysignf(t * t, v); };
	const float speed = 900.0f;  // pixels per second at full tilt
	float mx = curve(axis(SDL_GAMEPAD_AXIS_RIGHTX)), my = curve(axis(SDL_GAMEPAD_AXIS_RIGHTY));
	MoveMouse(mx * speed * dt, my * speed * dt);
	if (active || mx || my) TouchUiHide();
}

static void PadEvent(const SDL_Event& e)
{
	if (e.type == SDL_EVENT_GAMEPAD_ADDED)
	{
		if (SDL_Gamepad* g = SDL_OpenGamepad(e.gdevice.which)) { Pads.push_back({}); Pads.back().pad = g; }
	}
	else if (e.type == SDL_EVENT_GAMEPAD_REMOVED)
	{
		for (size_t i = 0; i < Pads.size(); i++)
			if (SDL_GetGamepadID(Pads[i].pad) == e.gdevice.which)
			{
				SDL_CloseGamepad(Pads[i].pad);
				Pads[i].pad = nullptr;
				PadApply(Pads[i], 0);
				Pads.erase(Pads.begin() + i);
				break;
			}
	}
}

static void PadFrame(float dt)
{
	for (auto& p : Pads) PadApply(p, dt);
}

static void TouchFrame();

// Called on every event pump: continuous sources (sticks) are sampled here.
static void InputFrame()
{
	static uint64_t last = SDL_GetTicksNS();
	uint64_t now = SDL_GetTicksNS();
	float dt = std::min((now - last) / 1e9f, 0.1f);
	last = now;
	PadFrame(dt);
	TouchFrame();
}
