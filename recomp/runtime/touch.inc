// Touch controls and Apple Pencil for iPhone and iPad, drawn over the game in its own art.
// Included after d3d7.inc.
//
// In play: a stick at the bottom left moves Harry, dragging anywhere else turns the camera, tapping
// something casts a spell at it, and buttons cast straight ahead, jump, drink a potion, show the map
// and open the menu, pressing the game's own keys (GAME_KEY_*; a game without the action has no
// button). During a cutscene only a skip button shows; a game whose skip key is also its "use" key in
// play (HP3) shows it with a hand icon in play. In menus a tap clicks where it lands. The
// Pencil works like a finger (but never as the stick); holding a squeeze aims the way Harry faces and
// letting go casts, and a double-tap casts at once.
//
// The games cast from a spell cursor fixed at the middle of the screen: holding the wand button aims, the
// camera turns to sweep the cursor onto a target, and releasing casts. A tap-to-cast does the same
// in one go: start aiming, turn the camera by the tapped point's angle, hold while the spell locks
// on, release.
//
// The menu cursor moves only by mouse deltas, so pointing steers it: the launcher reports where the
// cursor is each frame (launcher/refbridge.h) and the remaining distance is sent as movement
// until it arrives, then the click goes out.

static bool TouchUiEnabled()
{
#if TARGET_OS_IOS || defined(__ANDROID__)
	return true;
#else
	static const bool on = getenv("RECOMP_TOUCH_UI") != nullptr;
	return on;
#endif
}

// Touch controls hide while a controller or keyboard is in use and return with the next touch (outside
// iOS only a controller hides them: KeyboardMouseWithTouchUi).
static bool TouchUiVisible = true;
static void TouchUiHide() { TouchUiVisible = false; }

enum { IconCast, IconPotion, IconMap, IconMenu, IconJump, IconSkip, IconRing, IconKnob, IconUse };

struct TouchButton
{
	int icon, vk;
	float x, y, r;     // window points
	SDL_FingerID finger = 0;
	bool down = false, held = false;
};

struct TouchLayout
{
	float w = 1024, h = 768;            // window, points
	float gx = 0, gy = 0, gw = 1024, gh = 768;  // the game's 4:3 picture inside it
	float r = 48;                       // button radius
	float stickX = 0, stickY = 0, stickR = 0;
};

static TouchLayout Layout;
static TouchButton Buttons[6] = { { IconCast }, { IconJump }, { IconPotion }, { IconMap }, { IconMenu }, { IconSkip } };
enum { ButtonCast, ButtonJump, ButtonPotion, ButtonMap, ButtonMenu, ButtonSkip };

static void TouchSetKeys()
{
	const int keys[6] = { GAME_KEY_CAST, GAME_KEY_JUMP, GAME_KEY_POTION, GAME_KEY_MAP, GAME_KEY_MENU, GAME_KEY_SKIP };
	for (int i = 0; i < 6; i++) Buttons[i].vk = keys[i];
}

struct TouchStick
{
	SDL_FingerID finger = 0;
	bool active = false;
	float ox = 0, oy = 0, x = 0, y = 0;
	bool held[4] = {};
};
static TouchStick Stick;

// A touch in the view: a drag turns the camera, a short still touch is a tap (cast there).
struct TouchLook { SDL_FingerID finger = 0; bool active = false, dragging = false; float x = 0, y = 0, x0 = 0, y0 = 0; uint64_t t0 = 0; };
static TouchLook Look, PenLook;

// Menu pointing (finger or Pencil).
struct TouchPointer
{
	bool active = false, touching = false, clickPending = false, pressed = false;
	SDL_FingerID finger = 0;
	float tx = 0, ty = 0;   // target, in the menu cursor's space (GAME_MENU_W x GAME_MENU_H)
	uint32_t seq = 0, updates = 0;
};
static TouchPointer Pointer;

// The Pencil, when it isn't pointing in a menu, acts as an extra finger with this id.
static const SDL_FingerID PenFinger = (SDL_FingerID)0x50656E;
struct PenState { bool inRange = false, havePos = false; float x = 0, y = 0; };
static PenState Pen;

