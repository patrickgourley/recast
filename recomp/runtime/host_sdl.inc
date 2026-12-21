// Live window and input for the recompiled game (SDL3). Included into runtime.cpp after gui.inc.
// Frames blitted by WinDrv are shown in an SDL window; SDL keyboard and mouse events become the
// Windows messages WinDrv expects, and relative mouse motion moves the virtual cursor it polls.
#include <SDL3/SDL.h>

static SDL_Window* HostWindow;
static SDL_Renderer* HostRenderer;
static SDL_Texture* HostTexture;
static int HostTexW, HostTexH;
static SDL_PixelFormat HostTexFormat;
static bool HostHeadless = getenv("RECOMP_HEADLESS") != nullptr;
static bool HostActivated;

static uint32_t InputTarget()
{
	if (GuiFocus && GuiWindows.count(GuiFocus)) return GuiFocus;
	for (auto& [h, w] : GuiWindows)
		if (w.className.find(u"viewport") != std::u16string::npos) return h;
	return GuiMainWindow;
}

#if TARGET_OS_IOS
extern "C" void IosInstallPencil(void* uiWindow);  // ios_pencil.mm
#endif

static void HostInitWindow(int w, int h)
{
	if (HostWindow || HostHeadless) return;
	SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
	int ww = w, wh = h;
	while (ww < 1024) { ww *= 2; wh *= 2; }
	SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
	if (!getenv("RECOMP_WINDOWED")) flags |= SDL_WINDOW_FULLSCREEN;
	HostWindow = SDL_CreateWindow(Game ? GAME_TITLE : "Recast", ww, wh, flags);
#if TARGET_OS_IOS
	if (HostWindow) IosInstallPencil(SDL_GetPointerProperty(SDL_GetWindowProperties(HostWindow), SDL_PROP_WINDOW_UIKIT_WINDOW_POINTER, nullptr));
#endif
}

static bool HostMouseGrabbed;
static bool KeyboardHeld[256];  // keys down on the keyboard itself, as opposed to the touch controls

// Outside iOS, a keyboard and mouse work alongside the touch controls instead of hiding them: PC
// Android emulators (BlueStacks) pass the PC's own through, and players mix WASD with the on-screen
// buttons. The mouse acts as a finger there (TouchMouseEvent), so it's never captured. On a Mac this
// applies with RECOMP_TOUCH_UI, for trying the touch controls with a mouse.
static bool TouchUiEnabled();
static bool KeyboardMouseWithTouchUi()
{
#if TARGET_OS_IOS
	return false;
#else
	return TouchUiEnabled();
#endif
}
static void HostGrabMouse(bool grab)
{
	if (!HostWindow || grab == HostMouseGrabbed) return;
	HostMouseGrabbed = grab;
	SDL_SetWindowRelativeMouseMode(HostWindow, grab);
}

static int VirtualKey(const SDL_KeyboardEvent& k)
{
	SDL_Scancode s = k.scancode;
	if (s >= SDL_SCANCODE_A && s <= SDL_SCANCODE_Z) return 'A' + (s - SDL_SCANCODE_A);
	if (s >= SDL_SCANCODE_1 && s <= SDL_SCANCODE_9) return '1' + (s - SDL_SCANCODE_1);
	if (s == SDL_SCANCODE_0) return '0';
	if (s >= SDL_SCANCODE_F1 && s <= SDL_SCANCODE_F12) return 0x70 + (s - SDL_SCANCODE_F1);
	switch (s)
	{
	case SDL_SCANCODE_RETURN: return 0x0D;
	case SDL_SCANCODE_ESCAPE: return 0x1B;
	case SDL_SCANCODE_BACKSPACE: return 0x08;
	case SDL_SCANCODE_TAB: return 0x09;
	case SDL_SCANCODE_SPACE: return 0x20;
	case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return 0x10;
	case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: return 0x11;
	case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return 0x12;
	case SDL_SCANCODE_LEFT: return 0x25;
	case SDL_SCANCODE_UP: return 0x26;
	case SDL_SCANCODE_RIGHT: return 0x27;
	case SDL_SCANCODE_DOWN: return 0x28;
	case SDL_SCANCODE_INSERT: return 0x2D;
	case SDL_SCANCODE_DELETE: return 0x2E;
	case SDL_SCANCODE_HOME: return 0x24;
	case SDL_SCANCODE_END: return 0x23;
	case SDL_SCANCODE_PAGEUP: return 0x21;
	case SDL_SCANCODE_PAGEDOWN: return 0x22;
	case SDL_SCANCODE_GRAVE: return 0xC0;
	case SDL_SCANCODE_MINUS: return 0xBD;
	case SDL_SCANCODE_EQUALS: return 0xBB;
	case SDL_SCANCODE_LEFTBRACKET: return 0xDB;
	case SDL_SCANCODE_RIGHTBRACKET: return 0xDD;
	case SDL_SCANCODE_SEMICOLON: return 0xBA;
	case SDL_SCANCODE_APOSTROPHE: return 0xDE;
	case SDL_SCANCODE_COMMA: return 0xBC;
	case SDL_SCANCODE_PERIOD: return 0xBE;
	case SDL_SCANCODE_SLASH: return 0xBF;
	case SDL_SCANCODE_BACKSLASH: return 0xDC;
	default: return 0;
	}
}

