#include <SDL3/SDL.h>
#include <pthread.h>
#include <math.h>

#include "win32.h"

#define MAX_BUFFERS 1024
#define OUT_RATE 44100
#define DS_OK 0u
#define DSERR_INVALIDPARAM 0x80070057u
#define DSBCAPS_PRIMARYBUFFER 0x1u
#define DSBPLAY_LOOPING 0x1u
#define DSBLOCK_FROMWRITECURSOR 0x1u
#define DSBLOCK_ENTIREBUFFER 0x2u
#define DSBSTATUS_PLAYING 0x1u
#define DSBSTATUS_LOOPING 0x4u

/* PCM storage is shared between a buffer and its duplicates. */
typedef struct {
    uint32_t pcm, bytes;
    int refs;
} PcmData;

typedef struct {
    uint32_t obj;
    PcmData *data;
    uint32_t flags;
    int channels, bits, rate, block;
    int freq;
    int volume, pan;
    bool playing, looping, primary;
    double pos;
} SoundBuffer;

static SoundBuffer buffers[MAX_BUFFERS];
static uint32_t vt_ds, vt_buf, ds_obj;
static pthread_mutex_t mix_lock = PTHREAD_MUTEX_INITIALIZER;
static int master_volume;
static FILE *dump;
static uint32_t dump_bytes;

static const char *const ds_methods[] = {"QueryInterface", "AddRef", "Release", "CreateSoundBuffer",
                                         "GetCaps", "DuplicateSoundBuffer", "SetCooperativeLevel", "Compact",
                                         "GetSpeakerConfig", "SetSpeakerConfig", "Initialize"};
static const char *const buf_methods[] = {
    "QueryInterface", "AddRef", "Release", "GetCaps", "GetCurrentPosition", "GetFormat", "GetVolume",
    "GetPan", "GetFrequency", "GetStatus", "Initialize", "Lock", "Play", "SetCurrentPosition",
    "SetFormat", "SetVolume", "SetPan", "SetFrequency", "Stop", "Unlock", "Restore"};

static SoundBuffer *buffer_from_obj(uint32_t obj) {
    if (!obj) return NULL;
    uint32_t i = MEM32(obj + 8);
    return i > 0 && i < MAX_BUFFERS && buffers[i].obj == obj ? &buffers[i] : NULL;
}

static float db_gain(int hundredths) {
    if (hundredths <= -10000) return 0.0f;
    return powf(10.0f, (float)hundredths / 2000.0f);
}

static float sample_at(const SoundBuffer *b, uint32_t frame, int ch) {
    uint32_t off = frame * (uint32_t)b->block + (uint32_t)(ch < b->channels ? ch : 0) * (uint32_t)(b->bits / 8);
    if (b->bits == 8) return ((float)MEM8(b->data->pcm + off) - 128.0f) / 128.0f;
    return (float)(int16_t)MEM16(b->data->pcm + off) / 32768.0f;
}

static void mix(Uint8 *stream, int len) {
    float *out = (float *)stream;
    int frames = len / (int)(2 * sizeof(float));
    memset(stream, 0, (size_t)len);
    float master = db_gain(master_volume);
    for (int i = 1; i < MAX_BUFFERS; i++) {
        SoundBuffer *b = &buffers[i];
        if (!b->obj || !b->playing || b->primary || !b->data || b->block <= 0) continue;
        uint32_t total = b->data->bytes / (uint32_t)b->block;
        if (!total) continue;
        float gain = db_gain(b->volume) * master;
        float gl = gain * (b->pan > 0 ? db_gain(-b->pan) : 1.0f);
        float gr = gain * (b->pan < 0 ? db_gain(b->pan) : 1.0f);
        double step = (double)b->freq / OUT_RATE;
        for (int f = 0; f < frames; f++) {
            if (b->pos >= total) {
                if (!b->looping) {
                    b->playing = false;
                    b->pos = 0;
                    break;
                }
                b->pos = fmod(b->pos, (double)total);
            }
            uint32_t fr = (uint32_t)b->pos;
            out[2 * f] += sample_at(b, fr, 0) * gl;
            out[2 * f + 1] += sample_at(b, fr, 1) * gr;
            b->pos += step;
        }
    }
    cdaudio_mix(out, frames, master);
    movie_audio_mix(out, frames, master);
    for (int s = 0; s < 2 * frames; s++) out[s] = out[s] > 1.0f ? 1.0f : out[s] < -1.0f ? -1.0f : out[s];
    if (dump) {
        int16_t pcm[4096];
        for (int s = 0; s < 2 * frames && s < 4096; s++) pcm[s] = (int16_t)(out[s] * 32767.0f);
        fwrite(pcm, sizeof(int16_t), (size_t)(2 * frames < 4096 ? 2 * frames : 4096), dump);
        dump_bytes += (uint32_t)(2 * frames * (int)sizeof(int16_t));
    }
}

