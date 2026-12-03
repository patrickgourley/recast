// Launcher: boots a game's original engine DLLs (Core/Engine/...) in place of its SafeDisc-wrapped
// retail executable. It is recompiled with the engine for the native builds, and also runs under
// Wine to produce ground-truth traces from the retail engine.
//
// Built freestanding for i686-pc-windows-msvc (no CRT, no SDK headers). Every class layout and
// vtable order below was recovered from the HP2 DLLs themselves (exported base vtables and call
// sites), not from any SDK; see tools/pevtable.py and tools/vcalls.py.

#include "game.h"  // generated per game by launcher/build.sh

typedef int INT;
typedef unsigned int DWORD;
typedef int UBOOL;
typedef unsigned char BYTE;
typedef unsigned short WORD;
typedef long long SQWORD;
typedef wchar_t TCHAR;
typedef unsigned int size_t_;
typedef void* HANDLE;
typedef void* HMODULE;

extern "C" {
__declspec(dllimport) HMODULE __stdcall LoadLibraryW(const TCHAR*);
__declspec(dllimport) void* __stdcall GetProcAddress(HMODULE, const char*);
__declspec(dllimport) void __stdcall ExitProcess(unsigned);
__declspec(dllimport) HANDLE __stdcall GetProcessHeap();
__declspec(dllimport) void* __stdcall HeapAlloc(HANDLE, DWORD, size_t_);
__declspec(dllimport) void* __stdcall HeapReAlloc(HANDLE, DWORD, void*, size_t_);
__declspec(dllimport) int __stdcall HeapFree(HANDLE, DWORD, void*);
__declspec(dllimport) size_t_ __stdcall HeapSize(HANDLE, DWORD, const void*);
__declspec(dllimport) HANDLE __stdcall CreateFileW(const TCHAR*, DWORD, DWORD, void*, DWORD, DWORD, HANDLE);
__declspec(dllimport) int __stdcall ReadFile(HANDLE, void*, DWORD, DWORD*, void*);
__declspec(dllimport) int __stdcall WriteFile(HANDLE, const void*, DWORD, DWORD*, void*);
__declspec(dllimport) int __stdcall CloseHandle(HANDLE);
__declspec(dllimport) DWORD __stdcall SetFilePointer(HANDLE, INT, INT*, DWORD);
__declspec(dllimport) int __stdcall DeleteFileW(const TCHAR*);
__declspec(dllimport) int __stdcall MoveFileW(const TCHAR*, const TCHAR*);
__declspec(dllimport) int __stdcall CopyFileW(const TCHAR*, const TCHAR*, int);
__declspec(dllimport) DWORD __stdcall GetFileSize(HANDLE, DWORD*);
__declspec(dllimport) HANDLE __stdcall GetStdHandle(DWORD);
__declspec(dllimport) const TCHAR* __stdcall GetCommandLineW();
__declspec(dllimport) HANDLE __stdcall FindFirstFileW(const TCHAR*, void*);
__declspec(dllimport) int __stdcall FindNextFileW(HANDLE, void*);
__declspec(dllimport) int __stdcall FindClose(HANDLE);
__declspec(dllimport) DWORD __stdcall GetCurrentDirectoryW(DWORD, TCHAR*);
__declspec(dllimport) int __stdcall SetCurrentDirectoryW(const TCHAR*);
__declspec(dllimport) DWORD __stdcall GetFileAttributesW(const TCHAR*);
__declspec(dllimport) int __stdcall CreateDirectoryW(const TCHAR*, void*);
__declspec(dllimport) int __stdcall QueryPerformanceCounter(SQWORD*);
__declspec(dllimport) int __stdcall QueryPerformanceFrequency(SQWORD*);
__declspec(dllimport) void __stdcall Sleep(DWORD);
__declspec(dllimport) HMODULE __stdcall GetModuleHandleW(const TCHAR*);
__declspec(dllimport) DWORD __stdcall GetEnvironmentVariableW(const TCHAR*, TCHAR*, DWORD);
__declspec(dllimport) int __stdcall PeekMessageW(void*, void*, unsigned, unsigned, unsigned);
__declspec(dllimport) int __stdcall TranslateMessage(const void*);
__declspec(dllimport) long __stdcall DispatchMessageW(const void*);
int _fltused = 0;
}

static const DWORD INVALID_FILE_SIZE = 0xFFFFFFFF;
static HANDLE const INVALID_HANDLE = (HANDLE)-1;

void* operator new(unsigned int, void* p) { return p; }

// ---------------------------------------------------------------------------------------------
// Freestanding helpers

static HANDLE Heap;

static void* MemAlloc(DWORD n) { return HeapAlloc(Heap, 0, n ? n : 1); }
static void MemFree(void* p) { if (p) HeapFree(Heap, 0, p); }
// As the engine's own allocators: Realloc(NULL, 0) is NULL, so an empty TArray has no data pointer
// (HP1's Galaxy.dll decides whether a sound is in memory by that pointer).
static void* MemRealloc(void* p, DWORD n)
{
	if (!p) return n ? MemAlloc(n) : 0;
	if (!n) { MemFree(p); return 0; }
	return HeapReAlloc(Heap, 0, p, n);
}

extern "C" void* memcpy(void* d, const void* s, unsigned int n)
{
	BYTE* dd = (BYTE*)d; const BYTE* ss = (const BYTE*)s;
	while (n--) *dd++ = *ss++;
	return d;
}
extern "C" void* memset(void* d, int c, unsigned int n)
{
	BYTE* dd = (BYTE*)d;
	while (n--) *dd++ = (BYTE)c;
	return d;
}
extern "C" void* memmove(void* d, const void* s, unsigned int n)
{
	BYTE* dd = (BYTE*)d; const BYTE* ss = (const BYTE*)s;
	if (dd < ss) while (n--) *dd++ = *ss++;
	else { dd += n; ss += n; while (n--) *--dd = *--ss; }
	return d;
}

static INT StrLen(const TCHAR* s) { INT n = 0; while (s && s[n]) n++; return n; }
static TCHAR ToUpper(TCHAR c) { return (c >= 'a' && c <= 'z') ? c - 32 : c; }
static bool StrIEq(const TCHAR* a, const TCHAR* b)
{
	while (*a && *b) { if (ToUpper(*a) != ToUpper(*b)) return false; a++; b++; }
	return *a == *b;
}
static bool StrIEqN(const TCHAR* a, const TCHAR* b, INT n)
{
	for (INT i = 0; i < n; i++) { if (ToUpper(a[i]) != ToUpper(b[i])) return false; if (!a[i]) return true; }
	return true;
}
static TCHAR* StrDup(const TCHAR* s, INT len = -1)
{
	if (len < 0) len = StrLen(s);
	TCHAR* r = (TCHAR*)MemAlloc((len + 1) * 2);
	memcpy(r, s, len * 2);
	r[len] = 0;
	return r;
}
static void StrCopyN(TCHAR* d, const TCHAR* s, INT size)
{
	INT i = 0;
	for (; s && s[i] && i < size - 1; i++) d[i] = s[i];
	if (size > 0) d[i] = 0;
}
static INT AtoI(const TCHAR* s)
{
	while (*s == ' ' || *s == '\t') s++;
	bool neg = false;
	if (*s == '-') { neg = true; s++; } else if (*s == '+') s++;
	INT v = 0;
	while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
	return neg ? -v : v;
}
static float AtoF(const TCHAR* s)
{
	while (*s == ' ' || *s == '\t') s++;
	bool neg = false;
	if (*s == '-') { neg = true; s++; } else if (*s == '+') s++;
	double v = 0, scale = 1;
	while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
	if (*s == '.') { s++; while (*s >= '0' && *s <= '9') { scale /= 10; v += (*s++ - '0') * scale; } }
	if (*s == 'e' || *s == 'E') { s++; INT e = AtoI(s); while (e > 0) { v *= 10; e--; } while (e < 0) { v /= 10; e++; } }
	return (float)(neg ? -v : v);
}

