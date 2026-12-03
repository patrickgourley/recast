#include <fcntl.h>
#include <media/NdkImageReader.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../win32/audio_file.h"
#include "../win32/movie.h"

/* Movies on Android: the H.264 copies the imports make, decoded by the NDK's media codec into an
   image reader (whose YUV layout every decoder supports) and converted to 0xAARRGGBB; the sound is
   decoded up front, as on Apple. */

struct Movie {
    int fd;
    AMediaExtractor *ex;
    AMediaCodec *codec;
    AImageReader *reader;
    int w, h;
    double duration;
    uint32_t *pixels;
    bool input_done, output_done;
    ssize_t pending;               /* a decoded frame not yet due, or -1 */
    int64_t pending_us;
    bool pending_has_frame;        /* false for an empty end-of-stream buffer */
    int16_t *pcm;
    uint32_t pcm_frames;
};

static void decode_audio(Movie *m, const char *path, int rate) {
    uint32_t frames = 0;
    AudioFile *a = audio_file_open(path, rate, &frames);
    if (!a) return;
    uint32_t cap = frames + (uint32_t)rate, used = 0;
    m->pcm = malloc((size_t)cap * 4);
    for (;;) {
        if (used == cap) {
            cap *= 2;
            m->pcm = realloc(m->pcm, (size_t)cap * 4);
        }
        uint32_t n = audio_file_read(a, m->pcm + 2 * used, cap - used);
        if (!n) break;
        used += n;
    }
    audio_file_close(a);
    m->pcm_frames = used;
}

Movie *movie_open(const char *path, int audio_rate) {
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
        if (!mime || strncmp(mime, "video/", 6)) {
            AMediaFormat_delete(fmt);
            continue;
        }
        Movie *m = calloc(1, sizeof *m);
        m->fd = fd;
        m->ex = ex;
        m->pending = -1;
        AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, &m->w);
        AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, &m->h);
        int64_t us = 0;
        AMediaFormat_getInt64(fmt, AMEDIAFORMAT_KEY_DURATION, &us);
        m->duration = (double)us / 1e6;
        ANativeWindow *window = NULL;
        if (m->w <= 0 || m->h <= 0 || AImageReader_new(m->w, m->h, AIMAGE_FORMAT_YUV_420_888, 3, &m->reader) != AMEDIA_OK ||
            AImageReader_getWindow(m->reader, &window) != AMEDIA_OK || !(m->codec = AMediaCodec_createDecoderByType(mime)) ||
            AMediaCodec_configure(m->codec, fmt, window, NULL, 0) != AMEDIA_OK || AMediaCodec_start(m->codec) != AMEDIA_OK) {
            AMediaFormat_delete(fmt);
            movie_close(m);
            return NULL;
        }
        AMediaFormat_delete(fmt);
        AMediaExtractor_selectTrack(ex, t);
        m->pixels = calloc((size_t)m->w * (size_t)m->h, 4);
        decode_audio(m, path, audio_rate);
        return m;
    }
    AMediaExtractor_delete(ex);
    close(fd);
    return NULL;
}

void movie_close(Movie *m) {
    if (!m) return;
    if (m->codec) {
        AMediaCodec_stop(m->codec);
        AMediaCodec_delete(m->codec);
    }
    if (m->reader) AImageReader_delete(m->reader);
    AMediaExtractor_delete(m->ex);
    close(m->fd);
    free(m->pixels);
    free(m->pcm);
    free(m);
}

int movie_width(const Movie *m) { return m->w; }
int movie_height(const Movie *m) { return m->h; }
double movie_duration(const Movie *m) { return m->duration; }
const uint32_t *movie_pixels(const Movie *m) { return m->pixels; }

const int16_t *movie_audio(const Movie *m, uint32_t *frames) {
    *frames = m->pcm_frames;
    return m->pcm;
}

static uint8_t clamp8(int v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; }

/* The newest frame the reader holds, converted from video-range BT.601 YUV. */
static bool take_frame(Movie *m) {
    AImage *img = NULL;
    if (AImageReader_acquireLatestImage(m->reader, &img) != AMEDIA_OK || !img) return false;
    uint8_t *plane[3];
    int len, stride[3], step[3];
    for (int p = 0; p < 3; p++) {
        AImage_getPlaneData(img, p, &plane[p], &len);
        AImage_getPlaneRowStride(img, p, &stride[p]);
        AImage_getPlanePixelStride(img, p, &step[p]);
    }
    for (int y = 0; y < m->h; y++) {
        const uint8_t *yr = plane[0] + y * stride[0];
        const uint8_t *ur = plane[1] + (y / 2) * stride[1], *vr = plane[2] + (y / 2) * stride[2];
        uint32_t *out = m->pixels + (size_t)y * (size_t)m->w;
        for (int x = 0; x < m->w; x++) {
            int c = (yr[x * step[0]] - 16) * 298, d = ur[(x / 2) * step[1]] - 128, e = vr[(x / 2) * step[2]] - 128;
            out[x] = 0xFF000000u | (uint32_t)clamp8((c + 409 * e + 128) >> 8) << 16 |
                     (uint32_t)clamp8((c - 100 * d - 208 * e + 128) >> 8) << 8 | clamp8((c + 516 * d + 128) >> 8);
        }
    }
    AImage_delete(img);
    return true;
}

bool movie_advance(Movie *m, double t) {
    bool changed = false;
    int64_t due = (int64_t)(t * 1e6);
    for (int spins = 0; spins < 64; spins++) {
        if (m->pending >= 0) {
            if (m->pending_us > due) break;
            AMediaCodec_releaseOutputBuffer(m->codec, (size_t)m->pending, m->pending_has_frame);
            m->pending = -1;
            if (m->pending_has_frame) changed |= take_frame(m);
            continue;
        }
        if (m->output_done) break;
        while (!m->input_done) {
            ssize_t in = AMediaCodec_dequeueInputBuffer(m->codec, 0);
            if (in < 0) break;
            size_t cap;
            uint8_t *buf = AMediaCodec_getInputBuffer(m->codec, (size_t)in, &cap);
            ssize_t n = AMediaExtractor_readSampleData(m->ex, buf, cap);
            if (n < 0) {
                AMediaCodec_queueInputBuffer(m->codec, (size_t)in, 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                m->input_done = true;
            } else {
                AMediaCodec_queueInputBuffer(m->codec, (size_t)in, 0, (size_t)n, AMediaExtractor_getSampleTime(m->ex), 0);
                AMediaExtractor_advance(m->ex);
            }
        }
        AMediaCodecBufferInfo info;
        ssize_t out = AMediaCodec_dequeueOutputBuffer(m->codec, &info, 2000);
        if (out == AMEDIACODEC_INFO_TRY_AGAIN_LATER || out == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED ||
            out == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED)
            continue;
        if (out < 0) {
            m->output_done = true;
            break;
        }
        if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) m->output_done = true;
        m->pending = out;
        m->pending_us = info.presentationTimeUs;
        m->pending_has_frame = info.size > 0;
    }
    /* The reader gets frames a little after they're released; pick up a late one. */
    if (!changed) changed = take_frame(m);
    return changed;
}
