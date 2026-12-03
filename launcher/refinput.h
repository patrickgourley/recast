// Scripted input for the reference engine: REFLAUNCH_INPUT=frame:Key:press|release,... with the
// key names UE1 uses in User.ini (the same format as the port's UE1PAD_INPUT). UE1 key codes are
// Windows virtual-key codes, so events go to the viewport window as ordinary key/button messages.

extern "C" {
__declspec(dllimport) int __stdcall PostMessageW(void*, unsigned, unsigned, long);
__declspec(dllimport) int __stdcall EnumThreadWindows(DWORD, int(__stdcall*)(void*, long), long);
__declspec(dllimport) int __stdcall EnumChildWindows(void*, int(__stdcall*)(void*, long), long);
__declspec(dllimport) int __stdcall GetClassNameW(void*, TCHAR*, int);
__declspec(dllimport) DWORD __stdcall GetCurrentThreadId();
__declspec(dllimport) unsigned __stdcall MapVirtualKeyW(unsigned, unsigned);
__declspec(dllimport) short __stdcall GetKeyState(int);
__declspec(dllimport) int __stdcall VirtualProtect(void*, unsigned, DWORD, DWORD*);
}

static void* ViewportWindow;
static bool ScriptedKeyDown[256];

// WinDrv polls GetKeyState each frame and releases keys Windows reports as up, which would drop
// keys that only exist as posted messages. Its import is redirected here.
static short __stdcall ScriptedGetKeyState(int vk)
{
	if (vk >= 0 && vk < 256 && ScriptedKeyDown[vk]) return (short)0x8001;
	return GetKeyState(vk);
}

static void HookImport(HMODULE module, const char* dll, const char* name, void* replacement)
{
	BYTE* base = (BYTE*)module;
	if (!base) return;
	BYTE* nt = base + *(DWORD*)(base + 0x3C);
	DWORD importRva = *(DWORD*)(nt + 24 + 104);
	for (BYTE* desc = base + importRva; *(DWORD*)(desc + 12); desc += 20)
	{
		const char* dllName = (const char*)(base + *(DWORD*)(desc + 12));
		bool match = true;
		for (INT i = 0; dll[i] || dllName[i]; i++)
			if ((dll[i] | 32) != (dllName[i] | 32)) { match = false; break; }
		if (!match) continue;
		DWORD* names = (DWORD*)(base + (*(DWORD*)desc ? *(DWORD*)desc : *(DWORD*)(desc + 16)));
		void** iat = (void**)(base + *(DWORD*)(desc + 16));
		for (INT i = 0; names[i]; i++)
		{
			if (names[i] & 0x80000000) continue;
			const char* fn = (const char*)(base + names[i] + 2);
			INT k = 0; while (name[k] && fn[k] == name[k]) k++;
			if (name[k] || fn[k]) continue;
			DWORD old;
			VirtualProtect(&iat[i], 4, 0x04, &old);
			iat[i] = replacement;
			VirtualProtect(&iat[i], 4, old, &old);
		}
	}
}

static void InstallInputHooks()
{
	HookImport(GetModuleHandleW(L"WinDrv.dll"), "USER32.dll", "GetKeyState", (void*)&ScriptedGetKeyState);
}

static int __stdcall FindViewportChild(void* hwnd, long)
{
	TCHAR cls[128];
	GetClassNameW(hwnd, cls, 128);
	for (TCHAR* p = cls; *p; p++)
		if (StrIEqN(p, L"Viewport", 8)) { ViewportWindow = hwnd; return 0; }
	return 1;
}

static int __stdcall FindViewportTop(void* hwnd, long)
{
	if (FindViewportChild(hwnd, 0) == 0) return 0;
	EnumChildWindows(hwnd, &FindViewportChild, 0);
	return ViewportWindow ? 0 : 1;
}

static INT KeyCode(const TCHAR* name, INT len)
{
	struct { const TCHAR* name; INT code; } table[] = {
		{ L"LeftMouse", 1 }, { L"RightMouse", 2 }, { L"MiddleMouse", 4 }, { L"Backspace", 8 }, { L"Tab", 9 },
		{ L"Enter", 13 }, { L"Shift", 16 }, { L"Ctrl", 17 }, { L"Alt", 18 }, { L"Escape", 27 }, { L"Space", 32 },
		{ L"Left", 37 }, { L"Up", 38 }, { L"Right", 39 }, { L"Down", 40 },
	};
	for (auto& k : table)
		if (StrLen(k.name) == len && StrIEqN(k.name, name, len)) return k.code;
	if (len == 1)
	{
		TCHAR c = ToUpper(name[0]);
		if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return c;
	}
	return -1;
}

static void SendKey(INT code, bool press)
{
	ScriptedKeyDown[code & 255] = press;
	if (!ViewportWindow) EnumThreadWindows(GetCurrentThreadId(), &FindViewportTop, 0);
	if (!ViewportWindow) return;
	if (code == 1) PostMessageW(ViewportWindow, press ? 0x201 : 0x202, press ? 1 : 0, 0);
	else if (code == 2) PostMessageW(ViewportWindow, press ? 0x204 : 0x205, press ? 2 : 0, 0);
	else if (code == 4) PostMessageW(ViewportWindow, press ? 0x207 : 0x208, press ? 16 : 0, 0);
	else
	{
		bool extended = code >= 33 && code <= 46;
		long lparam = 1 | ((long)MapVirtualKeyW(code, 0) << 16) | (extended ? (1L << 24) : 0);
		if (!press) lparam |= (long)0xC0000000;
		PostMessageW(ViewportWindow, press ? 0x100 : 0x101, code, lparam);
	}
}

static void FeedScriptedInput(INT frame)
{
	static TCHAR script[4096];
	static INT loaded = 0;
	if (!loaded) loaded = EnvValue(L"REFLAUNCH_INPUT", script, 4096) ? 1 : -1;
	if (loaded < 0) return;
	if (loaded == 1) { InstallInputHooks(); loaded = 2; }
	const TCHAR* p = script;
	while (*p)
	{
		const TCHAR* end = p; while (*end && *end != ',') end++;
		INT f = AtoI(p);
		const TCHAR* a = p; while (a < end && *a != ':') a++;
		const TCHAR* b = end; while (b > a && b[-1] != ':') b--;
		if (f == frame && a < end && b > a + 1)
		{
			INT code = KeyCode(a + 1, (INT)(b - 1 - (a + 1)));
			bool press = StrIEqN(b, L"press", 5);
			if (code >= 0)
			{
				SendKey(code, press);
				TextBuf t; t.Add(L"reflaunch: input ").Add(a + 1, (INT)(b - 1 - (a + 1))).Add(press ? L" press" : L" release");
				LogLine(L"Input", t.data);
				MemFree(t.data);
			}
		}
		p = *end ? end + 1 : end;
	}
}