// Casting at a point: aim (wand button held), turn the camera, wait for the lock-on, release.
struct TouchCast
{
	bool active = false, held = false;
	bool squeezed = false;      // held by a Pencil squeeze; released when the squeeze ends
	bool disturbed = false;     // the camera was also turned or Harry moved, so the turn can't be measured
	uint64_t releaseAt = 0;
	uint64_t settleAt = 0;
	int32_t yawStart = 0;
	float turned = 0;           // mouse pixels sent
	float unitsPerPixel = 28.8f;  // camera yaw per mouse pixel, at HP2's default mouse speed
};
static TouchCast Cast;

// Spell drawing (HP1's lessons): the wand follows the finger or Pencil. The game moves it by mouse
// movement, so it is steered to the touched point using where the launcher reports it is (as the
// menu cursor is), and the cast button is held once it gets there, so the game records the stroke.
struct TouchDraw
{
	bool touching = false, drawing = false, held = false;
	SDL_FingerID finger = 0;
	float tx = 0, ty = 0;       // target, in the wand's -1..1 coordinates (y up)
	uint32_t seq = 0;
	int updates = 0;
	float gain = 0.004f;        // wand units per mouse pixel; learned as it moves
	float lastX = 0, sentX = 0;
};
static TouchDraw Draw;

static bool InGesture() { return Bridge.live && Bridge.gesture && !Bridge.menu; }
struct SqueezeEvent { int kind; bool hasPos; float x, y; };
static std::vector<SqueezeEvent> SqueezeEvents;

static bool InMenu() { return Bridge.live && Bridge.menu; }
// A full-screen movie (HP3's logos, which can't be skipped) hides the controls.
static bool MoviePlaying() { return D8MovieFrame && GuiFrameCount + 1 - D8MovieFrame < 10; }
static bool InCutscene() { return (Bridge.live && Bridge.cutscene && !Bridge.menu) || MoviePlaying(); }

static void UpdateLayout()
{
	TouchLayout& L = Layout;
	int ww = 0, wh = 0;
	if (HostWindow) SDL_GetWindowSize(HostWindow, &ww, &wh);
	L.w = ww > 0 ? (float)ww : (float)DisplayW;
	L.h = wh > 0 ? (float)wh : (float)DisplayH;
	float scale = std::min(L.w / (float)DisplayW, L.h / (float)DisplayH);
	L.gw = DisplayW * scale; L.gh = DisplayH * scale;
	L.gx = (L.w - L.gw) * 0.5f; L.gy = (L.h - L.gh) * 0.5f;
	L.r = std::clamp(L.h * 0.07f, 34.0f, 56.0f);
	float r = L.r;
	// Controls stay clear of the iPhone's camera housing, rounded corners and home indicator.
	float left = 0, right = L.w, top0 = 0, bottom = L.h;
	SDL_Rect safe;
	if (HostWindow && SDL_GetWindowSafeArea(HostWindow, &safe) && safe.w > 0 && safe.h > 0)
	{
		left = (float)safe.x; right = (float)(safe.x + safe.w); top0 = (float)safe.y; bottom = (float)(safe.y + safe.h);
	}
	auto place = [&](int i, float x, float y, float radius) { Buttons[i].x = x; Buttons[i].y = y; Buttons[i].r = radius; };
	float cx = right - 1.7f * r, cy = bottom - 1.7f * r;
	place(ButtonCast, cx, cy, 1.3f * r);
	place(ButtonJump, cx - 2.7f * r, cy + 0.3f * r, r);
	place(ButtonPotion, cx + 0.2f * r, cy - 2.7f * r, r);
	// The top buttons sit in the margins beside the 4:3 picture when there are any, clear of the
	// HUD's health bolt in the picture's top-left corner.
	float margin = std::min(L.gx - left, right - (L.gx + L.gw)), top = 0.8f * r;
	if (margin > 2 * 0.6f * r) top = std::min(top, margin * 0.46f);
	float tx = margin > 2 * 0.6f * r ? margin * 0.5f : 1.2f * r;
	place(ButtonMap, right - tx, top0 + top + 0.4f * r, top);
	place(ButtonMenu, left + tx, top0 + top + 0.4f * r, top);
	if (GAME_SKIP_IN_PLAY && !InCutscene() && !GAME_KEY_POTION) place(ButtonSkip, Buttons[ButtonPotion].x, Buttons[ButtonPotion].y, r);
	else place(ButtonSkip, right - 1.7f * r, top0 + 1.2f * r, r);
	L.stickR = 1.6f * r;
	L.stickX = left + 2.3f * r; L.stickY = bottom - 2.3f * r;
}

