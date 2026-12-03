#include <fcntl.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <media/NdkMediaFormat.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../win32/audio_file.h"

/* Music decoding on Android: the file's audio track through the NDK's media extractor and decoder,
   then converted to 16-bit stereo at the mixer's rate (the imports already write 44.1 kHz stereo, so
   that is usually a copy). */

struct AudioFile {
    int fd;
    AMediaExtractor *ex;
    AMediaCodec *codec;
    int rate, channels, out_rate;
    bool input_done, output_done;
    int16_t *pending;              /* decoded but not yet handed out, at the file's rate and layout */
    size_t pending_frames, pending_cap, pending_pos;
    double resample_pos;
};

AudioFile *audio_file_open(const char *path, int rate, uint32_t *frames) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    struct stat st;
    fstat(fd, &st);
    AMediaExtractor *ex = AMediaExtractor_new();
    if (AMediaExtractor_setDataSourceFd(ex, fd, 0, st.st_size) != AMEDIA_OK) {
        AMediaExtractor_delete(ex);
        close(fd);
        return NULL;
    }
    for (size_t t = 0; t < AMediaExtractor_getTrackCount(ex); t++) {
        AMediaFormat *fmt = AMediaExtractor_getTrackFormat(ex, t);
        const char *mime = NULL;
        AMediaFormat_getString(fmt, AMEDIAFORMAT_KEY_MIME, &mime);
        if (!mime || strncmp(mime, "audio/", 6)) {
            AMediaFormat_delete(fmt);
            continue;
        }
        AMediaCodec *codec = AMediaCodec_createDecoderByType(mime);
        if (!codec || AMediaCodec_configure(codec, fmt, NULL, NULL, 0) != AMEDIA_OK || AMediaCodec_start(codec) != AMEDIA_OK) {
            if (codec) AMediaCodec_delete(codec);
            AMediaFormat_delete(fmt);
            break;
        }
        AudioFile *a = calloc(1, sizeof *a);
        a->fd = fd;
        a->ex = ex;
        a->codec = codec;
        a->out_rate = rate;
        int32_t v = 0;
        a->rate = AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_SAMPLE_RATE, &v) && v > 0 ? v : rate;
        a->channels = AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_CHANNEL_COUNT, &v) && v > 0 ? v : 2;
        int64_t us = 0;
        AMediaFormat_getInt64(fmt, AMEDIAFORMAT_KEY_DURATION, &us);
        *frames = (uint32_t)((double)us / 1e6 * rate);
        AMediaFormat_delete(fmt);
        AMediaExtractor_selectTrack(ex, t);
        return a;
    }
    AMediaExtractor_delete(ex);
    close(fd);
    return NULL;
}

static double now_seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + t.tv_nsec / 1e9;
}

/* Feeds the decoder and collects its output until there is some or the file has ended. A decoder
   that fails, or makes no progress for 15 seconds, ends the file rather than hanging its caller; a
   busy device can be slow, so the limit is generous. */
static void decode_more(AudioFile *a) {
    double last_progress = now_seconds();
    while (!a->output_done) {
        if (now_seconds() - last_progress > 15) {
            a->output_done = true;
            break;
        }
        if (!a->input_done) {
            ssize_t in = AMediaCodec_dequeueInputBuffer(a->codec, 2000);
            if (in >= 0) {
                last_progress = now_seconds();
                size_t cap;
                uint8_t *buf = AMediaCodec_getInputBuffer(a->codec, (size_t)in, &cap);
                ssize_t n = AMediaExtractor_readSampleData(a->ex, buf, cap);
                if (n < 0) {
                    AMediaCodec_queueInputBuffer(a->codec, (size_t)in, 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                    a->input_done = true;
                } else {
                    AMediaCodec_queueInputBuffer(a->codec, (size_t)in, 0, (size_t)n, AMediaExtractor_getSampleTime(a->ex), 0);
                    AMediaExtractor_advance(a->ex);
                }
            }
        }
        AMediaCodecBufferInfo info;
        ssize_t out = AMediaCodec_dequeueOutputBuffer(a->codec, &info, 2000);
        if (out == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            AMediaFormat *fmt = AMediaCodec_getOutputFormat(a->codec);
            int32_t v;
            if (AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_SAMPLE_RATE, &v) && v > 0) a->rate = v;
            if (AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_CHANNEL_COUNT, &v) && v > 0) a->channels = v;
            AMediaFormat_delete(fmt);
            continue;
        }
        if (out == AMEDIACODEC_INFO_TRY_AGAIN_LATER || out == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
        if (out < 0) {
            a->output_done = true;
            break;
        }
        last_progress = now_seconds();
        size_t size;
        uint8_t *buf = AMediaCodec_getOutputBuffer(a->codec, (size_t)out, &size);
        size_t frames = info.size / (2 * (size_t)a->channels);
        if (a->pending_pos) {
            /* Downsampling can step past the end of what was decoded; the overshoot carries into the new data. */
            size_t drop = a->pending_pos < a->pending_frames ? a->pending_pos : a->pending_frames;
            memmove(a->pending, a->pending + drop * a->channels, (a->pending_frames - drop) * 2 * a->channels);
            a->pending_frames -= drop;
            a->pending_pos -= drop;
        }
        if (a->pending_frames + frames > a->pending_cap) {
            a->pending_cap = (a->pending_frames + frames) * 2;
            a->pending = realloc(a->pending, a->pending_cap * 2 * a->channels);
        }
        memcpy(a->pending + a->pending_frames * a->channels, buf + info.offset, frames * 2 * a->channels);
        a->pending_frames += frames;
        AMediaCodec_releaseOutputBuffer(a->codec, (size_t)out, false);
        if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) a->output_done = true;
        if (frames) return;
    }
}

uint32_t audio_file_read(AudioFile *a, int16_t *out, uint32_t frames) {
    uint32_t done = 0;
    double step = (double)a->rate / a->out_rate;
    while (done < frames) {
        size_t at = a->pending_pos + (size_t)a->resample_pos;
        if (at >= a->pending_frames) {
            if (a->output_done) break;
            decode_more(a);
            continue;
        }
        const int16_t *src = a->pending + at * a->channels;
        out[2 * done] = src[0];
        out[2 * done + 1] = a->channels > 1 ? src[1] : src[0];
        done++;
        a->resample_pos += step;
        size_t whole = (size_t)a->resample_pos;
        a->pending_pos += whole;
        a->resample_pos -= (double)whole;
    }
    return done;
}

void audio_file_close(AudioFile *a) {
    AMediaCodec_stop(a->codec);
    AMediaCodec_delete(a->codec);
    AMediaExtractor_delete(a->ex);
    close(a->fd);
    free(a->pending);
    free(a);
}
