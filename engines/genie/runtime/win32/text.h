#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Text for GDI's TextOut and DrawText, drawn by the platform: CoreText on Apple
   (runtime/apple/text_coretext.c), stb_truetype with the Liberation fonts on
   Android (runtime/android/text_stb.c). Strings are Windows-1252. */
typedef struct TextFont TextFont;

TextFont *text_font_open(const char *face, double size, bool bold);
void text_font_close(TextFont *f);
void text_font_metrics(TextFont *f, int *ascent, int *descent);
int text_font_width(TextFont *f, const char *s, int n);
/* Draws s into an 8-bit coverage mask of w x h (rows from the top), its baseline descent rows above
   the bottom, without antialiasing, as Windows draws these fonts. */
void text_font_draw(TextFont *f, const char *s, int n, uint8_t *mask, int w, int h, int descent);