static bool ButtonShown(int i)
{
	if (InMenu() || MoviePlaying() || !Buttons[i].vk) return false;
	if (InGesture()) return i == ButtonMenu;
	if (InCutscene()) return i == ButtonSkip;
	return i != ButtonSkip || GAME_SKIP_IN_PLAY;
}

static int OverlayRows = 2;  // rows of icons in the control atlas; a third holds the use icon
static int ButtonIcon(int i)
{
	if (i == ButtonSkip && GAME_SKIP_IN_PLAY && !InCutscene() && OverlayRows > 2) return IconUse;
	return Buttons[i].icon;
}

static int ButtonAt(float x, float y)
{
	for (int i = 0; i < 6; i++)
	{
		if (!ButtonShown(i)) continue;
		float dx = x - Buttons[i].x, dy = y - Buttons[i].y, rr = Buttons[i].r * 1.2f;
		if (dx * dx + dy * dy <= rr * rr) return i;
	}
	return -1;
}

static void PointAt(float x, float y)
{
	const TouchLayout& L = Layout;
	Pointer.tx = std::clamp((x - L.gx) / L.gw, 0.0f, 1.0f) * GAME_MENU_W;
	Pointer.ty = std::clamp((y - L.gy) / L.gh, 0.0f, 1.0f) * GAME_MENU_H;
	Pointer.active = true;
	Pointer.updates = 0;
}

// The wand's position for a point on screen: it sits at (1, x, y) * FOVRatio in front of the
// camera, so x spans tan(fov/2) / FOVRatio across half the view.
static void DrawTarget(float x, float y)
{
	const TouchLayout& L = Layout;
	float nx = (x - (L.gx + L.gw * 0.5f)) / (L.gw * 0.5f);
	float ny = ((L.gy + L.gh * 0.5f) - y) / (L.gh * 0.5f);
	float t = tanf((Bridge.fov > 1 ? Bridge.fov : 90.0f) * 0.5f * 3.14159265f / 180.0f);
	float scale = Bridge.gestureScale > 0.01f ? Bridge.gestureScale : 1.0f;
	Draw.tx = std::clamp(nx * t / scale, -1.0f, 1.0f);
	Draw.ty = std::clamp(ny * t * (L.gh / L.gw) / scale, -1.0f, 1.0f);
}

static void DrawRelease()
{
	Draw.touching = false; Draw.drawing = false;
	HoldKey(GAME_KEY_CAST, false, Draw.held);
}

// Once per launcher update while drawing: move the wand part of the way to the target (the game
// smooths mouse input, so going all the way at once would overshoot).
static void DrawFrame()
{
	if (Bridge.seq == Draw.seq) return;
	Draw.seq = Bridge.seq;
	if (!InGesture()) { if (Draw.touching || Draw.held) DrawRelease(); return; }
	if (!Draw.touching) return;
	if (fabsf(Draw.sentX) > 4)
	{
		float seen = (Bridge.gestureX - Draw.lastX) / Draw.sentX;
		if (seen > 0.0002f && seen < 0.05f) Draw.gain = Draw.gain * 0.8f + seen * 0.2f;
	}
	float ex = Draw.tx - Bridge.gestureX, ey = Draw.ty - Bridge.gestureY;
	float px = ex / Draw.gain * 0.4f, py = -ey / Draw.gain * 0.4f;
	MoveMouse(px, py);
	Draw.sentX = px; Draw.lastX = Bridge.gestureX;
	if (!Draw.drawing && (hypotf(ex, ey) < 0.04f || ++Draw.updates > 15))
	{
		Draw.drawing = true;
		HoldKey(GAME_KEY_CAST, true, Draw.held);
	}
}

static void UpdateStickKeys()
{
	const float dead = 0.3f;
	float dx = 0, dy = 0;
	if (Stick.active)
	{
		dx = (Stick.x - Stick.ox) / Layout.stickR;
		dy = (Stick.y - Stick.oy) / Layout.stickR;
	}
	HoldKey(GAME_KEY_FORWARD, dy < -dead, Stick.held[0]);
	HoldKey(GAME_KEY_BACK, dy > dead, Stick.held[1]);
	HoldKey(GAME_KEY_LEFT, dx < -dead, Stick.held[2]);
	HoldKey(GAME_KEY_RIGHT, dx > dead, Stick.held[3]);
}

