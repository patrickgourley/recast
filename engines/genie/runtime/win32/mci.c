#include <AudioToolbox/AudioToolbox.h>
#include <dirent.h>
#include <pthread.h>
#include <unistd.h>

#include "win32.h"

/* MCI "cdaudio" emulation. The original disc carried the in-game soundtrack
   as Red Book audio tracks, which a .iso image cannot hold, so tracks are read
   from files instead: <music dir>/trackNN.{mp3,m4a,flac,wav,aif,aiff}, where
   the music dir is $AOE_MUSIC_DIR or music/ in the game folder (games/<game>/
   extract.sh puts the soundtrack there). Track 1 is the data track.
   The drive always opens, as a PC's does with a disc in it: the game checks
   for the disc that way before single-player games. Without music files it
   holds just the data track, like the Collector's Edition DVD.

   Without CD audio, Age of Empires plays its MIDI files through the MIDI
   "sequencer" device. Those were rendered to audio at import (name.m4a beside
   name.mid, engines/genie/tools/midi_render.swift), since iOS has no General
   MIDI synthesizer, and play through the same decoder and mixer as the CD;
   track slot 0 holds the file. */

#define MCI_OPEN 0x803
#define MCI_CLOSE 0x804
#define MCI_PLAY 0x806
#define MCI_SEEK 0x807
#define MCI_STOP 0x808
#define MCI_PAUSE 0x809
#define MCI_SET 0x80D
#define MCI_STATUS 0x814
#define MCI_RESUME 0x855
#define MCI_NOTIFY 0x1u
#define MCI_FROM 0x4u
#define MCI_TO 0x8u
#define MCI_TRACK 0x10u
#define MCI_STATUS_ITEM 0x100u
#define MM_MCINOTIFY 0x3B9u
#define MCI_NOTIFY_SUCCESSFUL 1u
#define MCI_MODE_STOP 525u
#define MCI_MODE_PLAY 526u
#define MCI_MODE_PAUSE 529u
#define MCIERR_DEVICE_NOT_READY 276u
#define CD_DEVICE_ID 1u
#define SEQ_DEVICE_ID 2u
#define MCI_OPEN_ELEMENT 0x200u
#define MAX_TRACKS 99
#define MIX_RATE 44100

static char track_path[MAX_TRACKS + 1][1024];
static int track_count;
static bool scanned, opened;
static uint32_t playing_device;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int16_t *pcm;
static uint32_t pcm_frames, pcm_ready, pcm_pos;
static int cur_track, end_track;
static bool playing, paused;
static uint32_t notify_hwnd;
static uint64_t decode_gen;

static void scan_tracks(void) {
    if (scanned) return;
    scanned = true;
    char def[1024];
    snprintf(def, sizeof def, "%s/music", game_root);
    const char *dir = getenv("AOE_MUSIC_DIR") ? getenv("AOE_MUSIC_DIR") : def;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        int n;
        char ext[8];
        if (sscanf(e->d_name, "%*[Tt]%*[Rr]%*[Aa]%*[Cc]%*[Kk]%d.%7s", &n, ext) == 2 && n >= 2 && n <= MAX_TRACKS) {
            snprintf(track_path[n], sizeof track_path[n], "%s/%s", dir, e->d_name);
            if (n > track_count) track_count = n;
        }
    }
    closedir(d);
    LOG("cdaudio: %d tracks available in %s", track_count ? track_count - 1 : 0, dir);
}

typedef struct {
    int track;
    uint64_t gen;
} DecodeJob;

/* Decodes a whole track to 16-bit stereo at the mix rate on a background
   thread; the mixer may start playing as soon as the first frames land. */
