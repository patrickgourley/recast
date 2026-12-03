#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>

#include "win32.h"

enum { G_DC = 1, G_FONT, G_PEN, G_BRUSH, G_PALETTE, G_REGION };

typedef struct {
    int kind;
} GdiObj;

typedef struct {
    int kind;
    uint8_t logfont[60];
    CTFontRef ct;
} Font;

typedef struct {
    int kind;
    uint32_t color;
    bool null;
} PenBrush;

typedef struct {
    int kind;
    uint32_t n;
    uint8_t rgb[256][4];
} GPalette;

typedef struct {
    int kind;
    int32_t l, t, r, b;
} Region;

typedef struct {
    int kind;
    Surface *surf;
    bool screen;
    uint32_t font, pen, brush, palette;
    uint32_t text_color, bk_color, bk_mode, align;
    int32_t cx, cy;
    bool clip;
    int32_t cl, ct, cr, cb;
} DC;

static uint32_t stock[20];

static void *gdi(uint32_t h, int kind) {
    GdiObj *o = handle_get(h, H_GDI);
    return o && (!kind || o->kind == kind) ? o : NULL;
}

static uint32_t new_obj(void *o) { return handle_new(H_GDI, o); }

static uint32_t make_font(const char *face, int32_t height, int32_t weight) {
    Font *f = calloc(1, sizeof *f);
    f->kind = G_FONT;
    memcpy(f->logfont, &height, 4);
    memcpy(f->logfont + 16, &weight, 4);
    snprintf((char *)f->logfont + 28, 32, "%s", face);
    return new_obj(f);
}

static uint32_t stock_object(uint32_t i) {
    if (i >= 20) return 0;
    if (stock[i]) return stock[i];
    if (i <= 5) {
        static const uint32_t colors[] = {0xFFFFFF, 0xC0C0C0, 0x808080, 0x404040, 0x000000, 0};
        PenBrush *b = calloc(1, sizeof *b);
        b->kind = G_BRUSH;
        b->color = colors[i];
        b->null = i == 5;
        stock[i] = new_obj(b);
    } else if (i <= 8) {
        PenBrush *p = calloc(1, sizeof *p);
        p->kind = G_PEN;
        p->color = i == 6 ? 0xFFFFFF : 0;
        p->null = i == 8;
        stock[i] = new_obj(p);
    } else if (i == 15) {
        GPalette *p = calloc(1, sizeof *p);
        p->kind = G_PALETTE;
        p->n = 20;
        stock[i] = new_obj(p);
    } else {
        stock[i] = make_font(i == 10 || i == 11 ? "Courier New" : "Arial", -13, i == 13 ? 700 : 400);
    }
    return stock[i];
}

static uint32_t new_dc(Surface *s, bool screen) {
    DC *d = calloc(1, sizeof *d);
    d->kind = G_DC;
    d->surf = s;
    d->screen = screen;
    d->font = stock_object(13);
    d->pen = stock_object(7);
    d->brush = stock_object(0);
    d->text_color = 0;
    d->bk_color = 0xFFFFFF;
    d->bk_mode = 2;
    return new_obj(d);
}

uint32_t gdi_surface_dc(Surface *s) { return new_dc(s, false); }
uint32_t gdi_scratch_dc(void) { return new_dc(NULL, false); }

static uint32_t to_rgb(uint32_t cr) {
    if ((cr >> 24) == 1) {
        const uint8_t *e = display_palette()[cr & 0xFF];
        return (uint32_t)e[0] | ((uint32_t)e[1] << 8) | ((uint32_t)e[2] << 16);
    }
    return cr & 0xFFFFFF;
}

void gdi_dc_colors(uint32_t hdc, uint32_t brush, uint32_t *text_rgb, uint32_t *bk_rgb, bool *opaque) {
    DC *d = gdi(hdc, G_DC);
    PenBrush *b = gdi(brush, G_BRUSH);
    *text_rgb = d ? to_rgb(d->text_color) : 0;
    *bk_rgb = b ? to_rgb(b->color) : d ? to_rgb(d->bk_color) : 0xFFFFFF;
    *opaque = b ? !b->null : true;
}

void gdi_release_dc(uint32_t hdc) {
    DC *d = gdi(hdc, G_DC);
    if (d) {
        free(d);
        handle_close(hdc);
    }
}

static Surface *dc_target(DC *d) {
    if (d->surf) return d->surf;
    return d->screen ? primary_surface() : NULL;
}

