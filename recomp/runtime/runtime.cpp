// Host runtime for statically recompiled 32-bit Windows modules (see recomp/x86recomp.py).
//
// Guest code runs on an emulated register file over a flat 4 GB guest address space. Modules are
// loaded at the addresses they were recompiled for; their imports resolve either to other
// recompiled modules or to the host implementations of Win32 / MSVCRT functions below.

#include "x86rt.h"
#include "game.h"

// The game being played (chosen at startup when several are built in) and its settings.
static const GameInfo* Game;
#define GAME_TITLE (Game->title)
#define GAME_EXE (Game->exe)
#define GAME_CONFIG_DIR (Game->configDir)
#define GAME_INI (Game->ini)
#define GAME_KEY_FORWARD (Game->keys.forward)
#define GAME_KEY_BACK (Game->keys.back)
#define GAME_KEY_LEFT (Game->keys.left)
#define GAME_KEY_RIGHT (Game->keys.right)
#define GAME_KEY_JUMP (Game->keys.jump)
#define GAME_KEY_CAST (Game->keys.cast)
#define GAME_KEY_POTION (Game->keys.potion)
#define GAME_KEY_MAP (Game->keys.map)
#define GAME_KEY_MENU (Game->keys.menu)
#define GAME_KEY_SKIP (Game->keys.skip)
#define GAME_MENU_W (Game->menuW)
#define GAME_MENU_H (Game->menuH)
#define GAME_MENU_SCALE (Game->menuScale)
#define GAME_SKIP_IN_PLAY (Game->skipInPlay)

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstdarg>
#include <ctime>
#include <string>
#include <vector>
#include <map>
#include <unordered_map>
#include <functional>
#include <utility>
#include <algorithm>
#include <set>
#include <deque>
#include <atomic>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <dirent.h>
#include <fnmatch.h>
#include <pthread.h>
#ifdef __APPLE__
#include <TargetConditionals.h>
#endif
#include <thread>
#include <mutex>
#include <condition_variable>

uint8_t* M;

// ---------------------------------------------------------------------------------------------
// Guest address space layout

static const uint32_t StackBase = 0x00100000, StackSize = 0x01000000;
static const uint32_t TebAddr = 0x7FFD0000;
static const uint32_t HeapStart = 0x20000000, HeapEnd = 0x7F000000;
static const uint32_t ShimBase = 0xF0000000;
static const uint32_t ReturnToHost = 0xFFFFFFF0;

[[noreturn]] static void fatal(const char* fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fprintf(stderr, "recomp: ");
	vfprintf(stderr, fmt, ap);
	fprintf(stderr, "\n");
	va_end(ap);
	fflush(stderr);
	_exit(70);
}

// ---------------------------------------------------------------------------------------------
// Guest heap: segregated free lists for small blocks, first-fit list for large ones.

struct GuestHeap
{
	uint32_t next = HeapStart;
	std::map<uint32_t, uint32_t> sizes; // block -> usable size
	std::unordered_map<uint32_t, std::vector<uint32_t>> freeBySize;

	static uint32_t Round(uint32_t n) { if (n < 16) return 16; if (n <= 4096) return (n + 15) & ~15u; return (n + 4095) & ~4095u; }

	uint32_t Alloc(uint32_t n)
	{
		uint32_t size = Round(n);
		auto& list = freeBySize[size];
		uint32_t p;
		if (!list.empty()) { p = list.back(); list.pop_back(); }
		else
		{
			if (size >= 4096) next = (next + 4095) & ~4095u;
			p = next;
			next += size;
			if (next > HeapEnd) fatal("guest heap exhausted");
		}
		sizes[p] = size;
		memset(M + p, 0, size);
		return p;
	}
	void Free(uint32_t p)
	{
		if (!p) return;
		auto it = sizes.find(p);
		if (it == sizes.end()) { fprintf(stderr, "recomp: free of unknown block %08x\n", p); return; }
		freeBySize[it->second].push_back(p);
		sizes.erase(it);
	}
	uint32_t Size(uint32_t p) { auto it = sizes.find(p); return it == sizes.end() ? 0 : it->second; }
	uint32_t Realloc(uint32_t p, uint32_t n)
	{
		if (!p) return Alloc(n);
		if (!n) { Free(p); return 0; }
		uint32_t old = Size(p);
		if (n <= old) return p;
		uint32_t q = Alloc(n);
		memcpy(M + q, M + p, old);
		Free(p);
		return q;
	}
} Heap;

// ---------------------------------------------------------------------------------------------
// Dispatch

static std::unordered_map<uint32_t, GuestFn> Functions;
static std::unordered_map<uint32_t, std::string> ShimNames;

// Indirect calls (virtual functions, the script VM's native table) go through a direct-mapped
// cache in front of the function map.
struct DispatchSlot { uint32_t addr; GuestFn fn; };
static DispatchSlot DispatchCache[1 << 16];

static std::vector<const CopiedCode*> CopiedCodes;

// A call into code a module copied out of itself (Galaxy.dll's mixers): recognise which copy it is
// by the bytes every copy has, and run its recompiled version with operands read from the live copy.
// Checked on every call, since a module may build a different copy in the same place later.
static bool RunCopiedCode(CPU* c, uint32_t target)
{
	for (const CopiedCode* cc : CopiedCodes)
	{
		uint32_t start = target - cc->entry;
		bool match = true;
		for (uint32_t i = 0; i < cc->size && match; i++)
			if (cc->mask[i] && M[(uint32_t)(start + i)] != cc->bytes[i]) match = false;
		if (!match) continue;
		auto it = Functions.find(cc->base + cc->entry);
		if (it == Functions.end()) return false;
		*cc->copybase = start;
		it->second(c);
		return true;
	}
	return false;
}

// Debugging aid: RECOMP_TRACE_CALL=addr,... logs the stack arguments and result of indirect calls
// to those guest addresses.
static std::set<uint32_t> TracedCalls = [] {
	std::set<uint32_t> out;
	if (const char* list = getenv("RECOMP_TRACE_CALL"))
		for (const char* p = list; *p;) { char* end; out.insert((uint32_t)strtoul(p, &end, 16)); p = *end ? end + 1 : end; }
	return out;
}();

static void TraceCall(CPU* c, uint32_t target, GuestFn fn)
{
	uint32_t sp = c->r[4].e;
	fprintf(stderr, "call %08x(", target);
	for (uint32_t i = 1; i <= 9; i++) fprintf(stderr, "%08x%s", R32(sp + 4 * i), i < 9 ? ", " : "");
	fprintf(stderr, ") ecx=%08x esp=%08x", c->r[1].e, sp);
	// RECOMP_TRACE_CALL_DUMP=arg0 dumps 16 bytes at the first argument after the call; =ecx+<hex> or
	// =arg0+<hex> dumps 48 bytes of that object; =ebp+<hex> dumps 16 bytes of the caller's frame.
	static const char* dump = getenv("RECOMP_TRACE_CALL_DUMP");
	uint32_t at = R32(sp + 4), n = 16;
	if (dump && !strncmp(dump, "ecx+", 4)) { at = c->r[1].e + (uint32_t)strtoul(dump + 4, nullptr, 16); n = 48; }
	if (dump && !strncmp(dump, "arg0+", 5)) { at = R32(sp + 4) + (uint32_t)strtoul(dump + 5, nullptr, 16); n = 48; }
	if (dump && !strncmp(dump, "ebp+", 4)) { at = c->r[5].e + (uint32_t)strtoul(dump + 4, nullptr, 16); n = 16; }
	fn(c);
	fprintf(stderr, " -> %08x", c->r[0].e);
	if (dump) { fprintf(stderr, " ["); for (uint32_t i = 0; i < n; i++) fprintf(stderr, "%02x%s", M[(uint32_t)(at + i)], i % 4 == 3 ? " " : ""); fprintf(stderr, "]"); }
	fprintf(stderr, "\n");
}

// Debugging aid: RECOMP_WATCH=<hex address> reports, at the next dispatched call, every change to
// the 32-bit value there, with the call being made.
static uint32_t WatchAddr = [] { const char* w = getenv("RECOMP_WATCH"); return w ? (uint32_t)strtoul(w, nullptr, 16) : 0u; }();
static void CheckWatch(CPU* c, uint32_t target)
{
	static uint32_t last = 0;
	uint32_t v = R32(WatchAddr);
	if (v != last) fprintf(stderr, "watch: [%08x] %08x -> %08x before call %08x (return %08x)\n", WatchAddr, last, v, target, R32(c->r[4].e));
	last = v;
}

extern "C" void dispatch(CPU* c, uint32_t target)
{
	if (WatchAddr) CheckWatch(c, target);
	if (!TracedCalls.empty() && TracedCalls.count(target))
	{
		auto it = Functions.find(target);
		if (it != Functions.end()) { TraceCall(c, target, it->second); return; }
	}
	DispatchSlot& slot = DispatchCache[(target >> 1) & 0xFFFF];
	if (slot.addr == target && slot.fn) { slot.fn(c); return; }
	auto it = Functions.find(target);
	if (it != Functions.end() && it->second) { slot.addr = target; slot.fn = it->second; }
	if (it == Functions.end() && RunCopiedCode(c, target)) return;
	if (it == Functions.end())
		fatal("no code at %08x (called from around %08x; ecx=%08x vtable=%08x)", target, R32(c->r[4].e), c->r[1].e, c->r[1].e ? R32(c->r[1].e) : 0);
	it->second(c);
}

extern "C" void x86_trap(CPU* c, uint32_t addr) { fatal("trap at %08x", addr); }
extern "C" void x86_unhandled(CPU* c, uint32_t addr, const char* text) { fatal("unhandled instruction at %08x: %s", addr, text); }
extern "C" void x86_cpuid(CPU* c)
{
	uint32_t leaf = c->r[0].e;
	if (leaf == 0) { c->r[0].e = 1; c->r[3].e = 0x756E6547; c->r[2].e = 0x49656E69; c->r[1].e = 0x6C65746E; }
	else { c->r[0].e = 0x0686; c->r[3].e = 0; c->r[1].e = 0; c->r[2].e = (1 << 0) | (1 << 4) | (1 << 15); } // FPU, TSC, CMOV: no MMX/SSE
}
static uint32_t GuiFrameCount = 0;  // presented frames

