// OpenAL and Ogg Vorbis for the recompiled game. Included into runtime.cpp.
// ALAudio.dll's OpenAL32 imports (cdecl) map onto native OpenAL Soft; guest pointers are translated
// and host device/context pointers are exposed to the guest as small handles. The few vorbisfile
// entry points Core and ALAudio use run on native libvorbisfile, keyed by the guest's
// OggVorbis_File address.
#include <AL/al.h>
#include <AL/alc.h>
#include <vorbis/vorbisfile.h>

static std::map<uint32_t, void*> AlHandles;
static uint32_t AlNextHandle = 0x100;
static uint32_t AlHandle(void* p) { if (!p) return 0; uint32_t h = AlNextHandle++; AlHandles[h] = p; return h; }
static void* AlPointer(uint32_t h) { auto it = AlHandles.find(h); return it == AlHandles.end() ? nullptr : it->second; }
static float ArgF32(CPU* c, int i) { float f; uint32_t v = Arg(c, i); memcpy(&f, &v, 4); return f; }

struct GuestVorbis { OggVorbis_File vf; uint32_t info = 0; };
static std::map<uint32_t, GuestVorbis*> Vorbis;

static size_t VorbisRead(void* ptr, size_t size, size_t n, void* src) { return fread(ptr, size, n, (FILE*)src); }
static int VorbisSeek(void* src, ogg_int64_t off, int whence) { return fseek((FILE*)src, (long)off, whence); }
static long VorbisTell(void* src) { return ftell((FILE*)src); }

static bool AlTrace = getenv("RECOMP_AL_TRACE") != nullptr;

