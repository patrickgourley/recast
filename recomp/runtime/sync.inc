// Win32 synchronisation for guest threads: thread ids, critical sections, events, mutexes, waits and
// per-thread message queues. Guest threads run one at a time under GuestGil, so these objects only
// track ownership and signal state; a thread that has to wait gives the lock up until it can go on.
// Included into runtime.cpp.

static thread_local uint32_t GuestThreadId = 1;
static uint32_t NextGuestThreadId = 2;

struct SyncObject
{
	enum Kind { Event, Mutex, Thread } kind;
	bool signaled = false, manualReset = false;
	uint32_t owner = 0, count = 0;
};
static std::map<uint32_t, SyncObject> SyncObjects;

struct CritSec { uint32_t owner = 0, count = 0; };
static std::map<uint32_t, CritSec> CritSecs;  // keyed by the guest CRITICAL_SECTION's address

struct ThreadMsg { uint32_t hwnd, msg, w, l; };
static std::map<uint32_t, std::deque<ThreadMsg>> ThreadQueues;

// Called whenever a guest thread has been waiting, so devices that finish work in the background
// (waveOut buffers) can report it.
static void (*GuestWaitHook)() = nullptr;

static void GuestWaitTick()
{
	GuestGil.unlock();
	usleep(500);
	GuestGil.lock();
	if (GuestWaitHook) GuestWaitHook();
}