// Growable UTF-16 text buffer used for log lines and trace output.
struct TextBuf
{
	TCHAR* data = 0; INT len = 0, cap = 0;
	void Reserve(INT n) { if (n + 1 > cap) { cap = (n + 1) * 2 + 64; data = (TCHAR*)MemRealloc(data, cap * 2); } }
	TextBuf& Add(const TCHAR* s, INT n = -1) { if (!s) s = L"(null)"; if (n < 0) n = StrLen(s); Reserve(len + n); memcpy(data + len, s, n * 2); len += n; data[len] = 0; return *this; }
	TextBuf& AddChar(TCHAR c) { Reserve(len + 1); data[len++] = c; data[len] = 0; return *this; }
	TextBuf& AddInt(SQWORD v)
	{
		TCHAR tmp[24]; INT i = 23; tmp[i] = 0; bool neg = v < 0; unsigned long long u = neg ? -v : v;
		do { tmp[--i] = (TCHAR)('0' + u % 10); u /= 10; } while (u);
		if (neg) tmp[--i] = '-';
		return Add(tmp + i);
	}
	TextBuf& AddFloat(double v, INT decimals = 3)
	{
		if (v != v) return Add(L"nan");
		if (v < 0) { AddChar('-'); v = -v; }
		double scale = 1; for (INT i = 0; i < decimals; i++) scale *= 10;
		unsigned long long whole = (unsigned long long)v;
		unsigned long long frac = (unsigned long long)((v - (double)whole) * scale + 0.5);
		if (frac >= (unsigned long long)scale) { whole++; frac -= (unsigned long long)scale; }
		AddInt((SQWORD)whole);
		if (decimals) { AddChar('.'); TCHAR tmp[16]; for (INT i = decimals - 1; i >= 0; i--) { tmp[i] = (TCHAR)('0' + frac % 10); frac /= 10; } tmp[decimals] = 0; Add(tmp); }
		return *this;
	}
	TextBuf& AddHex(DWORD v) { TCHAR tmp[9]; for (INT i = 7; i >= 0; i--) { tmp[i] = L"0123456789abcdef"[v & 15]; v >>= 4; } tmp[8] = 0; return Add(tmp); }
	void Clear() { len = 0; if (data) data[0] = 0; }
};

// Plain byte sink that writes UTF-8 to a Win32 handle.
struct Utf8File
{
	HANDLE h = INVALID_HANDLE;
	bool Open(const TCHAR* path) { h = CreateFileW(path, 0x40000000, 1, 0, 2, 0x80, 0); return h != INVALID_HANDLE; }
	void Write(const TCHAR* s, INT n)
	{
		if (h == INVALID_HANDLE) return;
		BYTE buf[2048]; INT o = 0;
		for (INT i = 0; i < n; i++)
		{
			DWORD c = s[i];
			if (o > 2040) { DWORD w; WriteFile(h, buf, o, &w, 0); o = 0; }
			if (c < 0x80) buf[o++] = (BYTE)c;
			else if (c < 0x800) { buf[o++] = (BYTE)(0xC0 | (c >> 6)); buf[o++] = (BYTE)(0x80 | (c & 63)); }
			else { buf[o++] = (BYTE)(0xE0 | (c >> 12)); buf[o++] = (BYTE)(0x80 | ((c >> 6) & 63)); buf[o++] = (BYTE)(0x80 | (c & 63)); }
		}
		if (o) { DWORD w; WriteFile(h, buf, o, &w, 0); }
	}
};

static Utf8File LogFile, Console;

static void Print(const TCHAR* s, INT n = -1)
{
	if (n < 0) n = StrLen(s);
	LogFile.Write(s, n);
	Console.Write(s, n);
}

// ---------------------------------------------------------------------------------------------
// Engine ABI: arrays and strings use the engine allocator (GMalloc), which is ours.

struct FArray { void* Data; INT ArrayNum; INT ArrayMax; };
struct FString : FArray {};

static void FStringSet(FString& s, const TCHAR* v, INT n = -1)
{
	if (n < 0) n = StrLen(v);
	MemFree(s.Data);
	if (n == 0) { s.Data = 0; s.ArrayNum = s.ArrayMax = 0; return; }
	s.Data = MemAlloc((n + 1) * 2);
	memcpy(s.Data, v, n * 2);
	((TCHAR*)s.Data)[n] = 0;
	s.ArrayNum = s.ArrayMax = n + 1;
}

class FOutputDevice
{
public:
	virtual void Serialize(const TCHAR* V, INT Event) = 0;
#ifdef GAME_UE2
	virtual void Flush() {}
#endif
};

class FOutputDeviceError : public FOutputDevice
{
public:
	virtual void HandleError() = 0;
};

class FFeedbackContext : public FOutputDevice
{
public:
	virtual UBOOL YesNof(const TCHAR* Fmt, ...) = 0;
	virtual void BeginSlowTask(const TCHAR* Task, UBOOL StatusWindow, UBOOL Cancelable) = 0;
	virtual void EndSlowTask() = 0;
	virtual UBOOL StatusUpdatef(INT Numerator, INT Denominator, const TCHAR* Fmt, ...) = 0;
	virtual void SetContext(void* Supplier) = 0;
#ifdef GAME_UE2
	virtual void MapCheck_Show() {}
	virtual void MapCheck_ShowConditionally() {}
	virtual void MapCheck_Hide() {}
	virtual void MapCheck_Clear() {}
	virtual void MapCheck_Add(INT Type, void* Actor, const TCHAR* Message) {}
#endif
};

class FMalloc
{
public:
	virtual void* Malloc(DWORD Count, const TCHAR* Tag) = 0;
	virtual void* Realloc(void* Original, DWORD Count, const TCHAR* Tag) = 0;
	virtual void Free(void* Original) = 0;
#ifndef GAME_UE2
	virtual INT MemSize(void* Original) = 0;
	virtual void SetTag(const TCHAR* Tag) = 0;
	virtual const TCHAR* GetTag() = 0;
#endif
	virtual void DumpAllocs() = 0;
	virtual void HeapCheck() = 0;
	virtual void Init() = 0;
	virtual void Exit() = 0;
#ifdef GAME_UE2
	virtual void DumpMemory() {}
#endif
};

class FFileManager
{
public:
#ifdef GAME_UE2
	virtual void Init(UBOOL Startup) = 0;
#endif
	virtual void* CreateFileReader(const TCHAR* Filename, DWORD ReadFlags, FOutputDevice* Error) = 0;
	virtual void* CreateFileWriter(const TCHAR* Filename, DWORD WriteFlags, FOutputDevice* Error) = 0;
	virtual INT FileSize(const TCHAR* Filename) = 0;
	virtual UBOOL Delete(const TCHAR* Filename, UBOOL RequireExists, UBOOL EvenReadOnly) = 0;
	virtual UBOOL Copy(const TCHAR* Dest, const TCHAR* Src, UBOOL Replace, UBOOL EvenIfReadOnly, UBOOL Attributes, void* Progress) = 0;
	virtual UBOOL Move(const TCHAR* Dest, const TCHAR* Src, UBOOL Replace, UBOOL EvenIfReadOnly, UBOOL Attributes) = 0;
	virtual SQWORD GetGlobalTime(const TCHAR* Filename) = 0;
	virtual UBOOL SetGlobalTime(const TCHAR* Filename) = 0;
	virtual UBOOL MakeDirectory(const TCHAR* Path, UBOOL Tree) = 0;
	virtual UBOOL DeleteDirectory(const TCHAR* Path, UBOOL RequireExists, UBOOL Tree) = 0;
	virtual FArray FindFiles(const TCHAR* Filename, UBOOL Files, UBOOL Directories) = 0;
	virtual UBOOL SetDefaultDirectory(const TCHAR* Filename) = 0;
	virtual FString GetDefaultDirectory() = 0;
#ifndef GAME_UE2
	virtual void Init(UBOOL Startup) = 0;
#endif
};