// The time the game sees, in nanoseconds (rdtsc runs at 1 GHz, matching GSecondsPerCycle). Headless
// fixed-step runs (tests) use a clock that advances one step per presented frame, so timing in the
// game (splash screens, console ticks) is the same on every run whatever the host's speed.
static uint64_t GuestNanos()
{
	static const double step = [] {
		const char* s = getenv("REFLAUNCH_FIXEDSTEP");
		return getenv("RECOMP_HEADLESS") && s ? atof(s) : 0.0; }();
	if (step > 0)
	{
		// Each query moves time on a microsecond within the frame. Startup, before the first frame,
		// isn't capped to one step: engines time loops against the clock there (UE2 measures the
		// CPU's speed over a fixed interval).
		static uint32_t frame = ~0u;
		static uint64_t frameStart = 0, now = 0;
		uint64_t stepNs = (uint64_t)(step * 1e9);
		if (GuiFrameCount != frame) { frame = GuiFrameCount; frameStart = std::max(frameStart + stepNs, now + 1); now = frameStart; }
		now += 1000;
		if (GuiFrameCount != 0) now = std::min(now, frameStart + stepNs - 1);
		return now;
	}
#if defined(__aarch64__) && !defined(__ANDROID__)
	static const double scale = [] { uint64_t f; asm volatile("mrs %0, cntfrq_el0" : "=r"(f)); return 1e9 / (double)f; }();
	uint64_t ticks;
	asm volatile("mrs %0, cntvct_el0" : "=r"(ticks));
	return (uint64_t)((double)ticks * scale);
#else
	// Not only for x86 hosts: some phones' firmware leaves ARM's timer frequency register (cntfrq_el0)
	// at 0, as on the Exynos 7880 in the Galaxy A7 (2017); the kernel knows the real rate.
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

extern "C" void x86_rdtsc(CPU* c)
{
	uint64_t cycles = GuestNanos();
	c->r[0].e = (uint32_t)cycles;
	c->r[2].e = (uint32_t)(cycles >> 32);
}
extern "C" double RF80(uint32_t a)
{
	uint64_t mant; uint16_t se;
	memcpy(&mant, M + a, 8); memcpy(&se, M + a + 8, 2);
	int exp = se & 0x7FFF;
	if (!exp && !mant) return (se & 0x8000) ? -0.0 : 0.0;
	double v = ldexp((double)mant, exp - 16383 - 63);
	return (se & 0x8000) ? -v : v;
}
extern "C" void WF80(uint32_t a, double v)
{
	uint64_t mant = 0; uint16_t se = 0;
	if (v != 0)
	{
		int e; double f = frexp(fabs(v), &e);
		mant = (uint64_t)ldexp(f, 64);
		se = (uint16_t)((e - 1 + 16383) & 0x7FFF);
	}
	if (signbit(v)) se |= 0x8000;
	memcpy(M + a, &mant, 8); memcpy(M + a + 8, &se, 2);
}

// The CPU of the guest thread running on this host thread.
static thread_local CPU* MainCpu;

// Calls guest code from the host with stack arguments; returns eax.
static uint32_t CallGuest(uint32_t addr, std::initializer_list<uint32_t> args, uint32_t thisPtr = 0)
{
	CPU* c = MainCpu;
	uint32_t savedEsp = c->r[4].e;
	std::vector<uint32_t> v(args);
	for (auto it = v.rbegin(); it != v.rend(); ++it) PUSH32(c, *it);
	PUSH32(c, ReturnToHost);
	c->r[1].e = thisPtr ? thisPtr : c->r[1].e;
	dispatch(c, addr);
	c->r[4].e = savedEsp;
	return c->r[0].e;
}

// ---------------------------------------------------------------------------------------------
// Strings and paths

static std::u16string GuestW(uint32_t p) { std::u16string s; if (!p) return s; for (;; p += 2) { uint16_t ch = R16(p); if (!ch) break; s += (char16_t)ch; } return s; }
static std::string GuestA(uint32_t p) { std::string s; if (!p) return s; for (;; p++) { uint8_t ch = M[p]; if (!ch) break; s += (char)ch; } return s; }
static std::string Narrow(const std::u16string& w) { std::string s; for (char16_t ch : w) s += ch < 0x80 ? (char)ch : '?'; return s; }
static std::u16string Widen(const std::string& s) { std::u16string w; for (unsigned char ch : s) w += (char16_t)ch; return w; }
static uint32_t PutW(uint32_t dst, const std::u16string& s, uint32_t maxChars = 0xFFFFFFFF)
{
	uint32_t n = std::min<uint32_t>((uint32_t)s.size(), maxChars ? maxChars - 1 : 0);
	for (uint32_t i = 0; i < n; i++) W16(dst + 2 * i, s[i]);
	if (maxChars) W16(dst + 2 * n, 0);
	return n;
}
static uint32_t PutA(uint32_t dst, const std::string& s, uint32_t maxChars = 0xFFFFFFFF)
{
	uint32_t n = std::min<uint32_t>((uint32_t)s.size(), maxChars ? maxChars - 1 : 0);
	memcpy(M + dst, s.data(), n);
	if (maxChars) M[dst + n] = 0;
	return n;
}

static std::string GameRoot;   // host path of the game folder (contains System/)
static std::string SystemDir;  // host path of System/
static std::string DocsDir;    // host path standing in for "My Documents"

// Windows path -> host path. Paths may be relative to the guest current directory (System).
// Windows paths are case-insensitive and the game's own names don't match the files' case
// ("Cutscenes" is CUTSCENES/, "HPDialog.int" is hpdialog.int). Case-sensitive filesystems (iOS)
// need each missing component matched against its directory's entries. Game data is read-only, so
// its listings are cached; "My Documents" changes, so it is listed afresh.
static std::string Lower(std::string s);
static std::string MatchCase(const std::string& path)
{
	if (access(path.c_str(), F_OK) == 0) return path;
	static std::unordered_map<std::string, std::unordered_map<std::string, std::string>> cache;
	std::string out;
	size_t pos = 0;
	if (!path.empty() && path[0] == '/') { out = ""; pos = 1; }
	while (pos <= path.size())
	{
		size_t end = path.find('/', pos); if (end == std::string::npos) end = path.size();
		std::string part = path.substr(pos, end - pos);
		std::string dir = out.empty() ? (path[0] == '/' ? "/" : ".") : out;
		std::string next = (out.empty() && path[0] != '/') ? part : out + "/" + part;
		if (!part.empty() && part != "." && part != ".." && access(next.c_str(), F_OK) != 0)
		{
			bool cacheable = dir.rfind(DocsDir.substr(0, DocsDir.size() - 1), 0) != 0;
			auto it = cacheable ? cache.find(dir) : cache.end();
			std::unordered_map<std::string, std::string> fresh;
			const std::unordered_map<std::string, std::string>* names = it != cache.end() ? &it->second : nullptr;
			if (!names)
			{
				if (DIR* d = opendir(dir.c_str()))
				{
					while (dirent* e = readdir(d)) fresh[Lower(e->d_name)] = e->d_name;
					closedir(d);
				}
				names = cacheable ? &(cache[dir] = std::move(fresh)) : &fresh;
			}
			auto found = names->find(Lower(part));
			if (found == names->end()) return path;
			next = (out.empty() && path[0] != '/') ? found->second : out + "/" + found->second;
		}
		out = next;
		if (end == path.size()) break;
		pos = end + 1;
	}
	return out;
}

static std::string HostPath(std::string p)
{
	std::replace(p.begin(), p.end(), '\\', '/');
	if (p.size() >= 2 && p[1] == ':')
	{
		std::string rest = p.substr(2);
		auto pos = rest.find("/My Documents/");
		if (pos != std::string::npos) return MatchCase(DocsDir + rest.substr(pos + 13));
		return MatchCase(rest);
	}
	if (!p.empty() && p[0] == '/') return MatchCase(p);
	return MatchCase(SystemDir + "/" + p);
}
static std::string GuestPathFromHost(const std::string& host)
{
	std::string p = "Z:" + host;
	std::replace(p.begin(), p.end(), '/', '\\');
	return p;
}

// ---------------------------------------------------------------------------------------------
// Shims: each reads its arguments from the guest stack (esp+4...) and pops like the real ABI.

// KERNEL32 is all shims, not a loaded module; this handle lets GetProcAddress look shims up by name.
static const uint32_t Kernel32Handle = 0xEEE00000;

struct GameBridge { bool live, menu, cutscene; float mouseX, mouseY; uint32_t found, seq; int32_t yaw, pitch; float fov; bool gesture; float gestureX, gestureY, gestureScale; };
static GameBridge Bridge;

struct Shim { const char* dll; const char* name; int argBytes; bool cdecl_; std::function<uint32_t(CPU*, uint32_t)> fn; };
static std::vector<Shim> Shims;
static std::unordered_map<std::string, uint32_t> ShimAddr; // "dll!name" -> guest address

static uint32_t Arg(CPU* c, int i) { return R32(c->r[4].e + 4 + 4 * i); }
static double ArgF64(CPU* c, int i) { return RF64(c->r[4].e + 4 + 4 * i); }

static std::string Lower(std::string s) { for (auto& ch : s) ch = (char)tolower(ch); return s; }

static void AddShim(const char* dll, const char* name, int argBytes, bool cdecl_, std::function<uint32_t(CPU*, uint32_t)> fn)
{
	Shims.push_back({ dll, name, argBytes, cdecl_, fn });
}

static void RegisterShims();

// GuestFn has no context pointer, so shims are generated as distinct trampolines indexed by slot.
static const Shim* ShimSlots[4096];
static const int MaxShimSlots = 4096;
static uint32_t ShimSlotAddr[4096];
template <int N> static void ShimTrampoline(CPU* c)
{
	const Shim* s = ShimSlots[N];
	uint32_t r = s->fn(c, ShimSlotAddr[N]);
	c->r[0].e = r;
	c->r[4].e += 4 + (s->cdecl_ ? 0 : s->argBytes);
}
template <int... I> static GuestFn TrampolineAt(std::integer_sequence<int, I...>, int i) { static const GuestFn t[] = { &ShimTrampoline<I>... }; return t[i]; }
static GuestFn Trampoline(int i) { return TrampolineAt(std::make_integer_sequence<int, 4096>{}, i); }
static int ShimSlotCount = 0;

// Later Visual C++ runtimes export the same C functions as MSVCRT.
static std::string ImportDll(const std::string& dll)
{
	std::string d = Lower(dll);
	return d == "msvcr70.dll" || d == "msvcr71.dll" ? "msvcrt.dll" : d;
}

static uint32_t BindImport(const std::string& rawDll, const std::string& name)
{
	std::string dll = ImportDll(rawDll);
	std::string key = dll + "!" + name;
	auto it = ShimAddr.find(key);
	if (it != ShimAddr.end()) return it->second;
	uint32_t addr = ShimBase + 16 * (uint32_t)ShimAddr.size();
	ShimAddr[key] = addr;
	const Shim* shim = nullptr;
	for (auto it = Shims.rbegin(); it != Shims.rend(); ++it)
		if (Lower(it->dll) == Lower(dll) && name == it->name) { shim = &*it; break; }
	if (!shim)
	{
		Shims.push_back({ strdup(dll.c_str()), strdup(name.c_str()), 0, true, [key](CPU* c, uint32_t) -> uint32_t {
			fatal("unimplemented import %s (return address %08x)", key.c_str(), R32(c->r[4].e));
			return 0;
		} });
		shim = &Shims.back();
	}
	int slot = ShimSlotCount++;
	if (slot >= MaxShimSlots) fatal("too many imports");
	ShimSlots[slot] = new Shim(*shim);
	ShimSlotAddr[slot] = addr;
	Functions[addr] = Trampoline(slot);
	return addr;
}


// ---------------------------------------------------------------------------------------------
// MSVC C++ exceptions (x86 frame-based model). Throwing walks the guest fs:[0] registration chain;
// each C++ frame's handler stub is "mov eax, FuncInfo; jmp __CxxFrameHandler". The matching catch
// funclet runs on the current stack, then execution resumes at the continuation it returns, inside
// the recompiled function that owns the frame (via its EHLanding).

thread_local EHLanding* eh_top;

static uint32_t CurExceptionObject, CurThrowInfo;
static std::vector<std::pair<uint32_t, uint32_t>> ActiveCatches; // (registration, try block)

static uint32_t FrameFuncInfo(uint32_t reg)
{
	uint32_t handler = R32(reg + 4);
	if (handler >= ShimBase || M[handler] != 0xB8) return 0;
	uint32_t fi = R32(handler + 1);
	return (R32(fi) & 0xFFFFFFF0u) == 0x19930520u ? fi : 0;
}

static uint32_t CallFunclet(CPU* c, uint32_t addr, uint32_t ebp)
{
	uint32_t saved[8];
	for (int i = 0; i < 8; i++) saved[i] = c->r[i].e;
	c->r[5].e = ebp;
	CallGuest(addr, {});
	uint32_t result = c->r[0].e;
	for (int i = 1; i < 8; i++) c->r[i].e = saved[i];
	return result;
}

static void UnwindFrameToState(CPU* c, uint32_t reg, int32_t target)
{
	uint32_t fi = FrameFuncInfo(reg);
	if (!fi) return;
	uint32_t umap = R32(fi + 8);
	int32_t state = (int32_t)R32(reg + 8);
	while (state != target && state >= 0 && state < (int32_t)R32(fi + 4))
	{
		int32_t next = (int32_t)R32(umap + 8 * state);
		uint32_t action = R32(umap + 8 * state + 4);
		W32(reg + 8, (uint32_t)next);
		if (action) CallFunclet(c, action, reg + 0xC);
		state = next;
	}
	W32(reg + 8, (uint32_t)state);
}

static std::string TypeName(uint32_t td) { return td ? GuestA(td + 8) : std::string(); }

[[noreturn]] static void CxxThrow(CPU* c, uint32_t obj, uint32_t throwInfo)
{
	if (!obj && !throwInfo) { obj = CurExceptionObject; throwInfo = CurThrowInfo; }
	else { CurExceptionObject = obj; CurThrowInfo = throwInfo; }
	if (!throwInfo) fatal("rethrow with no active exception");

	uint32_t cta = R32(throwInfo + 12);
	uint32_t ntypes = R32(cta);
	std::vector<uint32_t> catchable(ntypes);
	std::vector<std::string> names(ntypes);
	for (uint32_t i = 0; i < ntypes; i++) { catchable[i] = R32(cta + 4 + 4 * i); names[i] = TypeName(R32(catchable[i] + 4)); }

	uint32_t fs0 = c->fsbase;
	for (uint32_t reg = R32(fs0); reg != 0xFFFFFFFFu && reg; reg = R32(reg))
	{
		uint32_t fi = FrameFuncInfo(reg);
		if (!fi) continue;
		int32_t state = (int32_t)R32(reg + 8);
		uint32_t ntry = R32(fi + 12), tbm = R32(fi + 16);
		for (uint32_t t = 0; t < ntry; t++)
		{
			uint32_t tb = tbm + 20 * t;
			int32_t tryLow = (int32_t)R32(tb), tryHigh = (int32_t)R32(tb + 4);
			if (state < tryLow || state > tryHigh) continue;
			if (std::find(ActiveCatches.begin(), ActiveCatches.end(), std::make_pair(reg, t)) != ActiveCatches.end()) continue;
			uint32_t ncatch = R32(tb + 12), handlers = R32(tb + 16);
			for (uint32_t h = 0; h < ncatch; h++)
			{
				uint32_t ht = handlers + 16 * h;
				uint32_t adjectives = R32(ht), ptype = R32(ht + 4), disp = R32(ht + 8), funclet = R32(ht + 12);
				int match = -1;
				if (!ptype || (adjectives & 0x40)) match = 0;
				else
					for (uint32_t i = 0; i < ntypes; i++)
						if (names[i] == TypeName(ptype)) { match = (int)i; break; }
				if (match < 0) continue;

				// Unwind every frame above this one, then this frame down to the try block.
				for (uint32_t r = R32(fs0); r != reg; r = R32(r)) UnwindFrameToState(c, r, -1);
				W32(fs0, reg);
				UnwindFrameToState(c, reg, tryLow);

				uint32_t ebp = reg + 0xC;
				if (disp && ptype && ntypes)
				{
					uint32_t ct = catchable[match];
					uint32_t dst = ebp + disp;
					if (adjectives & 8) W32(dst, obj);
					else
					{
						uint32_t size = R32(ct + 20), copy = R32(ct + 24);
						if (copy && !(R32(ct) & 1)) { uint32_t saved = c->r[1].e; CallGuest(copy, { obj }, dst); c->r[1].e = saved; }
						else memmove(M + dst, M + obj, size);
					}
				}

				ActiveCatches.push_back({ reg, t });
				struct PopCatch { ~PopCatch() { ActiveCatches.pop_back(); } } popCatch;
				uint32_t cont = CallFunclet(c, funclet, ebp);

				EHLanding* landing = eh_top;
				while (landing && landing->esp0 - 0x10 != reg) landing = landing->prev;
				if (!landing) fatal("no landing for exception frame %08x (continuation %08x)", reg, cont);
				W32(fs0, reg);
				c->r[5].e = ebp;
				c->r[4].e = R32(ebp - 0x10);
				throw GuestUnwind{ landing, cont };
			}
		}
	}
	std::string what = ntypes ? names[0] : "?";
	if (what == ".PAG") what += " \"" + Narrow(GuestW(R32(obj))) + "\"";
	fatal("unhandled C++ exception %s", what.c_str());
}

// A host function callable from guest code (COM methods, callbacks): stdcall with argBytes of
// stack arguments unless cdecl_. Returns its guest address.
static uint32_t HostFunction(const char* name, int argBytes, bool cdecl_, std::function<uint32_t(CPU*, uint32_t)> fn)
{
	static uint32_t next = 0xEE000000;
	uint32_t addr = next;
	next += 16;
	int slot = ShimSlotCount++;
	if (slot >= MaxShimSlots) fatal("too many host functions");
	ShimSlots[slot] = new Shim{ name, name, argBytes, cdecl_, fn };
	ShimSlotAddr[slot] = addr;
	Functions[addr] = Trampoline(slot);
	return addr;
}

// ---------------------------------------------------------------------------------------------
// Module loading

struct Module
{
	std::string name;
	uint32_t base = 0, size = 0, entry = 0;
	std::map<std::string, uint32_t> exports;
};
static std::vector<Module*> Modules;
static std::map<std::string, const GuestFunction*> RecompiledTables;
static std::map<std::string, unsigned> RecompiledCounts;
static std::map<std::string, uint32_t> RecompiledBases;

static Module* FindModule(std::string name)
{
	name = Lower(name);
	if (name.find('.') == std::string::npos) name += ".dll";
	for (auto* m : Modules) if (Lower(m->name) == name) return m;
	return nullptr;
}

static Module* LoadModule(const std::string& file, uint32_t base);

static uint32_t ResolveImport(const std::string& dll, const std::string& name)
{
	if (Module* m = FindModule(dll))
	{
		auto it = m->exports.find(name);
		if (it == m->exports.end()) fatal("%s has no export %s", dll.c_str(), name.c_str());
		return it->second;
	}
	std::string lower = Lower(dll);
	if (RecompiledTables.count(lower))
	{
		Module* m = LoadModule(MatchCase(SystemDir + "/" + dll), RecompiledBases[lower]);
		if (!m) fatal("cannot load %s (needed for %s)", dll.c_str(), name.c_str());
		auto it = m->exports.find(name);
		if (it == m->exports.end()) fatal("%s has no export %s", dll.c_str(), name.c_str());
		return it->second;
	}
	return BindImport(dll, name);
}

static void CallDllMain(Module* m);

static Module* LoadModule(const std::string& file, uint32_t base)
{
	FILE* f = fopen(file.c_str(), "rb");
	if (!f) return nullptr;
	std::vector<uint8_t> data;
	fseek(f, 0, SEEK_END); data.resize(ftell(f)); fseek(f, 0, SEEK_SET);
	fread(data.data(), 1, data.size(), f); fclose(f);
	auto u16 = [&](size_t o) { uint16_t v; memcpy(&v, &data[o], 2); return v; };
	auto u32 = [&](size_t o) { uint32_t v; memcpy(&v, &data[o], 4); return v; };
	uint32_t pe = u32(0x3C);
	uint16_t nsec = u16(pe + 6), optsize = u16(pe + 20);
	uint32_t opt = pe + 24;
	uint32_t prefBase = u32(opt + 28), size = u32(opt + 56), hdr = u32(opt + 60);
	auto* m = new Module();
	size_t slash = file.find_last_of('/');
	m->name = slash == std::string::npos ? file : file.substr(slash + 1);
	m->base = base ? base : prefBase;
	m->size = size;
	m->entry = u32(opt + 16) ? m->base + u32(opt + 16) : 0;
	Modules.push_back(m);
	memcpy(M + m->base, data.data(), hdr);
	for (int i = 0; i < nsec; i++)
	{
		uint32_t s = opt + optsize + i * 40;
		uint32_t vsize = u32(s + 8), va = u32(s + 12), rawsize = u32(s + 16), rawptr = u32(s + 20);
		uint32_t n = vsize ? std::min(vsize, rawsize) : rawsize;
		if (rawptr && n) memcpy(M + m->base + va, &data[rawptr], n);
	}
	auto dir = [&](int i) { return std::make_pair(u32(opt + 96 + 8 * i), u32(opt + 96 + 8 * i + 4)); };
	if (m->base != prefBase)
	{
		uint32_t delta = m->base - prefBase;
		auto [rva, sz] = dir(5);
		for (uint32_t p = rva; p < rva + sz;)
		{
			uint32_t page = R32(m->base + p), block = R32(m->base + p + 4);
			if (!block) break;
			for (uint32_t i = 0; i < (block - 8) / 2; i++)
			{
				uint16_t e = R16(m->base + p + 8 + 2 * i);
				if (e >> 12 == 3) { uint32_t a = m->base + page + (e & 0xFFF); W32(a, R32(a) + delta); }
			}
			p += block;
		}
	}
	{
		auto [rva, sz] = dir(0);
		if (rva)
		{
			uint32_t e = m->base + rva;
			uint32_t nfunc = R32(e + 20), nnames = R32(e + 24), funcs = R32(e + 28), names = R32(e + 32), ords = R32(e + 36);
			for (uint32_t i = 0; i < nnames; i++)
			{
				std::string name = GuestA(m->base + R32(m->base + names + 4 * i));
				uint16_t o = R16(m->base + ords + 2 * i);
				m->exports[name] = m->base + R32(m->base + funcs + 4 * o);
			}
		}
	}
	std::string lower = Lower(m->name);
	if (RecompiledTables.count(lower))
	{
		const GuestFunction* t = RecompiledTables[lower];
		for (unsigned i = 0; i < RecompiledCounts[lower]; i++) Functions[t[i].addr] = t[i].fn;
	}
	{
		auto [rva, sz] = dir(1);
		for (uint32_t p = m->base + rva; rva && R32(p + 12); p += 20)
		{
			std::string dll = GuestA(m->base + R32(p + 12));
			uint32_t ilt = R32(p), iat = R32(p + 16);
			uint32_t src = m->base + (ilt ? ilt : iat);
			for (uint32_t i = 0;; i++)
			{
				uint32_t e = R32(src + 4 * i);
				if (!e) break;
				std::string name = (e & 0x80000000) ? "#" + std::to_string(e & 0xFFFF) : GuestA(m->base + e + 2);
				W32(m->base + iat + 4 * i, ResolveImport(dll, name));
			}
		}
	}
	fprintf(stderr, "recomp: loaded %s at %08x\n", m->name.c_str(), m->base);
	if (!(u16(pe + 22) & 0x2000) || m->entry == 0) return m; // not a DLL: entry runs separately
	CallDllMain(m);
	return m;
}

static void CallDllMain(Module* m)
{
	if (!Functions.count(m->entry)) { fprintf(stderr, "recomp: %s entry not recompiled\n", m->name.c_str()); return; }
	uint32_t ok = CallGuest(m->entry, { m->base, 1, 0 });
	fprintf(stderr, "recomp: %s DllMain -> %u\n", m->name.c_str(), ok);
}

// ---------------------------------------------------------------------------------------------
// Win32 handles

struct HostFile { FILE* f = nullptr; };
static std::map<uint32_t, HostFile> Files;
struct FindState { std::vector<std::string> names; std::vector<bool> dirs; size_t pos = 0; };
static std::map<uint32_t, FindState> Finds;
static uint32_t NextHandle = 0x100;
static uint32_t LastError = 0;

static uint32_t CommandLineW, CommandLineA;

static void FillFindData(uint32_t p, const std::string& name, bool dir)
{
	memset(M + p, 0, 592);
	W32(p, dir ? 0x10 : 0x80);
	PutW(p + 44, Widen(name), 260);
}

static bool NextFindMatch(FindState& st, uint32_t out)
{
	if (st.pos >= st.names.size()) return false;
	FillFindData(out, st.names[st.pos], st.dirs[st.pos]);
	st.pos++;
	return true;
}

// ---------------------------------------------------------------------------------------------
// printf for guest varargs (MSVC semantics: in wide functions %s is wide, %S narrow)

static std::u16string FormatGuest(const std::u16string& fmt, uint32_t args, bool wide)
{
	std::u16string out;
	for (size_t i = 0; i < fmt.size(); i++)
	{
		char16_t ch = fmt[i];
		if (ch != '%') { out += ch; continue; }
		if (i + 1 < fmt.size() && fmt[i + 1] == '%') { out += '%'; i++; continue; }
		std::string spec = "%";
		size_t j = i + 1;
		while (j < fmt.size() && strchr("-+ #0", (char)fmt[j])) spec += (char)fmt[j++];
		auto num = [&]() { while (j < fmt.size()) { if (fmt[j] == '*') { spec += std::to_string((int32_t)R32(args)); args += 4; j++; } else if (fmt[j] >= '0' && fmt[j] <= '9') spec += (char)fmt[j++]; else break; } };
		num();
		if (j < fmt.size() && fmt[j] == '.') { spec += '.'; j++; num(); }
		bool isLong = false, isShort = false, is64 = false;
		while (j < fmt.size())
		{
			if (fmt[j] == 'l') { isLong = true; j++; }
			else if (fmt[j] == 'h') { isShort = true; j++; }
			else if (fmt[j] == 'I' && j + 2 < fmt.size() && fmt[j + 1] == '6' && fmt[j + 2] == '4') { is64 = true; j += 3; }
			else break;
		}
		if (j >= fmt.size()) break;
		char conv = (char)fmt[j];
		char buf[512];
		switch (conv)
		{
		case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'c':
			if (conv == 'c') { uint32_t v = R32(args); args += 4; out += (char16_t)(v & 0xFFFF); break; }
			if (is64) { uint64_t v = R64(args); args += 8; spec += "ll"; spec += conv; snprintf(buf, sizeof buf, spec.c_str(), v); }
			else { uint32_t v = R32(args); args += 4; spec += conv; if (conv == 'd' || conv == 'i') snprintf(buf, sizeof buf, spec.c_str(), (int32_t)v); else snprintf(buf, sizeof buf, spec.c_str(), v); }
			out += Widen(buf);
			break;
		case 'f': case 'g': case 'e': case 'G': case 'E':
		{
			double v = RF64(args); args += 8; spec += conv; snprintf(buf, sizeof buf, spec.c_str(), v); out += Widen(buf); break;
		}
		case 'p': { uint32_t v = R32(args); args += 4; snprintf(buf, sizeof buf, "%08X", v); out += Widen(buf); break; }
		case 's': case 'S':
		{
			uint32_t p = R32(args); args += 4;
			bool w = (conv == 's') == wide;
			if (isLong) w = true;
			if (isShort) w = false;
			std::u16string s = p ? (w ? GuestW(p) : Widen(GuestA(p))) : u"(null)";
			std::string narrowSpec = spec + "s";
			std::string tmp = Narrow(s);
			snprintf(buf, sizeof buf, narrowSpec.c_str(), tmp.c_str());
			if (spec == "%") out += s; else out += Widen(buf);
			break;
		}
		default: out += ch; out += (char16_t)conv; break;
		}
		i = j;
	}
	return out;
}

// ---------------------------------------------------------------------------------------------
// Guest threads. Only one guest thread runs at a time (a global lock, handed over in FIFO order
// whenever the running thread sleeps, pumps messages or waits on the GPU), which keeps the
// runtime's shared state consistent - effectively the single-CPU machines HP2 shipped for.

struct GuestLock
{
	std::mutex m;
	std::condition_variable cv;
	uint64_t nextTicket = 0, serving = 0;
	void lock() { std::unique_lock<std::mutex> l(m); uint64_t t = nextTicket++; cv.wait(l, [&] { return serving == t; }); }
	void unlock() { std::lock_guard<std::mutex> l(m); serving++; cv.notify_all(); }
	bool contended() { std::lock_guard<std::mutex> l(m); return nextTicket > serving + 1; }
} GuestGil;

// Lets any waiting guest thread run, then resumes this one.
static void GuestYield()
{
	if (!GuestGil.contended()) return;
	GuestGil.unlock();
	GuestGil.lock();
}

struct GuestThreadExit {};
static std::atomic<uint32_t> NextThreadStack{ 0x01200000 };

#include "sync.inc"

// Runs fn on a new guest thread: a host thread with its own guest CPU, stack and TEB, holding
// GuestGil whenever it runs. Returns the thread's handle (signaled when fn returns) and stores its
// id in *id.
static uint32_t StartGuestContext(std::function<void()> fn, uint32_t* id = nullptr)
{
	uint32_t stackSize = 0x00100000;
	uint32_t stackBase = NextThreadStack.fetch_add(stackSize);
	uint32_t teb = Heap.Alloc(0x1000);
	W32(teb, 0xFFFFFFFF); W32(teb + 4, stackBase + stackSize); W32(teb + 8, stackBase); W32(teb + 0x18, teb);
	uint32_t handle = 0x7000 + (stackBase >> 20), threadId = NextGuestThreadId++;
	if (id) *id = threadId;
	SyncObjects[handle] = SyncObject{ SyncObject::Thread };
	struct Start { std::function<void()> fn; uint32_t stackBase, stackSize, teb, handle, id; };
	auto body = [](void* p) -> void* {
		Start* st = (Start*)p;
		GuestGil.lock();
		GuestThreadId = st->id;
		CPU* c = (CPU*)calloc(1, sizeof(CPU));
		FINIT(c);
		c->r[4].e = st->stackBase + st->stackSize - 64;
		c->fsbase = st->teb;
		MainCpu = c;
		try { st->fn(); }
		catch (GuestThreadExit&) {}
		catch (...) { fprintf(stderr, "recomp: guest thread %u ended by an exception\n", st->id); }
		auto it = SyncObjects.find(st->handle);
		if (it != SyncObjects.end()) it->second.signaled = true;
		GuestGil.unlock();
		delete st;
		return nullptr; };
	// Guest recursion runs on the host stack; the platform default (512 KB) is too small.
	pthread_attr_t attr; pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, 16u << 20);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	pthread_t thread;
	pthread_create(&thread, &attr, body, new Start{ std::move(fn), stackBase, stackSize, teb, handle, threadId });
	pthread_attr_destroy(&attr);
	return handle;
}

