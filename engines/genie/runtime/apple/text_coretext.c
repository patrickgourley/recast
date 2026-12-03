#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>
#include <math.h>
#include <stdlib.h>

#include "../win32/text.h"

struct TextFont {
    CTFontRef ct;
};

TextFont *text_font_open(const char *face, double size, bool bold) {
    CFStringRef name = CFStringCreateWithCString(NULL, face && face[0] ? face : "Arial", kCFStringEncodingWindowsLatin1);
    CTFontRef base = CTFontCreateWithName(name, size, NULL);
    CFRelease(name);
    if (bold) {
        CTFontRef b = CTFontCreateCopyWithSymbolicTraits(base, size, NULL, kCTFontBoldTrait, kCTFontBoldTrait);
        if (b) {
            CFRelease(base);
            base = b;
        }
    }
    TextFont *f = malloc(sizeof *f);
    f->ct = base;
    return f;
}

void text_font_close(TextFont *f) {
    CFRelease(f->ct);
    free(f);
}

void text_font_metrics(TextFont *f, int *ascent, int *descent) {
    *ascent = (int)ceil(CTFontGetAscent(f->ct));
    *descent = (int)ceil(CTFontGetDescent(f->ct));
}

static CTLineRef make_line(TextFont *f, const char *s, int n) {
    CFStringRef str = CFStringCreateWithBytes(NULL, (const UInt8 *)s, n, kCFStringEncodingWindowsLatin1, false);
    if (!str) str = CFStringCreateWithCString(NULL, "", kCFStringEncodingASCII);
    CFStringRef keys[] = {kCTFontAttributeName};
    CFTypeRef vals[] = {f->ct};
    CFDictionaryRef attrs = CFDictionaryCreate(NULL, (const void **)keys, (const void **)vals, 1,
                                               &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFAttributedStringRef as = CFAttributedStringCreate(NULL, str, attrs);
    CTLineRef line = CTLineCreateWithAttributedString(as);
    CFRelease(as);
    CFRelease(attrs);
    CFRelease(str);
    return line;
}

int text_font_width(TextFont *f, const char *s, int n) {
    if (n <= 0) return 0;
    CTLineRef line = make_line(f, s, n);
    double w = CTLineGetTypographicBounds(line, NULL, NULL, NULL);
    CFRelease(line);
    return (int)ceil(w);
}

void text_font_draw(TextFont *f, const char *s, int n, uint8_t *mask, int w, int h, int descent) {
    CGContextRef ctx = CGBitmapContextCreate(mask, (size_t)w, (size_t)h, 8, (size_t)w, NULL, kCGImageAlphaOnly);
    CGContextSetShouldAntialias(ctx, false);
    CGContextSetShouldSmoothFonts(ctx, false);
    CTLineRef line = make_line(f, s, n);
    CGContextSetTextPosition(ctx, 0, descent);
    CTLineDraw(line, ctx);
    CFRelease(line);
    CGContextRelease(ctx);
}
