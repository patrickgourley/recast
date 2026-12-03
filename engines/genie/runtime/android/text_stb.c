#include <SDL3/SDL.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

#include "../win32/text.h"

/* Text on Android: Android has no Arial or Times New Roman, so the Liberation fonts stand in (the same
   metrics, so the game's layouts fit), bundled in the app's assets (fonts/) and drawn by stb_truetype. */

struct TextFont {
    stbtt_fontinfo info;
    float scale;
    int ascent, descent;
};

static const char *font_file(const char *face, bool bold) {
    char lower[64] = {0};
    for (int i = 0; face && face[i] && i < 63; i++) lower[i] = (char)tolower((unsigned char)face[i]);
    const char *family = "Sans";
    if (strstr(lower, "courier") || strstr(lower, "mono") || strstr(lower, "fixed")) family = "Mono";
    else if (!strstr(lower, "sans") && (strstr(lower, "times") || strstr(lower, "serif") || strstr(lower, "roman")))
        family = "Serif";
    static char name[64];
    snprintf(name, sizeof name, "fonts/Liberation%s-%s.ttf", family, bold ? "Bold" : "Regular");
    return name;
}

/* Font files stay loaded: stb_truetype reads glyphs from them as it goes. */
static const unsigned char *font_data(const char *file) {
    static struct {
        char name[64];
        void *data;
    } loaded[12];
    for (int i = 0; i < 12; i++)
        if (loaded[i].data && !strcmp(loaded[i].name, file)) return loaded[i].data;
    for (int i = 0; i < 12; i++) {
        if (loaded[i].data) continue;
        loaded[i].data = SDL_LoadFile(file, NULL);
        if (!loaded[i].data) return NULL;
        snprintf(loaded[i].name, sizeof loaded[i].name, "%s", file);
        return loaded[i].data;
    }
    return NULL;
}

TextFont *text_font_open(const char *face, double size, bool bold) {
    const unsigned char *data = font_data(font_file(face, bold));
    if (!data) data = font_data(font_file("", false));
    if (!data) return NULL;
    TextFont *f = calloc(1, sizeof *f);
    stbtt_InitFont(&f->info, data, stbtt_GetFontOffsetForIndex(data, 0));
    f->scale = stbtt_ScaleForMappingEmToPixels(&f->info, (float)size);
    int ascent, descent, gap;
    stbtt_GetFontVMetrics(&f->info, &ascent, &descent, &gap);
    f->ascent = (int)ceilf(ascent * f->scale);
    f->descent = (int)ceilf(-descent * f->scale);
    return f;
}

void text_font_close(TextFont *f) { free(f); }

void text_font_metrics(TextFont *f, int *ascent, int *descent) {
    *ascent = f ? f->ascent : 10;
    *descent = f ? f->descent : 3;
}

/* Windows-1252: Latin-1, except 0x80-0x9F. */
static int codepoint(unsigned char c) {
    static const uint16_t high[32] = {0x20AC, 0,      0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
                                      0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0,      0x017D, 0,
                                      0,      0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
                                      0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0,      0x017E, 0x0178};
    if (c >= 0x80 && c < 0xA0) return high[c - 0x80] ? high[c - 0x80] : '?';
    return c;
}

static float advance(TextFont *f, int cp, int next) {
    int adv, lsb;
    stbtt_GetCodepointHMetrics(&f->info, cp, &adv, &lsb);
    float x = adv * f->scale;
    if (next) x += stbtt_GetCodepointKernAdvance(&f->info, cp, next) * f->scale;
    return x;
}

int text_font_width(TextFont *f, const char *s, int n) {
    if (!f) return n * 6;
    float x = 0;
    for (int i = 0; i < n; i++) x += advance(f, codepoint((unsigned char)s[i]), i + 1 < n ? codepoint((unsigned char)s[i + 1]) : 0);
    return (int)ceilf(x);
}

void text_font_draw(TextFont *f, const char *s, int n, uint8_t *mask, int w, int h, int descent) {
    if (!f) return;
    int baseline = h - descent;
    float x = 0;
    for (int i = 0; i < n; i++) {
        int cp = codepoint((unsigned char)s[i]);
        float shift = x - floorf(x);
        int x0, y0, x1, y1;
        stbtt_GetCodepointBitmapBoxSubpixel(&f->info, cp, f->scale, f->scale, shift, 0, &x0, &y0, &x1, &y1);
        int gw = x1 - x0, gh = y1 - y0;
        if (gw > 0 && gh > 0) {
            unsigned char *glyph = malloc((size_t)(gw * gh));
            stbtt_MakeCodepointBitmapSubpixel(&f->info, glyph, gw, gh, gw, f->scale, f->scale, shift, 0, cp);
            for (int gy = 0; gy < gh; gy++)
                for (int gx = 0; gx < gw; gx++) {
                    int px = (int)floorf(x) + x0 + gx, py = baseline + y0 + gy;
                    if (px < 0 || py < 0 || px >= w || py >= h) continue;
                    uint8_t v = glyph[gy * gw + gx];
                    if (v > mask[py * w + px]) mask[py * w + px] = v;
                }
            free(glyph);
        }
        x += advance(f, cp, i + 1 < n ? codepoint((unsigned char)s[i + 1]) : 0);
    }
}