static const uint8_t (*dc_palette(DC *d))[4] {
    Surface *s = dc_target(d);
    Palette *p = s ? palette_from_obj(s->palette) : NULL;
    return p ? (const uint8_t (*)[4])p->rgb : display_palette();
}

static uint8_t dc_color(DC *d, uint32_t cr) { return nearest_index(dc_palette(d), cr); }

static void put_pixel(DC *d, Surface *s, int32_t x, int32_t y, uint8_t idx) {
    if (x < 0 || y < 0 || x >= s->w || y >= s->h) return;
    if (d->clip && (x < d->cl || x >= d->cr || y < d->ct || y >= d->cb)) return;
    MEM8(s->pixels + (uint32_t)(y * s->pitch + x)) = idx;
}

static void fill_rect(DC *d, int32_t l, int32_t t, int32_t r, int32_t b, uint8_t idx) {
    Surface *s = dc_target(d);
    if (!s) return;
    for (int32_t y = t; y < b; y++)
        for (int32_t x = l; x < r; x++) put_pixel(d, s, x, y, idx);
}

static CTFontRef font_ref(DC *d) {
    Font *f = gdi(d->font, G_FONT);
    if (!f) f = gdi(stock_object(13), G_FONT);
    if (f->ct) return f->ct;
    int32_t height, weight;
    memcpy(&height, f->logfont, 4);
    memcpy(&weight, f->logfont + 16, 4);
    const char *face = (const char *)f->logfont + 28;
    double size = height < 0 ? -height : height > 0 ? height * 0.82 : 13;
    CFStringRef name = CFStringCreateWithCString(NULL, face[0] ? face : "Arial", kCFStringEncodingWindowsLatin1);
    CTFontRef base = CTFontCreateWithName(name, size, NULL);
    CFRelease(name);
    if (weight >= 600) {
        CTFontRef bold = CTFontCreateCopyWithSymbolicTraits(base, size, NULL, kCTFontBoldTrait, kCTFontBoldTrait);
        if (bold) {
            CFRelease(base);
            base = bold;
        }
    }
    f->ct = base;
    return f->ct;
}