static void *decode_thread(void *arg) {
    DecodeJob job = *(DecodeJob *)arg;
    free(arg);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)track_path[job.track],
                                                           (CFIndex)strlen(track_path[job.track]), false);
    ExtAudioFileRef f = NULL;
    OSStatus st = ExtAudioFileOpenURL(url, &f);
    CFRelease(url);
    if (st) {
        LOG("cdaudio: cannot open %s (%d)", track_path[job.track], (int)st);
        return NULL;
    }
    AudioStreamBasicDescription src, dst = {.mSampleRate = MIX_RATE,
                                            .mFormatID = kAudioFormatLinearPCM,
                                            .mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked,
                                            .mBytesPerPacket = 4,
                                            .mFramesPerPacket = 1,
                                            .mBytesPerFrame = 4,
                                            .mChannelsPerFrame = 2,
                                            .mBitsPerChannel = 16};
    UInt32 sz = sizeof src;
    SInt64 frames = 0;
    ExtAudioFileGetProperty(f, kExtAudioFileProperty_FileDataFormat, &sz, &src);
    sz = sizeof frames;
    ExtAudioFileGetProperty(f, kExtAudioFileProperty_FileLengthFrames, &sz, &frames);
    ExtAudioFileSetProperty(f, kExtAudioFileProperty_ClientDataFormat, sizeof dst, &dst);
    uint32_t total = (uint32_t)((double)frames * MIX_RATE / (src.mSampleRate ? src.mSampleRate : MIX_RATE)) + 4096;
    int16_t *buf = calloc(total, 4);

    pthread_mutex_lock(&lock);
    if (job.gen != decode_gen) {
        pthread_mutex_unlock(&lock);
        free(buf);
        ExtAudioFileDispose(f);
        return NULL;
    }
    free(pcm);
    pcm = buf;
    pcm_frames = total;
    pcm_ready = 0;
    pcm_pos = 0;
    pthread_mutex_unlock(&lock);

    uint32_t done = 0;
    while (done < total) {
        UInt32 n = total - done < 16384 ? total - done : 16384;
        AudioBufferList bl = {.mNumberBuffers = 1};
        bl.mBuffers[0] = (AudioBuffer){.mNumberChannels = 2, .mDataByteSize = n * 4, .mData = buf + 2 * done};
        if (ExtAudioFileRead(f, &n, &bl) || n == 0) break;
        done += n;
        pthread_mutex_lock(&lock);
        bool stale = job.gen != decode_gen;
        if (!stale) pcm_ready = done;
        pthread_mutex_unlock(&lock);
        if (stale) break;
    }
    pthread_mutex_lock(&lock);
    if (job.gen == decode_gen) pcm_frames = done;
    pthread_mutex_unlock(&lock);
    ExtAudioFileDispose(f);
    return NULL;
}

static void start_track_locked(int track) {
    cur_track = track;
    decode_gen++;
    free(pcm);
    pcm = NULL;
    pcm_frames = pcm_ready = pcm_pos = 0;
    DecodeJob *job = malloc(sizeof *job);
    *job = (DecodeJob){track, decode_gen};
    pthread_t t;
    pthread_create(&t, NULL, decode_thread, job);
    pthread_detach(t);
}

void cdaudio_mix(float *out, int frames, float gain) {
    pthread_mutex_lock(&lock);
    if (!playing || paused || !pcm) {
        pthread_mutex_unlock(&lock);
        return;
    }
    int f = 0;
    for (; f < frames && pcm_pos < pcm_ready; f++, pcm_pos++) {
        out[2 * f] += pcm[2 * pcm_pos] / 32768.0f * gain;
        out[2 * f + 1] += pcm[2 * pcm_pos + 1] / 32768.0f * gain;
    }
    bool finished = pcm_pos >= pcm_frames && pcm_ready == pcm_frames;
    if (finished) {
        int next = cur_track + 1;
        if (next < end_track && next <= track_count && track_path[next][0]) {
            start_track_locked(next);
        } else {
            playing = false;
            if (notify_hwnd) win_post_message(notify_hwnd, MM_MCINOTIFY, MCI_NOTIFY_SUCCESSFUL, playing_device);
            notify_hwnd = 0;
            playing_device = 0;
        }
    }
    pthread_mutex_unlock(&lock);
}

static uint32_t track_seconds(int t) {
    if (t < 2 || t > track_count || !track_path[t][0]) return 0;
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)track_path[t],
                                                           (CFIndex)strlen(track_path[t]), false);
    AudioFileID af;
    Float64 secs = 0;
    if (!AudioFileOpenURL(url, kAudioFileReadPermission, 0, &af)) {
        UInt32 sz = sizeof secs;
        AudioFileGetProperty(af, kAudioFilePropertyEstimatedDuration, &sz, &secs);
        AudioFileClose(af);
    }
    CFRelease(url);
    return (uint32_t)secs;
}

static uint32_t msf(uint32_t secs) { return (secs / 60) | ((secs % 60) << 8); }

static uint32_t mci_status(uint32_t flags, uint32_t parms) {
    uint32_t item = MEM32(parms + 8), track = MEM32(parms + 12);
    uint32_t r = 0;
    switch (item) {
    case 1:
        r = msf(flags & MCI_TRACK ? track_seconds((int)track) : 0);
        break;
    case 2:
        pthread_mutex_lock(&lock);
        r = (uint32_t)cur_track | (msf(pcm_pos / MIX_RATE) << 8);
        pthread_mutex_unlock(&lock);
        break;
    case 3:
        r = (uint32_t)(track_count ? track_count : 1);
        break;
    case 4:
        r = playing ? (paused ? MCI_MODE_PAUSE : MCI_MODE_PLAY) : MCI_MODE_STOP;
        break;
    case 5:
    case 7:
        r = 1;
        break;
    case 8:
        r = (uint32_t)(cur_track ? cur_track : 2);
        break;
    case 0x4001:
        r = track >= 2 ? 1088 : 1089;
        break;
    }
    MEM32(parms + 4) = r;
    return 0;
}

