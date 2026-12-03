// DirectInput 8 for UE2's WinDrv: the system mouse and keyboard, read from the same input the game's
// window messages come from. No joysticks are reported (controllers are mapped to keys and mouse
// movement in input.inc). Included into runtime.cpp after com.inc.

struct DIDevice
{
	bool mouse = false;
	uint8_t lastButtons[8] = {};
	uint8_t lastKeys[256] = {};
	uint32_t sequence = 0;
};
static std::unordered_map<uint32_t, DIDevice> DIDevices;  // guest object -> device
static uint32_t DIDeviceVTable = 0;

// Windows virtual-key code -> DirectInput key code (the keyboard scan code).
static uint8_t DIKeyFor(int vk)
{
	static uint8_t table[256];
	static bool built = false;
	if (!built)
	{
		built = true;
		const char* letters = "QWERTYUIOPASDFGHJKLZXCVBNM";
		const uint8_t letterKeys[] = { 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24,
			0x25, 0x26, 0x2C, 0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x32 };
		for (int i = 0; i < 26; i++) table[(uint8_t)letters[i]] = letterKeys[i];
		for (int d = 1; d <= 9; d++) table['0' + d] = (uint8_t)(0x01 + d);
		table['0'] = 0x0B;
		for (int f = 0; f < 10; f++) table[0x70 + f] = (uint8_t)(0x3B + f);
		table[0x7A] = 0x57; table[0x7B] = 0x58;
		const uint8_t pairs[][2] = { { 0x1B, 0x01 }, { 0x08, 0x0E }, { 0x09, 0x0F }, { 0x0D, 0x1C }, { 0x11, 0x1D }, { 0x10, 0x2A }, { 0x12, 0x38 },
			{ 0x20, 0x39 }, { 0x14, 0x3A }, { 0x26, 0xC8 }, { 0x25, 0xCB }, { 0x27, 0xCD }, { 0x28, 0xD0 }, { 0x24, 0xC7 }, { 0x23, 0xCF },
			{ 0x21, 0xC9 }, { 0x22, 0xD1 }, { 0x2D, 0xD2 }, { 0x2E, 0xD3 }, { 0xBD, 0x0C }, { 0xBB, 0x0D }, { 0xDB, 0x1A }, { 0xDD, 0x1B },
			{ 0xBA, 0x27 }, { 0xDE, 0x28 }, { 0xC0, 0x29 }, { 0xDC, 0x2B }, { 0xBC, 0x33 }, { 0xBE, 0x34 }, { 0xBF, 0x35 } };
		for (auto& p : pairs) table[p[0]] = p[1];
	}
	return table[vk & 0xFF];
}

static void DIKeyboardState(uint8_t keys[256])
{
	memset(keys, 0, 256);
	for (int vk = 1; vk < 256; vk++)
		if (GuiKeyDown[vk] && DIKeyFor(vk)) keys[DIKeyFor(vk)] = 0x80;
}

static void DIMouseButtons(uint8_t buttons[8])
{
	memset(buttons, 0, 8);
	buttons[0] = GuiKeyDown[1] ? 0x80 : 0;
	buttons[1] = GuiKeyDown[2] ? 0x80 : 0;
	buttons[2] = GuiKeyDown[4] ? 0x80 : 0;
}

// Buffered reads (GetDeviceData): DIDEVICEOBJECTDATA records for what changed since the last read.
// Only the records handed over are consumed; what didn't fit is reported by the next read. Without a
// buffer (out == 0) the changes are counted, and flushed unless peeking.
static uint32_t DIDeviceData(DIDevice& d, uint32_t recordSize, uint32_t out, uint32_t countPtr, uint32_t flags)
{
	struct Record { uint32_t ofs, data; };
	std::vector<Record> records;
	bool peek = (flags & 1) != 0;  // DIGDD_PEEK
	uint8_t state[256];
	if (d.mouse)
	{
		if (RawMouseDX) records.push_back({ 0, (uint32_t)RawMouseDX });
		if (RawMouseDY) records.push_back({ 4, (uint32_t)RawMouseDY });
		if (RawMouseWheel) records.push_back({ 8, (uint32_t)RawMouseWheel });
		DIMouseButtons(state);
		for (int i = 0; i < 8; i++)
			if (state[i] != d.lastButtons[i]) records.push_back({ (uint32_t)(12 + i), state[i] });
	}
	else
	{
		DIKeyboardState(state);
		for (int i = 0; i < 256; i++)
			if (state[i] != d.lastKeys[i]) records.push_back({ (uint32_t)i, state[i] });
	}
	uint32_t n = out ? std::min<uint32_t>(R32(countPtr), (uint32_t)records.size()) : (uint32_t)records.size();
	for (uint32_t k = 0; k < n; k++)
	{
		const Record& r = records[k];
		if (out)
		{
			uint32_t p = out + k * recordSize;
			memset(M + p, 0, recordSize);
			W32(p, r.ofs); W32(p + 4, r.data); W32(p + 8, (uint32_t)NowMs()); W32(p + 12, ++d.sequence);
		}
		if (peek) continue;
		if (!d.mouse) d.lastKeys[r.ofs] = (uint8_t)r.data;
		else if (r.ofs >= 12) d.lastButtons[r.ofs - 12] = (uint8_t)r.data;
		else (r.ofs == 0 ? RawMouseDX : r.ofs == 4 ? RawMouseDY : RawMouseWheel) -= (int32_t)r.data;
	}
	W32(countPtr, n);
	return 0;
}

