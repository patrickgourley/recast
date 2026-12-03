// WINMM for games that drive the sound card themselves (HP1's Galaxy.dll): multimedia timers and
// waveOut, played through an SDL audio stream. Mixer, aux and MCI devices are reported absent.
// Included into runtime.cpp after sync.inc.

// Debugging aid: RECOMP_TRACE_WAVEOUT=1 logs timers, buffer writes and completions.
static const bool TraceWaveOut = getenv("RECOMP_TRACE_WAVEOUT") != nullptr;

// Debugging aid: RECOMP_WAVEOUT_DUMP=<file> saves the raw PCM sent to the device.
static void WaveOutDump(const uint8_t* data, size_t length)
{
	static FILE* dump = getenv("RECOMP_WAVEOUT_DUMP") ? fopen(getenv("RECOMP_WAVEOUT_DUMP"), "wb") : nullptr;
	if (dump) { fwrite(data, 1, length, dump); fflush(dump); }
}

struct MMTimer { bool killed = false; };
static std::map<uint32_t, std::shared_ptr<MMTimer>> MMTimers;
static uint32_t NextMMTimer = 1;

struct WaveOut
{
	SDL_AudioStream* stream = nullptr;
	uint32_t callbackType = 0, callback = 0, instance = 0;
	uint64_t written = 0;
	struct Pending { uint32_t header; uint64_t end; };
	std::deque<Pending> pending;
	// A buffer written with WHDR_BEGINLOOP | WHDR_ENDLOOP and endless loops is a ring the game keeps
	// mixing into ahead of the play position (Galaxy.dll does this): the device reads it as it plays,
	// like a sound card's DMA.
	uint32_t ring = 0, ringLength = 0, ringPos = 0;
};
static std::map<uint32_t, WaveOut> WaveOuts;

enum : uint32_t { WOM_OPEN = 0x3BB, WOM_CLOSE = 0x3BC, WOM_DONE = 0x3BD };
enum : uint32_t { WHDR_DONE = 1, WHDR_PREPARED = 2, WHDR_BEGINLOOP = 4, WHDR_ENDLOOP = 8, WHDR_INQUEUE = 0x10 };

// The audio device asks for more: copy it from the ring at the play position. Plain reads of guest
// memory, so no guest lock is needed.
static void SDLCALL WaveOutRingFeed(void* user, SDL_AudioStream* stream, int additional, int)
{
	WaveOut* w = (WaveOut*)user;
	uint8_t chunk[8192];
	while (additional > 0 && w->ringLength)
	{
		int n = std::min<int>(additional, sizeof chunk);
		for (int i = 0; i < n; i++) chunk[i] = M[w->ring + (w->ringPos + i) % w->ringLength];
		SDL_PutAudioStreamData(stream, chunk, n);
		WaveOutDump(chunk, n);
		w->ringPos = (w->ringPos + n) % w->ringLength;
		__atomic_add_fetch(&w->written, (uint64_t)n, __ATOMIC_RELAXED);
		additional -= n;
	}
}

static void WaveOutNotify(uint32_t handle, const WaveOut& w, uint32_t msg, uint32_t header)
{
	switch (w.callbackType)
	{
	case 0x30000: CallGuest(w.callback, { handle, msg, w.instance, header, 0 }); break;  // CALLBACK_FUNCTION
	case 0x20000: PostThreadMsg(w.callback, msg, handle, header); break;                 // CALLBACK_THREAD
	case 0x10000: GuiQueue.push_back({ w.callback, msg, handle, header }); break;        // CALLBACK_WINDOW
	case 0x50000: { auto it = SyncObjects.find(w.callback); if (it != SyncObjects.end()) it->second.signaled = true; break; }  // CALLBACK_EVENT
	}
}

static uint64_t WaveOutPlayed(const WaveOut& w)
{
	int queued = SDL_GetAudioStreamQueued(w.stream);
	return __atomic_load_n(&w.written, __ATOMIC_RELAXED) - (uint64_t)std::max(queued, 0);
}

