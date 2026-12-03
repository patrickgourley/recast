#pragma once
#include <stdint.h>

/* Audio files (the music: AAC, MP3, WAV) decoded by the platform: AudioToolbox on Apple
   (runtime/apple/audio_file_apple.c), the NDK's media codecs on Android
   (runtime/android/audio_file_android.c). */
typedef struct AudioFile AudioFile;

/* Opens path decoded to interleaved 16-bit stereo at rate; *frames is its length at that rate,
   possibly estimated. */
AudioFile *audio_file_open(const char *path, int rate, uint32_t *frames);
/* Decodes up to frames frames into out; 0 at the end. */
uint32_t audio_file_read(AudioFile *f, int16_t *out, uint32_t frames);
void audio_file_close(AudioFile *f);