static uint32_t NewDIDevice(bool mouse)
{
	uint32_t obj = NewComInstance(DIDeviceVTable);
	DIDevices[obj].mouse = mouse;
	return obj;
}

static void InitDInput(uint32_t& directInputVTable)
{
	auto fn = [](int bytes, std::function<uint32_t(CPU*, uint32_t)> f) { return std::make_pair(bytes, std::move(f)); };
	auto ok = [fn](int bytes) { return fn(bytes, [](CPU*, uint32_t) { return 0u; }); };
	auto one = fn(0, [](CPU*, uint32_t) { return 1u; });
	auto none = fn(8, [](CPU* c, uint32_t) { W32(Arg(c, 2), 0); return 0x80004002u; });

	DIDeviceVTable = MakeComVTable(32, "IDirectInputDevice8", {
		{ 0, none }, { 1, one }, { 2, one },
		{ 3, fn(4, [](CPU* c, uint32_t) {  // GetCapabilities
			uint32_t p = Arg(c, 1); bool mouse = DIDevices[Arg(c, 0)].mouse;
			W32(p + 4, 1); W32(p + 8, mouse ? 0x112 : 0x413); W32(p + 12, mouse ? 3 : 0); W32(p + 16, mouse ? 8 : 128); W32(p + 20, 0);
			return 0u; }) },
		{ 4, ok(12) },                     // EnumObjects
		{ 5, fn(8, [](CPU*, uint32_t) { return 0x80004001u; }) },  // GetProperty: DIERR_UNSUPPORTED
		{ 6, ok(8) },                      // SetProperty
		{ 7, ok(0) }, { 8, ok(0) },        // Acquire, Unacquire
		{ 9, fn(8, [](CPU* c, uint32_t) {  // GetDeviceState
			DIDevice& d = DIDevices[Arg(c, 0)];
			uint32_t size = Arg(c, 1), p = Arg(c, 2);
			memset(M + p, 0, size);
			if (d.mouse)
			{
				W32(p, (uint32_t)RawMouseDX); W32(p + 4, (uint32_t)RawMouseDY); W32(p + 8, (uint32_t)RawMouseWheel);
				RawMouseDX = RawMouseDY = RawMouseWheel = 0;
				uint8_t buttons[8];
				DIMouseButtons(buttons);
				memcpy(M + p + 12, buttons, std::min<uint32_t>(size > 12 ? size - 12 : 0, 8));
			}
			else
			{
				uint8_t keys[256];
				DIKeyboardState(keys);
				memcpy(M + p, keys, std::min<uint32_t>(size, 256));
			}
			return 0u; }) },
		{ 10, fn(16, [](CPU* c, uint32_t) { return DIDeviceData(DIDevices[Arg(c, 0)], Arg(c, 1), Arg(c, 2), Arg(c, 3), Arg(c, 4)); }) },
		{ 11, ok(4) },                     // SetDataFormat
		{ 12, ok(4) },                     // SetEventNotification
		{ 13, ok(8) },                     // SetCooperativeLevel
		{ 25, ok(0) },                     // Poll
	});

	directInputVTable = MakeComVTable(11, "IDirectInput8", {
		{ 0, none }, { 1, one }, { 2, one },
		{ 3, fn(12, [](CPU* c, uint32_t) -> uint32_t {  // CreateDevice
			uint32_t guid = R32(Arg(c, 1));
			if (guid != 0x6F1D2B60u && guid != 0x6F1D2B61u) { W32(Arg(c, 2), 0); return 0x80040154u; }  // DIERR_DEVICENOTREG
			W32(Arg(c, 2), NewDIDevice(guid == 0x6F1D2B60u));
			return 0u; }) },
		{ 4, ok(16) },                     // EnumDevices: none to report
		{ 5, fn(4, [](CPU*, uint32_t) { return 1u; }) },  // GetDeviceStatus: DI_NOTATTACHED
	});
}

static void RegisterDInputShims()
{
	AddShim("DINPUT8.dll", "DirectInput8Create", 20, false, [](CPU* c, uint32_t) {
		static uint32_t vtable = 0;
		if (!vtable) InitDInput(vtable);
		W32(Arg(c, 3), NewComInstance(vtable));
		return 0u; });
}