static void ReleaseGameplayTouches()
{
	Stick.active = false; UpdateStickKeys();
	Look.active = false; PenLook.active = false;
	for (auto& b : Buttons) { b.down = false; b.finger = 0; HoldKey(b.vk, false, b.held); }
	Cast.active = false; Cast.squeezed = false; HoldKey(GAME_KEY_CAST, false, Cast.held);
}

static bool Moving()
{
	return Stick.held[0] || Stick.held[1] || Stick.held[2] || Stick.held[3] || GuiKeyDown[GAME_KEY_FORWARD] || GuiKeyDown[GAME_KEY_BACK]
		|| GuiKeyDown[GAME_KEY_LEFT] || GuiKeyDown[GAME_KEY_RIGHT];
}

// Casts at a point on screen (window points); without one, straight ahead. A held cast keeps the
// wand raised until CastRelease.
static void CastAt(bool hasPoint, float x, float y, bool hold = false)
{
	if (InMenu() || InCutscene() || Cast.active) return;
	float pixels = 0;
	if (hasPoint && Bridge.live)
	{
		const TouchLayout& L = Layout;
		float nx = (x - (L.gx + L.gw * 0.5f)) / (L.gw * 0.5f);
		float half = (Bridge.fov > 1 ? Bridge.fov : 90.0f) * 0.5f * 3.14159265f / 180.0f;
		float yaw = atanf(nx * tanf(half)) * 65536.0f / (2 * 3.14159265f);
		pixels = yaw / Cast.unitsPerPixel;
	}
	Cast.active = true;
	Cast.disturbed = hold || Moving();
	Cast.yawStart = Bridge.yaw;
	Cast.turned = pixels;
	HoldKey(GAME_KEY_CAST, true, Cast.held);
	MoveMouse(pixels, 0);
	// Long enough for the camera to settle (it eases over about half a second) and the spell to lock.
	Cast.settleAt = SDL_GetTicksNS() + (pixels != 0 ? 550 : 250) * 1000000ull;
	Cast.squeezed = hold;
	Cast.releaseAt = hold ? UINT64_MAX : Cast.settleAt;
}

static void CastRelease()
{
	if (!Cast.active || !Cast.squeezed) return;
	Cast.squeezed = false;
	Cast.releaseAt = std::max(SDL_GetTicksNS(), Cast.settleAt);
}

static void CastFrame()
{
	if (!Cast.active) return;
	if (Moving()) Cast.disturbed = true;
	if (SDL_GetTicksNS() < Cast.releaseAt) return;
	Cast.active = false;
	HoldKey(GAME_KEY_CAST, false, Cast.held);
	// Learn the camera's turn rate from turns made standing still (moving swings the camera too),
	// so a changed mouse speed setting is picked up.
	if (fabsf(Cast.turned) > 40 && !Cast.disturbed && Bridge.live)
	{
		int32_t d = (int16_t)(uint16_t)(Bridge.yaw - Cast.yawStart);
		float rate = d / Cast.turned;
		if (rate > 10 && rate < 80) Cast.unitsPerPixel = std::clamp(Cast.unitsPerPixel * 0.6f + rate * 0.4f, 14.0f, 60.0f);
	}
}

// Called from the iPad's Pencil interaction: squeeze pressed (0) and released (1), or double-tap (2).
static void PencilSqueeze(int kind, bool hasPos, float x, float y)
{
	SqueezeEvents.push_back({ kind, hasPos, x, y });
}

static void ScriptedSqueeze(int kind, float nx, float ny)
{
	UpdateLayout();
	PencilSqueeze(kind, true, nx * Layout.w, ny * Layout.h);
}

static void HandleSqueeze(const SqueezeEvent& e, bool menu)
{
	if (menu)
	{
		if (e.kind == 0) return;
		if (e.hasPos) PointAt(e.x, e.y);
		else { Pointer.tx = Bridge.mouseX; Pointer.ty = Bridge.mouseY; Pointer.active = true; Pointer.updates = 0; }
		Pointer.clickPending = true;
		return;
	}
	// A squeeze casts the way Harry faces; with the Pencil on the screen it can still be dragged to aim.
	if (e.kind == 1) CastRelease();
	else CastAt(false, 0, 0, e.kind == 0);
}

