// Minimal Win32 windowing / GDI emulation for the recompiled Window.dll and WinDrv.dll.
// Included into runtime.cpp. Windows are bookkeeping only: messages are delivered to the guest
// window procedures, and the software renderer's DIB section is captured when it is blitted to a
// window DC (that is the frame the original game would show).

struct GuiClass { uint32_t wndproc = 0, clsExtra = 0, wndExtra = 0, style = 0; std::u16string name; };
struct GuiWindow
{
	uint32_t wndproc = 0, parent = 0, style = 0, exstyle = 0, id = 0;
	int32_t x = 0, y = 0, w = 640, h = 480;
	bool visible = false, enabled = true;
	std::map<int32_t, uint32_t> longs;
	std::u16string text, className;
};
struct GuiBitmap { int32_t w = 0, h = 0; uint32_t bpp = 32; uint32_t bits = 0; bool topDown = false; uint32_t masks[3] = { 0, 0, 0 }; };
struct GuiDC { uint32_t window = 0; uint32_t bitmap = 0; };
struct GuiMsg { uint32_t hwnd, msg, w, l; };

static std::map<std::u16string, GuiClass> GuiClasses;
static std::map<uint32_t, GuiWindow> GuiWindows;
static std::map<uint32_t, GuiBitmap> GuiBitmaps;
static std::map<uint32_t, GuiDC> GuiDCs;
static std::vector<GuiMsg> GuiQueue;
static uint32_t GuiNextHandle = 0x10000;
static uint32_t GuiFocus = 0, GuiCapture = 0, GuiMainWindow = 0;
static int32_t GuiCursorX = 320, GuiCursorY = 240;
static bool GuiGameFullscreen;  // the game switched the display mode (its own fullscreen)
static bool traceCursor = getenv("RECOMP_TRACE_CURSOR") != nullptr;
static void HostPresent(const GuiBitmap& bm);
static void HostPumpEvents();
static uint8_t GuiKeyDown[256];
// Relative mouse movement and wheel since DirectInput last read them (dinput.inc).
static int32_t RawMouseDX, RawMouseDY, RawMouseWheel;

static std::u16string ClassKey(uint32_t p)
{
	if (p < 0x10000) return u"#atom" + Widen(std::to_string(p));
	std::u16string s = GuestW(p);
	for (auto& ch : s) if (ch >= 'A' && ch <= 'Z') ch += 32;
	return s;
}

static uint32_t SendGuiMessage(uint32_t hwnd, uint32_t msg, uint32_t w, uint32_t l)
{
	auto it = GuiWindows.find(hwnd);
	if (it == GuiWindows.end() || !it->second.wndproc) return 0;
	uint32_t saved[8];
	for (int i = 0; i < 8; i++) saved[i] = MainCpu->r[i].e;
	uint32_t r = CallGuest(it->second.wndproc, { hwnd, msg, w, l });
	for (int i = 1; i < 8; i++) if (i != 4) MainCpu->r[i].e = saved[i];
	return r;
}

static void SendSize(uint32_t hwnd)
{
	auto& wnd = GuiWindows[hwnd];
	SendGuiMessage(hwnd, 0x0003 /*WM_MOVE*/, 0, (uint32_t)((wnd.y & 0xFFFF) << 16 | (wnd.x & 0xFFFF)));
	SendGuiMessage(hwnd, 0x0005 /*WM_SIZE*/, 0, (uint32_t)((wnd.h & 0xFFFF) << 16 | (wnd.w & 0xFFFF)));
}

static void WriteRect(uint32_t p, int32_t l, int32_t t, int32_t r, int32_t b) { W32(p, l); W32(p + 4, t); W32(p + 8, r); W32(p + 12, b); }

// Presents (captures) the software renderer's frame.
static void PresentBitmap(const GuiBitmap& bm, int32_t sx, int32_t sy, int32_t w, int32_t h);

static uint32_t CreateWindowGuest(uint32_t ex, uint32_t cls, uint32_t title, uint32_t style, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t parent, uint32_t menu, uint32_t param, bool wide)
{
	std::u16string key = ClassKey(cls);
	auto ci = GuiClasses.find(key);
	uint32_t hwnd = GuiNextHandle += 4;
	GuiWindow& wnd = GuiWindows[hwnd];
	wnd.className = key;
	wnd.wndproc = ci != GuiClasses.end() ? ci->second.wndproc : 0;
	wnd.parent = parent; wnd.style = style; wnd.exstyle = ex; wnd.id = menu;
	wnd.x = x == (int32_t)0x80000000 ? 0 : x; wnd.y = y == (int32_t)0x80000000 ? 0 : y;
	wnd.w = w == (int32_t)0x80000000 ? 640 : w; wnd.h = h == (int32_t)0x80000000 ? 480 : h;
	wnd.visible = (style & 0x10000000) != 0;
	wnd.text = title ? (wide ? GuestW(title) : Widen(GuestA(title))) : u"";
	if (!parent && !GuiMainWindow) GuiMainWindow = hwnd;
	fprintf(stderr, "recomp: CreateWindow %s \"%s\" %dx%d -> %x\n", Narrow(key).c_str(), Narrow(wnd.text).c_str(), wnd.w, wnd.h, hwnd);

	uint32_t cs = Heap.Alloc(48);
	W32(cs, param); W32(cs + 4, 0x00400000); W32(cs + 8, menu); W32(cs + 12, parent);
	W32(cs + 16, (uint32_t)wnd.h); W32(cs + 20, (uint32_t)wnd.w); W32(cs + 24, (uint32_t)wnd.y); W32(cs + 28, (uint32_t)wnd.x);
	W32(cs + 32, style); W32(cs + 36, title); W32(cs + 40, cls); W32(cs + 44, ex);
	if (!SendGuiMessage(hwnd, 0x0081 /*WM_NCCREATE*/, 0, cs)) { fprintf(stderr, "recomp: WM_NCCREATE refused\n"); }
	SendGuiMessage(hwnd, 0x0001 /*WM_CREATE*/, 0, cs);
	Heap.Free(cs);
	if (GuiWindows.count(hwnd)) SendSize(hwnd);
	return hwnd;
}

