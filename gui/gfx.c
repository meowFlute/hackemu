#include "gfx.h"
#include "font.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static uint32_t *px;
static int width, height, cx0, cy0, cx1, cy1;

/* The pixel font at a scale; `advance` is the width of a character. */
static const struct { int scale, advance, height, top; } fonts[] = {
    [SMALL] = {1, 7, 14, 3}, [MEDIUM] = {1, 8, 17, 4}, [LARGE] = {2, 14, 24, 4}, [CODE] = {1, 7, 14, 3},
};

void gfx_target(uint32_t *pixels, int w, int h)
{
    px = pixels; width = w; height = h;
    gfx_clip(0, 0, 0, 0);
}

static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void gfx_clip(int x, int y, int w, int h)
{
    if (!w) { x = y = 0; w = width; h = height; }
    cx0 = clamp(x, 0, width);  cx1 = clamp(x + w, 0, width);
    cy0 = clamp(y, 0, height); cy1 = clamp(y + h, 0, height);
}

Color gfx_mix(Color a, Color b, float t)
{
    int k = clamp((int)(t * 256), 0, 256);
    Color rb = (((a & 0xFF00FF) * (Color)(256 - k) + (b & 0xFF00FF) * (Color)k) >> 8) & 0xFF00FF;
    Color g = (((a & 0x00FF00) * (Color)(256 - k) + (b & 0x00FF00) * (Color)k) >> 8) & 0x00FF00;
    return rb | g;
}

static void blend(int x, int y, Color c, float cover)
{
    if (cover <= 0 || x < cx0 || x >= cx1 || y < cy0 || y >= cy1) return;
    uint32_t *p = &px[y * width + x];
    *p = cover >= 1 ? c : gfx_mix(*p, c, cover);
}

void fill_rect(int x, int y, int w, int h, Color c)
{
    int x0 = clamp(x, cx0, cx1), x1 = clamp(x + w, cx0, cx1);
    int y0 = clamp(y, cy0, cy1), y1 = clamp(y + h, cy0, cy1);
    for (int j = y0; j < y1; j++)
        for (int i = x0; i < x1; i++) px[j * width + i] = c;
}

void frame_rect(int x, int y, int w, int h, Color c)
{
    fill_rect(x, y, w, 1, c);
    fill_rect(x, y + h - 1, w, 1, c);
    fill_rect(x, y, 1, h, c);
    fill_rect(x + w - 1, y, 1, h, c);
}

void walls(int x, int y, int w, int h, int thick, Color wall, Color inside)
{
    fill_rect(x, y, w, h, wall);
    fill_rect(x + thick, y + thick, w - 2 * thick, h - 2 * thick, inside);
}

void arc(float x, float y, float r, float from, float to, float w, Color c)
{
    const int n = 2 + (int)(fabsf(to - from) * r / 4);
    for (int i = 0; i < n; i++) {
        float a = from + (to - from) * (float)i / (float)n, b = from + (to - from) * (float)(i + 1) / (float)n;
        line(x + r * cosf(a), y - r * sinf(a), x + r * cosf(b), y - r * sinf(b), w, c);
    }
}

void line(float x0, float y0, float x1, float y1, float w, Color c)
{
    float dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy;
    int l = (int)floorf(fminf(x0, x1) - w), r = (int)ceilf(fmaxf(x0, x1) + w);
    int t = (int)floorf(fminf(y0, y1) - w), b = (int)ceilf(fmaxf(y0, y1) + w);
    for (int j = t; j <= b; j++)
        for (int i = l; i <= r; i++) {
            float px_ = (float)i + .5f - x0, py = (float)j + .5f - y0;
            float k = len2 > 0 ? (px_ * dx + py * dy) / len2 : 0;
            k = k < 0 ? 0 : k > 1 ? 1 : k;
            blend(i, j, c, w / 2 + .5f - hypotf(px_ - k * dx, py - k * dy));
        }
}

void disc(float x, float y, float r, Color c)
{
    for (int j = (int)(y - r) - 1; j <= (int)(y + r) + 1; j++)
        for (int i = (int)(x - r) - 1; i <= (int)(x + r) + 1; i++)
            blend(i, j, c, r + .5f - hypotf((float)i + .5f - x, (float)j + .5f - y));
}

void polygon(const float *p, int n, Color fill, Color edge)
{
    float l = 1e9f, r = -1e9f, t = 1e9f, b = -1e9f, area = 0;
    for (int i = 0; i < n; i++) {
        int k = (i + 1) % n;
        l = fminf(l, p[2 * i]);     r = fmaxf(r, p[2 * i]);
        t = fminf(t, p[2 * i + 1]); b = fmaxf(b, p[2 * i + 1]);
        area += p[2 * i] * p[2 * k + 1] - p[2 * k] * p[2 * i + 1];
    }
    for (int j = (int)t - 1; j <= (int)b + 1; j++)
        for (int i = (int)l - 1; i <= (int)r + 1; i++) {
            float inside = 1e9f;                    /* distance to the nearest edge */
            for (int k = 0; k < n; k++) {
                int m = (k + 1) % n;
                float ex = p[2 * m] - p[2 * k], ey = p[2 * m + 1] - p[2 * k + 1];
                float d = (ex * ((float)j + .5f - p[2 * k + 1]) - ey * ((float)i + .5f - p[2 * k])) / hypotf(ex, ey);
                inside = fminf(inside, area > 0 ? d : -d);
            }
            blend(i, j, fill, inside + .5f);
        }
    for (int k = 0; k < n; k++) {
        int m = (k + 1) % n;
        line(p[2 * k], p[2 * k + 1], p[2 * m], p[2 * m + 1], 1.5f, edge);
    }
}

int text_width(FontSize size, const char *s) { return (int)strlen(s) * fonts[size].advance; }

int text(int x, int y, FontSize size, Color c, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    const int k = fonts[size].scale;
    for (const char *s = buf; *s; s++, x += fonts[size].advance) {
        int ch = *s < 32 || *s > 126 ? '?' : *s;
        if (size != CODE && ch >= 'a' && ch <= 'z') ch += 'A' - 'a';
        for (int j = 0; j < 8; j++)
            for (int i = 0; i < 8; i++)
                if (font[ch - 32][j] >> i & 1) fill_rect(x + i * k, y + fonts[size].top + j * k, k, k, c);
    }
    return x;
}
