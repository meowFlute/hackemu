/* ui.h -- the state of the emulator window, shared by its panes. */
#ifndef HACK_UI_H
#define HACK_UI_H

#include "chips.h"
#include "gfx.h"
#include "hackmap.h"

enum { UI_W = 1280, UI_H = 800 };

typedef enum { VIEW_CPU, VIEW_ALU, VIEW_ADDER, VIEW_PC, VIEW_MEMORY, VIEW_PAD, VIEW_COUNT } View;
extern const char *const view_name[VIEW_COUNT];

typedef struct {
    Hack       *cpu;
    HackMap    *map;                    /* NULL: no debug information */
    Chips       chips;
    View        view;
    int         adder_bit;              /* full adder that is magnified */
    /* activity, fading with time: 0 to 255 */
    uint8_t     read_heat[HACK_RAM_WORDS], write_heat[HACK_RAM_WORDS];
    uint8_t     rom_heat[HACK_ROM_WORDS];
    uint16_t    pad;                    /* buttons, as drawn */
    const char *pad_name;
    int         pad_learning;           /* button, or -1 */
    int         mouse_x, mouse_y;
} Ui;

/* What a click on a part of the picture does. */
typedef enum { HIT_NONE, HIT_VIEW, HIT_ADDER_BIT, HIT_PAD_BUTTON, HIT_COMMAND } HitKind;
typedef struct { int x, y, w, h; HitKind kind; int arg; } Hit;
void hit_clear(void);
void hit_add(int x, int y, int w, int h, HitKind kind, int arg);
Hit  hit_at(int x, int y);

/* colours: flat, on black */
enum {
    C_BACK = 0x17181A, C_GRID = 0xA8A8AA, C_TEXT = 0xF4F4F4, C_DIM = 0xA0A0A4, C_FAINT = 0x66676C,
    C_WHITE = 0xF4F4F4, C_PINK = 0xF095BD, C_BLUE = 0x77CEE0, C_YELLOW = 0xFFBD33, C_ORANGE = 0xE8733A,
    C_RED = 0xD8464E,
    C_ZERO = 0x3C3D42, C_ONE = C_WHITE, C_CHANGE = C_ORANGE,        /* bits */
    C_READ = C_BLUE, C_WRITE = C_PINK, C_USED = 0x5A5B61, C_UNUSED = 0x232427,      /* memory */
    C_ACTIVE = C_YELLOW                                             /* under the mouse */
};

Color bit_shade(const Ui *ui, SignalId s, int bit);
void draw_view(Ui *ui, int x, int y, int w, int h);

#endif