static CTLineRef make_line(DC *d, const char *s, int n) {
    CFStringRef str = CFStringCreateWithBytes(NULL, (const UInt8 *)s, n, kCFStringEncodingWindowsLatin1, false);
    if (!str) str = CFStringCreateWithCString(NULL, "", kCFStringEncodingASCII);
    CFStringRef keys[] = {kCTFontAttributeName};
    CFTypeRef vals[] = {font_ref(d)};
    CFDictionaryRef attrs = CFDictionaryCreate(NULL, (const void **)keys, (const void **)vals, 1,
                                               &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFAttributedStringRef as = CFAttributedStringCreate(NULL, str, attrs);
    CTLineRef line = CTLineCreateWithAttributedString(as);
    CFRelease(as);
    CFRelease(attrs);
    CFRelease(str);
    return line;
}

static void metrics(DC *d, int *ascent, int *descent) {
    CTFontRef f = font_ref(d);
    *ascent = (int)ceil(CTFontGetAscent(f));
    *descent = (int)ceil(CTFontGetDescent(f));
}

static int text_width(DC *d, const char *s, int n) {
    if (n <= 0) return 0;
    CTLineRef line = make_line(d, s, n);
    double w = CTLineGetTypographicBounds(line, NULL, NULL, NULL);
    CFRelease(line);
    return (int)ceil(w);
}

static void draw_text(DC *d, int32_t x, int32_t y, const char *s, int n) {
    Surface *surf = dc_target(d);
    if (!surf || n <= 0) return;
    int asc, desc;
    metrics(d, &asc, &desc);
    int w = text_width(d, s, n) + 2, h = asc + desc;
    if (w <= 0 || h <= 0) return;
    if (d->bk_mode == 2) fill_rect(d, x, y, x + w - 2, y + h, dc_color(d, d->bk_color));
    uint8_t *mask = calloc((size_t)(w * h), 1);
    CGContextRef ctx = CGBitmapContextCreate(mask, (size_t)w, (size_t)h, 8, (size_t)w, NULL, kCGImageAlphaOnly);
    CGContextSetShouldAntialias(ctx, false);
    CGContextSetShouldSmoothFonts(ctx, false);
    CTLineRef line = make_line(d, s, n);
    CGContextSetTextPosition(ctx, 0, desc);
    CTLineDraw(line, ctx);
    CFRelease(line);
    CGContextRelease(ctx);
    uint8_t idx = dc_color(d, d->text_color);
    for (int yy = 0; yy < h; yy++)
        for (int xx = 0; xx < w; xx++)
            if (mask[yy * w + xx] >= 128) put_pixel(d, surf, x + xx, y + yy, idx);
    free(mask);
}

void gdi_overlay_edit(uint32_t *rgba, int stride, int fw, int fh, int x, int y, int w, int h, const char *text,
                      uint32_t font, uint32_t text_rgb, uint32_t bk_rgb, bool opaque, int caret) {
    DC tmp = {.kind = G_DC, .font = gdi(font, G_FONT) ? font : stock_object(13)};
    uint32_t text_px = 0xFF000000u | ((text_rgb & 0xFF) << 16) | (text_rgb & 0xFF00) | ((text_rgb >> 16) & 0xFF);
    uint32_t bk_px = 0xFF000000u | ((bk_rgb & 0xFF) << 16) | (bk_rgb & 0xFF00) | ((bk_rgb >> 16) & 0xFF);
    for (int yy = y; opaque && yy < y + h && yy < fh; yy++)
        for (int xx = x; xx < x + w && xx < fw; xx++)
            if (xx >= 0 && yy >= 0) rgba[yy * stride + xx] = bk_px;
    int n = (int)strlen(text);
    int asc, desc;
    metrics(&tmp, &asc, &desc);
    int th = asc + desc, ty = y + (h - th) / 2, tx = x + 3;
    if (n > 0) {
        int tw = text_width(&tmp, text, n) + 2;
        uint8_t *mask = calloc((size_t)(tw * th), 1);
        CGContextRef ctx = CGBitmapContextCreate(mask, (size_t)tw, (size_t)th, 8, (size_t)tw, NULL, kCGImageAlphaOnly);
        CGContextSetShouldAntialias(ctx, false);
        CTLineRef line = make_line(&tmp, text, n);
        CGContextSetTextPosition(ctx, 0, desc);
        CTLineDraw(line, ctx);
        CFRelease(line);
        CGContextRelease(ctx);
        for (int yy = 0; yy < th; yy++)
            for (int xx = 0; xx < tw && tx + xx < x + w; xx++) {
                int px = tx + xx, py = ty + yy;
                if (mask[yy * tw + xx] >= 128 && px >= 0 && py >= 0 && px < fw && py < fh)
                    rgba[py * stride + px] = text_px;
            }
        free(mask);
    }
    if (caret >= 0) {
        int cx = tx + text_width(&tmp, text, caret < n ? caret : n);
        for (int yy = ty; yy < ty + th && yy < fh; yy++)
            if (cx >= 0 && cx < fw && yy >= 0) rgba[yy * stride + cx] = text_px;
    }
}

WINAPI_SHIM(USER32, GetDC, 1) { return new_dc(NULL, true); }

WINAPI_SHIM(USER32, ReleaseDC, 2) {
    gdi_release_dc(ARG(1));
    video_mark_dirty();
    return 1;
}

WINAPI_SHIM(GDI32, CreateICA, 4) { return new_dc(NULL, false); }
WINAPI_SHIM(GDI32, DeleteDC, 1) {
    gdi_release_dc(ARG(0));
    return 1;
}

WINAPI_SHIM(GDI32, GetStockObject, 1) { return stock_object(ARG(0)); }

WINAPI_SHIM(GDI32, CreateFontIndirectA, 1) {
    Font *f = calloc(1, sizeof *f);
    f->kind = G_FONT;
    memcpy(f->logfont, M + ARG(0), 60);
    if (trace_calls) LOG("CreateFontIndirectA(%s, h=%d)", (char *)f->logfont + 28, *(int32_t *)f->logfont);
    return new_obj(f);
}

WINAPI_SHIM(GDI32, CreatePen, 3) {
    PenBrush *p = calloc(1, sizeof *p);
    p->kind = G_PEN;
    p->color = ARG(2);
    p->null = ARG(0) == 5;
    return new_obj(p);
}

WINAPI_SHIM(GDI32, CreateRectRgn, 4) {
    Region *r = calloc(1, sizeof *r);
    r->kind = G_REGION;
    r->l = (int32_t)ARG(0);
    r->t = (int32_t)ARG(1);
    r->r = (int32_t)ARG(2);
    r->b = (int32_t)ARG(3);
    return new_obj(r);
}

WINAPI_SHIM(GDI32, SelectClipRgn, 2) {
    DC *d = gdi(ARG(0), G_DC);
    Region *r = gdi(ARG(1), G_REGION);
    if (!d) return 0;
    d->clip = r != NULL;
    if (r) {
        d->cl = r->l;
        d->ct = r->t;
        d->cr = r->r;
        d->cb = r->b;
    }
    return 2;
}

WINAPI_SHIM(GDI32, SelectObject, 2) {
    DC *d = gdi(ARG(0), G_DC);
    GdiObj *o = gdi(ARG(1), 0);
    if (!d || !o) return 0;
    uint32_t old = 0;
    switch (o->kind) {
    case G_FONT: old = d->font; d->font = ARG(1); break;
    case G_PEN: old = d->pen; d->pen = ARG(1); break;
    case G_BRUSH: old = d->brush; d->brush = ARG(1); break;
    case G_REGION: d->clip = true; old = 1; break;
    }
    return old;
}

WINAPI_SHIM(GDI32, DeleteObject, 1) {
    for (int i = 0; i < 20; i++)
        if (stock[i] == ARG(0)) return 1;
    GdiObj *o = gdi(ARG(0), 0);
    if (!o) return 0;
    if (o->kind == G_FONT && ((Font *)o)->ct) CFRelease(((Font *)o)->ct);
    free(o);
    handle_close(ARG(0));
    return 1;
}

WINAPI_SHIM(GDI32, GetObjectA, 3) {
    GdiObj *o = gdi(ARG(0), 0);
    if (!o) return 0;
    if (o->kind == G_FONT) {
        uint32_t n = ARG(1) < 60 ? ARG(1) : 60;
        if (ARG(2)) memcpy(M + ARG(2), ((Font *)o)->logfont, n);
        return n;
    }
    if (o->kind == G_PALETTE) {
        if (ARG(2)) MEM16(ARG(2)) = (uint16_t)((GPalette *)o)->n;
        return 2;
    }
    return 0;
}

WINAPI_SHIM(GDI32, SetTextColor, 2) {
    DC *d = gdi(ARG(0), G_DC);
    if (!d) return 0xFFFFFFFFu;
    uint32_t old = d->text_color;
    d->text_color = ARG(1);
    return old;
}

WINAPI_SHIM(GDI32, SetBkColor, 2) {
    DC *d = gdi(ARG(0), G_DC);
    if (!d) return 0xFFFFFFFFu;
    uint32_t old = d->bk_color;
    d->bk_color = ARG(1);
    return old;
}

WINAPI_SHIM(GDI32, SetBkMode, 2) {
    DC *d = gdi(ARG(0), G_DC);
    if (!d) return 0;
    uint32_t old = d->bk_mode;
    d->bk_mode = ARG(1);
    return old;
}

WINAPI_SHIM(GDI32, SetTextAlign, 2) {
    DC *d = gdi(ARG(0), G_DC);
    if (!d) return 0xFFFFFFFFu;
    uint32_t old = d->align;
    d->align = ARG(1);
    return old;
}

WINAPI_SHIM(GDI32, TextOutA, 5) {
    DC *d = gdi(ARG(0), G_DC);
    if (!d) return 0;
    int32_t x = (int32_t)ARG(1), y = (int32_t)ARG(2);
    const char *s = gstr(ARG(3));
    int n = (int)ARG(4);
    int w = text_width(d, s, n), asc, desc;
    metrics(d, &asc, &desc);
    if ((d->align & 6) == 6) x -= w / 2;
    else if (d->align & 2) x -= w;
    if ((d->align & 24) == 24) y -= asc;
    else if (d->align & 8) y -= asc + desc;
    draw_text(d, x, y, s, n);
    return 1;
}

WINAPI_SHIM(GDI32, GetTextExtentPoint32A, 4) {
    DC *d = gdi(ARG(0), G_DC);
    if (!d) return 0;
    int asc, desc;
    metrics(d, &asc, &desc);
    MEM32(ARG(3)) = (uint32_t)text_width(d, gstr(ARG(1)), (int)ARG(2));
    MEM32(ARG(3) + 4) = (uint32_t)(asc + desc);
    return 1;
}

WINAPI_SHIM(GDI32, GetTextMetricsA, 2) {
    DC *d = gdi(ARG(0), G_DC);
    if (!d) return 0;
    int asc, desc;
    metrics(d, &asc, &desc);
    uint32_t t = ARG(1);
    memset(M + t, 0, 56);
    MEM32(t) = (uint32_t)(asc + desc);
    MEM32(t + 4) = (uint32_t)asc;
    MEM32(t + 8) = (uint32_t)desc;
    MEM32(t + 20) = (uint32_t)text_width(d, "x", 1);
    MEM32(t + 24) = (uint32_t)text_width(d, "W", 1);
    Font *f = gdi(d->font, G_FONT);
    MEM32(t + 28) = f ? *(uint32_t *)(f->logfont + 16) : 400;
    MEM32(t + 36) = 96;
    MEM32(t + 40) = 96;
    MEM8(t + 44) = 32;
    MEM8(t + 45) = 255;
    MEM8(t + 46) = '?';
    MEM8(t + 47) = ' ';
    return 1;
}

static int draw_text_block(DC *d, const char *s, int n, uint32_t rect, uint32_t fmt) {
    int32_t l = (int32_t)MEM32(rect), t = (int32_t)MEM32(rect + 4), r = (int32_t)MEM32(rect + 8),
            b = (int32_t)MEM32(rect + 12);
    if (n < 0) n = (int)strlen(s);
    char buf[4096];
    int k = 0;
    for (int i = 0; i < n && k < (int)sizeof buf - 1; i++) {
        if (s[i] == '&' && !(fmt & 0x800)) {
            if (i + 1 < n && s[i + 1] == '&') buf[k++] = s[++i];
            continue;
        }
        buf[k++] = s[i];
    }
    buf[k] = 0;
    int asc, desc;
    metrics(d, &asc, &desc);
    int lh = asc + desc;
    int width = r - l;
    struct {
        int start, len;
    } lines[128];
    int nl = 0;
    int i = 0;
    while (i <= k && nl < 128) {
        int start = i, last_break = -1, j = i;
        while (j < k && buf[j] != '\n') {
            if (buf[j] == ' ') last_break = j;
            if ((fmt & 0x10) && !(fmt & 0x20) && text_width(d, buf + start, j - start + 1) > width && j > start) {
                if (last_break > start) j = last_break;
                break;
            }
            j++;
        }
        int len = j - start;
        while (len > 0 && buf[start + len - 1] == '\r') len--;
        lines[nl].start = start;
        lines[nl].len = len;
        nl++;
        if (j >= k) break;
        i = j + 1;
        if (fmt & 0x20) break;
    }
    int total = nl * lh;
    if (fmt & 0x400) {
        int maxw = 0;
        for (int q = 0; q < nl; q++) {
            int w = text_width(d, buf + lines[q].start, lines[q].len);
            if (w > maxw) maxw = w;
        }
        if (!(fmt & 0x10)) MEM32(rect + 8) = (uint32_t)(l + maxw);
        MEM32(rect + 12) = (uint32_t)(t + total);
        return total;
    }
    int y = t;
    if ((fmt & 0x20) && (fmt & 4)) y = t + ((b - t) - lh) / 2;
    else if ((fmt & 0x20) && (fmt & 8)) y = b - lh;
    for (int q = 0; q < nl; q++, y += lh) {
        int w = text_width(d, buf + lines[q].start, lines[q].len);
        int x = l;
        if (fmt & 1) x = l + (width - w) / 2;
        else if (fmt & 2) x = r - w;
        uint32_t saved_mode = d->bk_mode;
        draw_text(d, x, y, buf + lines[q].start, lines[q].len);
        d->bk_mode = saved_mode;
    }
    return total;
}

WINAPI_SHIM(USER32, DrawTextA, 5) {
    DC *d = gdi(ARG(0), G_DC);
    return d ? (uint32_t)draw_text_block(d, gstr(ARG(1)), (int)ARG(2), ARG(3), ARG(4)) : 0;
}

WINAPI_SHIM(USER32, DrawTextExA, 6) {
    DC *d = gdi(ARG(0), G_DC);
    return d ? (uint32_t)draw_text_block(d, gstr(ARG(1)), (int)ARG(2), ARG(3), ARG(4)) : 0;
}

WINAPI_SHIM(USER32, FillRect, 3) {
    DC *d = gdi(ARG(0), G_DC);
    if (!d) return 0;
    uint32_t color;
    PenBrush *b = gdi(ARG(2), G_BRUSH);
    if (b) {
        if (b->null) return 1;
        color = b->color;
    } else {
        color = ARG(2) ? 0xC0C0C0 : 0;
    }
    uint32_t r = ARG(1);
    fill_rect(d, (int32_t)MEM32(r), (int32_t)MEM32(r + 4), (int32_t)MEM32(r + 8), (int32_t)MEM32(r + 12),
              dc_color(d, color));
    return 1;
}

WINAPI_SHIM(GDI32, MoveToEx, 4) {
    DC *d = gdi(ARG(0), G_DC);
    if (!d) return 0;
    if (ARG(3)) {
        MEM32(ARG(3)) = (uint32_t)d->cx;
        MEM32(ARG(3) + 4) = (uint32_t)d->cy;
    }
    d->cx = (int32_t)ARG(1);
    d->cy = (int32_t)ARG(2);
    return 1;
}

WINAPI_SHIM(GDI32, LineTo, 3) {
    DC *d = gdi(ARG(0), G_DC);
    Surface *s = d ? dc_target(d) : NULL;
    if (!d) return 0;
    int32_t x1 = (int32_t)ARG(1), y1 = (int32_t)ARG(2);
    PenBrush *p = gdi(d->pen, G_PEN);
    if (s && (!p || !p->null)) {
        uint8_t idx = dc_color(d, p ? p->color : 0);
        int32_t x = d->cx, y = d->cy, dx = abs(x1 - x), dy = -abs(y1 - y);
        int32_t sx = x < x1 ? 1 : -1, sy = y < y1 ? 1 : -1, err = dx + dy;
        while (x != x1 || y != y1) {
            put_pixel(d, s, x, y, idx);
            int32_t e2 = 2 * err;
            if (e2 >= dy) {
                err += dy;
                x += sx;
            }
            if (e2 <= dx) {
                err += dx;
                y += sy;
            }
        }
    }
    d->cx = x1;
    d->cy = y1;
    return 1;
}

WINAPI_SHIM(GDI32, GetDeviceCaps, 2) {
    switch (ARG(1)) {
    case 8: return (uint32_t)display_w;
    case 10: return (uint32_t)display_h;
    case 12: return 8;
    case 14: return 1;
    case 38: return 0x100 | 0x1 | 0x8;
    case 88: case 90: return 96;
    case 104: return 256;
    case 106: return 20;
    case 108: return 18;
    }
    return 0;
}

WINAPI_SHIM(GDI32, CreatePalette, 1) {
    GPalette *p = calloc(1, sizeof *p);
    p->kind = G_PALETTE;
    p->n = MEM16(ARG(0) + 2);
    if (p->n > 256) p->n = 256;
    memcpy(p->rgb, M + ARG(0) + 4, 4 * p->n);
    return new_obj(p);
}

WINAPI_SHIM(GDI32, GetPaletteEntries, 4) {
    GPalette *p = gdi(ARG(0), G_PALETTE);
    if (!p) return 0;
    if (!ARG(3)) return p->n;
    uint32_t start = ARG(1), n = ARG(2);
    if (start >= p->n) return 0;
    if (start + n > p->n) n = p->n - start;
    memcpy(M + ARG(3), p->rgb[start], 4 * n);
    return n;
}

WINAPI_SHIM(GDI32, SetPaletteEntries, 4) {
    GPalette *p = gdi(ARG(0), G_PALETTE);
    if (!p) return 0;
    uint32_t start = ARG(1), n = ARG(2);
    if (start >= 256) return 0;
    if (start + n > 256) n = 256 - start;
    memcpy(p->rgb[start], M + ARG(3), 4 * n);
    return n;
}

WINAPI_SHIM(GDI32, ResizePalette, 2) {
    GPalette *p = gdi(ARG(0), G_PALETTE);
    if (!p) return 0;
    p->n = ARG(1) > 256 ? 256 : ARG(1);
    return 1;
}

WINAPI_SHIM(GDI32, GetNearestPaletteIndex, 2) {
    GPalette *p = gdi(ARG(0), G_PALETTE);
    if (!p) return 0;
    return nearest_index((const uint8_t (*)[4])p->rgb, ARG(1) & 0xFFFFFF);
}

WINAPI_SHIM(GDI32, GetSystemPaletteEntries, 4) {
    if (!ARG(3)) return 256;
    const uint8_t (*pal)[4] = display_palette();
    uint32_t start = ARG(1), n = ARG(2);
    if (start + n > 256) n = 256 - start;
    memcpy(M + ARG(3), pal[start], 4 * n);
    return n;
}

WINAPI_SHIM(GDI32, SelectPalette, 3) {
    DC *d = gdi(ARG(0), G_DC);
    if (!d) return 0;
    uint32_t old = d->palette ? d->palette : stock_object(15);
    d->palette = ARG(1);
    return old;
}

WINAPI_SHIM(GDI32, RealizePalette, 1) { return 0; }