static void write_wav_header(void) {
    uint8_t h[44];
    memcpy(h, "RIFF", 4);
    *(uint32_t *)(h + 4) = 36 + dump_bytes;
    memcpy(h + 8, "WAVEfmt ", 8);
    *(uint32_t *)(h + 16) = 16;
    *(uint16_t *)(h + 20) = 1;
    *(uint16_t *)(h + 22) = 2;
    *(uint32_t *)(h + 24) = OUT_RATE;
    *(uint32_t *)(h + 28) = OUT_RATE * 4;
    *(uint16_t *)(h + 32) = 4;
    *(uint16_t *)(h + 34) = 16;
    memcpy(h + 36, "data", 4);
    *(uint32_t *)(h + 40) = dump_bytes;
    fseek(dump, 0, SEEK_SET);
    fwrite(h, 1, sizeof h, dump);
    fflush(dump);
    fseek(dump, 0, SEEK_END);
}

/* SDL asks for more output as the device drains. */
static void SDLCALL feed(void *userdata, SDL_AudioStream *stream, int additional, int total) {
    float buf[2 * 1024];
    while (additional > 0) {
        int len = additional < (int)sizeof buf ? additional : (int)sizeof buf;
        len -= len % (int)(2 * sizeof(float));
        if (len <= 0) break;
        pthread_mutex_lock(&mix_lock);
        mix((Uint8 *)buf, len);
        pthread_mutex_unlock(&mix_lock);
        SDL_PutAudioStreamData(stream, buf, len);
        additional -= len;
    }
}

/* AOE_AUDIO_DUMP=path.wav records the final mix, for checking audio headlessly. */
void audio_dump_finish(void) {
    if (!dump) return;
    pthread_mutex_lock(&mix_lock);
    write_wav_header();
    fclose(dump);
    dump = NULL;
    pthread_mutex_unlock(&mix_lock);
}

/* Opening the output device can stall (CoreAudio has been seen to wait forever
   for its I/O thread), so it happens off the game thread. Mixing state is
   guarded by mix_lock alone and needs no device; sound simply starts once the
   device is up. */
static void *open_device(void *unused) {
    SDL_AudioSpec spec = {.format = SDL_AUDIO_F32, .channels = 2, .freq = OUT_RATE};
    SDL_AudioStream *s = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, feed, NULL);
    if (!s) {
        LOG("DirectSound: SDL_OpenAudioDeviceStream failed: %s", SDL_GetError());
        return NULL;
    }
    SDL_ResumeAudioStreamDevice(s);
    return NULL;
}

bool dsound_device_open(void) {
    static bool started;
    if (started) return true;
    started = true;
    if (getenv("AOE_AUDIO_DUMP")) {
        dump = fopen(getenv("AOE_AUDIO_DUMP"), "wb");
        if (dump) {
            write_wav_header();
            atexit(audio_dump_finish);
        }
    }
    pthread_t t;
    if (pthread_create(&t, NULL, open_device, NULL) == 0) pthread_detach(t);
    return true;
}

static void lock_audio(void) { pthread_mutex_lock(&mix_lock); }
static void unlock_audio(void) { pthread_mutex_unlock(&mix_lock); }

static void set_format(SoundBuffer *b, uint32_t wfx) {
    b->channels = MEM16(wfx + 2) ? MEM16(wfx + 2) : 1;
    b->rate = (int)MEM32(wfx + 4);
    b->bits = MEM16(wfx + 14) == 8 ? 8 : 16;
    b->block = b->channels * b->bits / 8;
    b->freq = b->rate;
}

static SoundBuffer *new_buffer(void) {
    for (int i = 1; i < MAX_BUFFERS; i++) {
        if (!buffers[i].obj) {
            SoundBuffer *b = &buffers[i];
            memset(b, 0, sizeof *b);
            b->obj = com_object(vt_buf, 0);
            MEM32(b->obj + 8) = (uint32_t)i;
            return b;
        }
    }
    LOG("DirectSound: out of sound buffers");
    return NULL;
}