static TouchLook& LookFor(SDL_FingerID id) { return id == PenFinger ? PenLook : Look; }

static void FingerDown(SDL_FingerID id, float x, float y)
{
	TouchUiVisible = true;
	if (InMenu())
	{
		if (Pointer.touching) return;
		Pointer.touching = true; Pointer.finger = id; Pointer.clickPending = true;
		PointAt(x, y);
		return;
	}
	int b = ButtonAt(x, y);
	if (InGesture() && b < 0)
	{
		if (!Draw.touching)
		{
			Draw.touching = true; Draw.drawing = false; Draw.finger = id; Draw.updates = 0;
			DrawTarget(x, y);
		}
		return;
	}
	if (b >= 0)
	{
		Buttons[b].down = true; Buttons[b].finger = id;
		HoldKey(Buttons[b].vk, true, Buttons[b].held);
		return;
	}
	if (InCutscene()) return;
	if (id != PenFinger && !Stick.active && hypotf(x - Layout.stickX, y - Layout.stickY) < Layout.stickR * 1.6f)
	{
		Stick.active = true; Stick.finger = id;
		Stick.ox = Layout.stickX; Stick.oy = Layout.stickY;
		Stick.x = x; Stick.y = y;
		UpdateStickKeys();
		return;
	}
	TouchLook& look = LookFor(id);
	if (!look.active)
	{
		look.active = true; look.dragging = false; look.finger = id;
		look.x = look.x0 = x; look.y = look.y0 = y; look.t0 = SDL_GetTicksNS();
	}
}

static void FingerMove(SDL_FingerID id, float x, float y)
{
	if (Draw.touching && Draw.finger == id) { DrawTarget(x, y); return; }
	if (Pointer.touching && Pointer.finger == id) { PointAt(x, y); return; }
	if (Stick.active && Stick.finger == id)
	{
		Stick.x = x; Stick.y = y;
		UpdateStickKeys();
		return;
	}
	TouchLook& look = LookFor(id);
	if (look.active && look.finger == id)
	{
		// Small wobbles of a tap mustn't turn the camera; past a few points it's a drag.
		if (!look.dragging && hypotf(x - look.x0, y - look.y0) < 10) return;
		look.dragging = true;
		Cast.disturbed = true;
		const float lookScale = 2.2f;  // game mouse pixels per point dragged
		MoveMouse((x - look.x) * lookScale, (y - look.y) * lookScale);
		look.x = x; look.y = y;
	}
}

static void FingerUp(SDL_FingerID id)
{
	if (Draw.touching && Draw.finger == id) { DrawRelease(); return; }
	if (Pointer.touching && Pointer.finger == id) { Pointer.touching = false; return; }
	if (Stick.active && Stick.finger == id) { Stick.active = false; UpdateStickKeys(); return; }
	TouchLook& look = LookFor(id);
	if (look.active && look.finger == id)
	{
		look.active = false;
		if (!look.dragging && SDL_GetTicksNS() - look.t0 < 400000000ull) CastAt(true, look.x0, look.y0);
		return;
	}
	for (auto& b : Buttons)
		if (b.down && b.finger == id) { b.down = false; HoldKey(b.vk, false, b.held); }
}

static void PenMove(float x, float y, bool touching)
{
	TouchUiVisible = true;
	Pen.x = x; Pen.y = y; Pen.havePos = true;
	if (InMenu()) { PointAt(x, y); return; }
	if (touching) FingerMove(PenFinger, x, y);
}

// The first pencil events go to the log, so a Pencil problem on a device can be diagnosed from
// recast.log (in the app's Documents folder).
static void LogPenEvent(const SDL_Event& e)
{
	static int logged = 0;
	bool press = e.type == SDL_EVENT_PEN_DOWN || e.type == SDL_EVENT_PEN_UP;
	if (logged >= 60 && !(press && logged < 400)) return;
	logged++;
	if (e.type == SDL_EVENT_PEN_MOTION)
		fprintf(stderr, "pen: motion %.0f,%.0f state %x menu %d\n", e.pmotion.x, e.pmotion.y, e.pmotion.pen_state, InMenu());
	else if (e.type == SDL_EVENT_PEN_DOWN || e.type == SDL_EVENT_PEN_UP)
		fprintf(stderr, "pen: %s %.0f,%.0f\n", e.type == SDL_EVENT_PEN_DOWN ? "down" : "up", e.ptouch.x, e.ptouch.y);
	else
		fprintf(stderr, "pen: event %x\n", e.type);
}

