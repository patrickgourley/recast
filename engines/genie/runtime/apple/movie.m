#import <AVFoundation/AVFoundation.h>

#include "../win32/movie.h"

struct Movie {
    AVAssetReader *reader;
    AVAssetReaderTrackOutput *video;
    CMSampleBufferRef pending;
    uint32_t *pixels;
    int w, h;
    double duration;
    int16_t *pcm;
    uint32_t pcm_frames;
};

static AVAssetReader *reader_for(AVAsset *asset, AVAssetTrack *track, NSDictionary *settings,
                                 AVAssetReaderTrackOutput **out) {
    NSError *err = nil;
    AVAssetReader *r = [AVAssetReader assetReaderWithAsset:asset error:&err];
    if (!r) return nil;
    *out = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track outputSettings:settings];
    (*out).alwaysCopiesSampleData = NO;
    [r addOutput:*out];
    return [r startReading] ? r : nil;
}

static void decode_audio(Movie *m, AVAsset *asset, int rate) {
    AVAssetTrack *track = [[asset tracksWithMediaType:AVMediaTypeAudio] firstObject];
    if (!track) return;
    NSDictionary *settings = @{
        AVFormatIDKey : @(kAudioFormatLinearPCM),
        AVSampleRateKey : @(rate),
        AVNumberOfChannelsKey : @2,
        AVLinearPCMBitDepthKey : @16,
        AVLinearPCMIsFloatKey : @NO,
        AVLinearPCMIsBigEndianKey : @NO,
        AVLinearPCMIsNonInterleaved : @NO,
    };
    AVAssetReaderTrackOutput *out;
    AVAssetReader *r = reader_for(asset, track, settings, &out);
    if (!r) return;
    size_t cap = (size_t)(m->duration * rate + rate) * 4, used = 0;
    uint8_t *buf = malloc(cap);
    CMSampleBufferRef sb;
    while ((sb = [out copyNextSampleBuffer])) {
        CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sb);
        size_t n = bb ? CMBlockBufferGetDataLength(bb) : 0;
        if (used + n > cap) {
            cap = (used + n) * 2;
            buf = realloc(buf, cap);
        }
        if (n) CMBlockBufferCopyDataBytes(bb, 0, n, buf + used);
        used += n;
        CFRelease(sb);
    }
    m->pcm = (int16_t *)buf;
    m->pcm_frames = (uint32_t)(used / 4);
}

Movie *movie_open(const char *path, int audio_rate) {
    @autoreleasepool {
        NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
        AVURLAsset *asset = [AVURLAsset URLAssetWithURL:url options:nil];
        AVAssetTrack *track = [[asset tracksWithMediaType:AVMediaTypeVideo] firstObject];
        if (!track) return NULL;
        Movie *m = calloc(1, sizeof *m);
        CGSize size = track.naturalSize;
        m->w = (int)size.width;
        m->h = (int)size.height;
        m->duration = CMTimeGetSeconds(asset.duration);
        m->pixels = calloc((size_t)(m->w * m->h), 4);
        NSDictionary *settings = @{(id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA)};
        AVAssetReaderTrackOutput *video;
        m->reader = reader_for(asset, track, settings, &video);
        m->video = video;
        if (!m->reader) {
            movie_close(m);
            return NULL;
        }
        decode_audio(m, asset, audio_rate);
        return m;
    }
}

void movie_close(Movie *m) {
    if (!m) return;
    if (m->pending) CFRelease(m->pending);
    [m->reader cancelReading];
    m->reader = nil;
    m->video = nil;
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

/* BGRA in memory is 0xAARRGGBB as a little-endian word, the layout the
   presenter uses, so rows copy straight across. */
static void take_frame(Movie *m, CMSampleBufferRef sb) {
    CVImageBufferRef img = CMSampleBufferGetImageBuffer(sb);
    if (!img) return;
    CVPixelBufferLockBaseAddress(img, kCVPixelBufferLock_ReadOnly);
    const uint8_t *base = CVPixelBufferGetBaseAddress(img);
    size_t stride = CVPixelBufferGetBytesPerRow(img);
    int w = (int)CVPixelBufferGetWidth(img), h = (int)CVPixelBufferGetHeight(img);
    for (int y = 0; y < h && y < m->h; y++)
        memcpy(m->pixels + (size_t)y * (size_t)m->w, base + (size_t)y * stride, (size_t)(w < m->w ? w : m->w) * 4);
    CVPixelBufferUnlockBaseAddress(img, kCVPixelBufferLock_ReadOnly);
}

bool movie_advance(Movie *m, double t) {
    bool changed = false;
    @autoreleasepool {
        for (;;) {
            if (!m->pending) m->pending = [m->video copyNextSampleBuffer];
            if (!m->pending) break;
            if (CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(m->pending)) > t) break;
            take_frame(m, m->pending);
            CFRelease(m->pending);
            m->pending = NULL;
            changed = true;
        }
    }
    return changed;
}