// Marks the buffers the device has finished with as done and tells the game, as Windows does.
static void WaveOutPollAll()
{
	static bool polling = false;
	if (polling) return;
	polling = true;
	for (auto& [handle, w] : WaveOuts)
	{
		uint64_t played = WaveOutPlayed(w);
		while (!w.pending.empty() && w.pending.front().end <= played)
		{
			uint32_t h = w.pending.front().header;
			w.pending.pop_front();
			W32(h + 16, (R32(h + 16) & ~WHDR_INQUEUE) | WHDR_DONE);
			if (TraceWaveOut) fprintf(stderr, "winmm: done %08x\n", h);
			WaveOutNotify(handle, w, WOM_DONE, h);
		}
	}
	polling = false;
}

static void StartAudioSubsystem()
{
	if (SDL_WasInit(SDL_INIT_AUDIO)) return;
	if (HostHeadless) SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
	if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) fprintf(stderr, "recomp: SDL audio: %s\n", SDL_GetError());
}

static void RegisterWinmmShims()
{
	GuestWaitHook = WaveOutPollAll;
	auto zero = [](CPU*, uint32_t) { return 0u; };

	AddShim("WINMM.dll", "timeBeginPeriod", 4, false, zero);
	AddShim("WINMM.dll", "timeEndPeriod", 4, false, zero);
	AddShim("WINMM.dll", "timeGetDevCaps", 8, false, [](CPU* c, uint32_t) { W32(Arg(c, 0), 1); W32(Arg(c, 0) + 4, 1000000); return 0u; });
	// fuEvent: TIME_PERIODIC 1; TIME_CALLBACK_EVENT_SET 0x10 and _PULSE 0x20 signal an event instead
	// of calling a function. The callback runs on a thread of its own, as on Windows.
	AddShim("WINMM.dll", "timeSetEvent", 20, false, [](CPU* c, uint32_t) {
		uint32_t delay = std::max<uint32_t>(Arg(c, 0), 1), proc = Arg(c, 2), user = Arg(c, 3), flags = Arg(c, 4);
		uint32_t id = NextMMTimer++;
		if (TraceWaveOut) fprintf(stderr, "winmm: timer %u every %u ms, flags %x, proc %08x\n", id, delay, flags, proc);
		auto timer = std::make_shared<MMTimer>();
		MMTimers[id] = timer;
		StartGuestContext([=] {
			uint64_t next = NowMs() + delay;
			for (;;)
			{
				while (NowMs() < next && !timer->killed) GuestWaitTick();
				if (timer->killed) return;
				if (flags & 0x30)
				{
					auto it = SyncObjects.find(proc);
					if (it != SyncObjects.end()) it->second.signaled = true;
				}
				else CallGuest(proc, { id, 0, user, 0, 0 });
				if (!(flags & 1)) return;
				next = std::max(next + delay, NowMs());
			}
		});
		return id; });
	AddShim("WINMM.dll", "timeKillEvent", 4, false, [](CPU* c, uint32_t) -> uint32_t {
		auto it = MMTimers.find(Arg(c, 0));
		if (it == MMTimers.end()) return 97;  // MMSYSERR_INVALPARAM
		it->second->killed = true;
		MMTimers.erase(it);
		return 0; });

	AddShim("WINMM.dll", "waveOutGetNumDevs", 0, false, [](CPU*, uint32_t) { return 1u; });
	auto devCaps = [](CPU* c, uint32_t) {
		uint32_t p = Arg(c, 1);
		memset(M + p, 0, Arg(c, 2));
		W16(p, 1); W16(p + 2, 1); W32(p + 4, 0x0100);
		PutA(p + 8, "recast audio", 32);
		W32(p + 40, 0xFFF); W16(p + 44, 2); W32(p + 48, 0x0C);
		return 0u; };
	AddShim("WINMM.dll", "waveOutGetDevCapsA", 12, false, devCaps);
	AddShim("WINMM.dll", "waveOutOpen", 24, false, [](CPU* c, uint32_t) -> uint32_t {
		uint32_t fmt = Arg(c, 2), flags = Arg(c, 5);
		uint16_t tag = R16(fmt), channels = R16(fmt + 2), bits = R16(fmt + 14);
		uint32_t rate = R32(fmt + 4);
		if (tag != 1 || (bits != 8 && bits != 16) || channels < 1 || channels > 2) return 32;  // WAVERR_BADFORMAT
		if (flags & 1) return 0;  // WAVE_FORMAT_QUERY
		StartAudioSubsystem();
		SDL_AudioSpec spec = { bits == 8 ? SDL_AUDIO_U8 : SDL_AUDIO_S16LE, channels, (int)rate };
		SDL_AudioStream* stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
		if (!stream) { fprintf(stderr, "recomp: waveOutOpen: %s\n", SDL_GetError()); return 1; }
		SDL_ResumeAudioStreamDevice(stream);
		uint32_t handle = NextHandle++;
		WaveOut& w = WaveOuts[handle];
		w.stream = stream; w.callbackType = flags & 0x70000; w.callback = Arg(c, 3); w.instance = Arg(c, 4);
		if (Arg(c, 0)) W32(Arg(c, 0), handle);
		fprintf(stderr, "recomp: waveOut %u Hz, %u-bit, %u channels, callback type %x\n", rate, bits, channels, w.callbackType >> 16);
		WaveOutNotify(handle, w, WOM_OPEN, 0);
		return 0; });
	AddShim("WINMM.dll", "waveOutPrepareHeader", 12, false, [](CPU* c, uint32_t) { uint32_t h = Arg(c, 1); W32(h + 16, R32(h + 16) | WHDR_PREPARED); return 0u; });
	AddShim("WINMM.dll", "waveOutUnprepareHeader", 12, false, [](CPU* c, uint32_t) -> uint32_t {
		uint32_t h = Arg(c, 1);
		if (R32(h + 16) & WHDR_INQUEUE) return 33;  // WAVERR_STILLPLAYING
		W32(h + 16, R32(h + 16) & ~WHDR_PREPARED);
		return 0; });
	AddShim("WINMM.dll", "waveOutWrite", 12, false, [](CPU* c, uint32_t) -> uint32_t {
		auto it = WaveOuts.find(Arg(c, 0));
		if (it == WaveOuts.end()) return 5;  // MMSYSERR_INVALHANDLE
		WaveOut& w = it->second;
		uint32_t h = Arg(c, 1), data = R32(h), length = R32(h + 4);
		W32(h + 16, (R32(h + 16) & ~WHDR_DONE) | WHDR_INQUEUE);
		if (TraceWaveOut) fprintf(stderr, "winmm: write %08x, %u bytes, flags %x, loops %u\n", h, length, R32(h + 16), R32(h + 20));
		if ((R32(h + 16) & (WHDR_BEGINLOOP | WHDR_ENDLOOP)) == (WHDR_BEGINLOOP | WHDR_ENDLOOP) && R32(h + 20) > 1)
		{
			SDL_LockAudioStream(w.stream);
			w.ring = data; w.ringLength = length; w.ringPos = 0;
			SDL_UnlockAudioStream(w.stream);
			SDL_SetAudioStreamGetCallback(w.stream, WaveOutRingFeed, &w);
			return 0;
		}
		SDL_PutAudioStreamData(w.stream, M + data, (int)length);
		WaveOutDump(M + data, length);
		w.written += length;
		w.pending.push_back({ h, w.written });
		WaveOutPollAll();
		return 0; });
	AddShim("WINMM.dll", "waveOutGetPosition", 12, false, [](CPU* c, uint32_t) -> uint32_t {
		auto it = WaveOuts.find(Arg(c, 0));
		if (it == WaveOuts.end()) return 5;
		WaveOutPollAll();
		uint64_t played = WaveOutPlayed(it->second);
		SDL_AudioSpec spec; SDL_GetAudioStreamFormat(it->second.stream, &spec, nullptr);
		uint32_t frame = (uint32_t)(SDL_AUDIO_BYTESIZE(spec.format) * spec.channels), p = Arg(c, 1);
		switch (R32(p))
		{
		case 2: W32(p + 4, (uint32_t)(played / frame)); break;                                       // TIME_SAMPLES
		case 1: W32(p + 4, (uint32_t)(played / frame * 1000 / (uint64_t)spec.freq)); break;           // TIME_MS
		default: W32(p, 4); W32(p + 4, (uint32_t)played); break;                                      // TIME_BYTES
		}
		return 0; });
	AddShim("WINMM.dll", "waveOutReset", 4, false, [](CPU* c, uint32_t) -> uint32_t {
		auto it = WaveOuts.find(Arg(c, 0));
		if (it == WaveOuts.end()) return 5;
		WaveOut& w = it->second;
		SDL_SetAudioStreamGetCallback(w.stream, nullptr, nullptr);
		w.ringLength = 0;
		SDL_ClearAudioStream(w.stream);
		w.written = 0;
		while (!w.pending.empty())
		{
			uint32_t h = w.pending.front().header;
			w.pending.pop_front();
			W32(h + 16, (R32(h + 16) & ~WHDR_INQUEUE) | WHDR_DONE);
			WaveOutNotify(it->first, w, WOM_DONE, h);
		}
		return 0; });
	AddShim("WINMM.dll", "waveOutClose", 4, false, [](CPU* c, uint32_t) -> uint32_t {
		auto it = WaveOuts.find(Arg(c, 0));
		if (it == WaveOuts.end()) return 5;
		WaveOutNotify(it->first, it->second, WOM_CLOSE, 0);
		SDL_DestroyAudioStream(it->second.stream);
		WaveOuts.erase(it);
		return 0; });
	AddShim("WINMM.dll", "waveOutPause", 4, false, [](CPU* c, uint32_t) { auto it = WaveOuts.find(Arg(c, 0)); if (it != WaveOuts.end()) SDL_PauseAudioStreamDevice(it->second.stream); return 0u; });
	AddShim("WINMM.dll", "waveOutRestart", 4, false, [](CPU* c, uint32_t) { auto it = WaveOuts.find(Arg(c, 0)); if (it != WaveOuts.end()) SDL_ResumeAudioStreamDevice(it->second.stream); return 0u; });
	AddShim("WINMM.dll", "waveOutSetVolume", 8, false, zero);
	AddShim("WINMM.dll", "waveOutGetVolume", 8, false, [](CPU* c, uint32_t) { if (Arg(c, 1)) W32(Arg(c, 1), 0xFFFFFFFF); return 0u; });

	auto noDevice = [](CPU*, uint32_t) { return 2u; };  // MMSYSERR_BADDEVICEID
	AddShim("WINMM.dll", "mixerGetNumDevs", 0, false, zero);
	AddShim("WINMM.dll", "mixerGetDevCapsA", 12, false, noDevice);
	AddShim("WINMM.dll", "mixerGetLineInfoA", 12, false, noDevice);
	AddShim("WINMM.dll", "mixerGetControlDetailsA", 12, false, noDevice);
	AddShim("WINMM.dll", "mixerSetControlDetails", 12, false, noDevice);
	AddShim("WINMM.dll", "auxGetNumDevs", 0, false, zero);
	AddShim("WINMM.dll", "auxGetDevCapsA", 12, false, noDevice);
	AddShim("WINMM.dll", "auxSetVolume", 8, false, noDevice);
	AddShim("WINMM.dll", "mciSendCommandA", 16, false, [](CPU*, uint32_t) { return 263u; });  // MCIERR_INVALID_DEVICE_NAME

	// No DirectSound: Galaxy falls back to waveOut.
	AddShim("ole32.dll", "CoCreateInstance", 20, false, [](CPU* c, uint32_t) { if (Arg(c, 4)) W32(Arg(c, 4), 0); return 0x80040154u; });
	AddShim("ADVAPI32.dll", "RegCreateKeyExW", 36, false, [](CPU* c, uint32_t) { W32(Arg(c, 7), 0x9999); if (Arg(c, 8)) W32(Arg(c, 8), 2); return 0u; });
	AddShim("ADVAPI32.dll", "RegOpenKeyExW", 20, false, [](CPU*, uint32_t) { return 2u; });
	AddShim("ADVAPI32.dll", "RegCloseKey", 4, false, zero);
}