static void RegisterAudioShims()
{
	const char* AL = "OpenAL32.dll";
	auto AddAl = [](const char* dll, const char* name, int bytes, bool cd, std::function<uint32_t(CPU*, uint32_t)> fn) {
		AddShim(dll, name, bytes, cd, [name, fn](CPU* c, uint32_t a) {
			uint32_t r = fn(c, a);
			if (AlTrace) fprintf(stderr, "al: %s(%x, %x, %x, %x) -> %x\n", name, Arg(c, 0), Arg(c, 1), Arg(c, 2), Arg(c, 3), r);
			return r; });
	};
	AddShim(AL, "alcOpenDevice", 0, true, [](CPU* c, uint32_t) { return AlHandle(alcOpenDevice(nullptr)); });
	AddAl(AL, "alcCloseDevice", 0, true, [](CPU* c, uint32_t) { return (uint32_t)alcCloseDevice((ALCdevice*)AlPointer(Arg(c, 0))); });
	AddAl(AL, "alcCreateContext", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		std::vector<ALCint> attrs;
		if (uint32_t p = Arg(c, 1)) for (;; p += 4) { int32_t v = (int32_t)R32(p); attrs.push_back(v); if (!v) break; }
		return AlHandle(alcCreateContext((ALCdevice*)AlPointer(Arg(c, 0)), attrs.empty() ? nullptr : attrs.data())); });
	AddAl(AL, "alcMakeContextCurrent", 0, true, [](CPU* c, uint32_t) { return (uint32_t)alcMakeContextCurrent((ALCcontext*)AlPointer(Arg(c, 0))); });
	AddAl(AL, "alcDestroyContext", 0, true, [](CPU* c, uint32_t) { alcDestroyContext((ALCcontext*)AlPointer(Arg(c, 0))); return 0u; });
	AddAl(AL, "alGetError", 0, true, [](CPU*, uint32_t) { return (uint32_t)alGetError(); });
	AddAl(AL, "alDistanceModel", 0, true, [](CPU* c, uint32_t) { alDistanceModel((ALenum)Arg(c, 0)); return 0u; });
	AddAl(AL, "alDopplerFactor", 0, true, [](CPU* c, uint32_t) { alDopplerFactor(ArgF32(c, 0)); return 0u; });
	auto gen = [](void (*fn)(ALsizei, ALuint*)) {
		return [fn](CPU* c, uint32_t) { ALsizei n = (ALsizei)Arg(c, 0); std::vector<ALuint> ids(n); fn(n, ids.data()); for (ALsizei i = 0; i < n; i++) W32(Arg(c, 1) + 4 * i, ids[i]); return 0u; }; };
	auto del = [](void (*fn)(ALsizei, const ALuint*)) {
		return [fn](CPU* c, uint32_t) { ALsizei n = (ALsizei)Arg(c, 0); std::vector<ALuint> ids(n); for (ALsizei i = 0; i < n; i++) ids[i] = R32(Arg(c, 1) + 4 * i); fn(n, ids.data()); return 0u; }; };
	AddAl(AL, "alGenBuffers", 0, true, gen(alGenBuffers));
	AddAl(AL, "alGenSources", 0, true, gen(alGenSources));
	AddAl(AL, "alDeleteBuffers", 0, true, del(alDeleteBuffers));
	AddAl(AL, "alDeleteSources", 0, true, del(alDeleteSources));
	AddAl(AL, "alBufferData", 0, true, [](CPU* c, uint32_t) { alBufferData(Arg(c, 0), (ALenum)Arg(c, 1), M + Arg(c, 2), (ALsizei)Arg(c, 3), (ALsizei)Arg(c, 4)); return 0u; });
	AddAl(AL, "alSourcei", 0, true, [](CPU* c, uint32_t) { alSourcei(Arg(c, 0), (ALenum)Arg(c, 1), (ALint)Arg(c, 2)); return 0u; });
	AddAl(AL, "alSourcef", 0, true, [](CPU* c, uint32_t) { alSourcef(Arg(c, 0), (ALenum)Arg(c, 1), ArgF32(c, 2)); return 0u; });
	AddAl(AL, "alSourcefv", 0, true, [](CPU* c, uint32_t) { float v[6]; memcpy(v, M + Arg(c, 2), sizeof v); alSourcefv(Arg(c, 0), (ALenum)Arg(c, 1), v); return 0u; });
	AddAl(AL, "alListenerfv", 0, true, [](CPU* c, uint32_t) { float v[6]; memcpy(v, M + Arg(c, 1), sizeof v); alListenerfv((ALenum)Arg(c, 0), v); return 0u; });
	AddAl(AL, "alSourcePlay", 0, true, [](CPU* c, uint32_t) { alSourcePlay(Arg(c, 0)); return 0u; });
	AddAl(AL, "alSourceStop", 0, true, [](CPU* c, uint32_t) { alSourceStop(Arg(c, 0)); return 0u; });
	AddAl(AL, "alSourcePause", 0, true, [](CPU* c, uint32_t) { alSourcePause(Arg(c, 0)); return 0u; });
	AddAl(AL, "alSourceRewind", 0, true, [](CPU* c, uint32_t) { alSourceRewind(Arg(c, 0)); return 0u; });
	AddAl(AL, "alSourceQueueBuffers", 0, true, [](CPU* c, uint32_t) {
		ALsizei n = (ALsizei)Arg(c, 1); std::vector<ALuint> ids(n); for (ALsizei i = 0; i < n; i++) ids[i] = R32(Arg(c, 2) + 4 * i);
		alSourceQueueBuffers(Arg(c, 0), n, ids.data()); return 0u; });
	AddAl(AL, "alSourceUnqueueBuffers", 0, true, [](CPU* c, uint32_t) {
		ALsizei n = (ALsizei)Arg(c, 1); std::vector<ALuint> ids(n); alSourceUnqueueBuffers(Arg(c, 0), n, ids.data());
		for (ALsizei i = 0; i < n; i++) W32(Arg(c, 2) + 4 * i, ids[i]); return 0u; });
	AddAl(AL, "alGetSourcei", 0, true, [](CPU* c, uint32_t) { ALint v = 0; alGetSourcei(Arg(c, 0), (ALenum)Arg(c, 1), &v); W32(Arg(c, 2), (uint32_t)v); return (uint32_t)v; });
	AddAl(AL, "alGetBufferi", 0, true, [](CPU* c, uint32_t) { ALint v = 0; alGetBufferi(Arg(c, 0), (ALenum)Arg(c, 1), &v); W32(Arg(c, 2), (uint32_t)v); return 0u; });

	// The rest of OpenAL 1.0, which UE2's ALAudio looks up by name (it refuses to start if any is
	// missing). Strings are copied into guest memory once per query.
	auto guestString = [](const char* s) -> uint32_t {
		static std::map<std::string, uint32_t> copies;
		if (!s) return 0;
		auto it = copies.find(s);
		if (it != copies.end()) return it->second;
		uint32_t n = (uint32_t)strlen(s) + 1, p = Heap.Alloc(n);
		memcpy(M + p, s, n); copies[s] = p; return p; };
	AddAl(AL, "alEnable", 0, true, [](CPU* c, uint32_t) { alEnable((ALenum)Arg(c, 0)); return 0u; });
	AddAl(AL, "alDisable", 0, true, [](CPU* c, uint32_t) { alDisable((ALenum)Arg(c, 0)); return 0u; });
	AddAl(AL, "alIsEnabled", 0, true, [](CPU* c, uint32_t) { return (uint32_t)alIsEnabled((ALenum)Arg(c, 0)); });
	AddAl(AL, "alGetBoolean", 0, true, [](CPU* c, uint32_t) { return (uint32_t)alGetBoolean((ALenum)Arg(c, 0)); });
	AddAl(AL, "alGetInteger", 0, true, [](CPU* c, uint32_t) { return (uint32_t)alGetInteger((ALenum)Arg(c, 0)); });
	AddAl(AL, "alGetFloat", 0, true, [](CPU* c, uint32_t) { FPUSH(c, alGetFloat((ALenum)Arg(c, 0))); return c->r[0].e; });
	AddAl(AL, "alGetDouble", 0, true, [](CPU* c, uint32_t) { FPUSH(c, alGetDouble((ALenum)Arg(c, 0))); return c->r[0].e; });
	AddAl(AL, "alGetBooleanv", 0, true, [](CPU* c, uint32_t) { ALboolean v = 0; alGetBooleanv((ALenum)Arg(c, 0), &v); M[Arg(c, 1)] = v; return 0u; });
	AddAl(AL, "alGetIntegerv", 0, true, [](CPU* c, uint32_t) { ALint v = 0; alGetIntegerv((ALenum)Arg(c, 0), &v); W32(Arg(c, 1), (uint32_t)v); return 0u; });
	AddAl(AL, "alGetFloatv", 0, true, [](CPU* c, uint32_t) { ALfloat v = 0; alGetFloatv((ALenum)Arg(c, 0), &v); memcpy(M + Arg(c, 1), &v, 4); return 0u; });
	AddAl(AL, "alGetDoublev", 0, true, [](CPU* c, uint32_t) { ALdouble v = 0; alGetDoublev((ALenum)Arg(c, 0), &v); memcpy(M + Arg(c, 1), &v, 8); return 0u; });
	AddAl(AL, "alGetString", 0, true, [guestString](CPU* c, uint32_t) { return guestString(alGetString((ALenum)Arg(c, 0))); });
	AddAl(AL, "alIsExtensionPresent", 0, true, [](CPU* c, uint32_t) { return (uint32_t)alIsExtensionPresent(GuestA(Arg(c, 0)).c_str()); });
	AddAl(AL, "alGetProcAddress", 0, true, [](CPU* c, uint32_t) { return 0u; });
	AddAl(AL, "alGetEnumValue", 0, true, [](CPU* c, uint32_t) { return (uint32_t)alGetEnumValue(GuestA(Arg(c, 0)).c_str()); });
	AddAl(AL, "alDopplerVelocity", 0, true, [](CPU* c, uint32_t) { alSpeedOfSound(ArgF32(c, 0) * 343.3f); return 0u; });
	AddAl(AL, "alIsBuffer", 0, true, [](CPU* c, uint32_t) { return (uint32_t)alIsBuffer(Arg(c, 0)); });
	AddAl(AL, "alIsSource", 0, true, [](CPU* c, uint32_t) { return (uint32_t)alIsSource(Arg(c, 0)); });
	AddAl(AL, "alListeneri", 0, true, [](CPU* c, uint32_t) { alListeneri((ALenum)Arg(c, 0), (ALint)Arg(c, 1)); return 0u; });
	AddAl(AL, "alListenerf", 0, true, [](CPU* c, uint32_t) { alListenerf((ALenum)Arg(c, 0), ArgF32(c, 1)); return 0u; });
	AddAl(AL, "alListener3f", 0, true, [](CPU* c, uint32_t) { alListener3f((ALenum)Arg(c, 0), ArgF32(c, 1), ArgF32(c, 2), ArgF32(c, 3)); return 0u; });
	AddAl(AL, "alGetListeneri", 0, true, [](CPU* c, uint32_t) { ALint v = 0; alGetListeneri((ALenum)Arg(c, 0), &v); W32(Arg(c, 1), (uint32_t)v); return 0u; });
	AddAl(AL, "alGetListenerf", 0, true, [](CPU* c, uint32_t) { ALfloat v = 0; alGetListenerf((ALenum)Arg(c, 0), &v); memcpy(M + Arg(c, 1), &v, 4); return 0u; });
	AddAl(AL, "alGetListener3f", 0, true, [](CPU* c, uint32_t) {
		ALfloat v[3] = {}; alGetListener3f((ALenum)Arg(c, 0), &v[0], &v[1], &v[2]);
		for (int i = 0; i < 3; i++) memcpy(M + Arg(c, 1 + i), &v[i], 4); return 0u; });
	// How many floats an alGet*fv parameter fills: vectors are 3, the listener's orientation 6.
	static auto AlFloatCount = [](ALenum p) -> size_t {
		return p == AL_ORIENTATION ? 6 : p == AL_POSITION || p == AL_VELOCITY || p == AL_DIRECTION ? 3 : 1; };
	AddAl(AL, "alGetListenerfv", 0, true, [](CPU* c, uint32_t) { ALfloat v[6] = {}; alGetListenerfv((ALenum)Arg(c, 0), v); memcpy(M + Arg(c, 1), v, AlFloatCount((ALenum)Arg(c, 0)) * 4); return 0u; });
	AddAl(AL, "alSource3f", 0, true, [](CPU* c, uint32_t) { alSource3f(Arg(c, 0), (ALenum)Arg(c, 1), ArgF32(c, 2), ArgF32(c, 3), ArgF32(c, 4)); return 0u; });
	AddAl(AL, "alGetSourcef", 0, true, [](CPU* c, uint32_t) { ALfloat v = 0; alGetSourcef(Arg(c, 0), (ALenum)Arg(c, 1), &v); memcpy(M + Arg(c, 2), &v, 4); return 0u; });
	AddAl(AL, "alGetSourcefv", 0, true, [](CPU* c, uint32_t) { ALfloat v[6] = {}; alGetSourcefv(Arg(c, 0), (ALenum)Arg(c, 1), v); memcpy(M + Arg(c, 2), v, AlFloatCount((ALenum)Arg(c, 1)) * 4); return 0u; });
	AddAl(AL, "alGetBufferf", 0, true, [](CPU* c, uint32_t) { ALfloat v = 0; alGetBufferf(Arg(c, 0), (ALenum)Arg(c, 1), &v); memcpy(M + Arg(c, 2), &v, 4); return 0u; });
	auto sourcesv = [](void (*fn)(ALsizei, const ALuint*)) {
		return [fn](CPU* c, uint32_t) { ALsizei n = (ALsizei)Arg(c, 0); std::vector<ALuint> ids(n); for (ALsizei i = 0; i < n; i++) ids[i] = R32(Arg(c, 1) + 4 * i); fn(n, ids.data()); return 0u; }; };
	AddAl(AL, "alSourcePlayv", 0, true, sourcesv(alSourcePlayv));
	AddAl(AL, "alSourceStopv", 0, true, sourcesv(alSourceStopv));
	AddAl(AL, "alSourcePausev", 0, true, sourcesv(alSourcePausev));
	AddAl(AL, "alSourceRewindv", 0, true, sourcesv(alSourceRewindv));
	AddAl(AL, "alcGetError", 0, true, [](CPU* c, uint32_t) { return (uint32_t)alcGetError((ALCdevice*)AlPointer(Arg(c, 0))); });
	AddAl(AL, "alcGetString", 0, true, [guestString](CPU* c, uint32_t) { return guestString(alcGetString((ALCdevice*)AlPointer(Arg(c, 0)), (ALCenum)Arg(c, 1))); });
	AddAl(AL, "alcGetIntegerv", 0, true, [](CPU* c, uint32_t) {
		ALCsizei n = (ALCsizei)Arg(c, 2); std::vector<ALCint> v(std::max<ALCsizei>(n, 1));
		alcGetIntegerv((ALCdevice*)AlPointer(Arg(c, 0)), (ALCenum)Arg(c, 1), n, v.data());
		for (ALCsizei i = 0; i < n; i++) W32(Arg(c, 3) + 4 * i, (uint32_t)v[i]); return 0u; });
	AddAl(AL, "alcProcessContext", 0, true, [](CPU* c, uint32_t) { alcProcessContext((ALCcontext*)AlPointer(Arg(c, 0))); return 0u; });
	AddAl(AL, "alcSuspendContext", 0, true, [](CPU* c, uint32_t) { alcSuspendContext((ALCcontext*)AlPointer(Arg(c, 0))); return 0u; });
	AddAl(AL, "alcGetCurrentContext", 0, true, [](CPU*, uint32_t) -> uint32_t {
		ALCcontext* cur = alcGetCurrentContext();
		for (auto& [h, p] : AlHandles) if (p == cur) return h;
		return 0; });
	AddAl(AL, "alcGetContextsDevice", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		ALCdevice* d = alcGetContextsDevice((ALCcontext*)AlPointer(Arg(c, 0)));
		for (auto& [h, p] : AlHandles) if (p == d) return h;
		return 0; });

	const char* VF = "vorbisfile.dll";
	AddShim(VF, "ov_open", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		auto it = Files.find(Arg(c, 0)); if (it == Files.end()) return (uint32_t)-1;
		auto* gv = new GuestVorbis();
		ov_callbacks cb = { VorbisRead, VorbisSeek, [](void* src) -> int { return fclose((FILE*)src); }, VorbisTell };
		int r = ov_open_callbacks(it->second.f, &gv->vf, nullptr, 0, cb);
		if (r < 0) { delete gv; return (uint32_t)r; }
		Files.erase(it);
		Vorbis[Arg(c, 1)] = gv;
		return 0; });
	AddShim(VF, "ov_clear", 0, true, [](CPU* c, uint32_t) {
		auto it = Vorbis.find(Arg(c, 0)); if (it == Vorbis.end()) return 0u;
		ov_clear(&it->second->vf); if (it->second->info) Heap.Free(it->second->info); delete it->second; Vorbis.erase(it); return 0u; });
	AddShim(VF, "ov_read", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		auto it = Vorbis.find(Arg(c, 0)); if (it == Vorbis.end()) return (uint32_t)-1;
		int bitstream = 0;
		long n = ov_read(&it->second->vf, (char*)M + Arg(c, 1), (int)Arg(c, 2), (int)Arg(c, 3), (int)Arg(c, 4), (int)Arg(c, 5), &bitstream);
		if (Arg(c, 6)) W32(Arg(c, 6), (uint32_t)bitstream);
		return (uint32_t)n; });
	AddShim(VF, "ov_time_seek", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		auto it = Vorbis.find(Arg(c, 0)); if (it == Vorbis.end()) return (uint32_t)-1;
		return (uint32_t)ov_time_seek(&it->second->vf, RF64(c->r[4].e + 8)); });
	AddShim(VF, "ov_info", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		auto it = Vorbis.find(Arg(c, 0)); if (it == Vorbis.end()) return 0;
		vorbis_info* vi = ov_info(&it->second->vf, (int)Arg(c, 1)); if (!vi) return 0;
		if (!it->second->info) it->second->info = Heap.Alloc(32);
		uint32_t p = it->second->info;
		W32(p, (uint32_t)vi->version); W32(p + 4, (uint32_t)vi->channels); W32(p + 8, (uint32_t)vi->rate);
		W32(p + 12, (uint32_t)vi->bitrate_upper); W32(p + 16, (uint32_t)vi->bitrate_nominal); W32(p + 20, (uint32_t)vi->bitrate_lower); W32(p + 24, (uint32_t)vi->bitrate_window);
		return p; });
	AddShim(VF, "ov_pcm_total", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		auto it = Vorbis.find(Arg(c, 0)); if (it == Vorbis.end()) { c->r[2].e = 0xFFFFFFFF; return (uint32_t)-1; }
		ogg_int64_t n = ov_pcm_total(&it->second->vf, (int)Arg(c, 1)); c->r[2].e = (uint32_t)((uint64_t)n >> 32); return (uint32_t)n; });
	AddShim(VF, "ov_time_total", 0, true, [](CPU* c, uint32_t) -> uint32_t {
		auto it = Vorbis.find(Arg(c, 0)); FPUSH(c, it == Vorbis.end() ? -1.0 : ov_time_total(&it->second->vf, (int)Arg(c, 1))); return c->r[0].e; });
}