// MSVC lays out overloads in reverse declaration order, so the FString& GetString is declared
// second to land in slot 3 and the buffer version in slot 4, matching the DLL call sites.
class FConfigCache
{
public:
	virtual UBOOL GetBool(const TCHAR* Section, const TCHAR* Key, UBOOL& Value, const TCHAR* Filename) = 0;
	virtual UBOOL GetInt(const TCHAR* Section, const TCHAR* Key, INT& Value, const TCHAR* Filename) = 0;
	virtual UBOOL GetFloat(const TCHAR* Section, const TCHAR* Key, float& Value, const TCHAR* Filename) = 0;
	virtual UBOOL GetString(const TCHAR* Section, const TCHAR* Key, TCHAR* Value, INT Size, const TCHAR* Filename) = 0;
	virtual UBOOL GetString(const TCHAR* Section, const TCHAR* Key, FString& Str, const TCHAR* Filename) = 0;
	virtual const TCHAR* GetStr(const TCHAR* Section, const TCHAR* Key, const TCHAR* Filename) = 0;
	virtual UBOOL GetSection(const TCHAR* Section, TCHAR* Value, INT Size, const TCHAR* Filename) = 0;
	virtual void* GetSectionPrivate(const TCHAR* Section, UBOOL Force, UBOOL Const, const TCHAR* Filename) = 0;
	virtual void EmptySection(const TCHAR* Section, const TCHAR* Filename) = 0;
	virtual void SetBool(const TCHAR* Section, const TCHAR* Key, UBOOL Value, const TCHAR* Filename) = 0;
	virtual void SetInt(const TCHAR* Section, const TCHAR* Key, INT Value, const TCHAR* Filename) = 0;
	virtual void SetFloat(const TCHAR* Section, const TCHAR* Key, float Value, const TCHAR* Filename) = 0;
	virtual void SetString(const TCHAR* Section, const TCHAR* Key, const TCHAR* Value, const TCHAR* Filename) = 0;
	virtual void Flush(UBOOL Read, const TCHAR* Filename) = 0;
	virtual void UnloadFile(const TCHAR* Filename) = 0;
#ifdef GAME_UE2
	virtual void Detach(const TCHAR* Filename) {}
#endif
	virtual void Init(const TCHAR* InSystem, const TCHAR* InUser, UBOOL RequireConfig) = 0;
	virtual void Exit() = 0;
	virtual void Dump(FOutputDevice& Ar) = 0;
	virtual ~FConfigCache() {}
};

// ---------------------------------------------------------------------------------------------
// Imports from the original DLLs (resolved by mangled name; no import libraries).

typedef const TCHAR* (__cdecl* SafeStringFn)(INT);
static SafeStringFn FNameSafeString;
static INT* GIsRequestingExitPtr;

static void* Need(HMODULE m, const char* name)
{
	void* p = GetProcAddress(m, name);
	if (!p)
	{
		TextBuf b; b.Add(L"reflaunch: missing export ");
		for (const char* c = name; *c; c++) b.AddChar((TCHAR)*c);
		b.Add(L"\n");
		Print(b.data, b.len);
		ExitProcess(3);
	}
	return p;
}

// ---------------------------------------------------------------------------------------------
// Output devices

static void LogLine(const TCHAR* tag, const TCHAR* v)
{
	TextBuf b;
	b.Add(tag).Add(L": ").Add(v).Add(L"\n");
	Print(b.data, b.len);
}

static const TCHAR* EventName(INT Event)
{
	return FNameSafeString ? FNameSafeString(Event) : L"Log";
}

class LogDevice : public FOutputDevice
{
public:
	void Serialize(const TCHAR* V, INT Event) override { LogLine(EventName(Event), V); }
};

class ErrorDevice : public FOutputDeviceError
{
public:
	void Serialize(const TCHAR* V, INT Event) override
	{
		LogLine(L"Critical", V);
		ExitProcess(1);
	}
	void HandleError() override {}
};

class WarnDevice : public FFeedbackContext
{
public:
	void Serialize(const TCHAR* V, INT Event) override { LogLine(EventName(Event), V); }
	UBOOL YesNof(const TCHAR* Fmt, ...) override { LogLine(L"YesNo(auto-yes)", Fmt); return 1; }
	void BeginSlowTask(const TCHAR*, UBOOL, UBOOL) override {}
	void EndSlowTask() override {}
	UBOOL StatusUpdatef(INT, INT, const TCHAR*, ...) override { return 1; }
	void SetContext(void*) override {}
};

class HeapMalloc : public FMalloc
{
	const TCHAR* tag = L"";
public:
	void* Malloc(DWORD Count, const TCHAR*) override { return MemAlloc(Count); }
	void* Realloc(void* Original, DWORD Count, const TCHAR*) override { return MemRealloc(Original, Count); }
	void Free(void* Original) override { MemFree(Original); }
#ifndef GAME_UE2
	INT MemSize(void* Original) override { return Original ? (INT)HeapSize(Heap, 0, Original) : 0; }
	void SetTag(const TCHAR* Tag) override { tag = Tag; }
	const TCHAR* GetTag() override { return tag; }
#endif
	void DumpAllocs() override {}
	void HeapCheck() override {}
	void Init() override {}
	void Exit() override {}
};

// ---------------------------------------------------------------------------------------------
// File manager. Readers reuse the engine's own FBufferReader over a whole-file buffer; writes are
// refused so the reference run can never modify the original game data.

// FArchive's size and virtual slots, from Core's FArchive constructor and exported vtable. UE2 adds
// fields and the AtStopper/SetStopper virtuals before Seek, and drops StreamAr.
#ifdef GAME_UE2
static const INT ArchiveSize = 0x40, ArSlotSeek = 15, ArSlotFlush = 19, ArSlotClose = 20, ArSlotCount = 22;
#else
static const INT ArchiveSize = 0x30, ArSlotSeek = 13, ArSlotFlush = 18, ArSlotClose = 19, ArSlotCount = 21;
#endif
static const INT ArSlotTell = 10, ArSlotTotalSize = 11;

struct OwnedBufferReader
{
	BYTE reader[ArchiveSize + 8];
	FArray bytes;
};

typedef void* (__fastcall* BufferReaderCtorFn)(void* self, void* edx, const FArray* bytes);
static BufferReaderCtorFn BufferReaderCtor;
static void** BufferReaderVTable;
static void* ReaderVTable[64];

static void* __fastcall ReaderDeletingDtor(void* self, void*, DWORD flags)
{
	OwnedBufferReader* r = (OwnedBufferReader*)self;
	MemFree(r->bytes.Data);
	r->bytes.Data = 0;
	if (flags & 1) MemFree(self);
	return self;
}

// File writer: an FArchive built with Core's own constructor, with the I/O slots replaced.
// Field offsets come from FArchive's constructor: ArIsSaving at 0x14, ArIsPersistent at 0x1c.
struct FileWriterArchive
{
	BYTE archive[ArchiveSize];
	HANDLE file;
	INT pos;
	INT size;
};
typedef void* (__fastcall* ArchiveCtorFn)(void* self, void*);
static ArchiveCtorFn ArchiveCtor;
static void** ArchiveVTable;
static void* WriterVTable[64];

static void* __fastcall WriterDeletingDtor(void* self, void*, DWORD flags)
{
	FileWriterArchive* w = (FileWriterArchive*)self;
	if (w->file != INVALID_HANDLE) { CloseHandle(w->file); w->file = INVALID_HANDLE; }
	if (flags & 1) MemFree(self);
	return self;
}
static bool TraceWriter;
static void TraceWriterOp(const TCHAR* op, INT a, INT b)
{
	if (!TraceWriter) return;
	TextBuf t; t.Add(op).AddChar(' ').AddInt(a).AddChar(' ').AddInt(b);
	LogLine(L"Writer", t.data); MemFree(t.data);
}
static void __fastcall WriterSerialize(void* self, void*, void* data, INT length)
{
	TraceWriterOp(L"serialize", ((FileWriterArchive*)self)->pos, length);
	FileWriterArchive* w = (FileWriterArchive*)self;
	DWORD written = 0;
	if (length > 0) WriteFile(w->file, data, (DWORD)length, &written, 0);
	w->pos += length;
	if (w->pos > w->size) w->size = w->pos;
}
static INT __fastcall WriterTell(void* self, void*) { TraceWriterOp(L"tell", ((FileWriterArchive*)self)->pos, 0); return ((FileWriterArchive*)self)->pos; }
static INT __fastcall WriterTotalSize(void* self, void*) { TraceWriterOp(L"totalsize", ((FileWriterArchive*)self)->size, 0); return ((FileWriterArchive*)self)->size; }
static void __fastcall WriterSeek(void* self, void*, INT pos)
{
	FileWriterArchive* w = (FileWriterArchive*)self;
	TraceWriterOp(L"seek", w->pos, pos);
	SetFilePointer(w->file, pos, 0, 0);
	w->pos = pos;
}
static void __fastcall WriterFlush(void*, void*) {}
static void WriteArchiveString(void* ar, const TCHAR* text)
{
	INT n = StrLen(text);
	WriterSerialize(ar, 0, &n, 4);
	WriterSerialize(ar, 0, (void*)text, n * 2);
}
static UBOOL __fastcall WriterClose(void* self, void*)
{
	FileWriterArchive* w = (FileWriterArchive*)self;
	if (w->file != INVALID_HANDLE) { CloseHandle(w->file); w->file = INVALID_HANDLE; }
	return 1;
}