static void init_vtables(void) {
    if (vt_ds) return;
    vt_ds = com_vtable("IDirectSound", NULL, ds_methods, 11);
    vt_buf = com_vtable("IDirectSoundBuffer", NULL, buf_methods, 21);
}

WINAPI_SHIM(DSOUND, DirectSoundCreate, 3) {
    init_vtables();
    if (!dsound_device_open()) {
        MEM32(ARG(1)) = 0;
        return 0x88780078u;
    }
    if (!ds_obj) ds_obj = com_object(vt_ds, 0);
    else MEM32(ds_obj + 4)++;
    MEM32(ARG(1)) = ds_obj;
    LOG("DirectSoundCreate -> %08x (SDL audio %d Hz stereo)", ds_obj, OUT_RATE);
    return DS_OK;
}

WINAPI_SHIM(DSOUND, DirectSoundEnumerateA, 2) { return DS_OK; }

WINAPI_SHIM(IDirectSound, QueryInterface, 3) {
    MEM32(ARG(2)) = 0;
    return E_NOINTERFACE;
}
WINAPI_SHIM(IDirectSound, AddRef, 1) { return ++MEM32(ARG(0) + 4); }
WINAPI_SHIM(IDirectSound, Release, 1) { return MEM32(ARG(0) + 4) ? --MEM32(ARG(0) + 4) : 0; }
WINAPI_SHIM(IDirectSound, SetCooperativeLevel, 3) { return DS_OK; }
WINAPI_SHIM(IDirectSound, Compact, 1) { return DS_OK; }
WINAPI_SHIM(IDirectSound, Initialize, 2) { return DS_OK; }
WINAPI_SHIM(IDirectSound, SetSpeakerConfig, 2) { return DS_OK; }

WINAPI_SHIM(IDirectSound, GetSpeakerConfig, 2) {
    MEM32(ARG(1)) = 4;
    return DS_OK;
}

WINAPI_SHIM(IDirectSound, GetCaps, 2) {
    uint32_t caps = ARG(1), size = MEM32(caps);
    memset(M + caps + 4, 0, size > 4 && size <= 256 ? size - 4 : 92);
    MEM32(caps + 4) = 0x0F | 0x400 | 0x800 | 0x0F00;
    MEM32(caps + 8) = 100;
    MEM32(caps + 12) = 100000;
    MEM32(caps + 20) = 256;
    MEM32(caps + 24) = 256;
    return DS_OK;
}

WINAPI_SHIM(IDirectSound, CreateSoundBuffer, 4) {
    uint32_t desc = ARG(1), out = ARG(2);
    uint32_t flags = MEM32(desc + 4), bytes = MEM32(desc + 8), wfx = MEM32(desc + 16);
    lock_audio();
    SoundBuffer *b = new_buffer();
    if (!b) {
        unlock_audio();
        return 0x8007000Eu;
    }
    b->flags = flags;
    b->primary = (flags & DSBCAPS_PRIMARYBUFFER) != 0;
    if (wfx) set_format(b, wfx);
    else {
        b->channels = 2, b->bits = 16, b->rate = b->freq = 22050;
        b->block = 4;
    }
    b->data = calloc(1, sizeof *b->data);
    b->data->refs = 1;
    if (!b->primary) {
        b->data->bytes = bytes;
        b->data->pcm = gcalloc(bytes ? bytes : 1);
    }
    unlock_audio();
    MEM32(out) = b->obj;
    if (trace_calls) LOG("CreateSoundBuffer(flags=%x bytes=%u %dHz %dbit %dch) -> %08x", flags, bytes, b->rate, b->bits,
                         b->channels, b->obj);
    return DS_OK;
}

WINAPI_SHIM(IDirectSound, DuplicateSoundBuffer, 3) {
    SoundBuffer *src = buffer_from_obj(ARG(1));
    if (!src) return DSERR_INVALIDPARAM;
    lock_audio();
    SoundBuffer *b = new_buffer();
    if (!b) {
        unlock_audio();
        return 0x8007000Eu;
    }
    uint32_t obj = b->obj;
    *b = *src;
    b->obj = obj;
    b->playing = false;
    b->pos = 0;
    b->data->refs++;
    unlock_audio();
    MEM32(ARG(2)) = b->obj;
    return DS_OK;
}

WINAPI_SHIM(IDirectSoundBuffer, QueryInterface, 3) {
    MEM32(ARG(2)) = 0;
    return E_NOINTERFACE;
}
WINAPI_SHIM(IDirectSoundBuffer, AddRef, 1) { return ++MEM32(ARG(0) + 4); }