static void TouchEvent(const SDL_Event& e)
{
	if (!TouchUiEnabled()) return;
	if (e.type >= SDL_EVENT_PEN_PROXIMITY_IN && e.type <= SDL_EVENT_PEN_MOTION) LogPenEvent(e);
	UpdateLayout();
	switch (e.type)
	{
	case SDL_EVENT_FINGER_DOWN: FingerDown(e.tfinger.fingerID, e.tfinger.x * Layout.w, e.tfinger.y * Layout.h); break;
	case SDL_EVENT_FINGER_MOTION: FingerMove(e.tfinger.fingerID, e.tfinger.x * Layout.w, e.tfinger.y * Layout.h); break;
	case SDL_EVENT_FINGER_UP: case SDL_EVENT_FINGER_CANCELED: FingerUp(e.tfinger.fingerID); break;
	case SDL_EVENT_PEN_PROXIMITY_IN: Pen.inRange = true; Pen.havePos = false; break;
	case SDL_EVENT_PEN_PROXIMITY_OUT: Pen.inRange = false; Pen.havePos = false; break;
	case SDL_EVENT_PEN_MOTION: PenMove(e.pmotion.x, e.pmotion.y, (e.pmotion.pen_state & SDL_PEN_INPUT_DOWN) != 0); break;
	case SDL_EVENT_PEN_DOWN:
		Pen.x = e.ptouch.x; Pen.y = e.ptouch.y; Pen.havePos = true;
		FingerDown(PenFinger, e.ptouch.x, e.ptouch.y);
		fprintf(stderr, "pen: down in %.0fx%.0f: menu %d cutscene %d button %d look %d\n", Layout.w, Layout.h, InMenu(), InCutscene(),
			ButtonAt(e.ptouch.x, e.ptouch.y), PenLook.active);
		break;
	case SDL_EVENT_PEN_UP:
		FingerUp(PenFinger);
		break;
	}
}

// A mouse alongside the touch controls (KeyboardMouseWithTouchUi): its left button is a finger, so it
// presses the on-screen buttons, drags to turn the camera, taps to cast and clicks in menus. (SDL's
// own mouse-to-touch events are off for this: android.inc.)
static const SDL_FingerID MouseFinger = (SDL_FingerID)0x4D6F7573;

static void TouchMouseEvent(const SDL_Event& e)
{
	if (!TouchUiEnabled()) return;
	// Mouse events SDL makes up from touches and the pen; those arrive as themselves.
	SDL_MouseID which = e.type == SDL_EVENT_MOUSE_MOTION ? e.motion.which : e.button.which;
	if (which == SDL_TOUCH_MOUSEID || which == SDL_PEN_MOUSEID) return;
	UpdateLayout();
	if (e.type == SDL_EVENT_MOUSE_MOTION)
	{
		if (e.motion.state & SDL_BUTTON_LMASK) FingerMove(MouseFinger, e.motion.x, e.motion.y);
	}
	else if (e.button.button == SDL_BUTTON_LEFT)
	{
		if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) FingerDown(MouseFinger, e.button.x, e.button.y);
		else FingerUp(MouseFinger);
	}
}

// The window lost focus, so the button-up may never come.
static void TouchMouseCancel() { FingerUp(MouseFinger); }

// Once per event pump: steer the menu cursor and drop gameplay holds when a menu opens.
static void TouchFrame()
{
	if (!TouchUiEnabled()) return;
	static bool wasMenu = false;
	bool menu = InMenu();
	if (menu && !wasMenu) ReleaseGameplayTouches();
	wasMenu = menu;
	if (!SqueezeEvents.empty())
	{
		UpdateLayout();
		for (const SqueezeEvent& e : SqueezeEvents) HandleSqueeze(e, menu);
		SqueezeEvents.clear();
	}
	CastFrame();
	DrawFrame();
	if (!Pointer.active || Bridge.seq == Pointer.seq) return;
	Pointer.seq = Bridge.seq;
	Pointer.updates++;
	// The menu moves its cursor GAME_MENU_SCALE units per mouse pixel.
	float ex = Pointer.tx - Bridge.mouseX, ey = Pointer.ty - Bridge.mouseY;
	bool arrived = fabsf(ex) < 1.5f && fabsf(ey) < 1.5f;
	if (!arrived) MoveMouse(ex / GAME_MENU_SCALE, ey / GAME_MENU_SCALE);
	if (!arrived && Pointer.updates < 8) return;
	if (Pointer.clickPending) { Pointer.clickPending = false; HoldKey(1, true, Pointer.pressed); return; }
	if (Pointer.pressed && !Pointer.touching) HoldKey(1, false, Pointer.pressed);
	if (!Pointer.pressed && !Pointer.touching && !Pen.inRange) Pointer.active = false;
}