// HP2's own file archives (in the encrypted retail Game.exe) can store names and object references,
// which its persistent-actor files rely on; Core's FArchive base ignores both. These store a name
// as a length-prefixed UTF-16 string and an object as its full path name, resolved on load.
typedef const TCHAR* (__fastcall* NameStrFn)(void* name, void*);
typedef void* (__fastcall* NameCtorFn)(void* name, void*, const TCHAR* str, INT findType);
typedef const TCHAR* (__fastcall* PathNameFn)(void* obj, void*, void* stopOuter, TCHAR* str);
typedef void* (__cdecl* FindObjectFn)(void* cls, void* outer, const TCHAR* name, UBOOL exact);
static NameStrFn NameToString;
static NameCtorFn NameFromString;
static PathNameFn ObjectPathName;
static FindObjectFn FindObjectByPath;

static void WriteArchiveString(void* ar, const TCHAR* text);
static void* __fastcall WriterSerializeName(void* self, void*, void* name)
{
	WriteArchiveString(self, NameToString(name, 0));
	return self;
}
static void* __fastcall WriterSerializeObject(void* self, void*, void** obj)
{
	WriteArchiveString(self, *obj ? ObjectPathName(*obj, 0, 0, 0) : L"");
	return self;
}

static bool TraceFiles;
typedef void (__fastcall* ArSerializeFn)(void* self, void*, void* data, INT length);
typedef void (__fastcall* ArSeekFn)(void* self, void*, INT pos);
static ArSerializeFn OrigReaderSerialize;
static ArSeekFn OrigReaderSeek;
static bool TraceReader;
static void __fastcall TracedReaderSerialize(void* self, void*, void* data, INT length)
{
	OwnedBufferReader* r = (OwnedBufferReader*)self;
	INT pos = *(INT*)(r->reader + ArchiveSize + 4);
	if (TraceReader && r->bytes.ArrayNum < 200000)
	{
		TextBuf t; t.Add(L"pos ").AddInt(pos).Add(L" len ").AddInt(length).Add(L" size ").AddInt(r->bytes.ArrayNum);
		LogLine(L"Reader", t.data); MemFree(t.data);
	}
	OrigReaderSerialize(self, 0, data, length);
}
static void ReadArchiveString(void* ar, TCHAR* out, INT cap)
{
	INT n = 0;
	((ArSerializeFn)(*(void***)ar)[1])(ar, 0, &n, 4);
	INT i = 0;
	for (; i < n; i++)
	{
		TCHAR ch = 0;
		((ArSerializeFn)(*(void***)ar)[1])(ar, 0, &ch, 2);
		if (i < cap - 1) out[i] = ch;
	}
	out[i < cap ? i : cap - 1] = 0;
}
static void* __fastcall ReaderSerializeName(void* self, void*, void* name)
{
	TCHAR text[1024];
	ReadArchiveString(self, text, 1024);
	NameFromString(name, 0, text, 1);
	return self;
}
static void* __fastcall ReaderSerializeObject(void* self, void*, void** obj)
{
	TCHAR text[1024];
	ReadArchiveString(self, text, 1024);
	*obj = text[0] ? FindObjectByPath(0, 0, text, 0) : 0;
	return self;
}

static void __fastcall TracedReaderSeek(void* self, void*, INT pos)
{
	OwnedBufferReader* r = (OwnedBufferReader*)self;
	if (TraceReader && r->bytes.ArrayNum < 200000)
	{
		TextBuf t; t.Add(L"seek ").AddInt(pos).Add(L" size ").AddInt(r->bytes.ArrayNum);
		LogLine(L"Reader", t.data); MemFree(t.data);
	}
	OrigReaderSeek(self, 0, pos);
}

class WinFileManager : public FFileManager
{
public:
	void* CreateFileReader(const TCHAR* Filename, DWORD, FOutputDevice*) override
	{
		if (TraceFiles) LogLine(L"RefFileRead", Filename);
		HANDLE h = CreateFileW(Filename, 0x80000000, 1, 0, 3, 0x80, 0);
		if (h == INVALID_HANDLE) return 0;
		DWORD size = GetFileSize(h, 0);
		OwnedBufferReader* r = (OwnedBufferReader*)MemAlloc(sizeof(OwnedBufferReader));
		memset(r, 0, sizeof(*r));
		r->bytes.Data = MemAlloc(size);
		r->bytes.ArrayNum = r->bytes.ArrayMax = (INT)size;
		DWORD got = 0;
		ReadFile(h, r->bytes.Data, size, &got, 0);
		CloseHandle(h);
		BufferReaderCtor(r->reader, 0, &r->bytes);
		// FBufferReader marks itself transactional; a file reader is persistent instead (ArIsTrans
		// at 0x18, ArIsPersistent at 0x1c), which changes how object references serialize.
		*(INT*)(r->reader + 0x18) = 0;
		*(INT*)(r->reader + 0x1c) = 1;
		*(void***)r->reader = ReaderVTable;
		return r;
	}
	void* CreateFileWriter(const TCHAR* Filename, DWORD WriteFlags, FOutputDevice*) override
	{
		bool append = (WriteFlags & 0x10) != 0; // FILEWRITE_Append (0x08 is FILEWRITE_Unbuffered)
		HANDLE h = CreateFileW(Filename, 0x40000000, 1, 0, append ? 4 : 2, 0x80, 0);
		if (h == INVALID_HANDLE) { LogLine(L"RefWriteRefused", Filename); return 0; }
		FileWriterArchive* w = (FileWriterArchive*)MemAlloc(sizeof(FileWriterArchive));
		memset(w, 0, sizeof(*w));
		ArchiveCtor(w->archive, 0);
		*(INT*)(w->archive + 0x14) = 1;
		*(INT*)(w->archive + 0x1c) = 1;
		*(void***)w->archive = WriterVTable;
		w->file = h;
		if (append) w->pos = w->size = (INT)SetFilePointer(h, 0, 0, 2);
		return w;
	}
	INT FileSize(const TCHAR* Filename) override
	{
		if (TraceFiles) LogLine(L"RefFileSize", Filename);
		HANDLE h = CreateFileW(Filename, 0x80000000, 1, 0, 3, 0x80, 0);
		if (h == INVALID_HANDLE) return -1;
		DWORD size = GetFileSize(h, 0);
		CloseHandle(h);
		return size == INVALID_FILE_SIZE ? -1 : (INT)size;
	}
	UBOOL Delete(const TCHAR* Filename, UBOOL RequireExists, UBOOL) override
	{
		UBOOL ok = DeleteFileW(Filename);
		return ok || !RequireExists;
	}
	UBOOL Copy(const TCHAR* Dest, const TCHAR* Src, UBOOL Replace, UBOOL, UBOOL, void*) override
	{
		if (!Replace && GetFileAttributesW(Dest) != 0xFFFFFFFF) return 0;
		return CopyFileW(Src, Dest, 0);
	}
	UBOOL Move(const TCHAR* Dest, const TCHAR* Src, UBOOL Replace, UBOOL, UBOOL) override
	{
		if (GetFileAttributesW(Dest) != 0xFFFFFFFF)
		{
			if (!Replace) return 0;
			DeleteFileW(Dest);
		}
		return MoveFileW(Src, Dest);
	}
	SQWORD GetGlobalTime(const TCHAR*) override { return 0; }
	UBOOL SetGlobalTime(const TCHAR*) override { return 0; }
	UBOOL MakeDirectory(const TCHAR* Path, UBOOL Tree) override
	{
		if (Tree)
		{
			TCHAR partial[512];
			INT n = StrLen(Path);
			for (INT i = 0; i < n && i < 511; i++)
			{
				partial[i] = Path[i];
				if ((Path[i] == '\\' || Path[i] == '/') && i > 2) { partial[i] = 0; CreateDirectoryW(partial, 0); partial[i] = Path[i]; }
			}
		}
		CreateDirectoryW(Path, 0);
		return 1;
	}
	UBOOL DeleteDirectory(const TCHAR*, UBOOL, UBOOL) override { return 0; }
	FArray FindFiles(const TCHAR* Filename, UBOOL Files, UBOOL Directories) override
	{
		if (TraceFiles) LogLine(L"RefFindFiles", Filename);
		FArray result = { 0, 0, 0 };
		BYTE findData[600];
		HANDLE h = FindFirstFileW(Filename, findData);
		if (h == INVALID_HANDLE) return result;
		do
		{
			DWORD attrs = *(DWORD*)findData;
			const TCHAR* name = (const TCHAR*)(findData + 44);
			bool isDir = (attrs & 0x10) != 0;
			if ((isDir && !Directories) || (!isDir && !Files)) continue;
			if (isDir && (StrIEq(name, L".") || StrIEq(name, L".."))) continue;
			if (result.ArrayNum == result.ArrayMax)
			{
				result.ArrayMax = result.ArrayMax * 2 + 16;
				result.Data = MemRealloc(result.Data, result.ArrayMax * sizeof(FString));
			}
			FString* s = (FString*)result.Data + result.ArrayNum++;
			s->Data = 0; s->ArrayNum = s->ArrayMax = 0;
			FStringSet(*s, name);
		} while (FindNextFileW(h, findData));
		FindClose(h);
		return result;
	}
	UBOOL SetDefaultDirectory(const TCHAR* Filename) override { return SetCurrentDirectoryW(Filename); }
	FString GetDefaultDirectory() override
	{
		TCHAR buf[1024];
		GetCurrentDirectoryW(1024, buf);
		FString s; s.Data = 0; s.ArrayNum = s.ArrayMax = 0;
		FStringSet(s, buf);
		return s;
	}
	void Init(UBOOL) override {}
};