WINAPI_SHIM(IDirectSoundBuffer, Release, 1) {
    uint32_t obj = ARG(0);
    if (MEM32(obj + 4) && --MEM32(obj + 4)) return MEM32(obj + 4);
    SoundBuffer *b = buffer_from_obj(obj);
    if (!b) return 0;
    lock_audio();
    PcmData *d = b->data;
    b->obj = 0;
    b->playing = false;
    if (d && --d->refs == 0) {
        gfree(d->pcm);
        free(d);
    }
    unlock_audio();
    gfree(obj);
    return 0;
}

WINAPI_SHIM(IDirectSoundBuffer, GetCaps, 2) {
    SoundBuffer *b = buffer_from_obj(ARG(0));
    if (!b) return DSERR_INVALIDPARAM;
    MEM32(ARG(1) + 4) = b->flags;
    MEM32(ARG(1) + 8) = b->data ? b->data->bytes : 0;
    MEM32(ARG(1) + 12) = 0;
    MEM32(ARG(1) + 16) = 0;
    return DS_OK;
}

static uint32_t play_cursor(const SoundBuffer *b) {
    if (!b->data || !b->data->bytes) return 0;
    return ((uint32_t)b->pos * (uint32_t)b->block) % b->data->bytes;
}

/* DirectSound keeps the write cursor slightly ahead of the play cursor; ~15ms
   is the conventional safety margin streaming code expects. */
static uint32_t write_cursor(const SoundBuffer *b) {
    if (!b->data || !b->data->bytes) return 0;
    uint32_t ahead = ((uint32_t)b->freq * 15 / 1000) * (uint32_t)b->block;
    return (play_cursor(b) + (b->playing ? ahead : 0)) % b->data->bytes;
}

WINAPI_SHIM(IDirectSoundBuffer, GetCurrentPosition, 3) {
    SoundBuffer *b = buffer_from_obj(ARG(0));
    if (!b) return DSERR_INVALIDPARAM;
    lock_audio();
    if (ARG(1)) MEM32(ARG(1)) = play_cursor(b);
    if (ARG(2)) MEM32(ARG(2)) = write_cursor(b);
    unlock_audio();
    return DS_OK;
}

WINAPI_SHIM(IDirectSoundBuffer, SetCurrentPosition, 2) {
    SoundBuffer *b = buffer_from_obj(ARG(0));
    if (!b) return DSERR_INVALIDPARAM;
    lock_audio();
    b->pos = b->block ? (double)(ARG(1) / (uint32_t)b->block) : 0;
    unlock_audio();
    return DS_OK;
}

WINAPI_SHIM(IDirectSoundBuffer, GetFormat, 4) {
    SoundBuffer *b = buffer_from_obj(ARG(0));
    if (!b) return DSERR_INVALIDPARAM;
    uint32_t wfx = ARG(1);
    if (ARG(3)) MEM32(ARG(3)) = 18;
    if (!wfx) return DS_OK;
    MEM16(wfx) = 1;
    MEM16(wfx + 2) = (uint16_t)b->channels;
    MEM32(wfx + 4) = (uint32_t)b->rate;
    MEM32(wfx + 8) = (uint32_t)(b->rate * b->block);
    MEM16(wfx + 12) = (uint16_t)b->block;
    MEM16(wfx + 14) = (uint16_t)b->bits;
    if (ARG(2) >= 18) MEM16(wfx + 16) = 0;
    return DS_OK;
}

WINAPI_SHIM(IDirectSoundBuffer, SetFormat, 2) {
    SoundBuffer *b = buffer_from_obj(ARG(0));
    if (!b || !ARG(1)) return DSERR_INVALIDPARAM;
    lock_audio();
    set_format(b, ARG(1));
    unlock_audio();
    return DS_OK;
}

WINAPI_SHIM(IDirectSoundBuffer, GetVolume, 2) {
    SoundBuffer *b = buffer_from_obj(ARG(0));
    if (!b) return DSERR_INVALIDPARAM;
    MEM32(ARG(1)) = (uint32_t)(b->primary ? master_volume : b->volume);
    return DS_OK;
}

WINAPI_SHIM(IDirectSoundBuffer, SetVolume, 2) {
    SoundBuffer *b = buffer_from_obj(ARG(0));
    if (!b) return DSERR_INVALIDPARAM;
    int v = (int)ARG(1);
    v = v > 0 ? 0 : v < -10000 ? -10000 : v;
    if (b->primary) master_volume = v;
    else b->volume = v;
    return DS_OK;
}