static void PostInput(uint32_t msg, uint32_t w, uint32_t l)
{
	uint32_t target = InputTarget();
	if (!target) return;
	// Windows keeps at most one WM_MOUSEMOVE queued, carrying the latest position. WinDrv relies on
	// that: it sums every queued move's offset from the window centre, so stale moves would be
	// counted again and the camera would overshoot.
	if (msg == 0x0200)
		for (auto& m : GuiQueue)
			if (m.hwnd == target && m.msg == 0x0200) { m.w = w; m.l = l; return; }
	GuiQueue.push_back({ target, msg, w, l });
}

static void HostActivate()
{
	if (HostActivated) return;
	uint32_t target = InputTarget();
	if (!target) return;
	HostActivated = true;
	GuiFocus = target;
	SendGuiMessage(target, 0x001C /*WM_ACTIVATEAPP*/, 1, 0);
	SendGuiMessage(target, 0x0006 /*WM_ACTIVATE*/, 1, 0);
	SendGuiMessage(target, 0x0007 /*WM_SETFOCUS*/, 0, 0);
}

static void PadEvent(const SDL_Event& e);
static void InputFrame();
static void TouchEvent(const SDL_Event& e);
static void ScriptedSqueeze(int kind, float nx, float ny);
static void TouchUiHide();
static void TouchMouseEvent(const SDL_Event& e);
static void TouchMouseCancel();
static bool VirtuallyHeld(int vk);