static void RegisterGuiShims()
{
	static std::map<std::u16string, uint32_t> atoms;
	auto addAtom = [](const std::u16string& name) {
		auto it = atoms.find(name);
		if (it != atoms.end()) return it->second;
		uint32_t atom = 0xC000 + (uint32_t)atoms.size();
		atoms[name] = atom;
		return atom; };
	AddShim("KERNEL32.dll", "GlobalAddAtomW", 4, false, [addAtom](CPU* c, uint32_t) { return addAtom(GuestW(Arg(c, 0))); });
	AddShim("KERNEL32.dll", "GlobalAddAtomA", 4, false, [addAtom](CPU* c, uint32_t) { return addAtom(Widen(GuestA(Arg(c, 0)))); });
	AddShim("KERNEL32.dll", "GlobalDeleteAtom", 4, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("USER32.dll", "RegisterHotKey", 16, false, [](CPU*, uint32_t) { return 1u; });
	AddShim("USER32.dll", "UnregisterHotKey", 8, false, [](CPU*, uint32_t) { return 1u; });
	auto zero = [](CPU*, uint32_t) { return 0u; };
	auto one = [](CPU*, uint32_t) { return 1u; };
	auto handle = [](CPU*, uint32_t) { return GuiNextHandle += 4; };

	auto registerClass = [](CPU* c, uint32_t) -> uint32_t {
		uint32_t wc = Arg(c, 0);
		GuiClass cls; cls.style = R32(wc + 4); cls.wndproc = R32(wc + 8); cls.clsExtra = R32(wc + 12); cls.wndExtra = R32(wc + 16);
		std::u16string key = ClassKey(R32(wc + 40));
		GuiClasses[key] = cls;
		return 0xC000u + (uint32_t)GuiClasses.size(); };
	AddShim("USER32.dll", "RegisterClassExW", 4, false, registerClass);
	AddShim("USER32.dll", "RegisterClassExA", 4, false, [](CPU* c, uint32_t) -> uint32_t {
		uint32_t wc = Arg(c, 0); GuiClass cls; cls.wndproc = R32(wc + 8);
		std::u16string key = R32(wc + 40) < 0x10000 ? ClassKey(R32(wc + 40)) : Widen(GuestA(R32(wc + 40)));
		for (auto& ch : key) if (ch >= 'A' && ch <= 'Z') ch += 32;
		GuiClasses[key] = cls; return 0xC000u + (uint32_t)GuiClasses.size(); });
	AddShim("USER32.dll", "GetClassInfoExW", 12, false, [](CPU* c, uint32_t) -> uint32_t {
		auto it = GuiClasses.find(ClassKey(Arg(c, 1))); if (it == GuiClasses.end()) return 0; W32(Arg(c, 2) + 8, it->second.wndproc); return 1; });
	AddShim("USER32.dll", "GetClassInfoExA", 12, false, zero);
	AddShim("USER32.dll", "CreateWindowExW", 48, false, [](CPU* c, uint32_t) {
		return CreateWindowGuest(Arg(c, 0), Arg(c, 1), Arg(c, 2), Arg(c, 3), (int32_t)Arg(c, 4), (int32_t)Arg(c, 5), (int32_t)Arg(c, 6), (int32_t)Arg(c, 7), Arg(c, 8), Arg(c, 9), Arg(c, 11), true); });
	AddShim("USER32.dll", "CreateWindowExA", 48, false, [](CPU* c, uint32_t) {
		return CreateWindowGuest(Arg(c, 0), Arg(c, 1), Arg(c, 2), Arg(c, 3), (int32_t)Arg(c, 4), (int32_t)Arg(c, 5), (int32_t)Arg(c, 6), (int32_t)Arg(c, 7), Arg(c, 8), Arg(c, 9), Arg(c, 11), false); });
	AddShim("USER32.dll", "DestroyWindow", 4, false, [](CPU* c, uint32_t) -> uint32_t {
		uint32_t h = Arg(c, 0); if (!GuiWindows.count(h)) return 0;
		SendGuiMessage(h, 0x0002 /*WM_DESTROY*/, 0, 0); SendGuiMessage(h, 0x0082 /*WM_NCDESTROY*/, 0, 0);
		GuiWindows.erase(h); if (GuiMainWindow == h) GuiMainWindow = 0; return 1; });
	AddShim("USER32.dll", "DefWindowProcW", 16, false, [](CPU* c, uint32_t) -> uint32_t { return Arg(c, 1) == 0x0081 ? 1 : 0; });
	AddShim("USER32.dll", "DefWindowProcA", 16, false, [](CPU* c, uint32_t) -> uint32_t { return Arg(c, 1) == 0x0081 ? 1 : 0; });
	AddShim("USER32.dll", "DefMDIChildProcW", 16, false, zero);
	AddShim("USER32.dll", "DefMDIChildProcA", 16, false, zero);
	auto callWindowProc = [](CPU* c, uint32_t) -> uint32_t {
		uint32_t proc = Arg(c, 0); if (!proc) return 0;
		uint32_t saved[8]; for (int i = 0; i < 8; i++) saved[i] = c->r[i].e;
		uint32_t r = CallGuest(proc, { Arg(c, 1), Arg(c, 2), Arg(c, 3), Arg(c, 4) });
		for (int i = 1; i < 8; i++) if (i != 4) c->r[i].e = saved[i];
		return r; };
	AddShim("USER32.dll", "CallWindowProcW", 20, false, callWindowProc);
	AddShim("USER32.dll", "CallWindowProcA", 20, false, callWindowProc);
	AddShim("USER32.dll", "SendMessageW", 16, false, [](CPU* c, uint32_t) { return SendGuiMessage(Arg(c, 0), Arg(c, 1), Arg(c, 2), Arg(c, 3)); });
	AddShim("USER32.dll", "SendMessageA", 16, false, [](CPU* c, uint32_t) { return SendGuiMessage(Arg(c, 0), Arg(c, 1), Arg(c, 2), Arg(c, 3)); });
	auto post = [](CPU* c, uint32_t) { GuiQueue.push_back({ Arg(c, 0), Arg(c, 1), Arg(c, 2), Arg(c, 3) }); return 1u; };
	AddShim("USER32.dll", "PostMessageW", 16, false, post);
	AddShim("USER32.dll", "PostMessageA", 16, false, post);
	auto peek = [](CPU* c, uint32_t) -> uint32_t {
		GuestYield();
		HostPumpEvents();
		uint32_t hwnd = Arg(c, 1), lo = Arg(c, 2), hi = Arg(c, 3);
		auto it = std::find_if(GuiQueue.begin(), GuiQueue.end(), [&](const GuiMsg& m) {
			return (!hwnd || m.hwnd == hwnd) && ((!lo && !hi) || (m.msg >= lo && m.msg <= hi)); });
		if (it == GuiQueue.end()) return 0;
		GuiMsg m = *it;
		uint32_t p = Arg(c, 0);
		W32(p, m.hwnd); W32(p + 4, m.msg); W32(p + 8, m.w); W32(p + 12, m.l); W32(p + 16, 0); W32(p + 20, (uint32_t)GuiCursorX); W32(p + 24, (uint32_t)GuiCursorY);
		if (Arg(c, 4) & 1) GuiQueue.erase(it);
		return 1; };
	AddShim("USER32.dll", "PeekMessageW", 20, false, peek);
	AddShim("USER32.dll", "PeekMessageA", 20, false, peek);
	auto dispatchMsg = [](CPU* c, uint32_t) { uint32_t p = Arg(c, 0); return SendGuiMessage(R32(p), R32(p + 4), R32(p + 8), R32(p + 12)); };
	AddShim("USER32.dll", "DispatchMessageW", 4, false, dispatchMsg);
	AddShim("USER32.dll", "DispatchMessageA", 4, false, dispatchMsg);
	AddShim("USER32.dll", "TranslateMessage", 4, false, zero);
	AddShim("USER32.dll", "GetMessageTime", 0, false, [](CPU*, uint32_t) { return (uint32_t)(GuestNanos() / 1000000); });
	auto getLong = [](CPU* c, uint32_t) -> uint32_t {
		auto it = GuiWindows.find(Arg(c, 0)); if (it == GuiWindows.end()) return 0;
		int32_t i = (int32_t)Arg(c, 1);
		if (i == -4) return it->second.wndproc; if (i == -16) return it->second.style; if (i == -20) return it->second.exstyle;
		if (i == -8) return it->second.parent; if (i == -12) return it->second.id;
		return it->second.longs[i]; };
	auto setLong = [](CPU* c, uint32_t) -> uint32_t {
		auto it = GuiWindows.find(Arg(c, 0)); if (it == GuiWindows.end()) return 0;
		int32_t i = (int32_t)Arg(c, 1); uint32_t v = Arg(c, 2), old;
		if (i == -4) { old = it->second.wndproc; it->second.wndproc = v; return old; }
		if (i == -16) { old = it->second.style; it->second.style = v; return old; }
		if (i == -20) { old = it->second.exstyle; it->second.exstyle = v; return old; }
		old = it->second.longs[i]; it->second.longs[i] = v; return old; };
	AddShim("USER32.dll", "GetWindowLongW", 8, false, getLong);
	AddShim("USER32.dll", "GetWindowLongA", 8, false, getLong);
	AddShim("USER32.dll", "SetWindowLongW", 12, false, setLong);
	AddShim("USER32.dll", "SetWindowLongA", 12, false, setLong);
	AddShim("USER32.dll", "GetClassLongW", 8, false, zero);
	AddShim("USER32.dll", "GetClassLongA", 8, false, zero);
	AddShim("USER32.dll", "SetClassLongW", 12, false, zero);
	AddShim("USER32.dll", "SetClassLongA", 12, false, zero);
	AddShim("USER32.dll", "GetClientRect", 8, false, [](CPU* c, uint32_t) -> uint32_t {
		auto it = GuiWindows.find(Arg(c, 0)); if (it == GuiWindows.end()) return 0; WriteRect(Arg(c, 1), 0, 0, it->second.w, it->second.h); return 1; });
	AddShim("USER32.dll", "GetWindowRect", 8, false, [](CPU* c, uint32_t) -> uint32_t {
		auto it = GuiWindows.find(Arg(c, 0));
		if (it == GuiWindows.end()) { WriteRect(Arg(c, 1), 0, 0, 1280, 960); return 1; }
		auto& w = it->second; WriteRect(Arg(c, 1), w.x, w.y, w.x + w.w, w.y + w.h); return 1; });
	AddShim("USER32.dll", "AdjustWindowRect", 12, false, one);
	AddShim("USER32.dll", "MoveWindow", 24, false, [](CPU* c, uint32_t) -> uint32_t {
		auto it = GuiWindows.find(Arg(c, 0)); if (it == GuiWindows.end()) return 0;
		auto& w = it->second; w.x = (int32_t)Arg(c, 1); w.y = (int32_t)Arg(c, 2); w.w = (int32_t)Arg(c, 3); w.h = (int32_t)Arg(c, 4);
		SendSize(Arg(c, 0)); return 1; });
	AddShim("USER32.dll", "SetWindowPos", 28, false, [](CPU* c, uint32_t) -> uint32_t {
		auto it = GuiWindows.find(Arg(c, 0)); if (it == GuiWindows.end()) return 0;
		auto& w = it->second; uint32_t flags = Arg(c, 6);
		if (!(flags & 2)) { w.x = (int32_t)Arg(c, 2); w.y = (int32_t)Arg(c, 3); }
		if (!(flags & 1)) { w.w = (int32_t)Arg(c, 4); w.h = (int32_t)Arg(c, 5); }
		if (flags & 0x40) w.visible = true;
		if (flags & 0x80) w.visible = false;
		if (!(flags & 3)) SendSize(Arg(c, 0)); else if (!(flags & 1)) SendSize(Arg(c, 0));
		return 1; });
	AddShim("USER32.dll", "ShowWindow", 8, false, [](CPU* c, uint32_t) -> uint32_t {
		auto it = GuiWindows.find(Arg(c, 0)); if (it == GuiWindows.end()) return 0;
		bool was = it->second.visible; it->second.visible = Arg(c, 1) != 0;
		if (it->second.visible && !was) { SendGuiMessage(Arg(c, 0), 0x0018 /*WM_SHOWWINDOW*/, 1, 0); SendSize(Arg(c, 0)); }
		return was; });
	AddShim("USER32.dll", "UpdateWindow", 4, false, one);
	AddShim("USER32.dll", "InvalidateRect", 12, false, one);
	AddShim("USER32.dll", "ValidateRect", 8, false, one);
	AddShim("USER32.dll", "GetUpdateRect", 12, false, zero);
	AddShim("USER32.dll", "BeginPaint", 8, false, [](CPU* c, uint32_t) { uint32_t dc = GuiNextHandle += 4; GuiDCs[dc].window = Arg(c, 0); memset(M + Arg(c, 1), 0, 64); W32(Arg(c, 1), dc); return dc; });
	AddShim("USER32.dll", "EndPaint", 8, false, one);
	AddShim("USER32.dll", "GetDC", 4, false, [](CPU* c, uint32_t) { uint32_t dc = GuiNextHandle += 4; GuiDCs[dc].window = Arg(c, 0) ? Arg(c, 0) : 1; return dc; });
	AddShim("USER32.dll", "ReleaseDC", 8, false, [](CPU* c, uint32_t) { GuiDCs.erase(Arg(c, 1)); return 1u; });
	AddShim("USER32.dll", "IsWindow", 4, false, [](CPU* c, uint32_t) { return (uint32_t)GuiWindows.count(Arg(c, 0)); });
	AddShim("USER32.dll", "IsWindowVisible", 4, false, [](CPU* c, uint32_t) { auto it = GuiWindows.find(Arg(c, 0)); return (uint32_t)(it != GuiWindows.end() && it->second.visible); });
	AddShim("USER32.dll", "IsWindowEnabled", 4, false, one);
	AddShim("USER32.dll", "EnableWindow", 8, false, zero);
	AddShim("USER32.dll", "IsIconic", 4, false, zero);
	AddShim("USER32.dll", "IsZoomed", 4, false, zero);
	AddShim("USER32.dll", "GetParent", 4, false, [](CPU* c, uint32_t) { auto it = GuiWindows.find(Arg(c, 0)); return it == GuiWindows.end() ? 0u : it->second.parent; });
	AddShim("USER32.dll", "SetParent", 8, false, [](CPU* c, uint32_t) { auto it = GuiWindows.find(Arg(c, 0)); if (it == GuiWindows.end()) return 0u; uint32_t o = it->second.parent; it->second.parent = Arg(c, 1); return o; });
	AddShim("USER32.dll", "GetWindow", 8, false, zero);
	AddShim("USER32.dll", "GetDesktopWindow", 0, false, [](CPU*, uint32_t) { return 1u; });
	AddShim("USER32.dll", "FindWindowW", 8, false, zero);
	AddShim("USER32.dll", "EnumChildWindows", 12, false, zero);
	AddShim("USER32.dll", "GetDlgItem", 8, false, zero);
	AddShim("USER32.dll", "GetDlgCtrlID", 4, false, zero);
	AddShim("USER32.dll", "SetWindowTextW", 8, false, [](CPU* c, uint32_t) { auto it = GuiWindows.find(Arg(c, 0)); if (it != GuiWindows.end()) it->second.text = GuestW(Arg(c, 1)); return 1u; });
	AddShim("USER32.dll", "GetWindowTextW", 12, false, [](CPU* c, uint32_t) { auto it = GuiWindows.find(Arg(c, 0)); return it == GuiWindows.end() ? 0u : PutW(Arg(c, 1), it->second.text, Arg(c, 2)); });
	AddShim("USER32.dll", "GetWindowTextA", 12, false, zero);
	AddShim("USER32.dll", "GetWindowTextLengthW", 4, false, [](CPU* c, uint32_t) { auto it = GuiWindows.find(Arg(c, 0)); return it == GuiWindows.end() ? 0u : (uint32_t)it->second.text.size(); });
	AddShim("USER32.dll", "ClientToScreen", 8, false, one);
	AddShim("USER32.dll", "ScreenToClient", 8, false, one);
	AddShim("USER32.dll", "MapWindowPoints", 16, false, zero);

	AddShim("USER32.dll", "SetFocus", 4, false, [](CPU* c, uint32_t) { uint32_t o = GuiFocus; GuiFocus = Arg(c, 0); return o; });
	AddShim("USER32.dll", "GetFocus", 0, false, [](CPU*, uint32_t) { return GuiFocus; });
	AddShim("USER32.dll", "SetActiveWindow", 4, false, [](CPU* c, uint32_t) { return GuiMainWindow; });
	AddShim("USER32.dll", "GetActiveWindow", 0, false, [](CPU*, uint32_t) { return GuiMainWindow; });
	AddShim("USER32.dll", "SetForegroundWindow", 4, false, one);
	AddShim("USER32.dll", "GetForegroundWindow", 0, false, [](CPU*, uint32_t) { return GuiMainWindow; });
	AddShim("USER32.dll", "SetCapture", 4, false, [](CPU* c, uint32_t) { if (traceCursor) fprintf(stderr, "cursor: f%u SetCapture(%x)\n", GuiFrameCount, Arg(c, 0)); uint32_t o = GuiCapture; GuiCapture = Arg(c, 0); return o; });
	AddShim("USER32.dll", "GetCapture", 0, false, [](CPU*, uint32_t) { return GuiCapture; });
	AddShim("USER32.dll", "ReleaseCapture", 0, false, [](CPU*, uint32_t) { if (traceCursor) fprintf(stderr, "cursor: f%u ReleaseCapture\n", GuiFrameCount); GuiCapture = 0; return 1u; });
	AddShim("USER32.dll", "ClipCursor", 4, false, [](CPU* c, uint32_t) { if (traceCursor) fprintf(stderr, "cursor: f%u ClipCursor(%x)\n", GuiFrameCount, Arg(c, 0)); return 1u; });
	// Windows keeps a display count (shown while >= 0); WinDrv loops on it until the cursor is hidden.
	AddShim("USER32.dll", "ShowCursor", 4, false, [](CPU* c, uint32_t) {
		static int32_t count = 0;
		count += Arg(c, 0) ? 1 : -1;
		if (traceCursor) fprintf(stderr, "cursor: f%u ShowCursor(%d) -> %d ret=%08x\n", GuiFrameCount, Arg(c, 0), count, R32(c->r[4].e));
		return (uint32_t)count; });
	AddShim("USER32.dll", "SetCursor", 4, false, zero);
	AddShim("USER32.dll", "GetCursorPos", 4, false, [](CPU* c, uint32_t) { if (traceCursor) fprintf(stderr, "cursor: f%u GetCursorPos -> %d,%d\n", GuiFrameCount, GuiCursorX, GuiCursorY); W32(Arg(c, 0), (uint32_t)GuiCursorX); W32(Arg(c, 0) + 4, (uint32_t)GuiCursorY); return 1u; });
	AddShim("USER32.dll", "SetCursorPos", 8, false, [](CPU* c, uint32_t) { if (traceCursor) fprintf(stderr, "cursor: f%u SetCursorPos(%d,%d) ret=%08x\n", GuiFrameCount, Arg(c, 0), Arg(c, 1), R32(c->r[4].e)); GuiCursorX = (int32_t)Arg(c, 0); GuiCursorY = (int32_t)Arg(c, 1); return 1u; });
	AddShim("USER32.dll", "GetKeyState", 4, false, [](CPU* c, uint32_t) -> uint32_t { return GuiKeyDown[Arg(c, 0) & 0xFF] ? 0xFFFF8001u : 0u; });

	for (const char* n : { "LoadIconW", "LoadIconA", "LoadCursorW", "LoadCursorA", "LoadMenuW", "LoadMenuA" })
		AddShim("USER32.dll", n, 8, false, handle);
	AddShim("USER32.dll", "LoadImageA", 24, false, handle);
	AddShim("USER32.dll", "GetMenu", 4, false, zero);
	AddShim("USER32.dll", "SetMenu", 8, false, one);
	AddShim("USER32.dll", "GetSubMenu", 8, false, zero);
	AddShim("USER32.dll", "GetMenuItemCount", 4, false, zero);
	AddShim("USER32.dll", "GetMenuState", 12, false, zero);
	AddShim("USER32.dll", "CheckMenuItem", 12, false, zero);
	AddShim("USER32.dll", "GetMenuItemInfoW", 16, false, zero);
	AddShim("USER32.dll", "GetMenuItemInfoA", 16, false, zero);
	AddShim("USER32.dll", "SetMenuItemInfoW", 16, false, zero);
	AddShim("USER32.dll", "SetMenuItemInfoA", 16, false, zero);
	AddShim("USER32.dll", "TrackPopupMenu", 28, false, zero);
	AddShim("USER32.dll", "DialogBoxParamW", 20, false, zero);
	AddShim("USER32.dll", "DialogBoxParamA", 20, false, zero);
	AddShim("USER32.dll", "CreateDialogParamW", 20, false, zero);
	AddShim("USER32.dll", "CreateDialogParamA", 20, false, zero);
	AddShim("USER32.dll", "CreateDialogIndirectParamA", 20, false, zero);
	AddShim("USER32.dll", "EndDialog", 8, false, one);
	AddShim("USER32.dll", "SetTimer", 16, false, [](CPU* c, uint32_t) { return Arg(c, 1) ? Arg(c, 1) : 1u; });
	AddShim("USER32.dll", "KillTimer", 8, false, one);
	static uint32_t nextMsg = 0xC100;
	AddShim("USER32.dll", "RegisterWindowMessageW", 4, false, [](CPU*, uint32_t) { return nextMsg++; });
	AddShim("USER32.dll", "RegisterWindowMessageA", 4, false, [](CPU*, uint32_t) { return nextMsg++; });
	AddShim("USER32.dll", "GetSysColor", 4, false, [](CPU*, uint32_t) { return 0xC0C0C0u; });
	AddShim("USER32.dll", "SystemParametersInfoW", 16, false, zero);
	AddShim("USER32.dll", "SystemParametersInfoA", 16, false, zero);
	AddShim("USER32.dll", "GetIconInfo", 8, false, zero);
	for (const char* n : { "DrawEdge", "DrawFocusRect", "DrawIcon", "FillRect" })
		AddShim("USER32.dll", n, !strcmp(n, "DrawEdge") ? 16 : !strcmp(n, "DrawIcon") ? 16 : !strcmp(n, "FillRect") ? 12 : 8, false, one);
	AddShim("USER32.dll", "DrawTextW", 20, false, zero);
	AddShim("USER32.dll", "DrawTextA", 20, false, zero);
	AddShim("USER32.dll", "DrawTextExW", 24, false, zero);
	AddShim("USER32.dll", "DrawTextExA", 24, false, zero);

	AddShim("GDI32.dll", "CreateCompatibleDC", 4, false, [](CPU*, uint32_t) { uint32_t dc = GuiNextHandle += 4; GuiDCs[dc]; return dc; });
	AddShim("GDI32.dll", "CreateDCW", 16, false, [](CPU*, uint32_t) { uint32_t dc = GuiNextHandle += 4; GuiDCs[dc].window = 1; return dc; });
	AddShim("GDI32.dll", "DeleteDC", 4, false, [](CPU* c, uint32_t) { GuiDCs.erase(Arg(c, 0)); return 1u; });
	AddShim("GDI32.dll", "CreateDIBSection", 24, false, [](CPU* c, uint32_t) -> uint32_t {
		uint32_t bmi = Arg(c, 1);
		GuiBitmap bm; bm.w = (int32_t)R32(bmi + 4); int32_t h = (int32_t)R32(bmi + 8); bm.bpp = R16(bmi + 14);
		bm.topDown = h < 0; bm.h = h < 0 ? -h : h;
		if (R32(bmi + 16) == 3) { bm.masks[0] = R32(bmi + 40); bm.masks[1] = R32(bmi + 44); bm.masks[2] = R32(bmi + 48); }
		uint32_t stride = ((bm.w * bm.bpp / 8) + 3) & ~3u;
		bm.bits = Heap.Alloc(stride * bm.h + 16);
		if (Arg(c, 3)) W32(Arg(c, 3), bm.bits);
		uint32_t hb = GuiNextHandle += 4; GuiBitmaps[hb] = bm;
		fprintf(stderr, "recomp: CreateDIBSection %dx%d %ubpp -> %x\n", bm.w, bm.h, bm.bpp, hb);
		return hb; });
	AddShim("GDI32.dll", "CreateBitmap", 20, false, handle);
	AddShim("GDI32.dll", "CreateDIBitmap", 24, false, handle);
	AddShim("GDI32.dll", "SelectObject", 8, false, [](CPU* c, uint32_t) -> uint32_t {
		auto dc = GuiDCs.find(Arg(c, 0)); if (dc == GuiDCs.end()) return 0;
		if (GuiBitmaps.count(Arg(c, 1))) { uint32_t o = dc->second.bitmap; dc->second.bitmap = Arg(c, 1); return o ? o : 1; }
		return 1; });
	AddShim("GDI32.dll", "DeleteObject", 4, false, [](CPU* c, uint32_t) {
		auto it = GuiBitmaps.find(Arg(c, 0)); if (it != GuiBitmaps.end()) { Heap.Free(it->second.bits); GuiBitmaps.erase(it); } return 1u; });
	AddShim("GDI32.dll", "GetObjectA", 12, false, zero);
	AddShim("GDI32.dll", "GetStockObject", 4, false, handle);
	AddShim("GDI32.dll", "GetDeviceCaps", 8, false, [](CPU* c, uint32_t) -> uint32_t {
		switch (Arg(c, 1)) { case 8: return 1280; case 10: return 960; case 12: return 32; case 14: return 1; case 116: return 60; default: return 0; } });
	auto blit = [](CPU* c, uint32_t dstDC, int32_t dx, int32_t dy, int32_t w, int32_t h, uint32_t srcDC, int32_t sx, int32_t sy) -> uint32_t {
		auto src = GuiDCs.find(srcDC), dst = GuiDCs.find(dstDC);
		if (src == GuiDCs.end() || dst == GuiDCs.end() || !dst->second.window) return 1;
		auto bm = GuiBitmaps.find(src->second.bitmap); if (bm == GuiBitmaps.end()) return 1;
		PresentBitmap(bm->second, sx, sy, w, h);
		return 1; };
	AddShim("GDI32.dll", "BitBlt", 36, false, [blit](CPU* c, uint32_t) { return blit(c, Arg(c, 0), (int32_t)Arg(c, 1), (int32_t)Arg(c, 2), (int32_t)Arg(c, 3), (int32_t)Arg(c, 4), Arg(c, 5), (int32_t)Arg(c, 6), (int32_t)Arg(c, 7)); });
	AddShim("GDI32.dll", "StretchBlt", 44, false, [blit](CPU* c, uint32_t) { return blit(c, Arg(c, 0), (int32_t)Arg(c, 1), (int32_t)Arg(c, 2), (int32_t)Arg(c, 8), (int32_t)Arg(c, 9), Arg(c, 5), (int32_t)Arg(c, 6), (int32_t)Arg(c, 7)); });
	AddShim("GDI32.dll", "PatBlt", 24, false, one);
	for (const char* n : { "CreateFontA", "CreateFontW" }) AddShim("GDI32.dll", n, 56, false, handle);
	AddShim("GDI32.dll", "CreatePen", 12, false, handle);
	AddShim("GDI32.dll", "CreateSolidBrush", 4, false, handle);
	AddShim("GDI32.dll", "CreatePatternBrush", 4, false, handle);
	AddShim("GDI32.dll", "SetTextColor", 8, false, zero);
	AddShim("GDI32.dll", "SetBkColor", 8, false, zero);
	AddShim("GDI32.dll", "SetBkMode", 8, false, zero);
	AddShim("GDI32.dll", "TextOutW", 20, false, one);
	AddShim("GDI32.dll", "ExtTextOutA", 32, false, one);
	AddShim("GDI32.dll", "GetTextExtentPoint32W", 16, false, [](CPU* c, uint32_t) { W32(Arg(c, 3), 8 * Arg(c, 2)); W32(Arg(c, 3) + 4, 16); return 1u; });
	AddShim("GDI32.dll", "GetTextExtentPoint32A", 16, false, [](CPU* c, uint32_t) { W32(Arg(c, 3), 8 * Arg(c, 2)); W32(Arg(c, 3) + 4, 16); return 1u; });
	AddShim("GDI32.dll", "MoveToEx", 16, false, one);
	AddShim("GDI32.dll", "LineTo", 12, false, one);

	AddShim("ADVAPI32.dll", "RegOpenKeyW", 12, false, [](CPU*, uint32_t) { return 2u; });
	AddShim("ADVAPI32.dll", "RegCreateKeyW", 12, false, [](CPU* c, uint32_t) { W32(Arg(c, 2), 0x9999); return 0u; });
	AddShim("ADVAPI32.dll", "RegQueryValueExW", 24, false, [](CPU*, uint32_t) { return 2u; });
	AddShim("ADVAPI32.dll", "RegSetValueExW", 24, false, zero);
	AddShim("ADVAPI32.dll", "RegDeleteValueW", 8, false, zero);
	AddShim("WINMM.dll", "joyGetNumDevs", 0, false, zero);
	AddShim("WINMM.dll", "joyGetDevCapsA", 12, false, [](CPU*, uint32_t) { return 165u; });
	AddShim("WINMM.dll", "joyGetPosEx", 8, false, [](CPU*, uint32_t) { return 165u; });
	AddShim("WINMM.dll", "PlaySoundW", 12, false, zero);
	AddShim("SHELL32.dll", "Shell_NotifyIconA", 8, false, zero);
	AddShim("IMM32.dll", "ImmAssociateContext", 8, false, zero);
	AddShim("comdlg32.dll", "ChooseColorA", 4, false, zero);
	AddShim("KERNEL32.dll", "FindResourceA", 12, false, zero);
	AddShim("KERNEL32.dll", "LoadResource", 8, false, zero);
	AddShim("KERNEL32.dll", "LockResource", 4, false, zero);
	AddShim("KERNEL32.dll", "OutputDebugStringW", 4, false, [](CPU* c, uint32_t) { fprintf(stderr, "debug: %s", Narrow(GuestW(Arg(c, 0))).c_str()); return 0u; });
	AddShim("MSVCRT.dll", "_putenv", 0, true, zero);
	AddShim("MSVCRT.dll", "strncpy", 0, true, [](CPU* c, uint32_t) { strncpy((char*)M + Arg(c, 0), (const char*)M + Arg(c, 1), Arg(c, 2)); return Arg(c, 0); });
	AddShim("MSVCRT.dll", "strncat", 0, true, [](CPU* c, uint32_t) { strncat((char*)M + Arg(c, 0), (const char*)M + Arg(c, 1), Arg(c, 2)); return Arg(c, 0); });
	AddShim("MSVCRT.dll", "fwrite", 0, true, [](CPU* c, uint32_t) -> uint32_t { auto it = Files.find(Arg(c, 3)); if (it == Files.end()) return 0; return (uint32_t)fwrite(M + Arg(c, 0), Arg(c, 1), Arg(c, 2), it->second.f); });
}

// Frame capture: RECOMP_SHOT_DIR=<dir> RECOMP_SHOT_EVERY=<n> writes every nth presented frame as BMP.
static void PresentBitmap(const GuiBitmap& bm, int32_t sx, int32_t sy, int32_t w, int32_t h)
{
	GuiFrameCount++;
	if (getenv("RECOMP_FPS") && GuiFrameCount % 300 == 0)
	{
		static double last = 0;
		struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
		double now = ts.tv_sec + ts.tv_nsec * 1e-9;
		if (last) fprintf(stderr, "recomp: %.1f fps (%dx%d)\n", 300.0 / (now - last), bm.w, bm.h);
		last = now;
	}
	HostPresent(bm);
	const char* dir = getenv("RECOMP_SHOT_DIR");
	if (!dir) return;
	const char* everyText = getenv("RECOMP_SHOT_EVERY");
	uint32_t every = everyText ? (uint32_t)atoi(everyText) : 30;
	if (every == 0 || GuiFrameCount % every) return;
	int32_t W = bm.w, H = bm.h;
	uint32_t stride = ((W * bm.bpp / 8) + 3) & ~3u;
	std::vector<uint8_t> rgb((size_t)W * H * 3);
	for (int32_t y = 0; y < H; y++)
	{
		uint32_t row = bm.bits + (bm.topDown ? y : H - 1 - y) * stride;
		for (int32_t x = 0; x < W; x++)
		{
			uint8_t r, g, b;
			if (bm.bpp == 32) { uint32_t p = R32(row + 4 * x); b = p & 0xFF; g = (p >> 8) & 0xFF; r = (p >> 16) & 0xFF; }
			else if (bm.bpp == 16)
			{
				uint16_t p = R16(row + 2 * x);
				bool is565 = bm.masks[1] == 0x07E0;
				if (is565) { r = (p >> 11) << 3; g = ((p >> 5) & 63) << 2; b = (p & 31) << 3; }
				else { r = ((p >> 10) & 31) << 3; g = ((p >> 5) & 31) << 3; b = (p & 31) << 3; }
			}
			else { r = g = b = M[row + x]; }
			uint8_t* o = &rgb[((size_t)(H - 1 - y) * W + x) * 3];
			o[0] = b; o[1] = g; o[2] = r;
		}
	}
	char path[1024];
	snprintf(path, sizeof path, "%s/frame%05u.bmp", dir, GuiFrameCount);
	FILE* f = fopen(path, "wb");
	if (!f) return;
	uint32_t rowBytes = ((W * 3) + 3) & ~3u, imageSize = rowBytes * H;
	uint8_t hdr[54] = { 'B', 'M' };
	auto put32 = [&](int o, uint32_t v) { memcpy(hdr + o, &v, 4); };
	put32(2, 54 + imageSize); put32(10, 54); put32(14, 40); put32(18, (uint32_t)W); put32(22, (uint32_t)H);
	hdr[26] = 1; hdr[28] = 24; put32(34, imageSize);
	fwrite(hdr, 1, 54, f);
	std::vector<uint8_t> pad(rowBytes - W * 3, 0);
	for (int32_t y = 0; y < H; y++) { fwrite(&rgb[(size_t)y * W * 3], 1, (size_t)W * 3, f); fwrite(pad.data(), 1, pad.size(), f); }
	fclose(f);
	fprintf(stderr, "recomp: wrote %s\n", path);
}

// The rest of what UE2's Window, WinDrv and launcher-facing code import from USER32, GDI32, IMM32,
// the registry, VERSION and COMDLG32: windowing details with no effect on a single full-screen view.
static void RegisterGuiExtraShims()
{
	auto zero = [](CPU*, uint32_t) { return 0u; };
	auto one = [](CPU*, uint32_t) { return 1u; };
	auto handle = [](CPU*, uint32_t) { return GuiNextHandle += 4; };
	const char* U = "USER32.dll";
	AddShim(U, "RegisterClassA", 4, false, [](CPU* c, uint32_t) -> uint32_t {
		uint32_t wc = Arg(c, 0); GuiClass cls; cls.style = R32(wc); cls.wndproc = R32(wc + 4); cls.clsExtra = R32(wc + 8); cls.wndExtra = R32(wc + 12);
		std::u16string key = R32(wc + 36) < 0x10000 ? ClassKey(R32(wc + 36)) : Widen(GuestA(R32(wc + 36)));
		for (auto& ch : key) if (ch >= 'A' && ch <= 'Z') ch += 32;
		GuiClasses[key] = cls; return 0xC000u + (uint32_t)GuiClasses.size(); });
	AddShim(U, "RegisterClassW", 4, false, [](CPU* c, uint32_t) -> uint32_t {
		uint32_t wc = Arg(c, 0); GuiClass cls; cls.style = R32(wc); cls.wndproc = R32(wc + 4); cls.clsExtra = R32(wc + 8); cls.wndExtra = R32(wc + 12);
		GuiClasses[ClassKey(R32(wc + 36))] = cls; return 0xC000u + (uint32_t)GuiClasses.size(); });
	AddShim(U, "UnregisterClassA", 8, false, one);
	AddShim(U, "SetKeyboardState", 4, false, one);
	AddShim(U, "GetKeyNameTextW", 12, false, [](CPU* c, uint32_t) {
		uint32_t scan = (Arg(c, 0) >> 16) & 0xFF;
		char name[16]; snprintf(name, sizeof name, "Key%u", scan);
		return PutW(Arg(c, 1), Widen(name), Arg(c, 2)); });
	AddShim(U, "AttachThreadInput", 12, false, one);
	AddShim(U, "BringWindowToTop", 4, false, one);
	AddShim(U, "GetTopWindow", 4, false, zero);
	AddShim(U, "GetWindowThreadProcessId", 8, false, [](CPU* c, uint32_t) { if (Arg(c, 1)) W32(Arg(c, 1), 1); return 1u; });
	AddShim(U, "WindowFromPoint", 8, false, zero);
	AddShim(U, "MessageBeep", 4, false, one);
	AddShim(U, "GetSystemMetrics", 4, false, [](CPU* c, uint32_t) -> uint32_t {
		switch (Arg(c, 0)) { case 0: return 1024; case 1: return 768; case 16: return 1024; case 17: return 768; default: return 0; } });
	AddShim(U, "ChangeDisplaySettingsA", 8, false, zero);
	AddShim(U, "ChangeDisplaySettingsW", 8, false, zero);
	AddShim(U, "GetCursor", 0, false, one);
	AddShim(U, "CreatePopupMenu", 0, false, handle);
	AddShim(U, "DestroyMenu", 4, false, one);
	AddShim(U, "InsertMenuItemA", 16, false, one);
	AddShim(U, "GetSysColorBrush", 4, false, handle);
	AddShim(U, "MessageBoxA", 16, false, [](CPU* c, uint32_t) {
		fprintf(stderr, "recomp: MessageBox \"%s\": %s\n", Arg(c, 2) ? GuestA(Arg(c, 2)).c_str() : "", Arg(c, 1) ? GuestA(Arg(c, 1)).c_str() : "");
		return 1u; });
	AddShim(U, "BeginDeferWindowPos", 4, false, handle);
	AddShim(U, "EndDeferWindowPos", 4, false, one);
	const char* I = "IMM32.dll";
	AddShim(I, "ImmGetContext", 4, false, zero);
	AddShim(I, "ImmReleaseContext", 8, false, one);
	AddShim(I, "ImmCreateContext", 0, false, zero);
	AddShim(I, "ImmDestroyContext", 4, false, one);
	AddShim(I, "ImmDisableIME", 4, false, one);
	AddShim(I, "ImmAssociateContext", 8, false, zero);
	AddShim(I, "ImmGetCompositionStringW", 16, false, zero);
	const char* G = "GDI32.dll";
	AddShim(G, "CreateCompatibleBitmap", 12, false, handle);
	AddShim(G, "CreateFontIndirectA", 4, false, handle);
	AddShim(G, "GetDIBits", 28, false, zero);
	AddShim(G, "GetPixel", 12, false, zero);
	AddShim(G, "SetPixel", 16, false, zero);
	AddShim(G, "Rectangle", 20, false, one);
	AddShim(G, "SetDeviceGammaRamp", 8, false, one);
	AddShim(G, "SetStretchBltMode", 8, false, one);
	const char* A = "ADVAPI32.dll";
	AddShim(A, "RegOpenKeyExA", 20, false, [](CPU*, uint32_t) { return 2u; });
	AddShim(A, "RegOpenKeyA", 12, false, [](CPU*, uint32_t) { return 2u; });
	AddShim(A, "RegQueryValueExA", 24, false, [](CPU*, uint32_t) { return 2u; });
	AddShim(A, "RegCreateKeyExA", 36, false, [](CPU* c, uint32_t) { W32(Arg(c, 7), 0x80000100u); return 0u; });
	AddShim(A, "RegCreateKeyA", 12, false, [](CPU* c, uint32_t) { W32(Arg(c, 2), 0x80000100u); return 0u; });
	AddShim(A, "RegSetValueExA", 24, false, zero);
	AddShim("VERSION.dll", "GetFileVersionInfoA", 16, false, zero);
	AddShim("COMDLG32.dll", "GetSaveFileNameA", 4, false, zero);
	AddShim("DDRAW.dll", "DirectDrawCreate", 12, false, [](CPU*, uint32_t) { return 0x80004005u; });
}