static uint32_t StartGuestThread(uint32_t entry, uint32_t param, uint32_t* id = nullptr)
{
	return StartGuestContext([entry, param] { CallGuest(entry, { param }); }, id);
}

#include "gui.inc"
#include "host_sdl.inc"
#include "picker.inc"
#include "input.inc"
#include "audio.inc"
#include "winmm.inc"
#include "com.inc"
#include "d3d7.inc"
#include "d3d8.inc"
#include "dinput.inc"
#include "touch.inc"

#include "crt.inc"
#include "absent.inc"

static void RegisterShims()
{
	AddShim("KERNEL32.dll", "GetProcessHeap", 0, false, [](CPU*, uint32_t) { return 0x1234u; });
	AddShim("KERNEL32.dll", "HeapAlloc", 12, false, [](CPU* c, uint32_t) { return Heap.Alloc(Arg(c, 2)); });
	AddShim("KERNEL32.dll", "HeapReAlloc", 16, false, [](CPU* c, uint32_t) { return Heap.Realloc(Arg(c, 2), Arg(c, 3)); });
	AddShim("KERNEL32.dll", "HeapFree", 12, false, [](CPU* c, uint32_t) { Heap.Free(Arg(c, 2)); return 1u; });
	AddShim("KERNEL32.dll", "HeapSize", 12, false, [](CPU* c, uint32_t) { return Heap.Size(Arg(c, 2)); });
	AddShim("KERNEL32.dll", "GlobalAlloc", 8, false, [](CPU* c, uint32_t) {
		uint32_t p = Heap.Alloc(Arg(c, 1));
		if (p && (Arg(c, 0) & 0x40)) memset(M + p, 0, Arg(c, 1));  // GMEM_ZEROINIT
		return p; });
	AddShim("KERNEL32.dll", "GlobalFree", 4, false, [](CPU* c, uint32_t) { if (Arg(c, 0)) Heap.Free(Arg(c, 0)); return 0u; });
	AddShim("KERNEL32.dll", "GlobalLock", 4, false, [](CPU* c, uint32_t) { return Arg(c, 0); });
	AddShim("KERNEL32.dll", "GlobalUnlock", 4, false, [](CPU*, uint32_t) { return 1u; });
	AddShim("KERNEL32.dll", "ExitProcess", 4, false, [](CPU* c, uint32_t) -> uint32_t { fflush(stdout); fprintf(stderr, "recomp: ExitProcess(%u)\n", Arg(c, 0)); _exit((int)Arg(c, 0)); });
	AddShim("KERNEL32.dll", "ExitThread", 4, false, [](CPU* c, uint32_t) -> uint32_t { throw GuestThreadExit{}; });
	AddShim("KERNEL32.dll", "GetLastError", 0, false, [](CPU*, uint32_t) { return LastError; });
	AddShim("KERNEL32.dll", "GetCommandLineW", 0, false, [](CPU*, uint32_t) { return CommandLineW; });
	AddShim("KERNEL32.dll", "GetCommandLineA", 0, false, [](CPU*, uint32_t) { return CommandLineA; });
	AddShim("KERNEL32.dll", "GetStdHandle", 4, false, [](CPU* c, uint32_t) { return Arg(c, 0) == (uint32_t)-11 ? 1u : Arg(c, 0) == (uint32_t)-12 ? 2u : 0u; });
	AddShim("KERNEL32.dll", "GetCurrentProcess", 0, false, [](CPU*, uint32_t) { return 0xFFFFFFFFu; });
	AddShim("KERNEL32.dll", "GetCurrentThreadId", 0, false, [](CPU*, uint32_t) { return 1u; });
	AddShim("KERNEL32.dll", "GetProcessTimes", 20, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("KERNEL32.dll", "GetProcessWorkingSetSize", 12, false, [](CPU* c, uint32_t) { W32(Arg(c, 1), 2000000); W32(Arg(c, 2), 2000000); return 1u; });
	AddShim("KERNEL32.dll", "SetConsoleCtrlHandler", 8, false, [](CPU*, uint32_t) { return 1u; });
	AddShim("KERNEL32.dll", "CreateProcessW", 40, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("KERNEL32.dll", "CreateProcessA", 40, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("KERNEL32.dll", "GetExitCodeProcess", 8, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("KERNEL32.dll", "CreateThread", 24, false, [](CPU* c, uint32_t) {
		uint32_t id = 0, h = StartGuestThread(Arg(c, 2), Arg(c, 3), &id);
		if (Arg(c, 5)) W32(Arg(c, 5), id);
		return h; });
	AddShim("KERNEL32.dll", "FormatMessageW", 28, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("KERNEL32.dll", "FormatMessageA", 28, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("KERNEL32.dll", "Sleep", 4, false, [](CPU* c, uint32_t) {
		GuestGil.unlock();
		if (Arg(c, 0)) usleep(Arg(c, 0) * 1000); else std::this_thread::yield();
		GuestGil.lock();
		if (GuestWaitHook) GuestWaitHook();
		return 0u; });
	AddShim("KERNEL32.dll", "GetTickCount", 0, false, [](CPU*, uint32_t) { return (uint32_t)(GuestNanos() / 1000000); });
	AddShim("WINMM.dll", "timeGetTime", 0, false, [](CPU*, uint32_t) { return (uint32_t)(GuestNanos() / 1000000); });
	AddShim("KERNEL32.dll", "QueryPerformanceFrequency", 4, false, [](CPU* c, uint32_t) { W64(Arg(c, 0), 1000000000ull); return 1u; });
	AddShim("KERNEL32.dll", "QueryPerformanceCounter", 4, false, [](CPU* c, uint32_t) { W64(Arg(c, 0), GuestNanos()); return 1u; });
	AddShim("KERNEL32.dll", "GetLocalTime", 4, false, [](CPU* c, uint32_t) {
		time_t t = time(nullptr); struct tm lt; localtime_r(&t, &lt); uint32_t p = Arg(c, 0);
		W16(p, lt.tm_year + 1900); W16(p + 2, lt.tm_mon + 1); W16(p + 4, lt.tm_wday); W16(p + 6, lt.tm_mday);
		W16(p + 8, lt.tm_hour); W16(p + 10, lt.tm_min); W16(p + 12, lt.tm_sec); W16(p + 14, 0); return 0u; });
	AddShim("KERNEL32.dll", "GlobalMemoryStatus", 4, false, [](CPU* c, uint32_t) {
		uint32_t p = Arg(c, 0); W32(p, 32); W32(p + 4, 10); W32(p + 8, 0x7FFFFFFF); W32(p + 12, 0x40000000);
		W32(p + 16, 0x7FFFFFFF); W32(p + 20, 0x40000000); W32(p + 24, 0x7FFFFFFF); W32(p + 28, 0x40000000); return 0u; });
	AddShim("KERNEL32.dll", "GetSystemInfo", 4, false, [](CPU* c, uint32_t) {
		uint32_t p = Arg(c, 0); memset(M + p, 0, 36); W32(p + 4, 4096); W32(p + 8, 0x10000); W32(p + 12, 0x7FFEFFFF);
		W32(p + 16, 1); W32(p + 20, 1); W32(p + 24, 586); W32(p + 28, 0x10000); W16(p + 32, 6); return 0u; });
	AddShim("KERNEL32.dll", "GetVersionExW", 4, false, [](CPU* c, uint32_t) { uint32_t p = Arg(c, 0); W32(p + 4, 5); W32(p + 8, 1); W32(p + 12, 2600); W32(p + 16, 2); W16(p + 20, 0); return 1u; });
	AddShim("KERNEL32.dll", "GetVersionExA", 4, false, [](CPU* c, uint32_t) { uint32_t p = Arg(c, 0); W32(p + 4, 5); W32(p + 8, 1); W32(p + 12, 2600); W32(p + 16, 2); M[p + 20] = 0; return 1u; });
	AddShim("KERNEL32.dll", "GetComputerNameW", 8, false, [](CPU* c, uint32_t) { PutW(Arg(c, 0), u"IPAD", 16); W32(Arg(c, 1), 4); return 1u; });
	AddShim("KERNEL32.dll", "GetComputerNameA", 8, false, [](CPU* c, uint32_t) { PutA(Arg(c, 0), "IPAD", 16); W32(Arg(c, 1), 4); return 1u; });
	AddShim("ADVAPI32.dll", "GetUserNameW", 8, false, [](CPU* c, uint32_t) { PutW(Arg(c, 0), u"Player", 16); W32(Arg(c, 1), 7); return 1u; });
	AddShim("ADVAPI32.dll", "GetUserNameA", 8, false, [](CPU* c, uint32_t) { PutA(Arg(c, 0), "Player", 16); W32(Arg(c, 1), 7); return 1u; });
	AddShim("KERNEL32.dll", "GetModuleFileNameW", 12, false, [](CPU* c, uint32_t) { return PutW(Arg(c, 1), Widen(GuestPathFromHost(SystemDir + "/" + GAME_EXE)), Arg(c, 2)); });
	AddShim("KERNEL32.dll", "GetModuleFileNameA", 12, false, [](CPU* c, uint32_t) { return PutA(Arg(c, 1), GuestPathFromHost(SystemDir + "/" + GAME_EXE), Arg(c, 2)); });
	AddShim("KERNEL32.dll", "GetModuleHandleW", 4, false, [](CPU* c, uint32_t) -> uint32_t {
		if (!Arg(c, 0)) return 0x00400000;
		std::string name = Narrow(GuestW(Arg(c, 0)));
		if (Module* m = FindModule(name)) return m->base;
		return Lower(name).rfind("kernel32", 0) == 0 ? Kernel32Handle : 0u; });
	auto loadLibrary = [](const std::string& name) -> uint32_t {
		std::string base = name.substr(name.find_last_of("\\/") == std::string::npos ? 0 : name.find_last_of("\\/") + 1);
		if (Module* m = FindModule(base)) return m->base;
		std::string lower = Lower(base);
		if (lower.find('.') == std::string::npos) lower += ".dll";
		static const std::map<std::string, std::vector<const char*>> virtualModules = {
			{ "shfolder.dll", { "SHGetFolderPathW", "SHGetFolderPathA" } },
			{ "ddraw.dll", { "DirectDrawCreateEx", "DirectDrawEnumerateExA" } },
		};
		auto vm = virtualModules.find(lower);
		// UE2's ALAudio loads OpenAL itself (DefOpenAL32.dll is the copy it ships) and looks every
		// function up with GetProcAddress.
		std::string shimDll = lower == "defopenal32.dll" ? "openal32.dll" : lower;
		std::vector<const char*> shimExports;
		if (shimDll == "openal32.dll")
			for (const Shim& sh : Shims) if (Lower(sh.dll) == shimDll) shimExports.push_back(sh.name);
		if (vm != virtualModules.end() || !shimExports.empty())
		{
			// A host-implemented module: its exports are shims.
			static uint32_t nextBase = 0xEF000000;
			auto* m = new Module();
			m->name = lower;
			m->base = nextBase; nextBase += 0x10000;
			for (const char* e : vm != virtualModules.end() ? vm->second : shimExports) m->exports[e] = BindImport(shimDll, e);
			Modules.push_back(m);
			return m->base;
		}
		if (!RecompiledTables.count(lower)) { fprintf(stderr, "recomp: LoadLibrary(%s): not recompiled\n", base.c_str()); LastError = 126; return 0; }
		Module* m = LoadModule(MatchCase(SystemDir + "/" + base + (base.find('.') == std::string::npos ? ".dll" : "")), RecompiledBases[lower]);
		if (!m) { fprintf(stderr, "recomp: LoadLibrary(%s): cannot open the DLL\n", base.c_str()); LastError = 126; return 0; }
		return m->base;
	};
	AddShim("KERNEL32.dll", "LoadLibraryW", 4, false, [loadLibrary](CPU* c, uint32_t) { return loadLibrary(Narrow(GuestW(Arg(c, 0)))); });
	AddShim("KERNEL32.dll", "LoadLibraryA", 4, false, [loadLibrary](CPU* c, uint32_t) { return loadLibrary(GuestA(Arg(c, 0))); });
	AddShim("KERNEL32.dll", "FreeLibrary", 4, false, [](CPU*, uint32_t) { return 1u; });
	AddShim("KERNEL32.dll", "GetProcAddress", 8, false, [](CPU* c, uint32_t) -> uint32_t {
		uint32_t h = Arg(c, 0); std::string name = GuestA(Arg(c, 1));
		if (h == Kernel32Handle)
		{
			for (const Shim& sh : Shims) if (Lower(sh.dll) == "kernel32.dll" && name == sh.name) return BindImport("KERNEL32.dll", name);
			return 0u;
		}
		for (auto* m : Modules) if (m->base == h) { auto it = m->exports.find(name); return it == m->exports.end() ? 0 : it->second; }
		fprintf(stderr, "recomp: GetProcAddress(%08x, %s): no such module\n", h, name.c_str());
		return 0; });
	// Game state the launcher reports each frame for touch and Pencil input (launcher/refbridge.h).
	AddShim("KERNEL32.dll", "RecompBridge", 4, false, [](CPU* c, uint32_t) {
		uint32_t p = Arg(c, 0);
		if (R32(p) != 3) return 0u;
		GameBridge old = Bridge;
		Bridge.menu = R32(p + 4) != 0; Bridge.cutscene = R32(p + 8) != 0; Bridge.mouseX = RF32(p + 12); Bridge.mouseY = RF32(p + 16); Bridge.found = R32(p + 20); Bridge.live = true; Bridge.seq++;
		Bridge.yaw = (int32_t)R32(p + 24); Bridge.pitch = (int32_t)R32(p + 28); Bridge.fov = RF32(p + 32);
		Bridge.gesture = R32(p + 36) != 0; Bridge.gestureX = RF32(p + 40); Bridge.gestureY = RF32(p + 44); Bridge.gestureScale = RF32(p + 48);
		static bool trace = getenv("RECOMP_TRACE_BRIDGE") != nullptr;
		if (trace && (!old.live || old.menu != Bridge.menu || old.cutscene != Bridge.cutscene || old.mouseX != Bridge.mouseX || old.mouseY != Bridge.mouseY || old.yaw != Bridge.yaw || old.pitch != Bridge.pitch || old.gesture != Bridge.gesture || old.gestureX != Bridge.gestureX || old.gestureY != Bridge.gestureY))
			fprintf(stderr, "bridge: f%u menu=%d cutscene=%d mouse=%.1f,%.1f yaw=%d pitch=%d fov=%.1f gesture=%d %.3f,%.3f found=%x\n", GuiFrameCount, Bridge.menu, Bridge.cutscene, Bridge.mouseX, Bridge.mouseY, Bridge.yaw, Bridge.pitch, Bridge.fov, Bridge.gesture, Bridge.gestureX, Bridge.gestureY, Bridge.found);
		return 0u; });
	AddShim("KERNEL32.dll", "VirtualProtect", 16, false, [](CPU* c, uint32_t) { W32(Arg(c, 3), 4); return 1u; });
	AddShim("KERNEL32.dll", "GetEnvironmentVariableW", 12, false, [](CPU* c, uint32_t) -> uint32_t {
		const char* v = getenv(Narrow(GuestW(Arg(c, 0))).c_str()); if (!v) return 0; return PutW(Arg(c, 1), Widen(v), Arg(c, 2)); });
	AddShim("KERNEL32.dll", "GetCurrentDirectoryW", 8, false, [](CPU* c, uint32_t) { return PutW(Arg(c, 1), Widen(GuestPathFromHost(SystemDir)), Arg(c, 0)); });
	AddShim("KERNEL32.dll", "SetCurrentDirectoryW", 4, false, [](CPU*, uint32_t) { return 1u; });
	AddShim("KERNEL32.dll", "CreateDirectoryW", 8, false, [](CPU* c, uint32_t) { mkdir(HostPath(Narrow(GuestW(Arg(c, 0)))).c_str(), 0755); return 1u; });
	AddShim("KERNEL32.dll", "GetFileAttributesW", 4, false, [](CPU* c, uint32_t) -> uint32_t {
		struct stat st; if (stat(HostPath(Narrow(GuestW(Arg(c, 0)))).c_str(), &st)) return 0xFFFFFFFF; return S_ISDIR(st.st_mode) ? 0x10 : 0x80; });
	auto createFile = [](const std::string& path, uint32_t access, uint32_t disposition) -> uint32_t {
		std::string host = HostPath(path);
		bool write = (access & 0x40000000) != 0;
		FILE* f = nullptr;
		if (write)
		{
			if (host.rfind(DocsDir, 0) != 0 && getenv("RECOMP_ALLOW_WRITES") == nullptr) { fprintf(stderr, "recomp: write refused %s\n", host.c_str()); LastError = 5; return 0xFFFFFFFF; }
			struct stat st;
			bool exists = stat(host.c_str(), &st) == 0;
			// CREATE_NEW 1, CREATE_ALWAYS 2, OPEN_EXISTING 3, OPEN_ALWAYS 4, TRUNCATE_EXISTING 5
			if ((disposition == 1 && exists) || ((disposition == 3 || disposition == 5) && !exists))
			{
				LastError = exists ? 80 : 2;
				return 0xFFFFFFFF;
			}
			bool keep = disposition == 3 || (disposition == 4 && exists);
			f = fopen(host.c_str(), keep ? "r+b" : "w+b");
		}
		else f = fopen(host.c_str(), "rb");
		static bool trace = getenv("RECOMP_TRACE_FILES") != nullptr;
		if (trace) fprintf(stderr, "file: %s %s -> %s\n", write ? "write" : "read", path.c_str(), f ? "ok" : "missing");
		if (!f) { LastError = 2; return 0xFFFFFFFF; }
		uint32_t h = NextHandle++; Files[h].f = f; return h; };
	AddShim("KERNEL32.dll", "CreateFileW", 28, false, [createFile](CPU* c, uint32_t) { return createFile(Narrow(GuestW(Arg(c, 0))), Arg(c, 1), Arg(c, 4)); });
	AddShim("KERNEL32.dll", "CreateFileA", 28, false, [createFile](CPU* c, uint32_t) { return createFile(GuestA(Arg(c, 0)), Arg(c, 1), Arg(c, 4)); });
	AddShim("KERNEL32.dll", "ReadFile", 20, false, [](CPU* c, uint32_t) -> uint32_t {
		auto it = Files.find(Arg(c, 0)); if (it == Files.end()) return 0;
		fseek(it->second.f, 0, SEEK_CUR);
		size_t n = fread(M + Arg(c, 1), 1, Arg(c, 2), it->second.f); if (Arg(c, 3)) W32(Arg(c, 3), (uint32_t)n); return 1; });
	AddShim("KERNEL32.dll", "WriteFile", 20, false, [](CPU* c, uint32_t) -> uint32_t {
		uint32_t h = Arg(c, 0), n = Arg(c, 2);
		if (h == 1 || h == 2) fwrite(M + Arg(c, 1), 1, n, h == 1 ? stdout : stderr);
		else { auto it = Files.find(h); if (it == Files.end()) return 0; fseek(it->second.f, 0, SEEK_CUR); fwrite(M + Arg(c, 1), 1, n, it->second.f); fflush(it->second.f); }
		if (Arg(c, 3)) W32(Arg(c, 3), n); return 1; });
	// File management is confined to the sandboxed documents folder.
	auto inDocs = [](const std::string& host) { return host.rfind(DocsDir, 0) == 0; };
	AddShim("KERNEL32.dll", "DeleteFileW", 4, false, [inDocs](CPU* c, uint32_t) -> uint32_t {
		std::string p = HostPath(Narrow(GuestW(Arg(c, 0)))); if (!inDocs(p)) return 0; return unlink(p.c_str()) == 0; });
	AddShim("KERNEL32.dll", "MoveFileW", 8, false, [inDocs](CPU* c, uint32_t) -> uint32_t {
		std::string from = HostPath(Narrow(GuestW(Arg(c, 0)))), to = HostPath(Narrow(GuestW(Arg(c, 1))));
		if (!inDocs(from) || !inDocs(to)) return 0; return rename(from.c_str(), to.c_str()) == 0; });
	AddShim("KERNEL32.dll", "CopyFileW", 12, false, [inDocs](CPU* c, uint32_t) -> uint32_t {
		std::string from = HostPath(Narrow(GuestW(Arg(c, 0)))), to = HostPath(Narrow(GuestW(Arg(c, 1))));
		if (!inDocs(to)) return 0;
		FILE* a = fopen(from.c_str(), "rb"); if (!a) return 0;
		FILE* b = fopen(to.c_str(), "wb"); if (!b) { fclose(a); return 0; }
		char buf[65536]; size_t n; while ((n = fread(buf, 1, sizeof buf, a)) > 0) fwrite(buf, 1, n, b);
		fclose(a); fclose(b); return 1; });
	AddShim("KERNEL32.dll", "SetFilePointer", 16, false, [](CPU* c, uint32_t) -> uint32_t {
		auto it = Files.find(Arg(c, 0)); if (it == Files.end()) return 0xFFFFFFFF;
		fseek(it->second.f, (int32_t)Arg(c, 1), (int)Arg(c, 3)); return (uint32_t)ftell(it->second.f); });
	AddShim("KERNEL32.dll", "GetFileSize", 8, false, [](CPU* c, uint32_t) -> uint32_t {
		auto it = Files.find(Arg(c, 0)); if (it == Files.end()) return 0xFFFFFFFF;
		long p = ftell(it->second.f); fseek(it->second.f, 0, SEEK_END); long n = ftell(it->second.f); fseek(it->second.f, p, SEEK_SET); return (uint32_t)n; });
	AddShim("KERNEL32.dll", "CloseHandle", 4, false, [](CPU* c, uint32_t) { auto it = Files.find(Arg(c, 0)); if (it != Files.end()) { fclose(it->second.f); Files.erase(it); } return 1u; });
	AddShim("KERNEL32.dll", "FindFirstFileW", 8, false, [](CPU* c, uint32_t) -> uint32_t {
		std::string host = HostPath(Narrow(GuestW(Arg(c, 0))));
		size_t slash = host.find_last_of('/');
		std::string dir = host.substr(0, slash), pattern = host.substr(slash + 1);
		FindState st;
		if (DIR* d = opendir(dir.c_str()))
		{
			while (dirent* e = readdir(d))
				if (fnmatch(pattern.c_str(), e->d_name, FNM_CASEFOLD) == 0) { st.names.push_back(e->d_name); st.dirs.push_back(e->d_type == DT_DIR); }
			closedir(d);
		}
		std::vector<size_t> order(st.names.size());
		for (size_t i = 0; i < order.size(); i++) order[i] = i;
		std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return st.names[a] < st.names[b]; });
		FindState sorted;
		for (size_t i : order) { sorted.names.push_back(st.names[i]); sorted.dirs.push_back(st.dirs[i]); }
		st = sorted;
		if (st.names.empty()) return 0xFFFFFFFF;
		uint32_t h = NextHandle++; Finds[h] = st; NextFindMatch(Finds[h], Arg(c, 1)); return h; });
	AddShim("KERNEL32.dll", "FindNextFileW", 8, false, [](CPU* c, uint32_t) -> uint32_t { auto it = Finds.find(Arg(c, 0)); return it != Finds.end() && NextFindMatch(it->second, Arg(c, 1)); });
	AddShim("KERNEL32.dll", "FindClose", 4, false, [](CPU* c, uint32_t) { Finds.erase(Arg(c, 0)); return 1u; });
	AddShim("KERNEL32.dll", "WideCharToMultiByte", 32, false, [](CPU* c, uint32_t) -> uint32_t {
		uint32_t src = Arg(c, 2); int32_t n = (int32_t)Arg(c, 3); uint32_t dst = Arg(c, 4), cap = Arg(c, 5);
		std::u16string s = n < 0 ? GuestW(src) + u'\0' : std::u16string((const char16_t*)(M + src), n);
		if (!cap) return (uint32_t)s.size();
		uint32_t k = std::min<uint32_t>(cap, (uint32_t)s.size()); for (uint32_t i = 0; i < k; i++) M[dst + i] = s[i] < 0x100 ? (uint8_t)s[i] : '?'; return k; });
	AddShim("KERNEL32.dll", "MultiByteToWideChar", 24, false, [](CPU* c, uint32_t) -> uint32_t {
		uint32_t src = Arg(c, 2); int32_t n = (int32_t)Arg(c, 3); uint32_t dst = Arg(c, 4), cap = Arg(c, 5);
		std::string s = n < 0 ? GuestA(src) + '\0' : std::string((const char*)(M + src), n);
		if (!cap) return (uint32_t)s.size();
		uint32_t k = std::min<uint32_t>(cap, (uint32_t)s.size()); for (uint32_t i = 0; i < k; i++) W16(dst + 2 * i, (uint8_t)s[i]); return k; });

	AddShim("USER32.dll", "MessageBoxW", 16, false, [](CPU* c, uint32_t) { fprintf(stderr, "MessageBox: %s: %s\n", Narrow(GuestW(Arg(c, 2))).c_str(), Narrow(GuestW(Arg(c, 1))).c_str()); return 1u; });
	for (const char* n : { "GetClipboardData", "GetActiveWindow", "OpenClipboard", "EmptyClipboard", "SetClipboardData", "CloseClipboard" })
		AddShim("USER32.dll", n, !strcmp(n, "SetClipboardData") ? 8 : (!strcmp(n, "GetActiveWindow") || !strcmp(n, "EmptyClipboard") || !strcmp(n, "CloseClipboard")) ? 0 : 4, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("USER32.dll", "PostQuitMessage", 4, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("USER32.dll", "PeekMessageW", 20, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("USER32.dll", "TranslateMessage", 4, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("USER32.dll", "DispatchMessageW", 4, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("USER32.dll", "PostMessageW", 16, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("USER32.dll", "EnumThreadWindows", 12, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("USER32.dll", "EnumChildWindows", 12, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("USER32.dll", "GetClassNameW", 12, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("USER32.dll", "MapVirtualKeyW", 8, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("USER32.dll", "GetKeyState", 4, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("SHELL32.dll", "ShellExecuteW", 24, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("SHELL32.dll", "ShellExecuteA", 24, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("ole32.dll", "CoCreateGuid", 4, false, [](CPU* c, uint32_t) { for (int i = 0; i < 16; i++) M[Arg(c, 0) + i] = (uint8_t)arc4random(); return 0u; });

	AddShim("MSVCRT.dll", "malloc", 0, true, [](CPU* c, uint32_t) { return Heap.Alloc(Arg(c, 0)); });
	AddShim("MSVCRT.dll", "free", 0, true, [](CPU* c, uint32_t) { Heap.Free(Arg(c, 0)); return 0u; });
	AddShim("MSVCRT.dll", "memmove", 0, true, [](CPU* c, uint32_t) { memmove(M + Arg(c, 0), M + Arg(c, 1), Arg(c, 2)); return Arg(c, 0); });
	AddShim("MSVCRT.dll", "wcslen", 0, true, [](CPU* c, uint32_t) { return (uint32_t)GuestW(Arg(c, 0)).size(); });
	AddShim("MSVCRT.dll", "wcscpy", 0, true, [](CPU* c, uint32_t) { PutW(Arg(c, 0), GuestW(Arg(c, 1))); return Arg(c, 0); });
	AddShim("MSVCRT.dll", "wcscat", 0, true, [](CPU* c, uint32_t) { auto d = GuestW(Arg(c, 0)); PutW(Arg(c, 0) + 2 * (uint32_t)d.size(), GuestW(Arg(c, 1))); return Arg(c, 0); });
	AddShim("MSVCRT.dll", "wcsncpy", 0, true, [](CPU* c, uint32_t) {
		auto s = GuestW(Arg(c, 1)); uint32_t n = Arg(c, 2), d = Arg(c, 0);
		for (uint32_t i = 0; i < n; i++) W16(d + 2 * i, i < s.size() ? s[i] : 0); return d; });
	auto cmpw = [](const std::u16string& a, const std::u16string& b, size_t n, bool fold) -> uint32_t {
		for (size_t i = 0; i < n; i++)
		{
			char16_t x = i < a.size() ? a[i] : 0, y = i < b.size() ? b[i] : 0;
			if (fold) { if (x >= 'A' && x <= 'Z') x += 32; if (y >= 'A' && y <= 'Z') y += 32; }
			if (x != y) return (uint32_t)((int)x - (int)y);
			if (!x) return 0;
		}
		return 0; };
	AddShim("MSVCRT.dll", "wcscmp", 0, true, [cmpw](CPU* c, uint32_t) { return cmpw(GuestW(Arg(c, 0)), GuestW(Arg(c, 1)), SIZE_MAX, false); });
	AddShim("MSVCRT.dll", "wcsncmp", 0, true, [cmpw](CPU* c, uint32_t) { return cmpw(GuestW(Arg(c, 0)), GuestW(Arg(c, 1)), Arg(c, 2), false); });
	AddShim("MSVCRT.dll", "_wcsicmp", 0, true, [cmpw](CPU* c, uint32_t) { return cmpw(GuestW(Arg(c, 0)), GuestW(Arg(c, 1)), SIZE_MAX, true); });
	AddShim("MSVCRT.dll", "_wcsnicmp", 0, true, [cmpw](CPU* c, uint32_t) { return cmpw(GuestW(Arg(c, 0)), GuestW(Arg(c, 1)), Arg(c, 2), true); });
	AddShim("MSVCRT.dll", "wcschr", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		uint32_t p = Arg(c, 0); uint16_t ch = (uint16_t)Arg(c, 1);
		for (;; p += 2) { uint16_t v = R16(p); if (v == ch) return p; if (!v) return 0; } });
	AddShim("MSVCRT.dll", "wcsstr", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		auto h = GuestW(Arg(c, 0)), n = GuestW(Arg(c, 1)); size_t pos = h.find(n); return pos == std::u16string::npos ? 0 : Arg(c, 0) + 2 * (uint32_t)pos; });
	AddShim("MSVCRT.dll", "_wcsupr", 0, true, [](CPU* c, uint32_t) { for (uint32_t p = Arg(c, 0);; p += 2) { uint16_t v = R16(p); if (!v) break; if (v >= 'a' && v <= 'z') W16(p, v - 32); } return Arg(c, 0); });
	AddShim("MSVCRT.dll", "_wtoi", 0, true, [](CPU* c, uint32_t) { return (uint32_t)atoi(Narrow(GuestW(Arg(c, 0))).c_str()); });
	AddShim("MSVCRT.dll", "wcstoul", 0, true, [](CPU* c, uint32_t) {
		std::string s = Narrow(GuestW(Arg(c, 0))); char* end; unsigned long v = strtoul(s.c_str(), &end, (int)Arg(c, 2));
		if (Arg(c, 1)) W32(Arg(c, 1), Arg(c, 0) + 2 * (uint32_t)(end - s.c_str())); return (uint32_t)v; });
	AddShim("MSVCRT.dll", "atof", 0, true, [](CPU* c, uint32_t) { FPUSH(c, atof(GuestA(Arg(c, 0)).c_str())); return c->r[0].e; });
	AddShim("MSVCRT.dll", "_vsnwprintf", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		std::u16string s = FormatGuest(GuestW(Arg(c, 2)), Arg(c, 3), true); uint32_t cap = Arg(c, 1);
		if (s.size() >= cap) { PutW(Arg(c, 0), s.substr(0, cap), 0); for (uint32_t i = 0; i < cap; i++) W16(Arg(c, 0) + 2 * i, s[i]); return 0xFFFFFFFF; }
		PutW(Arg(c, 0), s); return (uint32_t)s.size(); });
	// Narrow printf family: the varargs start right after the named arguments on the guest stack.
	auto putNarrow = [](uint32_t dst, const std::u16string& s, uint32_t cap) -> uint32_t {
		std::string n = Narrow(s);
		if (n.size() >= cap) { memcpy(M + dst, n.data(), cap); return 0xFFFFFFFF; }
		PutA(dst, n, (uint32_t)n.size() + 1); return (uint32_t)n.size(); };
	AddShim("MSVCRT.dll", "sprintf", 0, true, [putNarrow](CPU* c, uint32_t) {
		return putNarrow(Arg(c, 0), FormatGuest(Widen(GuestA(Arg(c, 1))), c->r[4].e + 12, false), 0x7FFFFFFF); });
	AddShim("MSVCRT.dll", "vsprintf", 0, true, [putNarrow](CPU* c, uint32_t) {
		return putNarrow(Arg(c, 0), FormatGuest(Widen(GuestA(Arg(c, 1))), Arg(c, 2), false), 0x7FFFFFFF); });
	AddShim("MSVCRT.dll", "_snprintf", 0, true, [putNarrow](CPU* c, uint32_t) {
		return putNarrow(Arg(c, 0), FormatGuest(Widen(GuestA(Arg(c, 2))), c->r[4].e + 16, false), Arg(c, 1)); });
	AddShim("MSVCRT.dll", "_vsnprintf", 0, true, [putNarrow](CPU* c, uint32_t) {
		return putNarrow(Arg(c, 0), FormatGuest(Widen(GuestA(Arg(c, 2))), Arg(c, 3), false), Arg(c, 1)); });
	AddShim("MSVCRT.dll", "rand", 0, true, [](CPU*, uint32_t) { return (uint32_t)(rand() & 0x7FFF); });
	AddShim("MSVCRT.dll", "srand", 0, true, [](CPU* c, uint32_t) { srand(Arg(c, 0)); return 0u; });
	AddShim("MSVCRT.dll", "_ftol", 0, true, [](CPU* c, uint32_t) { int64_t v = (int64_t)trunc(FST0(c)); FPOP(c); c->r[2].e = (uint32_t)((uint64_t)v >> 32); return (uint32_t)v; });
	AddShim("MSVCRT.dll", "_CIpow", 0, true, [](CPU* c, uint32_t) { double y = FST0(c); FPOP(c); FSET0(c, pow(FST0(c), y)); return c->r[0].e; });
	AddShim("MSVCRT.dll", "_CIfmod", 0, true, [](CPU* c, uint32_t) { double y = FST0(c); FPOP(c); FSET0(c, fmod(FST0(c), y)); return c->r[0].e; });
	AddShim("MSVCRT.dll", "_CIacos", 0, true, [](CPU* c, uint32_t) { FSET0(c, acos(FST0(c))); return c->r[0].e; });
	AddShim("MSVCRT.dll", "ceil", 0, true, [](CPU* c, uint32_t) { FPUSH(c, ceil(ArgF64(c, 0))); return c->r[0].e; });
	AddShim("MSVCRT.dll", "_isnan", 0, true, [](CPU* c, uint32_t) { return (uint32_t)std::isnan(ArgF64(c, 0)); });
	AddShim("MSVCRT.dll", "_controlfp", 0, true, [](CPU*, uint32_t) { return 0x9001Fu; });
	AddShim("MSVCRT.dll", "_initterm", 0, true, [](CPU* c, uint32_t) {
		uint32_t a = Arg(c, 0), b = Arg(c, 1);
		for (uint32_t p = a; p < b; p += 4) { uint32_t fn = R32(p); if (fn) CallGuest(fn, {}); }
		return 0u; });
	AddShim("MSVCRT.dll", "_onexit", 0, true, [](CPU* c, uint32_t) { return Arg(c, 0); });
	AddShim("MSVCRT.dll", "__dllonexit", 0, true, [](CPU* c, uint32_t) { return Arg(c, 0); });
	AddShim("MSVCRT.dll", "?terminate@@YAXXZ", 0, true, [](CPU*, uint32_t) -> uint32_t { fatal("terminate()"); return 0; });
	AddShim("MSVCRT.dll", "_purecall", 0, true, [](CPU* c, uint32_t) -> uint32_t { fatal("pure virtual call from %08x", R32(c->r[4].e)); return 0; });
	AddShim("MSVCRT.dll", "??1type_info@@UAE@XZ", 0, false, [](CPU*, uint32_t) { return 0u; });
	AddShim("MSVCRT.dll", "_CxxThrowException", 8, false, [](CPU* c, uint32_t) -> uint32_t { CxxThrow(c, Arg(c, 0), Arg(c, 1)); });
	AddShim("MSVCRT.dll", "__CxxFrameHandler", 0, true, [](CPU*, uint32_t) -> uint32_t { fatal("__CxxFrameHandler called"); return 0; });
	AddShim("MSVCRT.dll", "_except_handler3", 0, true, [](CPU*, uint32_t) -> uint32_t { fatal("_except_handler3 called"); return 0; });
	AddShim("MSVCRT.dll", "qsort", 0, true, [](CPU* c, uint32_t) {
		uint32_t base = Arg(c, 0), n = Arg(c, 1), w = Arg(c, 2), cmp = Arg(c, 3);
		std::vector<uint32_t> idx(n); for (uint32_t i = 0; i < n; i++) idx[i] = i;
		std::vector<uint8_t> copy(M + base, M + base + (size_t)n * w);
		uint32_t tmpA = Heap.Alloc(w), tmpB = Heap.Alloc(w);
		std::stable_sort(idx.begin(), idx.end(), [&](uint32_t a, uint32_t b) {
			memcpy(M + tmpA, &copy[(size_t)a * w], w); memcpy(M + tmpB, &copy[(size_t)b * w], w);
			return (int32_t)CallGuest(cmp, { tmpA, tmpB }) < 0; });
		for (uint32_t i = 0; i < n; i++) memcpy(M + base + (size_t)i * w, &copy[(size_t)idx[i] * w], w);
		Heap.Free(tmpA); Heap.Free(tmpB); return 0u; });
	AddShim("MSVCRT.dll", "time", 0, true, [](CPU* c, uint32_t) { uint32_t t = (uint32_t)time(nullptr); if (Arg(c, 0)) W32(Arg(c, 0), t); return t; });
	AddShim("MSVCRT.dll", "difftime", 0, true, [](CPU* c, uint32_t) { FPUSH(c, (double)(int32_t)Arg(c, 0) - (double)(int32_t)Arg(c, 1)); return c->r[0].e; });
	static uint32_t tmBuf = 0;
	AddShim("MSVCRT.dll", "gmtime", 0, true, [](CPU* c, uint32_t) {
		if (!tmBuf) tmBuf = Heap.Alloc(64); time_t t = (time_t)R32(Arg(c, 0)); struct tm g; gmtime_r(&t, &g);
		int v[9] = { g.tm_sec, g.tm_min, g.tm_hour, g.tm_mday, g.tm_mon, g.tm_year, g.tm_wday, g.tm_yday, g.tm_isdst };
		for (int i = 0; i < 9; i++) W32(tmBuf + 4 * i, (uint32_t)v[i]); return tmBuf; });
	AddShim("MSVCRT.dll", "mktime", 0, true, [](CPU* c, uint32_t) {
		uint32_t p = Arg(c, 0); struct tm g = {}; g.tm_sec = R32(p); g.tm_min = R32(p + 4); g.tm_hour = R32(p + 8); g.tm_mday = R32(p + 12);
		g.tm_mon = R32(p + 16); g.tm_year = R32(p + 20); g.tm_isdst = -1; return (uint32_t)mktime(&g); });
	auto strTime = [](bool date, bool wide) {
		return [date, wide](CPU* c, uint32_t) { time_t t = time(nullptr); struct tm lt; localtime_r(&t, &lt); char buf[16];
			strftime(buf, sizeof buf, date ? "%m/%d/%y" : "%H:%M:%S", &lt); if (wide) PutW(Arg(c, 0), Widen(buf)); else PutA(Arg(c, 0), buf); return Arg(c, 0); }; };
	AddShim("MSVCRT.dll", "_strdate", 0, true, strTime(true, false));
	AddShim("MSVCRT.dll", "_strtime", 0, true, strTime(false, false));
	AddShim("MSVCRT.dll", "_wstrdate", 0, true, strTime(true, true));
	AddShim("MSVCRT.dll", "_wstrtime", 0, true, strTime(false, true));
	AddShim("MSVCRT.dll", "_wstat", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		struct stat st; if (stat(HostPath(Narrow(GuestW(Arg(c, 0)))).c_str(), &st)) return 0xFFFFFFFF;
		uint32_t p = Arg(c, 1); memset(M + p, 0, 36); W16(p + 6, S_ISDIR(st.st_mode) ? 0x4000 : 0x8000); W32(p + 20, (uint32_t)st.st_size);
		W32(p + 24, (uint32_t)st.st_atime); W32(p + 28, (uint32_t)st.st_mtime); W32(p + 32, (uint32_t)st.st_ctime); return 0; });
	AddShim("MSVCRT.dll", "_stat", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		struct stat st; if (stat(HostPath(GuestA(Arg(c, 0))).c_str(), &st)) return 0xFFFFFFFF;
		uint32_t p = Arg(c, 1); memset(M + p, 0, 36); W16(p + 6, S_ISDIR(st.st_mode) ? 0x4000 : 0x8000); W32(p + 20, (uint32_t)st.st_size); return 0; });
	AddShim("MSVCRT.dll", "_wfopen", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		std::string mode = Narrow(GuestW(Arg(c, 1))); if (mode.find('w') != std::string::npos || mode.find('a') != std::string::npos) return 0;
		FILE* f = fopen(HostPath(Narrow(GuestW(Arg(c, 0)))).c_str(), "rb");
		if (getenv("RECOMP_TRACE_FILES")) fprintf(stderr, "file: _wfopen %s -> %s\n", Narrow(GuestW(Arg(c, 0))).c_str(), f ? "ok" : "missing");
		if (!f) return 0; uint32_t h = NextHandle++; Files[h].f = f; return h; });
	AddShim("MSVCRT.dll", "fopen", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		std::string mode = GuestA(Arg(c, 1)); if (mode.find('w') != std::string::npos || mode.find('a') != std::string::npos) return 0;
		FILE* f = fopen(HostPath(GuestA(Arg(c, 0))).c_str(), "rb");
		if (getenv("RECOMP_TRACE_FILES")) fprintf(stderr, "file: fopen %s -> %s\n", GuestA(Arg(c, 0)).c_str(), f ? "ok" : "missing");
		if (!f) return 0; uint32_t h = NextHandle++; Files[h].f = f; return h; });
	AddShim("MSVCRT.dll", "fclose", 0, true, [](CPU* c, uint32_t) { auto it = Files.find(Arg(c, 0)); if (it != Files.end()) { fclose(it->second.f); Files.erase(it); } return 0u; });
	AddShim("MSVCRT.dll", "fread", 0, true, [](CPU* c, uint32_t) -> uint32_t { auto it = Files.find(Arg(c, 3)); if (it == Files.end()) return 0; return (uint32_t)fread(M + Arg(c, 0), Arg(c, 1), Arg(c, 2), it->second.f); });
	AddShim("MSVCRT.dll", "fseek", 0, true, [](CPU* c, uint32_t) -> uint32_t { auto it = Files.find(Arg(c, 0)); if (it == Files.end()) return 0xFFFFFFFF; return (uint32_t)fseek(it->second.f, (int32_t)Arg(c, 1), (int)Arg(c, 2)); });
	AddShim("MSVCRT.dll", "fgetpos", 0, true, [](CPU* c, uint32_t) -> uint32_t { auto it = Files.find(Arg(c, 0)); if (it == Files.end()) return 0xFFFFFFFF; W64(Arg(c, 1), (uint64_t)ftell(it->second.f)); return 0; });
	AddShim("MSVCRT.dll", "floor", 0, true, [](CPU* c, uint32_t) { FPUSH(c, floor(ArgF64(c, 0))); return c->r[0].e; });
	AddShim("MSVCRT.dll", "_CIasin", 0, true, [](CPU* c, uint32_t) { FSET0(c, asin(FST0(c))); return c->r[0].e; });
	RegisterGuiShims();
	RegisterAudioShims();
	RegisterD3D7Shims();
	RegisterD3D8Shims();
	RegisterCrtShims();
	RegisterKernelExtraShims();
	RegisterStaticCrtShims();
	RegisterAbsentLibraryShims();
	RegisterGuiExtraShims();
	RegisterSyncShims();
	RegisterWinmmShims();
	RegisterDInputShims();
	AddShim("shfolder.dll", "SHGetFolderPathW", 20, false, [](CPU* c, uint32_t) { PutW(Arg(c, 4), u"C:\\users\\Player\\My Documents", 260); return 0u; });
	AddShim("shfolder.dll", "SHGetFolderPathA", 20, false, [](CPU* c, uint32_t) { PutA(Arg(c, 4), "C:\\users\\Player\\My Documents", 260); return 0u; });
}

// MSVCRT data exports referenced through the IAT.
static void RegisterDataImports()
{
	uint32_t adjust = Heap.Alloc(4);
	W32(adjust, 0);
	ShimAddr["msvcrt.dll!_adjust_fdiv"] = adjust;
	RegisterCrtData();
}

// ---------------------------------------------------------------------------------------------

#include "config.inc"


#ifdef __ANDROID__
// Android apps carry each game's launcher and touch-control art as assets, which only SDL can read;
// the code that opens them by path gets a copy in the app's private storage. Empty if that fails.
static std::string AndroidUnpackAsset(const std::string& asset)
{
	const char* storage = SDL_GetAndroidInternalStoragePath();
	if (!storage) return "";
	std::string out = std::string(storage) + "/" + asset;
	size_t size = 0;
	void* data = SDL_LoadFile(asset.c_str(), &size);
	if (!data) { fprintf(stderr, "recomp: the app has no %s\n", asset.c_str()); return ""; }
	for (size_t slash = out.find('/', 1); slash != std::string::npos; slash = out.find('/', slash + 1))
		mkdir(out.substr(0, slash).c_str(), 0755);
	bool saved = SDL_SaveFile(out.c_str(), data, size);
	if (!saved) fprintf(stderr, "recomp: cannot unpack %s: %s\n", asset.c_str(), SDL_GetError());
	SDL_free(data);
	return saved ? out : "";
}
#endif

// Apps keep each game in Games/<id>/: its data in Game/, the launcher executable and the
// touch-control art (iOS: in the bundle; the Mac apps: RECOMP_GAMES_DIR; Android: the data in
// RECOMP_GAMES_DIR, the rest in the app). Running from the checkout, RECOMP_GAME and RECOMP_EXE say
// where things are instead.
static void SetGamePaths()
{
	std::string base;
#if TARGET_OS_IOS
	base = std::string(SDL_GetBasePath()) + "Games/";
#else
	if (const char* dir = getenv("RECOMP_GAMES_DIR")) base = std::string(dir) + "/";
#endif
	if (base.empty()) return;
	std::string dir = base + Game->id + "/";
	setenv("RECOMP_GAME", (dir + "Game").c_str(), 1);
	setenv("RECOMP_EXE", (dir + GAME_EXE).c_str(), 1);
	setenv("RECOMP_CONTROLS", (dir + "controls.rgba").c_str(), 1);
#ifdef __ANDROID__
	if (!Game->run)
	{
		std::string asset = std::string("Games/") + Game->id + "/";
		std::string exe = AndroidUnpackAsset(asset + GAME_EXE), controls = AndroidUnpackAsset(asset + "controls.rgba");
		if (!exe.empty()) setenv("RECOMP_EXE", exe.c_str(), 1);
		if (!controls.empty()) setenv("RECOMP_CONTROLS", controls.c_str(), 1);
	}
#endif
}

static int GuestMain(int argc, char** argv)
{
	setvbuf(stdout, nullptr, _IOLBF, 0);
	Game = ChooseGame();
	TouchSetKeys();
	SetGamePaths();
	if (Game->run)
	{
		const char* root = getenv("RECOMP_GAME");
		const char* docs = getenv("RECOMP_DOCS");
		if (!root) fatal("set RECOMP_GAME to the game folder");
		std::string user = std::string(docs ? docs : root);
		if (user.back() != '/') user += '/';
		user += GAME_CONFIG_DIR;
		mkdir(user.c_str(), 0755);
		return Game->run(root, user.c_str(), argc, argv);
	}
	M = (uint8_t*)mmap(nullptr, 0x100000000ull, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
	if (M == MAP_FAILED) fatal("cannot reserve guest memory");

	const char* root = getenv("RECOMP_GAME");
	if (!root) fatal("set RECOMP_GAME to the game folder");
	GameRoot = root;
	SystemDir = GameRoot + "/System";
	const char* docs = getenv("RECOMP_DOCS");
	DocsDir = docs ? docs : GameRoot + "/../docs";
	if (DocsDir.back() != '/') DocsDir += '/';
	PrepareConfig();

	GuestGil.lock();
	CPU* c = (CPU*)calloc(1, sizeof(CPU));
	MainCpu = c;
	FINIT(c);
	c->r[4].e = StackBase + StackSize - 64;
	c->fsbase = TebAddr;
	W32(TebAddr, 0xFFFFFFFF);
	W32(TebAddr + 4, StackBase + StackSize);
	W32(TebAddr + 8, StackBase);
	W32(TebAddr + 0x18, TebAddr);

	RegisterShims();
	RegisterDataImports();
	Functions[ReturnToHost] = [](CPU*) {};

	for (unsigned i = 0; i < Game->moduleCount; i++)
	{
		const RecompModule& m = Game->modules[i];
		std::string key = Lower(m.file);
		RecompiledTables[key] = m.functions;
		RecompiledCounts[key] = *m.count;
		RecompiledBases[key] = m.base;
		for (unsigned k = 0; k < *m.copyCount; k++) CopiedCodes.push_back(&m.copies[k]);
	}

	std::string cmd = std::string("Z:\\") + GAME_EXE;
	for (int i = 1; i < argc; i++) { cmd += " "; cmd += argv[i]; }
	// Extra arguments, e.g. a map to start in, for Android, which has no command line (env.txt).
	if (const char* extra = getenv("RECOMP_ARGS"); extra && *extra) { cmd += " "; cmd += extra; }
	CommandLineW = Heap.Alloc((uint32_t)cmd.size() * 2 + 2); PutW(CommandLineW, Widen(cmd));
	CommandLineA = Heap.Alloc((uint32_t)cmd.size() + 1); PutA(CommandLineA, cmd);

	const char* exe = getenv("RECOMP_EXE");
	Module* game = LoadModule(exe ? exe : SystemDir + "/" + GAME_EXE, 0);
	if (!game) fatal("cannot load the launcher executable");
	fprintf(stderr, "recomp: starting launcher at %08x\n", game->entry);
	CallGuest(game->entry, {});
	return 0;
}

#if TARGET_OS_IOS
#include "ios.inc"
#elif defined(__ANDROID__)
#include "android.inc"
#endif

// The guest runs on the main thread (SDL needs it on macOS and iOS). Guest recursion, the script VM
// in particular, runs on the host stack: on macOS the linker gives the main thread a large one.
int main(int argc, char** argv)
{
#if TARGET_OS_IOS
	IosPrepareEnvironment();
	return RunOnLargeStack(argc, argv);
#elif defined(__ANDROID__)
	AndroidPrepareEnvironment();
	return GuestMain(argc, argv);
#else
	return GuestMain(argc, argv);
#endif
}
