#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Movie files decoded by the platform (AVFoundation): frames as 0xAARRGGBB,
   audio as interleaved 16-bit stereo at the requested rate. */
typedef struct Movie Movie;

Movie *movie_open(const char *path, int audio_rate);
void movie_close(Movie *m);
int movie_width(const Movie *m);
int movie_height(const Movie *m);
double movie_duration(const Movie *m);
/* Decodes forward to the frame on screen at t seconds; true if it changed. */
bool movie_advance(Movie *m, double t);
const uint32_t *movie_pixels(const Movie *m);
const int16_t *movie_audio(const Movie *m, uint32_t *frames);