// ---------------------------------------------------------------------------------------------
// Drawing: textured quads from the control atlas (build/<game>/ios/controls.rgba, cells of 128x128).

static const char* OverlayShaderSource = R"(
#include <metal_stdlib>
using namespace metal;
struct Quad { float4 rect; float4 uv; float4 color; };
struct OverlayU { Quad q[16]; };
struct OOut { float4 pos [[position]]; float2 uv; float4 color; };
vertex OOut overlay_vs(uint id [[vertex_id]], constant OverlayU& u [[buffer(0)]]) {
	Quad q = u.q[id / 6];
	uint c = id % 6;
	float2 t = float2((c == 1 || c == 2 || c == 4) ? 1.0 : 0.0, (c == 2 || c == 4 || c == 5) ? 1.0 : 0.0);
	OOut o;
	o.pos = float4(mix(q.rect.xy, q.rect.zw, t), 0.0, 1.0);
	o.uv = mix(q.uv.xy, q.uv.zw, t);
	o.color = q.color;
	return o;
}
fragment float4 overlay_fs(OOut in [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) {
	float4 c = t.sample(s, in.uv) * in.color;
	return float4(c.rgb * c.a, c.a);
}
)";

struct OverlayQuad { float rect[4], uv[4], color[4]; };
static SDL_GPUGraphicsPipeline* OverlayPipe;
static SDL_GPUTexture* OverlayAtlas;
static bool OverlayFailed;

static bool OverlayInit(SDL_GPUCommandBuffer* cb)
{
	if (OverlayPipe) return true;
	if (OverlayFailed) return false;
	OverlayFailed = true;
	std::string path = getenv("RECOMP_CONTROLS") ? getenv("RECOMP_CONTROLS") : "";
	FILE* f = path.empty() ? nullptr : fopen(path.c_str(), "rb");
	if (!f) { fprintf(stderr, "recomp: no touch control art (%s)\n", path.c_str()); return false; }
	uint32_t size[2] = {};
	fread(size, 4, 2, f);
	OverlayRows = std::max<int>(1, (int)size[1] / 128);
	std::vector<uint8_t> pixels((size_t)size[0] * size[1] * 4);
	fread(pixels.data(), 1, pixels.size(), f);
	fclose(f);

	SDL_GPUShader* vs = GpuShader(OverlayShaderSource, "overlay_vs", SPIRV(overlay_vert), SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
	SDL_GPUShader* fs = GpuShader(OverlayShaderSource, "overlay_fs", SPIRV(overlay_frag), SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0);
	if (!vs || !fs) { fprintf(stderr, "recomp: overlay shader failed: %s\n", SDL_GetError()); return false; }
	SDL_GPUColorTargetDescription ctd = {};
	ctd.format = GpuSwapFormat;
	ctd.blend_state.enable_blend = true;
	ctd.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
	ctd.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
	ctd.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
	ctd.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
	ctd.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
	ctd.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
	SDL_GPUGraphicsPipelineCreateInfo pi = {};
	pi.vertex_shader = vs; pi.fragment_shader = fs;
	pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
	pi.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL; pi.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
	pi.target_info.color_target_descriptions = &ctd; pi.target_info.num_color_targets = 1;
	SDL_GPUGraphicsPipeline* pipe = SDL_CreateGPUGraphicsPipeline(Gpu, &pi);
	SDL_ReleaseGPUShader(Gpu, vs); SDL_ReleaseGPUShader(Gpu, fs);
	if (!pipe) { fprintf(stderr, "recomp: overlay pipeline failed: %s\n", SDL_GetError()); return false; }

	SDL_GPUTextureCreateInfo ti = {};
	ti.type = SDL_GPU_TEXTURETYPE_2D; ti.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM; ti.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
	ti.width = size[0]; ti.height = size[1]; ti.layer_count_or_depth = 1; ti.num_levels = 1;
	OverlayAtlas = SDL_CreateGPUTexture(Gpu, &ti);
	SDL_GPUTransferBufferCreateInfo tbi = { SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, (Uint32)pixels.size(), 0 };
	SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(Gpu, &tbi);
	memcpy(SDL_MapGPUTransferBuffer(Gpu, tb, false), pixels.data(), pixels.size());
	SDL_UnmapGPUTransferBuffer(Gpu, tb);
	SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cb);
	SDL_GPUTextureTransferInfo src = { tb, 0, size[0], size[1] };
	SDL_GPUTextureRegion dst = {}; dst.texture = OverlayAtlas; dst.w = size[0]; dst.h = size[1]; dst.d = 1;
	SDL_UploadToGPUTexture(cp, &src, &dst, false);
	SDL_EndGPUCopyPass(cp);
	SDL_ReleaseGPUTransferBuffer(Gpu, tb);
	OverlayPipe = pipe;
	OverlayFailed = false;
	return true;
}