WINAPI_SHIM(IDirectSoundBuffer, GetPan, 2) {
    SoundBuffer *b = buffer_from_obj(ARG(0));
    if (!b) return DSERR_INVALIDPARAM;
    MEM32(ARG(1)) = (uint32_t)b->pan;
    return DS_OK;
}

WINAPI_SHIM(IDirectSoundBuffer, SetPan, 2) {
    SoundBuffer *b = buffer_from_obj(ARG(0));
    if (!b) return DSERR_INVALIDPARAM;
    int p = (int)ARG(1);
    b->pan = p > 10000 ? 10000 : p < -10000 ? -10000 : p;
    return DS_OK;
}

WINAPI_SHIM(IDirectSoundBuffer, GetFrequency, 2) {
    SoundBuffer *b = buffer_from_obj(ARG(0));
    if (!b) return DSERR_INVALIDPARAM;
    MEM32(ARG(1)) = (uint32_t)b->freq;
    return DS_OK;
}

WINAPI_SHIM(IDirectSoundBuffer, SetFrequency, 2) {
    SoundBuffer *b = buffer_from_obj(ARG(0));
    if (!b) return DSERR_INVALIDPARAM;
    b->freq = ARG(1) ? (int)ARG(1) : b->rate;
    return DS_OK;
}

WINAPI_SHIM(IDirectSoundBuffer, GetStatus, 2) {
    SoundBuffer *b = buffer_from_obj(ARG(0));
    if (!b) return DSERR_INVALIDPARAM;
    MEM32(ARG(1)) = (b->playing ? DSBSTATUS_PLAYING : 0) | (b->playing && b->looping ? DSBSTATUS_LOOPING : 0);
    return DS_OK;
}

WINAPI_SHIM(IDirectSoundBuffer, Initialize, 3) { return DS_OK; }
WINAPI_SHIM(IDirectSoundBuffer, Restore, 1) { return DS_OK; }

WINAPI_SHIM(IDirectSoundBuffer, Play, 4) {
    SoundBuffer *b = buffer_from_obj(ARG(0));
    if (!b) return DSERR_INVALIDPARAM;
    lock_audio();
    b->playing = true;
    b->looping = (ARG(3) & DSBPLAY_LOOPING) != 0;
    unlock_audio();
    if (dump) {
        double sum = 0;
        uint32_t frames = b->data && b->block ? b->data->bytes / (uint32_t)b->block : 0;
        for (uint32_t f = 0; f < frames; f += 7) sum += sample_at(b, f, 0) * sample_at(b, f, 0);
        LOG("audio %6.2fs play %08x %u bytes %dHz %dbit %dch vol=%d pan=%d loop=%d pos=%.0f rms=%.4f",
            win_time() / 1000.0, b->obj, b->data ? b->data->bytes : 0, b->freq, b->bits, b->channels, b->volume,
            b->pan, b->looping, b->pos, frames ? sqrt(sum / (frames / 7 + 1)) : 0.0);
    }
    return DS_OK;
}

WINAPI_SHIM(IDirectSoundBuffer, Stop, 1) {
    SoundBuffer *b = buffer_from_obj(ARG(0));
    if (!b) return DSERR_INVALIDPARAM;
    lock_audio();
    bool was = b->playing;
    b->playing = false;
    unlock_audio();
    if (dump && was) LOG("audio %6.2fs stop %08x", win_time() / 1000.0, b->obj);
    return DS_OK;
}

WINAPI_SHIM(IDirectSoundBuffer, Lock, 8) {
    SoundBuffer *b = buffer_from_obj(ARG(0));
    if (!b || !b->data || !b->data->bytes) return DSERR_INVALIDPARAM;
    uint32_t size = b->data->bytes, flags = ARG(7);
    uint32_t off = ARG(1), n = ARG(2);
    if (flags & DSBLOCK_FROMWRITECURSOR) off = write_cursor(b);
    if (flags & DSBLOCK_ENTIREBUFFER) n = size;
    off %= size;
    if (n > size) n = size;
    uint32_t first = n < size - off ? n : size - off;
    MEM32(ARG(3)) = b->data->pcm + off;
    MEM32(ARG(4)) = first;
    if (ARG(5)) MEM32(ARG(5)) = first < n ? b->data->pcm : 0;
    if (ARG(6)) MEM32(ARG(6)) = n - first;
    return DS_OK;
}

WINAPI_SHIM(IDirectSoundBuffer, Unlock, 5) { return DS_OK; }