// ---------------------------------------------------------------------------------------------
// Config cache: case-insensitive, multi-key INI store. Writes stay in memory.

struct IniPair { TCHAR* key; TCHAR* value; };
struct IniSection { TCHAR* name; IniPair* pairs; INT count, cap; void* privateMap; };
struct IniFile { TCHAR* name; IniSection* sections; INT count, cap; bool dirty; };

// TMultiMap<FString,FString> as laid out by the engine: TArray<TPair>, INT* Hash, INT HashCount,
// TPair = { INT HashNext; FString Key; FString Value; }. A single hash bucket chains every pair
// (newest first, as TMap::Add links them), so lookups work without the engine's string hash.
struct MapPair { INT HashNext; FString Key; FString Value; };
struct MultiMap { FArray Pairs; INT* Hash; INT HashCount; };

static TextBuf StrBuf[8];
static bool TraceConfig;
static INT StrBufNext;

class IniConfig : public FConfigCache
{
	IniFile* files = 0; INT fileCount = 0, fileCap = 0;
	TCHAR* systemIni = 0;
	TCHAR* userIni = 0;

	static TCHAR* Trim(TCHAR* s, INT& len)
	{
		while (len && (*s == ' ' || *s == '\t')) { s++; len--; }
		while (len && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r')) len--;
		return s;
	}

	static IniSection* AddSection(IniFile* f, const TCHAR* name, INT len)
	{
		if (f->count == f->cap) { f->cap = f->cap * 2 + 16; f->sections = (IniSection*)MemRealloc(f->sections, f->cap * sizeof(IniSection)); }
		IniSection* s = &f->sections[f->count++];
		s->name = StrDup(name, len); s->pairs = 0; s->count = s->cap = 0; s->privateMap = 0;
		return s;
	}

	static void AddPair(IniSection* s, const TCHAR* key, INT klen, const TCHAR* value, INT vlen)
	{
		if (s->count == s->cap) { s->cap = s->cap * 2 + 16; s->pairs = (IniPair*)MemRealloc(s->pairs, s->cap * sizeof(IniPair)); }
		s->pairs[s->count].key = StrDup(key, klen);
		s->pairs[s->count].value = StrDup(value, vlen);
		s->count++;
	}

	static void Parse(IniFile* f, TCHAR* text, INT len)
	{
		IniSection* cur = 0;
		INT i = 0;
		while (i < len)
		{
			INT start = i;
			while (i < len && text[i] != '\n') i++;
			INT llen = i - start;
			TCHAR* line = Trim(text + start, llen);
			i++;
			if (!llen || line[0] == ';') continue;
			if (line[0] == '[')
			{
				INT e = 1; while (e < llen && line[e] != ']') e++;
				cur = 0;
				for (INT k = 0; k < f->count; k++)
					if (StrLen(f->sections[k].name) == e - 1 && StrIEqN(f->sections[k].name, line + 1, e - 1)) cur = &f->sections[k];
				if (!cur) cur = AddSection(f, line + 1, e - 1);
				continue;
			}
			if (!cur) continue;
			INT eq = 0; while (eq < llen && line[eq] != '=') eq++;
			if (eq == llen) continue;
			INT klen = eq; TCHAR* key = Trim(line, klen);
			INT vlen = llen - eq - 1; TCHAR* value = line + eq + 1;
#ifdef GAME_UE2
			// UE2 drops the quotes round a value: HP3's cutscenes build class names from
			// ProjectActionString="HGame.HPACTION_", and fail with them left in.
			if (vlen >= 2 && value[0] == '"' && value[vlen - 1] == '"') { value++; vlen -= 2; }
#endif
			AddPair(cur, key, klen, value, vlen);
		}
	}

	IniFile* Find(const TCHAR* Filename)
	{
		if (!Filename || StrIEq(Filename, L"System")) Filename = systemIni;
		else if (StrIEq(Filename, L"User")) Filename = userIni;
		for (INT i = 0; i < fileCount; i++)
			if (StrIEq(files[i].name, Filename)) return &files[i];
		if (fileCount == fileCap) { fileCap = fileCap * 2 + 16; files = (IniFile*)MemRealloc(files, fileCap * sizeof(IniFile)); }
		IniFile* f = &files[fileCount++];
		f->name = StrDup(Filename); f->sections = 0; f->count = f->cap = 0; f->dirty = false;
		HANDLE h = CreateFileW(Filename, 0x80000000, 1, 0, 3, 0x80, 0);
		if (h == INVALID_HANDLE) return f;
		DWORD size = GetFileSize(h, 0);
		BYTE* raw = (BYTE*)MemAlloc(size + 2);
		DWORD got = 0; ReadFile(h, raw, size, &got, 0); CloseHandle(h);
		TCHAR* text; INT len;
		if (got >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) { text = (TCHAR*)(raw + 2); len = (got - 2) / 2; Parse(f, text, len); }
		else
		{
			text = (TCHAR*)MemAlloc((got + 1) * 2);
			for (DWORD k = 0; k < got; k++) text[k] = raw[k];
			Parse(f, text, got);
			MemFree(text);
		}
		MemFree(raw);
		return f;
	}

	IniSection* FindSection(const TCHAR* Section, const TCHAR* Filename, bool create)
	{
		IniFile* f = Find(Filename);
		for (INT i = 0; i < f->count; i++)
			if (StrIEq(f->sections[i].name, Section)) return &f->sections[i];
		return create ? AddSection(f, Section, StrLen(Section)) : 0;
	}

	const TCHAR* Lookup(const TCHAR* Section, const TCHAR* Key, const TCHAR* Filename)
	{
		IniSection* s = FindSection(Section, Filename, false);
		if (s)
			for (INT i = 0; i < s->count; i++)
				if (StrIEq(s->pairs[i].key, Key)) return s->pairs[i].value;
		if (TraceConfig)
		{
			TextBuf b; b.Add(Filename ? Filename : systemIni).Add(L" [").Add(Section).Add(L"] ").Add(Key);
			LogLine(L"RefConfigMiss", b.data);
			MemFree(b.data);
		}
		return 0;
	}

public:
	UBOOL GetBool(const TCHAR* Section, const TCHAR* Key, UBOOL& Value, const TCHAR* Filename) override
	{
		const TCHAR* v = Lookup(Section, Key, Filename);
		if (!v) return 0;
		Value = StrIEq(v, L"True") || StrIEq(v, L"Yes") || StrIEq(v, L"On") || StrIEq(v, L"1");
		return 1;
	}
	UBOOL GetInt(const TCHAR* Section, const TCHAR* Key, INT& Value, const TCHAR* Filename) override
	{
		const TCHAR* v = Lookup(Section, Key, Filename);
		if (!v) return 0;
		Value = AtoI(v);
		return 1;
	}
	UBOOL GetFloat(const TCHAR* Section, const TCHAR* Key, float& Value, const TCHAR* Filename) override
	{
		const TCHAR* v = Lookup(Section, Key, Filename);
		if (!v) return 0;
		Value = AtoF(v);
		return 1;
	}
	UBOOL GetString(const TCHAR* Section, const TCHAR* Key, TCHAR* Value, INT Size, const TCHAR* Filename) override
	{
		const TCHAR* v = Lookup(Section, Key, Filename);
		if (Size > 0) Value[0] = 0;
		if (!v) return 0;
		StrCopyN(Value, v, Size);
		return 1;
	}
	UBOOL GetString(const TCHAR* Section, const TCHAR* Key, FString& Str, const TCHAR* Filename) override
	{
		const TCHAR* v = Lookup(Section, Key, Filename);
		FStringSet(Str, v ? v : L"");
		return v != 0;
	}
	const TCHAR* GetStr(const TCHAR* Section, const TCHAR* Key, const TCHAR* Filename) override
	{
		TextBuf& b = StrBuf[StrBufNext++ & 7];
		b.Clear();
		const TCHAR* v = Lookup(Section, Key, Filename);
		b.Add(v ? v : L"");
		return b.data;
	}
	UBOOL GetSection(const TCHAR* Section, TCHAR* Value, INT Size, const TCHAR* Filename) override
	{
		IniSection* s = FindSection(Section, Filename, false);
		if (Size > 1) { Value[0] = Value[1] = 0; }
		if (!s) return 0;
		INT o = 0;
		for (INT i = 0; i < s->count; i++)
		{
			INT kl = StrLen(s->pairs[i].key), vl = StrLen(s->pairs[i].value);
			if (o + kl + vl + 3 > Size) break;
			memcpy(Value + o, s->pairs[i].key, kl * 2); o += kl;
			Value[o++] = '=';
			memcpy(Value + o, s->pairs[i].value, vl * 2); o += vl;
			Value[o++] = 0;
		}
		Value[o] = 0;
		return 1;
	}
	void* GetSectionPrivate(const TCHAR* Section, UBOOL Force, UBOOL, const TCHAR* Filename) override
	{
		IniSection* s = FindSection(Section, Filename, Force != 0);
		if (!s) return 0;
		if (!s->privateMap)
		{
			MultiMap* m = (MultiMap*)MemAlloc(sizeof(MultiMap));
			m->Pairs.ArrayNum = m->Pairs.ArrayMax = s->count;
			m->Pairs.Data = s->count ? MemAlloc(s->count * sizeof(MapPair)) : 0;
			m->HashCount = 1;
			m->Hash = (INT*)MemAlloc(sizeof(INT));
			m->Hash[0] = s->count - 1;
			for (INT i = 0; i < s->count; i++)
			{
				MapPair* p = (MapPair*)m->Pairs.Data + i;
				memset(p, 0, sizeof(*p));
				p->HashNext = i - 1;
				FStringSet(p->Key, s->pairs[i].key);
				FStringSet(p->Value, s->pairs[i].value);
			}
			s->privateMap = m;
		}
		return s->privateMap;
	}
	void EmptySection(const TCHAR* Section, const TCHAR* Filename) override
	{
		IniSection* s = FindSection(Section, Filename, false);
		if (s) { s->count = 0; Find(Filename)->dirty = true; }
	}
	void SetBool(const TCHAR* Section, const TCHAR* Key, UBOOL Value, const TCHAR* Filename) override { SetString(Section, Key, Value ? L"True" : L"False", Filename); }
	void SetInt(const TCHAR* Section, const TCHAR* Key, INT Value, const TCHAR* Filename) override { TextBuf b; b.AddInt(Value); SetString(Section, Key, b.data, Filename); MemFree(b.data); }
	void SetFloat(const TCHAR* Section, const TCHAR* Key, float Value, const TCHAR* Filename) override { TextBuf b; b.AddFloat(Value, 6); SetString(Section, Key, b.data, Filename); MemFree(b.data); }
	void SetString(const TCHAR* Section, const TCHAR* Key, const TCHAR* Value, const TCHAR* Filename) override
	{
		IniSection* s = FindSection(Section, Filename, true);
		IniFile* f = Find(Filename);
		for (INT i = 0; i < s->count; i++)
			if (StrIEq(s->pairs[i].key, Key))
			{
				if (!StrIEq(s->pairs[i].value, Value) || StrLen(s->pairs[i].value) != StrLen(Value)) { MemFree(s->pairs[i].value); s->pairs[i].value = StrDup(Value); f->dirty = true; }
				return;
			}
		AddPair(s, Key, StrLen(Key), Value, StrLen(Value));
		f->dirty = true;
	}

	// Sections handed out through GetSectionPrivate may have been edited in place by the engine
	// (config arrays); their contents become the section's pairs again before writing.
	static void SyncPrivateMap(IniSection* s)
	{
		MultiMap* m = (MultiMap*)s->privateMap;
		if (!m) return;
		s->count = 0;
		for (INT i = 0; i < m->Pairs.ArrayNum; i++)
		{
			MapPair* p = (MapPair*)m->Pairs.Data + i;
			const TCHAR* k = p->Key.Data ? (const TCHAR*)p->Key.Data : L"";
			const TCHAR* v = p->Value.Data ? (const TCHAR*)p->Value.Data : L"";
			AddPair(s, k, StrLen(k), v, StrLen(v));
		}
	}

	static void WriteFileText(IniFile* f)
	{
		TextBuf text;
		for (INT i = 0; i < f->count; i++)
		{
			IniSection* s = &f->sections[i];
			SyncPrivateMap(s);
			text.AddChar('[').Add(s->name).Add(L"]\r\n");
			for (INT j = 0; j < s->count; j++) text.Add(s->pairs[j].key).AddChar('=').Add(s->pairs[j].value).Add(L"\r\n");
			text.Add(L"\r\n");
		}
		HANDLE h = CreateFileW(f->name, 0x40000000, 0, 0, 2, 0x80, 0);
		if (h == INVALID_HANDLE) return;
		BYTE* bytes = (BYTE*)MemAlloc(text.len + 1);
		for (INT i = 0; i < text.len; i++) bytes[i] = text.data[i] < 256 ? (BYTE)text.data[i] : '?';
		DWORD written = 0;
		WriteFile(h, bytes, (DWORD)text.len, &written, 0);
		CloseHandle(h);
		MemFree(bytes);
		MemFree(text.data);
		f->dirty = false;
	}

	void Flush(UBOOL, const TCHAR* Filename) override
	{
		IniFile* only = Filename ? Find(Filename) : 0;
		for (INT i = 0; i < fileCount; i++)
		{
			IniFile* f = &files[i];
			bool hasPrivate = false;
			for (INT j = 0; j < f->count; j++) hasPrivate |= f->sections[j].privateMap != 0;
			if ((only && f != only) || !(f->dirty || hasPrivate)) continue;
			// Only the live configuration (My Documents) is written; the shipped defaults stay untouched.
			if (!StrIEq(f->name, systemIni) && !StrIEq(f->name, userIni)) continue;
			WriteFileText(f);
		}
	}
	void UnloadFile(const TCHAR*) override {}
	void Init(const TCHAR* InSystem, const TCHAR* InUser, UBOOL) override
	{
		systemIni = StrDup(InSystem);
		userIni = StrDup(InUser ? InUser : L"");
		if (TraceConfig) { LogLine(L"RefConfigInit", InSystem); LogLine(L"RefConfigInitUser", userIni); }
	}
	void Exit() override { Flush(0, 0); }
	void Dump(FOutputDevice&) override {}
	~IniConfig() override {}
	static void operator delete(void* p) { MemFree(p); }
};

static FConfigCache* __cdecl ConfigFactory()
{
	return new (MemAlloc(sizeof(IniConfig))) IniConfig();
}

// ---------------------------------------------------------------------------------------------
// Command line

static const TCHAR* CmdLine;

static bool ParseValue(const TCHAR* name, TCHAR* out, INT size)
{
	INT n = StrLen(name);
	for (const TCHAR* p = CmdLine; *p; p++)
	{
		if ((p == CmdLine || p[-1] == ' ' || p[-1] == '-') && StrIEqN(p, name, n))
		{
			p += n;
			INT i = 0;
			while (*p && *p != ' ' && i < size - 1) out[i++] = *p++;
			out[i] = 0;
			return true;
		}
	}
	return false;
}

static bool EnvValue(const TCHAR* name, TCHAR* out, INT size)
{
	return GetEnvironmentVariableW(name, out, size) > 0;
}

typedef void* (__cdecl* StaticClassFn)();

#include "reftrace.h"
#include "refinput.h"
#include "refbridge.h"

typedef void (__cdecl* AppInitFn)(const TCHAR*, const TCHAR*, FMalloc*, FOutputDevice*, FOutputDeviceError*, FFeedbackContext*, FFileManager*, FConfigCache* (__cdecl*)(), UBOOL);
typedef void* (__cdecl* StaticLoadClassFn)(void* BaseClass, void* Outer, const TCHAR* Name, const TCHAR* Filename, DWORD Flags, void* Sandbox);
#ifdef GAME_UE2
typedef void* (__cdecl* StaticConstructObjectFn)(void* Class, void* Outer, INT Name, DWORD Flags, void* Template, FOutputDevice* Error, void* SubobjectRoot);
static const char* StaticConstructObjectName = "?StaticConstructObject@UObject@@SAPAV1@PAVUClass@@PAV1@VFName@@K1PAVFOutputDevice@@1@Z";
#else
typedef void* (__cdecl* StaticConstructObjectFn)(void* Class, void* Outer, INT Name, DWORD Flags, void* Template, FOutputDevice* Error);
static const char* StaticConstructObjectName = "?StaticConstructObject@UObject@@SAPAV1@PAVUClass@@PAV1@VFName@@K1PAVFOutputDevice@@@Z";
#endif
typedef void (__cdecl* VoidFn)();
typedef const TCHAR* (__cdecl* StrFn)();

typedef UBOOL (__fastcall* EngineExecFn)(void* self, void*, const TCHAR* cmd, FOutputDevice* out);
// UGameEngine's virtual slots, and where its FExec subobject sits (MSVC passes that as this to
// Exec); UE2 has five more UObject virtuals.
#ifdef GAME_UE2
static const INT EngineSlotTick = 27, EngineSlotInit = 28, EngineSlotMaxTickRate = 42, EngineExecOffset = 0x2c;
#else
static const INT EngineSlotTick = 22, EngineSlotInit = 26, EngineSlotMaxTickRate = 37, EngineExecOffset = 0x28;
#endif
static EngineExecFn EngineExec;

// REFLAUNCH_EXEC=frame:command;frame:command  runs console commands through UGameEngine::Exec.
static RefBridge* ScriptBridge;
static HMODULE ScriptCore;

static void RunScriptedExec(void* engine, INT frame, FOutputDevice* out)
{
	static TCHAR script[2048];
	static INT loaded = 0;
	if (!loaded) loaded = EnvValue(L"REFLAUNCH_EXEC", script, 2048) ? 1 : -1;
	if (loaded < 0 || !EngineExec) return;
	const TCHAR* p = script;
	while (*p)
	{
		const TCHAR* end = p; while (*end && *end != ';') end++;
		const TCHAR* colon = p; while (colon < end && *colon != ':') colon++;
		if (AtoI(p) == frame && colon < end)
		{
			TCHAR cmd[512]; INT n = (INT)(end - colon - 1); if (n > 511) n = 511;
			memcpy(cmd, colon + 1, n * 2); cmd[n] = 0;
			LogLine(L"reflaunch: exec", cmd);
			if (StrIEqN(cmd, L"!trigger ", 9) && ScriptBridge) { ScriptBridge->TriggerAll(ScriptCore, cmd + 9); p = *end ? end + 1 : end; continue; }
			EngineExec((BYTE*)engine + EngineExecOffset, 0, cmd, out);
		}
		p = *end ? end + 1 : end;
	}
}

typedef void (__fastcall* EngineInitFn)(void* self, void*);
typedef void (__fastcall* EngineTickFn)(void* self, void*, float delta);
typedef float (__fastcall* EngineMaxTickFn)(void* self, void*);

static HeapMalloc Malloc;
static LogDevice Log;
static ErrorDevice Error;
static WarnDevice Warn;
static WinFileManager FileManager;

extern "C" void __cdecl start()
{
	Heap = GetProcessHeap();
	new (&Malloc) HeapMalloc();
	new (&Log) LogDevice();
	new (&Error) ErrorDevice();
	new (&Warn) WarnDevice();
	new (&FileManager) WinFileManager();
	Console.h = GetStdHandle((DWORD)-11);
	CmdLine = GetCommandLineW();

	TCHAR path[512];
	if (ParseValue(L"reflog=", path, 512) || EnvValue(L"REFLAUNCH_LOG", path, 512)) LogFile.Open(path);

	TraceConfig = EnvValue(L"REFLAUNCH_TRACECONFIG", path, 512);
	TraceFiles = EnvValue(L"REFLAUNCH_TRACEFILES", path, 512);
	TraceWriter = EnvValue(L"REFLAUNCH_TRACE_WRITER", path, 512);
	HMODULE core = LoadLibraryW(L"Core.dll");
	if (!core) { Print(L"reflaunch: cannot load Core.dll\n"); ExitProcess(2); }
	bool coreOnly = EnvValue(L"REFLAUNCH_CORE_ONLY", path, 512);
	HMODULE engine = coreOnly ? 0 : LoadLibraryW(L"Engine.dll");
	bool noWindow = EnvValue(L"REFLAUNCH_NO_WINDOW", path, 512);
	HMODULE window = coreOnly || noWindow ? 0 : LoadLibraryW(L"Window.dll");
	if (!coreOnly && (!engine || (!window && !noWindow))) { Print(L"reflaunch: cannot load Engine.dll/Window.dll\n"); ExitProcess(2); }

	FNameSafeString = (SafeStringFn)Need(core, "?SafeString@FName@@SAPBGW4EName@@@Z");
	BufferReaderCtor = (BufferReaderCtorFn)Need(core, "??0FBufferReader@@QAE@ABV?$TArray@E@@@Z");
	BufferReaderVTable = (void**)Need(core, "??_7FBufferReader@@6B@");
	for (INT i = 0; i < 64; i++) ReaderVTable[i] = BufferReaderVTable[i];
	ReaderVTable[0] = (void*)&ReaderDeletingDtor;
	NameToString = (NameStrFn)Need(core, "??DFName@@QBEPBGXZ");
	NameFromString = (NameCtorFn)Need(core, "??0FName@@QAE@PBGW4EFindName@@@Z");
	ObjectPathName = (PathNameFn)Need(core, "?GetPathName@UObject@@QBEPBGPAV1@PAG@Z");
	FindObjectByPath = (FindObjectFn)Need(core, "?StaticFindObject@UObject@@SAPAV1@PAVUClass@@PAV1@PBGH@Z");
	ReaderVTable[6] = (void*)&ReaderSerializeObject;
	ReaderVTable[7] = (void*)&ReaderSerializeName;
	TraceReader = EnvValue(L"REFLAUNCH_TRACE_READER", path, 512);
	if (TraceReader)
	{
		OrigReaderSerialize = (ArSerializeFn)ReaderVTable[1]; ReaderVTable[1] = (void*)&TracedReaderSerialize;
		OrigReaderSeek = (ArSeekFn)ReaderVTable[ArSlotSeek]; ReaderVTable[ArSlotSeek] = (void*)&TracedReaderSeek;
	}
	ArchiveCtor = (ArchiveCtorFn)Need(core, "??0FArchive@@QAE@XZ");
	ArchiveVTable = (void**)Need(core, "??_7FArchive@@6B@");
	for (INT i = 0; i < ArSlotCount; i++) WriterVTable[i] = ArchiveVTable[i];
	WriterVTable[0] = (void*)&WriterDeletingDtor;
	WriterVTable[1] = (void*)&WriterSerialize;
	WriterVTable[ArSlotTell] = (void*)&WriterTell;
	WriterVTable[ArSlotTotalSize] = (void*)&WriterTotalSize;
	WriterVTable[ArSlotSeek] = (void*)&WriterSeek;
	WriterVTable[ArSlotFlush] = (void*)&WriterFlush;
	WriterVTable[ArSlotClose] = (void*)&WriterClose;
	WriterVTable[6] = (void*)&WriterSerializeObject;
	WriterVTable[7] = (void*)&WriterSerializeName;

	static TCHAR GPackage[64];
	StrCopyN(GPackage, ((StrFn)Need(core, "?appPackage@@YAPBGXZ"))(), 64);

	AppInitFn appInit = (AppInitFn)Need(core, "?appInit@@YAXPBG0PAVFMalloc@@PAVFOutputDevice@@PAVFOutputDeviceError@@PAVFFeedbackContext@@PAVFFileManager@@P6APAVFConfigCache@@XZH@Z");
	// HP2's appInit skips the program name itself, so it gets the whole command line.
	// Like the retail launcher: with no arguments, continue from save slot 0 if it exists, else
	// start a new game.
	{
		const TCHAR* args = CmdLine;
		if (*args == '"') { args++; while (*args && *args != '"') args++; if (*args) args++; }
		else { while (*args && *args != ' ') args++; }
		while (*args == ' ') args++;
#ifdef GAME_NEW_MAP
		if (!*args && !EnvValue(L"REFLAUNCH_NO_DEFAULT_MAP", path, 512))
		{
			bool haveSave = GetFileAttributesW(GAME_CONTINUE_SAVE) != 0xFFFFFFFF;
			TextBuf full; full.Add(CmdLine).Add(L" ").Add(haveSave ? L"-LOADGAME=0" : GAME_NEW_MAP).Add(L" ");
			CmdLine = full.data;
		}
#endif
	}
#ifdef GAME_INI_ARGS
	// This engine looks for its config next to the executable; it lives in My Documents instead.
	{
		TextBuf full; full.Add(CmdLine).Add(GAME_INI_ARGS);
		CmdLine = full.data;
	}
#endif
	appInit(GPackage, CmdLine, &Malloc, &Log, &Error, &Warn, &FileManager, &ConfigFactory, 1);

	if (coreOnly) { Print(L"reflaunch: appInit returned (core-only run)\n"); ExitProcess(0); }

	*(INT*)Need(core, "?GIsStarted@@3HA") = 1;
	*(INT*)Need(core, "?GIsServer@@3HA") = 1;
	*(INT*)Need(core, "?GIsClient@@3HA") = 1;
	*(INT*)Need(core, "?GIsEditor@@3HA") = 0;
	*(INT*)Need(core, "?GIsScriptable@@3HA") = 1;
#ifdef GAME_LAZY_LOAD
	// Like the retail launcher: lazy arrays load on demand. HP1 relies on it to stream sounds from
	// their packages (Galaxy unloads a sound's data and reads it back through FSoundData::Buffer).
	*(INT*)Need(core, "?GLazyLoad@@3HA") = 1;
#else
	*(INT*)Need(core, "?GLazyLoad@@3HA") = 0;
#endif
	GIsRequestingExitPtr = (INT*)Need(core, "?GIsRequestingExit@@3HA");
	INT* GIsRunning = (INT*)Need(core, "?GIsRunning@@3HA");

	if (window)
	{
		*(void**)Need(window, "?hInstanceWindow@@3PAUHINSTANCE__@@A") = GetModuleHandleW(0);
		((VoidFn)Need(window, "?InitWindowing@@YAXXZ"))();
	}

	StaticClassFn gameEngineClass = (StaticClassFn)Need(engine, "?StaticClass@UGameEngine@@SAPAVUClass@@XZ");
	StaticLoadClassFn staticLoadClass = (StaticLoadClassFn)Need(core, "?StaticLoadClass@UObject@@SAPAVUClass@@PAV2@PAV1@PBG2KPAVUPackageMap@@@Z");
	StaticConstructObjectFn construct = (StaticConstructObjectFn)Need(core, StaticConstructObjectName);
	StaticClassFn transient = (StaticClassFn)Need(core, "?GetTransientPackage@UObject@@SAPAVUPackage@@XZ");

	void* engineClass = staticLoadClass(gameEngineClass(), 0, L"ini:Engine.Engine.GameEngine", 0, 1, 0);
#ifdef GAME_UE2
	void* gameEngine = construct(engineClass, transient(), 0, 0, 0, &Error, 0);
#else
	void* gameEngine = construct(engineClass, transient(), 0, 0, 0, &Error);
#endif
	void** vt = *(void***)gameEngine;
	Print(L"reflaunch: engine constructed, calling Init\n");
	((EngineInitFn)vt[EngineSlotInit])(gameEngine, 0);
	Print(L"reflaunch: engine initialised\n");

	EngineExec = (EngineExecFn)GetProcAddress(engine, "?Exec@UGameEngine@@UAEHPBGAAVFOutputDevice@@@Z");

	RefTrace trace;
	trace.Init(core, engine);
	RefBridge bridge;
	ScriptBridge = &bridge;
	bridge.Init(core, engine);
	ScriptCore = core;

	TCHAR value[64];
	float fixedStep = 0;
	if (ParseValue(L"fixedstep=", value, 64) || EnvValue(L"REFLAUNCH_FIXEDSTEP", value, 64)) fixedStep = AtoF(value);
	INT maxFrames = 0;
	if (ParseValue(L"maxframes=", value, 64) || EnvValue(L"REFLAUNCH_MAXFRAMES", value, 64)) maxFrames = AtoI(value);

	SQWORD freq, last, now;
	QueryPerformanceFrequency(&freq);
	QueryPerformanceCounter(&last);
	*GIsRunning = 1;
	INT frame = 0;
	BYTE msg[48];
	while (*GIsRunning && !*GIsRequestingExitPtr)
	{
		QueryPerformanceCounter(&now);
		float delta = fixedStep > 0 ? fixedStep : (float)((double)(now - last) / (double)freq);
		last = now;
		FeedScriptedInput(frame + 1);
		RunScriptedExec(gameEngine, frame + 1, &Log);
		((EngineTickFn)vt[EngineSlotTick])(gameEngine, 0, delta);
		trace.AfterTick(frame, delta);
		bridge.AfterTick(frame);
		frame++;
		if (maxFrames && frame >= maxFrames) break;

		while (PeekMessageW(msg, 0, 0, 0, 1))
		{
			if (*(unsigned*)(msg + 4) == 0x0012) *GIsRequestingExitPtr = 1;
			TranslateMessage(msg);
			DispatchMessageW(msg);
		}

		if (fixedStep <= 0)
		{
			float maxRate = ((EngineMaxTickFn)vt[EngineSlotMaxTickRate])(gameEngine, 0);
			if (maxRate > 0)
			{
				QueryPerformanceCounter(&now);
				double elapsed = (double)(now - last) / (double)freq;
				double wait = 1.0 / maxRate - elapsed;
				if (wait > 0) Sleep((DWORD)(wait * 1000));
			}
		}
	}
	*GIsRunning = 0;
	trace.Finish();
	Print(L"reflaunch: exiting\n");
	((VoidFn)Need(core, "?appPreExit@@YAXXZ"))();
	ExitProcess(0);
}