static uint32_t mci_play(uint32_t flags, uint32_t parms) {
    pthread_mutex_lock(&lock);
    int from = flags & MCI_FROM ? (int)(MEM32(parms + 4) & 0xFF) : cur_track;
    end_track = flags & MCI_TO ? (int)(MEM32(parms + 8) & 0xFF) : track_count + 1;
    /* The game plays "to" the last track's number, which would leave that track out (and
       play nothing from the original CD, whose soundtrack is one track): it means the end. */
    if (end_track >= track_count) end_track = track_count + 1;
    if (end_track <= from) end_track = from + 1;
    if (from < 2) from = 2;
    notify_hwnd = flags & MCI_NOTIFY ? MEM32(parms) : 0;
    bool resume = !(flags & MCI_FROM) && paused && pcm;
    if (!resume) start_track_locked(from);
    playing_device = CD_DEVICE_ID;
    playing = true;
    paused = false;
    pthread_mutex_unlock(&lock);
    LOG("cdaudio: play track %d..%d%s", from, end_track - 1, resume ? " (resume)" : "");
    return 0;
}

/* MCI_OPEN_PARMS: callback, device ID, device type, element (the file), alias. */
static uint32_t seq_open(uint32_t parms) {
    char path[1024];
    const char *element = gstr(MEM32(parms + 12));
    track_path[0][0] = 0;
    if (element && host_path(element, path, sizeof path)) {
        char *dot = strrchr(path, '.');
        if (dot) snprintf(dot, sizeof path - (size_t)(dot - path), ".m4a");
        if (access(path, R_OK) == 0) snprintf(track_path[0], sizeof track_path[0], "%s", path);
        else LOG("sequencer: no rendered copy of %s", element);
    }
    MEM32(parms + 4) = SEQ_DEVICE_ID;
    return 0;
}

static uint32_t seq_play(uint32_t flags, uint32_t parms) {
    if (!track_path[0][0]) return 0;
    pthread_mutex_lock(&lock);
    notify_hwnd = flags & MCI_NOTIFY ? MEM32(parms) : 0;
    end_track = 1;
    playing_device = SEQ_DEVICE_ID;
    start_track_locked(0);
    playing = true;
    paused = false;
    pthread_mutex_unlock(&lock);
    LOG("sequencer: play %s", track_path[0]);
    return 0;
}

WINAPI_SHIM(WINMM, mciSendCommandA, 4) {
    uint32_t dev = ARG(0), msg = ARG(1), flags = ARG(2), parms = ARG(3);
    if (trace_calls) LOG("mciSendCommandA(dev=%u msg=%x flags=%x)", dev, msg, flags);
    switch (msg) {
    case MCI_OPEN:
        if (flags & MCI_OPEN_ELEMENT) return seq_open(parms);
        scan_tracks();
        opened = true;
        MEM32(parms + 4) = CD_DEVICE_ID;
        return 0;
    case MCI_CLOSE:
    case MCI_STOP:
        pthread_mutex_lock(&lock);
        if (playing_device && dev != playing_device) {
            pthread_mutex_unlock(&lock);
            return 0;
        }
        playing = paused = false;
        notify_hwnd = 0;
        playing_device = 0;
        if (msg == MCI_CLOSE) {
            decode_gen++;
            free(pcm);
            pcm = NULL;
            pcm_frames = pcm_ready = pcm_pos = 0;
            if (dev == CD_DEVICE_ID) opened = false;
        }
        pthread_mutex_unlock(&lock);
        return 0;
    case MCI_PAUSE:
        paused = playing;
        return 0;
    case MCI_RESUME:
        paused = false;
        return 0;
    case MCI_PLAY:
        if (dev == SEQ_DEVICE_ID) return seq_play(flags, parms);
        if (!opened) return MCIERR_DEVICE_NOT_READY;
        return track_count >= 2 ? mci_play(flags, parms) : 0;
    case MCI_SEEK:
    case MCI_SET:
        return 0;
    case MCI_STATUS:
        return flags & MCI_STATUS_ITEM ? mci_status(flags, parms) : 0;
    }
    return 0;
}