static uint64_t NowMs()
{
	struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static uint32_t NewSyncObject(SyncObject::Kind kind, bool signaled, bool manualReset = false)
{
	uint32_t h = NextHandle++;
	SyncObjects[h] = SyncObject{ kind, signaled, manualReset };
	return h;
}

// Whether a wait on h would succeed now. Handles this file doesn't know (files, the process) count
// as signaled.
static bool SyncReady(uint32_t h)
{
	auto it = SyncObjects.find(h);
	if (it == SyncObjects.end()) return true;
	const SyncObject& o = it->second;
	return o.kind == SyncObject::Mutex ? (!o.owner || o.owner == GuestThreadId) : o.signaled;
}

static void SyncAcquire(uint32_t h)
{
	auto it = SyncObjects.find(h);
	if (it == SyncObjects.end()) return;
	SyncObject& o = it->second;
	if (o.kind == SyncObject::Mutex) { o.owner = GuestThreadId; o.count++; }
	else if (o.kind == SyncObject::Event && !o.manualReset) o.signaled = false;
}

static uint32_t WaitForObjects(uint32_t count, const uint32_t* handles, bool all, uint32_t timeout)
{
	uint64_t start = NowMs();
	for (;;)
	{
		if (all)
		{
			bool ready = true;
			for (uint32_t i = 0; i < count; i++) ready &= SyncReady(handles[i]);
			if (ready) { for (uint32_t i = 0; i < count; i++) SyncAcquire(handles[i]); return 0; }
		}
		else
			for (uint32_t i = 0; i < count; i++)
				if (SyncReady(handles[i])) { SyncAcquire(handles[i]); return i; }
		if (timeout != 0xFFFFFFFF && NowMs() - start >= timeout) return 0x102;  // WAIT_TIMEOUT
		GuestWaitTick();
	}
}

static void PostThreadMsg(uint32_t thread, uint32_t msg, uint32_t w, uint32_t l)
{
	ThreadQueues[thread].push_back({ 0, msg, w, l });
}

static void RegisterSyncShims()
{
	AddShim("KERNEL32.dll", "GetCurrentThreadId", 0, false, [](CPU*, uint32_t) { return GuestThreadId; });
	AddShim("KERNEL32.dll", "GetCurrentThread", 0, false, [](CPU*, uint32_t) { return 0xFFFFFFFEu; });
	AddShim("KERNEL32.dll", "SetThreadPriority", 8, false, [](CPU*, uint32_t) { return 1u; });
	AddShim("KERNEL32.dll", "GetThreadPriority", 4, false, [](CPU*, uint32_t) { return 0u; });

	auto initCs = [](CPU* c, uint32_t) { CritSecs[Arg(c, 0)] = {}; return 1u; };
	AddShim("KERNEL32.dll", "InitializeCriticalSection", 4, false, initCs);
	AddShim("KERNEL32.dll", "InitializeCriticalSectionAndSpinCount", 8, false, initCs);
	AddShim("KERNEL32.dll", "DeleteCriticalSection", 4, false, [](CPU* c, uint32_t) { CritSecs.erase(Arg(c, 0)); return 0u; });
	AddShim("KERNEL32.dll", "EnterCriticalSection", 4, false, [](CPU* c, uint32_t) {
		uint32_t p = Arg(c, 0);
		while (CritSecs[p].owner && CritSecs[p].owner != GuestThreadId) GuestWaitTick();
		CritSec& cs = CritSecs[p];
		cs.owner = GuestThreadId; cs.count++;
		return 0u; });
	AddShim("KERNEL32.dll", "TryEnterCriticalSection", 4, false, [](CPU* c, uint32_t) -> uint32_t {
		CritSec& cs = CritSecs[Arg(c, 0)];
		if (cs.owner && cs.owner != GuestThreadId) return 0;
		cs.owner = GuestThreadId; cs.count++;
		return 1; });
	AddShim("KERNEL32.dll", "LeaveCriticalSection", 4, false, [](CPU* c, uint32_t) {
		CritSec& cs = CritSecs[Arg(c, 0)];
		if (cs.count && --cs.count == 0) cs.owner = 0;
		return 0u; });

	auto createEvent = [](CPU* c, uint32_t) { return NewSyncObject(SyncObject::Event, Arg(c, 2) != 0, Arg(c, 1) != 0); };
	AddShim("KERNEL32.dll", "CreateEventA", 16, false, createEvent);
	AddShim("KERNEL32.dll", "CreateEventW", 16, false, createEvent);
	auto setSignal = [](uint32_t h, bool on) -> uint32_t {
		auto it = SyncObjects.find(h);
		if (it == SyncObjects.end()) return 0;
		it->second.signaled = on;
		return 1; };
	AddShim("KERNEL32.dll", "SetEvent", 4, false, [setSignal](CPU* c, uint32_t) { return setSignal(Arg(c, 0), true); });
	AddShim("KERNEL32.dll", "ResetEvent", 4, false, [setSignal](CPU* c, uint32_t) { return setSignal(Arg(c, 0), false); });
	AddShim("KERNEL32.dll", "PulseEvent", 4, false, [setSignal](CPU* c, uint32_t) { return setSignal(Arg(c, 0), false); });

	auto createMutex = [](CPU* c, uint32_t) {
		uint32_t h = NewSyncObject(SyncObject::Mutex, false);
		if (Arg(c, 1)) { SyncObjects[h].owner = GuestThreadId; SyncObjects[h].count = 1; }
		return h; };
	AddShim("KERNEL32.dll", "CreateMutexA", 12, false, createMutex);
	AddShim("KERNEL32.dll", "CreateMutexW", 12, false, createMutex);
	AddShim("KERNEL32.dll", "ReleaseMutex", 4, false, [](CPU* c, uint32_t) -> uint32_t {
		auto it = SyncObjects.find(Arg(c, 0));
		if (it == SyncObjects.end() || it->second.owner != GuestThreadId) return 0;
		if (--it->second.count == 0) it->second.owner = 0;
		return 1; });

	AddShim("KERNEL32.dll", "WaitForSingleObject", 8, false, [](CPU* c, uint32_t) {
		uint32_t h = Arg(c, 0);
		return WaitForObjects(1, &h, false, Arg(c, 1)); });
	AddShim("KERNEL32.dll", "WaitForMultipleObjects", 16, false, [](CPU* c, uint32_t) {
		uint32_t n = std::min<uint32_t>(Arg(c, 0), 64), handles[64];
		for (uint32_t i = 0; i < n; i++) handles[i] = R32(Arg(c, 1) + 4 * i);
		return WaitForObjects(n, handles, Arg(c, 2) != 0, Arg(c, 3)); });

	auto postThread = [](CPU* c, uint32_t) { PostThreadMsg(Arg(c, 0), Arg(c, 1), Arg(c, 2), Arg(c, 3)); return 1u; };
	AddShim("USER32.dll", "PostThreadMessageA", 16, false, postThread);
	AddShim("USER32.dll", "PostThreadMessageW", 16, false, postThread);
	// A worker thread's GetMessage: blocks until something is posted to the thread; WM_QUIT ends it.
	auto getMessage = [](CPU* c, uint32_t) -> uint32_t {
		auto& q = ThreadQueues[GuestThreadId];
		while (q.empty()) GuestWaitTick();
		ThreadMsg m = q.front(); q.pop_front();
		uint32_t p = Arg(c, 0);
		W32(p, m.hwnd); W32(p + 4, m.msg); W32(p + 8, m.w); W32(p + 12, m.l); W32(p + 16, (uint32_t)NowMs()); W32(p + 20, 0); W32(p + 24, 0);
		return m.msg != 0x12; };
	AddShim("USER32.dll", "GetMessageA", 16, false, getMessage);
	AddShim("USER32.dll", "GetMessageW", 16, false, getMessage);

	AddShim("KERNEL32.dll", "CloseHandle", 4, false, [](CPU* c, uint32_t) {
		uint32_t h = Arg(c, 0);
		auto it = Files.find(h);
		if (it != Files.end()) { fclose(it->second.f); Files.erase(it); }
		SyncObjects.erase(h);
		return 1u; });
}