static void HostPumpEvents()
{
	if (HostHeadless || !HostWindow) { InputFrame(); return; }
#if TARGET_OS_IOS
	IosInstallPencil(SDL_GetPointerProperty(SDL_GetWindowProperties(HostWindow), SDL_PROP_WINDOW_UIKIT_WINDOW_POINTER, nullptr));
#endif
	SDL_Event e;
	while (SDL_PollEvent(&e))
	{
		switch (e.type)
		{
		case SDL_EVENT_GAMEPAD_ADDED:
		case SDL_EVENT_GAMEPAD_REMOVED:
			PadEvent(e);
			break;
		case SDL_EVENT_FINGER_DOWN: case SDL_EVENT_FINGER_MOTION: case SDL_EVENT_FINGER_UP: case SDL_EVENT_FINGER_CANCELED:
		case SDL_EVENT_PEN_PROXIMITY_IN: case SDL_EVENT_PEN_PROXIMITY_OUT: case SDL_EVENT_PEN_MOTION: case SDL_EVENT_PEN_DOWN: case SDL_EVENT_PEN_UP:
			TouchEvent(e);
			break;
		case SDL_EVENT_QUIT:
		{
			// Ask the engine to exit normally (it saves its configuration); a second request kills it.
			static bool requested = false;
			Module* core = FindModule("core.dll");
			auto it = core ? core->exports.find("?GIsRequestingExit@@3HA") : decltype(core->exports.end()){};
			if (requested || !core || it == core->exports.end()) { fprintf(stderr, "recomp: quit\n"); _exit(0); }
			requested = true;
			W32(it->second, 1);
			fprintf(stderr, "recomp: quit requested\n");
			break;
		}
		case SDL_EVENT_KEY_DOWN:
		case SDL_EVENT_KEY_UP:
		{
			if (e.key.scancode == SDL_SCANCODE_LGUI || e.key.scancode == SDL_SCANCODE_RGUI) { HostGrabMouse(false); break; }
			if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && (e.key.mod & SDL_KMOD_GUI) && (e.key.scancode == SDL_SCANCODE_F || e.key.scancode == SDL_SCANCODE_RETURN))
			{
				bool full = (SDL_GetWindowFlags(HostWindow) & SDL_WINDOW_FULLSCREEN) != 0;
				SDL_SetWindowFullscreen(HostWindow, !full);
				break;
			}
			if (e.key.mod & SDL_KMOD_GUI) break;
			int vk = VirtualKey(e.key);
			if (!vk) break;
			if (!KeyboardMouseWithTouchUi()) TouchUiHide();
			bool down = e.type == SDL_EVENT_KEY_DOWN;
			KeyboardHeld[vk] = down;
			if (!down && VirtuallyHeld(vk)) break;  // the stick or a button still holds it
			bool wasDown = GuiKeyDown[vk] != 0;
			GuiKeyDown[vk] = down;
			uint32_t scan = (uint32_t)e.key.scancode & 0xFF;
			uint32_t lparam = 1 | (scan << 16) | (down ? (wasDown ? 0x40000000u : 0) : 0xC0000000u);
			bool sys = vk == 0x12;
			PostInput(down ? (sys ? 0x0104 : 0x0100) : (sys ? 0x0105 : 0x0101), (uint32_t)vk, lparam);
			if (down && vk >= 0x20 && vk < 0x7F && !(vk >= 0x25 && vk <= 0x28))
			{
				char ch = (char)vk;
				if (vk >= 'A' && vk <= 'Z' && !GuiKeyDown[0x10]) ch = (char)(vk + 32);
				PostInput(0x0102 /*WM_CHAR*/, (uint32_t)(uint8_t)ch, lparam);
			}
			else if (down && (vk == 0x0D || vk == 0x08 || vk == 0x1B || vk == 0x09))
				PostInput(0x0102, (uint32_t)vk, lparam);
			break;
		}
		case SDL_EVENT_WINDOW_FOCUS_LOST:
			HostGrabMouse(false);
			if (KeyboardMouseWithTouchUi()) TouchMouseCancel();
			break;
		case SDL_EVENT_WINDOW_FOCUS_GAINED:
			if (GuiGameFullscreen && !KeyboardMouseWithTouchUi()) HostGrabMouse(true);
			break;
		case SDL_EVENT_MOUSE_MOTION:
			if (KeyboardMouseWithTouchUi()) { TouchMouseEvent(e); break; }
			if (!HostMouseGrabbed) break;
			GuiCursorX += (int32_t)e.motion.xrel;
			GuiCursorY += (int32_t)e.motion.yrel;
			RawMouseDX += (int32_t)e.motion.xrel;
			RawMouseDY += (int32_t)e.motion.yrel;
			PostInput(0x0200 /*WM_MOUSEMOVE*/, 0, (uint32_t)((GuiCursorY & 0xFFFF) << 16 | (GuiCursorX & 0xFFFF)));
			break;
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
		case SDL_EVENT_MOUSE_BUTTON_UP:
		{
			if (KeyboardMouseWithTouchUi() && e.button.button == SDL_BUTTON_LEFT) { TouchMouseEvent(e); break; }
			bool down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
			if (!HostMouseGrabbed && !KeyboardMouseWithTouchUi()) { if (down) HostGrabMouse(true); break; }
			int vk = 0; uint32_t msg = 0;
			if (e.button.button == SDL_BUTTON_LEFT) { vk = 1; msg = down ? 0x201 : 0x202; }
			else if (e.button.button == SDL_BUTTON_RIGHT) { vk = 2; msg = down ? 0x204 : 0x205; }
			else if (e.button.button == SDL_BUTTON_MIDDLE) { vk = 4; msg = down ? 0x207 : 0x208; }
			if (!msg) break;
			GuiKeyDown[vk] = down;
			uint32_t keys = (GuiKeyDown[1] ? 1 : 0) | (GuiKeyDown[2] ? 2 : 0) | (GuiKeyDown[4] ? 16 : 0);
			PostInput(msg, keys, (uint32_t)((GuiCursorY & 0xFFFF) << 16 | (GuiCursorX & 0xFFFF)));
			break;
		}
		case SDL_EVENT_MOUSE_WHEEL:
			PostInput(0x020A /*WM_MOUSEWHEEL*/, (uint32_t)((int16_t)(e.wheel.y * 120)) << 16, 0);
			RawMouseWheel += (int32_t)(e.wheel.y * 120);
			break;
		default:
			break;
		}
	}
	InputFrame();
}