// Called before the present pass begins (uploads must happen outside a render pass).
static void TouchOverlayPrepare(SDL_GPUCommandBuffer* cb)
{
	if (TouchUiEnabled() && TouchUiVisible) OverlayInit(cb);
}

static void TouchOverlayDraw(SDL_GPUCommandBuffer* cb, SDL_GPURenderPass* rp, uint32_t sw, uint32_t sh)
{
	if (!TouchUiEnabled() || !TouchUiVisible || !OverlayPipe || InMenu()) return;
	UpdateLayout();
	OverlayQuad quads[16]; int n = 0;
	auto add = [&](int icon, float x, float y, float r, float alpha) {
		if (n >= 16) return;
		OverlayQuad& q = quads[n++];
		float x0 = (x - r) / Layout.w * 2 - 1, x1 = (x + r) / Layout.w * 2 - 1;
		float y0 = 1 - (y - r) / Layout.h * 2, y1 = 1 - (y + r) / Layout.h * 2;
		q.rect[0] = x0; q.rect[1] = y0; q.rect[2] = x1; q.rect[3] = y1;
		float u = (icon % 4) * 0.25f, v = (float)(icon / 4) / OverlayRows;
		q.uv[0] = u; q.uv[1] = v; q.uv[2] = u + 0.25f; q.uv[3] = v + 1.0f / OverlayRows;
		q.color[0] = q.color[1] = q.color[2] = 1; q.color[3] = alpha;
	};
	for (int i = 0; i < 6; i++)
		if (ButtonShown(i)) add(ButtonIcon(i), Buttons[i].x, Buttons[i].y, Buttons[i].r * (Buttons[i].down ? 0.92f : 1.0f), Buttons[i].down ? 1.0f : 0.8f);
	if (!InCutscene())
	{
		float bx = Layout.stickX, by = Layout.stickY;
		float kx = Stick.active ? Stick.x : bx, ky = Stick.active ? Stick.y : by;
		float dx = kx - bx, dy = ky - by, d = sqrtf(dx * dx + dy * dy);
		if (d > Layout.stickR) { kx = bx + dx / d * Layout.stickR; ky = by + dy / d * Layout.stickR; }
		add(IconRing, bx, by, Layout.stickR, Stick.active ? 0.75f : 0.45f);
		add(IconKnob, kx, ky, Layout.r * 0.6f, Stick.active ? 0.95f : 0.6f);
	}
	if (!n) return;
	SDL_GPUViewport vp = { 0, 0, (float)sw, (float)sh, 0, 1 };
	SDL_SetGPUViewport(rp, &vp);
	SDL_BindGPUGraphicsPipeline(rp, OverlayPipe);
	SDL_GPUTextureSamplerBinding tsb = { OverlayAtlas, GpuPresentSampler };
	SDL_BindGPUFragmentSamplers(rp, 0, &tsb, 1);
	OverlayQuad all[16] = {};
	memcpy(all, quads, sizeof(OverlayQuad) * n);
	SDL_PushGPUVertexUniformData(cb, 0, all, sizeof all);
	SDL_DrawGPUPrimitives(rp, 6 * n, 1, 0, 0);
}

extern "C" void IosPencilSqueeze(int kind, int hasPos, float x, float y) { PencilSqueeze(kind, hasPos != 0, x, y); }
