/* gfx.h -- drawing into a buffer of 0xRRGGBB pixels, without SDL. */
#ifndef GFX_H
#define GFX_H

#include <stdint.h>

typedef uint32_t Color;
/* One pixel font; all but CODE is in capitals. */
typedef enum { SMALL, MEDIUM, LARGE, CODE } FontSize;

void  gfx_target(uint32_t *pixels, int width, int height);
void  gfx_clip(int x, int y, int w, int h);     /* w = 0: all */
Color gfx_mix(Color a, Color b, float t);       /* t = 0: a, 1: b */

void  fill_rect(int x, int y, int w, int h, Color c);
void  frame_rect(int x, int y, int w, int h, Color c);
void  walls(int x, int y, int w, int h, int thick, Color wall, Color inside);
/* angles in radians, 0 to the right, counterclockwise */
void  arc(float x, float y, float r, float from, float to, float width, Color c);
void  line(float x0, float y0, float x1, float y1, float width, Color c);
void  disc(float x, float y, float r, Color c);
void  polygon(const float *xy, int n, Color fill, Color edge);   /* convex */
/* returns the x after the text */
int   text(int x, int y, FontSize size, Color c, const char *fmt, ...)
#ifdef __GNUC__
    __attribute__((format(printf, 5, 6)))
#endif
    ;
int   text_width(FontSize size, const char *s);

#endif