// RECOMP_INPUT=frame:Key:press|release,... (frames are presented frames; key names as User.ini).
static void HostScriptedInput()
{
	static const char* script = getenv("RECOMP_INPUT");
	if (!script) return;
	static const std::map<std::string, int> names = {
		{ "LeftMouse", 1 }, { "RightMouse", 2 }, { "Enter", 13 }, { "Shift", 16 }, { "Ctrl", 17 }, { "Alt", 18 },
		{ "Escape", 27 }, { "Space", 32 }, { "Left", 37 }, { "Up", 38 }, { "Right", 39 }, { "Down", 40 } };
	std::string all = script;
	size_t pos = 0;
	while (pos < all.size())
	{
		size_t end = all.find(',', pos); if (end == std::string::npos) end = all.size();
		std::string ev = all.substr(pos, end - pos);
		pos = end + 1;
		size_t a = ev.find(':'), b = ev.rfind(':');
		if (a == std::string::npos || a == b || (uint32_t)atoi(ev.c_str()) != GuiFrameCount) continue;
		std::string key = ev.substr(a + 1, b - a - 1);
		bool down = ev.substr(b + 1) == "press";
		int vk = names.count(key) ? names.at(key) : (key.size() == 1 ? toupper(key[0]) : 0);
		if (key == "Touch")
		{
			std::string v = ev.substr(b + 1);
			char kind[8] = {}; int id = 0, x = 0, y = 0;
			if (sscanf(v.c_str(), "%7[a-z]/%d/%d/%d", kind, &id, &x, &y) == 4)
			{
				SDL_Event te = {};
				te.type = !strcmp(kind, "down") ? SDL_EVENT_FINGER_DOWN : !strcmp(kind, "up") ? SDL_EVENT_FINGER_UP : SDL_EVENT_FINGER_MOTION;
				te.tfinger.fingerID = (SDL_FingerID)id; te.tfinger.x = x / 1000.0f; te.tfinger.y = y / 1000.0f;
				TouchEvent(te);
			}
			continue;
		}
		if (key == "Squeeze")
		{
			char kind[8] = {}; int x = 0, y = 0;
			if (sscanf(ev.substr(b + 1).c_str(), "%7[a-z]/%d/%d", kind, &x, &y) == 3)
				ScriptedSqueeze(!strcmp(kind, "down") ? 0 : 1, x / 1000.0f, y / 1000.0f);
			continue;
		}
		if (key == "MouseX" || key == "MouseY")
		{
			int delta = atoi(ev.substr(b + 1).c_str());
			(key == "MouseX" ? GuiCursorX : GuiCursorY) += delta;
			(key == "MouseX" ? RawMouseDX : RawMouseDY) += delta;
			PostInput(0x0200, 0, (uint32_t)((GuiCursorY & 0xFFFF) << 16 | (GuiCursorX & 0xFFFF)));
			continue;
		}
		if (!vk) continue;
		GuiKeyDown[vk] = down;
		fprintf(stderr, "recomp: input %s %s at frame %u\n", key.c_str(), down ? "press" : "release", GuiFrameCount);
		if (vk == 1) PostInput(down ? 0x201 : 0x202, down ? 1 : 0, 0);
		else if (vk == 2) PostInput(down ? 0x204 : 0x205, down ? 2 : 0, 0);
		else PostInput(down ? 0x100 : 0x101, (uint32_t)vk, down ? 1u : 0xC0000001u);
	}
}

static void HostPresent(const GuiBitmap& bm)
{
	HostScriptedInput();
	if (HostHeadless) { HostActivate(); return; }
	HostInitWindow(bm.w, bm.h);
	HostActivate();
	if (!HostRenderer) { HostRenderer = SDL_CreateRenderer(HostWindow, nullptr); SDL_SetRenderVSync(HostRenderer, 0); }
	SDL_SetRenderLogicalPresentation(HostRenderer, bm.w, bm.h, SDL_LOGICAL_PRESENTATION_LETTERBOX);
	SDL_PixelFormat fmt = bm.bpp == 32 ? SDL_PIXELFORMAT_XRGB8888 : (bm.bpp == 16 && bm.masks[1] == 0x07E0 ? SDL_PIXELFORMAT_RGB565 : SDL_PIXELFORMAT_XRGB1555);
	if (!HostTexture || HostTexW != bm.w || HostTexH != bm.h || HostTexFormat != fmt)
	{
		if (HostTexture) SDL_DestroyTexture(HostTexture);
		HostTexture = SDL_CreateTexture(HostRenderer, fmt, SDL_TEXTUREACCESS_STREAMING, bm.w, bm.h);
		SDL_SetTextureScaleMode(HostTexture, SDL_SCALEMODE_LINEAR);
		HostTexW = bm.w; HostTexH = bm.h; HostTexFormat = fmt;
	}
	int stride = ((bm.w * (int)bm.bpp / 8) + 3) & ~3;
	SDL_UpdateTexture(HostTexture, nullptr, M + bm.bits, stride);
	SDL_RenderClear(HostRenderer);
	SDL_RenderTextureRotated(HostRenderer, HostTexture, nullptr, nullptr, 0, nullptr, bm.topDown ? SDL_FLIP_NONE : SDL_FLIP_VERTICAL);
	SDL_RenderPresent(HostRenderer);
	HostPumpEvents();
}
