#include <AudioToolbox/AudioToolbox.h>
#include <stdlib.h>
#include <string.h>

#include "../win32/audio_file.h"

struct AudioFile {
    ExtAudioFileRef f;
};

AudioFile *audio_file_open(const char *path, int rate, uint32_t *frames) {
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
    ExtAudioFileRef f = NULL;
    OSStatus st = ExtAudioFileOpenURL(url, &f);
    CFRelease(url);
    if (st) return NULL;
    AudioStreamBasicDescription src, dst = {.mSampleRate = rate,
                                            .mFormatID = kAudioFormatLinearPCM,
                                            .mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked,
                                            .mBytesPerPacket = 4,
                                            .mFramesPerPacket = 1,
                                            .mBytesPerFrame = 4,
                                            .mChannelsPerFrame = 2,
                                            .mBitsPerChannel = 16};
    UInt32 sz = sizeof src;
    SInt64 length = 0;
    ExtAudioFileGetProperty(f, kExtAudioFileProperty_FileDataFormat, &sz, &src);
    sz = sizeof length;
    ExtAudioFileGetProperty(f, kExtAudioFileProperty_FileLengthFrames, &sz, &length);
    ExtAudioFileSetProperty(f, kExtAudioFileProperty_ClientDataFormat, sizeof dst, &dst);
    *frames = (uint32_t)((double)length * rate / (src.mSampleRate ? src.mSampleRate : rate));
    AudioFile *a = malloc(sizeof *a);
    a->f = f;
    return a;
}

uint32_t audio_file_read(AudioFile *a, int16_t *out, uint32_t frames) {
    UInt32 n = frames;
    AudioBufferList bl = {.mNumberBuffers = 1};
    bl.mBuffers[0] = (AudioBuffer){.mNumberChannels = 2, .mDataByteSize = frames * 4, .mData = out};
    if (ExtAudioFileRead(a->f, &n, &bl)) return 0;
    return n;
}

void audio_file_close(AudioFile *a) {
    ExtAudioFileDispose(a->f);
    free(a);
}
