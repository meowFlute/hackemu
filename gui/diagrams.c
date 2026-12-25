/* diagrams.c -- live pictures of the chips.
 *
 * The parts and wires are those of rtl/.  A bit is grey for 0 and white for 1; it
 * gets orange with the rate at which it changes.  When many instructions run
 * between two pictures, the shades are averages.
 */
#include "ui.h"
#include "pad.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

const char *const view_name[VIEW_COUNT] = { "CPU", "ALU", "ADDER", "PC", "MEMORY", "PAD" };

static const Ui *ui;
static int ox, oy;                      /* corner of the pane */

/* ---- signals ----------------------------------------------------------- */

static uint16_t val(SignalId s) { return ui->chips.value[s]; }

Color bit_shade(const Ui *u, SignalId s, int bit)
{
    Color c = gfx_mix(C_ZERO, C_ONE, u->chips.high[s][bit]);
    return gfx_mix(c, C_CHANGE, u->chips.change[s][bit] * .75f);
}

static Color bit_color(SignalId s, int bit) { return bit_shade(ui, s, bit); }

static Color wire_color(SignalId s)
{
    if (signal_width[s] == 1) return bit_color(s, 0);
    float high = 0, change = 0;
    for (int b = 0; b < signal_width[s]; b++) {
        high = fmaxf(high, ui->chips.high[s][b]);
        change = fmaxf(change, ui->chips.change[s][b]);
    }
    return gfx_mix(gfx_mix(0x515257, C_BLUE, high), C_CHANGE, change * .8f);
}

/* A wire through points; buses are thicker. */
static void wire(SignalId s, int n, const int *p)
{
    float w = signal_width[s] == 1 ? 2.f : 4.f;
    Color c = wire_color(s);
    for (int i = 0; i + 1 < n; i++)
        line((float)(ox + p[2 * i]), (float)(oy + p[2 * i + 1]), (float)(ox + p[2 * i + 2]),
             (float)(oy + p[2 * i + 3]), w, c);
}
#define WIRE(s, ...) wire(SIG_##s, (int)(sizeof((int[]){__VA_ARGS__}) / sizeof(int) / 2), (int[]){__VA_ARGS__})

static void junction(SignalId s, int x, int y)
{
    disc((float)(ox + x), (float)(oy + y), signal_width[s] == 1 ? 3.f : 4.5f, wire_color(s));
}

static void arrow(SignalId s, int x, int y, int dx, int dy)     /* tip at x, y */
{
    float X = (float)(ox + x), Y = (float)(oy + y), a = signal_width[s] == 1 ? 5.f : 7.f;
    float p[6] = { X, Y, X - a * (float)dx - a * .7f * (float)dy, Y - a * (float)dy - a * .7f * (float)dx,
                   X - a * (float)dx + a * .7f * (float)dy, Y - a * (float)dy + a * .7f * (float)dx };
    polygon(p, 3, wire_color(s), wire_color(s));
}

/* 16 bits as lights, most significant first, with the value in hex; 150 wide */
static void bits(SignalId s, int x, int y, const char *label)
{
    x += ox; y += oy;
    if (label) text(x, y - 15, SMALL, C_DIM, "%s", label);
    for (int b = signal_width[s] - 1; b >= 0; b--)
        fill_rect(x + (15 - b) * 7 + (15 - b) / 4 * 2, y + 1, 5, 10, bit_color(s, b));
    text(x + 122, y - 1, SMALL, C_TEXT, "%04x", ui->chips.value[s]);
}

/* A single bit as a light with its value and, to one side, its name. */
static void lamp(SignalId s, int x, int y, const char *name, int side)
{
    char v[2] = { (char)('0' + val(s)), 0 };
    disc((float)(ox + x), (float)(oy + y), 9, C_BACK);
    disc((float)(ox + x), (float)(oy + y), 8, bit_color(s, 0));
    text(ox + x - 3, oy + y - 7, SMALL, val(s) ? C_BACK : C_TEXT, "%s", v);
    if (name) text(side < 0 ? ox + x - 13 - text_width(SMALL, name) : ox + x + 13, oy + y - 7, SMALL, C_DIM, "%s", name);
}

/* ---- parts -------------------------------------------------------------- */

static Color wall = C_PINK;             /* of the next boxes */

static void box(int x, int y, int w, int h, const char *title, int view)
{
    bool over = view >= 0 && ui->mouse_x >= ox + x && ui->mouse_x < ox + x + w &&
                ui->mouse_y >= oy + y && ui->mouse_y < oy + y + h;
    walls(ox + x, oy + y, w, h, 4, over ? C_ACTIVE : wall, C_BACK);
    if (title) text(ox + x + 11, oy + y + 6, MEDIUM, C_TEXT, "%s", title);
    if (view >= 0) hit_add(ox + x, oy + y, w, h, HIT_VIEW, view);
}

static void shape(int n, const int *p, Color fill, Color edge)
{
    float q[32];
    for (int i = 0; i < n; i++) { q[2 * i] = (float)(ox + p[2 * i]); q[2 * i + 1] = (float)(oy + p[2 * i + 1]); }
    polygon(q, n, fill, edge);
}

/* A mux with its inputs on top and the output below; a channel leads from the
 * chosen one.  The inputs are 30 to the left (first) and right of the centre. */
static void channel(int n, const int *p)
{
    for (int i = 0; i + 1 < n; i++)
        line((float)(ox + p[2 * i]), (float)(oy + p[2 * i + 1]), (float)(ox + p[2 * i + 2]), (float)(oy + p[2 * i + 3]),
             7, C_BACK);
}

static void mux_down(int x, int y, int sel, SignalId out, bool first_is_1)
{
    shape(4, (int[]){ x - 52, y, x + 52, y, x + 34, y + 26, x - 34, y + 26 }, C_YELLOW, C_YELLOW);
    const int in = x + ((sel == first_is_1) ? -30 : 30);
    channel(4, (int[]){ in, y + 1, in, y + 6, x, y + 18, x, y + 25 });
    wire(out, 4, (int[]){ in, y, in, y + 6, x, y + 18, x, y + 26 });
    text(ox + x - 45, oy + y, SMALL, C_BACK, "%d", first_is_1);
    text(ox + x + 39, oy + y, SMALL, C_BACK, "%d", !first_is_1);
}

/* the same from left to right; inputs 14 above (0) and below (1) */
static void mux_right(int x, int y, int sel, SignalId out)
{
    shape(4, (int[]){ x, y - 28, x + 22, y - 17, x + 22, y + 17, x, y + 28 }, C_YELLOW, C_YELLOW);
    const int in = y + (sel ? 14 : -14);
    channel(4, (int[]){ x + 1, in, x + 5, in, x + 16, y, x + 21, y });
    wire(out, 4, (int[]){ x, in, x + 5, in, x + 16, y, x + 22, y });
}

static void not_down(int x, int y)      /* 22 high */
{
    shape(3, (int[]){ x - 11, y, x + 11, y, x, y + 16 }, C_WHITE, C_WHITE);
    disc((float)(ox + x), (float)(oy + y + 19), 3.5f, C_WHITE);
}

/* small gate with a name, from left to right, 38 x 24 around x, y */
static void gate(int x, int y, const char *name)
{
    fill_rect(ox + x - 19, oy + y - 12, 38, 24, C_WHITE);
    text(ox + x - text_width(SMALL, name) / 2, oy + y - 7, SMALL, C_BACK, "%s", name);
}

/* the name of a wire that comes from above at x */
static void name_wire(int x, int y, const char *s) { text(ox + x - 8 - text_width(SMALL, s), oy + y, SMALL, C_DIM, "%s", s); }

static int word(uint16_t v) { return (int16_t)v; }

static int stage_w;

static void title(const char *s, const char *file)
{
    int x = ox + (stage_w - text_width(MEDIUM, s) - text_width(SMALL, file) - 12) / 2;
    x = text(x, oy - 22, MEDIUM, C_TEXT, "%s", s);
    text(x + 12, oy - 21, SMALL, C_FAINT, "%s", file);
}

/* ---- instruction ---------------------------------------------------------- */

static void instruction(int y)
{
    static const char *const names[16] = { "1", "", "", "a", "c1", "c2", "c3", "c4", "c5", "c6",
                                           "A", "D", "M", "<0", "=0", ">0" };
    uint16_t in = val(SIG_INSTRUCTION);
    bool c = in >> 15;
    char buf[40];
    for (int b = 15; b >= 0; b--) {
        int i = 15 - b, x = 14 + i * 25 + (i > 2) * 6 + (i > 3) * 6 + (i > 9) * 6 + (i > 12) * 6;
        Color k = bit_color(SIG_INSTRUCTION, b);
        fill_rect(ox + x, oy + y, 23, 24, k);
        text(ox + x + 8, oy + y + 4, MEDIUM, in >> b & 1 ? C_BACK : C_TEXT, "%d", in >> b & 1);
        if (c) text(ox + x + (int)(3 - strlen(names[i])) * 4, oy + y + 26, SMALL, C_DIM, "%s", names[i]);
    }
    if (!c) text(ox + 14, oy + y + 26, SMALL, C_DIM, "0   the other 15 bits are loaded into A");
    const char *s = ui->cpu->rom_len ? hack_disasm(in, buf, sizeof buf) : "";
    text(ox + 464, oy + y - 1, LARGE, C_CHANGE, "%s", s ? s : "(invalid)");
    text(ox + 464, oy + y + 26, SMALL, C_DIM, "%s", c ? "dest=comp;jump" : "A-instruction");
}

/* ---- CPU -------------------------------------------------------------------- */

static void memory_block(int x, int y, int view)
{
    wall = C_BLUE;
    box(x, y, 300, 128, "memory", view);
    wall = C_PINK;
    uint16_t a = val(SIG_A_OUT);
    bits(SIG_A_OUT, x + 10, y + 44, "address (A)");
    bits(SIG_IN_M, x + 10, y + 76, "out (M)");
    int chip = !(a & 0x4000) ? 0 : !(a & 0x2000) ? 1 : 2;
    static const char *const names[] = { "RAM16K", "SCREEN", "KEYBOARD" };
    for (int i = 0; i < 3; i++) {
        fill_rect(ox + x + 200, oy + y + 26 + i * 30, 88, 24, i == chip ? C_BLUE : C_ZERO);
        text(ox + x + 244 - text_width(SMALL, names[i]) / 2, oy + y + 31 + i * 30, SMALL, i == chip ? C_BACK : C_DIM,
             "%s", names[i]);
    }
    lamp(SIG_WRITE_M, x + 19, y + 110, "load (writeM)", 1);
}

static void view_cpu(void)
{
    title("CPU", "rtl/chapter_5/cpu.v");
    instruction(44);

    /* feedback of the ALU output: along the top to the registers, down to memory */
    WIRE(ALU_OUT, 640, 330, 700, 330, 700, 118, 24, 118, 24, 184, 50, 184);
    WIRE(ALU_OUT, 700, 330, 700, 620, 664, 620);
    WIRE(ALU_OUT, 24, 184, 24, 290, 104, 290);
    junction(SIG_ALU_OUT, 24, 184);
    junction(SIG_ALU_OUT, 700, 330);
    arrow(SIG_ALU_OUT, 104, 290, 1, 0);
    arrow(SIG_ALU_OUT, 664, 620, -1, 0);
    WIRE(INSTRUCTION, 36, 92, 36, 156, 50, 156);

    /* A */
    mux_right(50, 170, val(SIG_INSTRUCTION) >> 15, SIG_A_IN);
    WIRE(A_IN, 72, 170, 104, 170);
    arrow(SIG_A_IN, 104, 170, 1, 0);
    box(104, 134, 200, 74, "A register", -1);
    bits(SIG_A_OUT, 114, 160, NULL);
    lamp(SIG_LOAD_A, 123, 192, "load", 1);
    text(ox + 200, oy + 185, SMALL, C_DIM, "%d", word(val(SIG_A_OUT)));

    /* D */
    box(104, 250, 200, 74, "D register", -1);
    bits(SIG_D_OUT, 114, 276, NULL);
    lamp(SIG_LOAD_D, 123, 308, "load", 1);
    text(ox + 200, oy + 301, SMALL, C_DIM, "%d", word(val(SIG_D_OUT)));

    /* A to the mux of y, the jump target and the address */
    WIRE(A_OUT, 304, 170, 322, 170, 322, 374, 376, 374);
    WIRE(A_OUT, 322, 374, 322, 440, 72, 440, 72, 470);
    WIRE(A_OUT, 322, 440, 322, 516, 364, 516);
    junction(SIG_A_OUT, 322, 374);
    junction(SIG_A_OUT, 322, 440);
    arrow(SIG_A_OUT, 72, 470, 0, 1);
    arrow(SIG_A_OUT, 364, 516, 1, 0);
    WIRE(IN_M, 364, 548, 352, 548, 352, 402, 376, 402);
    mux_right(376, 388, val(SIG_INSTRUCTION) >> 12 & 1, SIG_ALU_Y);
    text(ox + 370, oy + 418, SMALL, C_DIM, "a=%d", val(SIG_INSTRUCTION) >> 12 & 1);
    text(ox + 342, oy + 358, SMALL, C_DIM, "A");
    text(ox + 358, oy + 404, SMALL, C_DIM, "M");

    /* ALU, a chevron: two halves, as polygons here are convex */
    WIRE(D_OUT, 304, 272, 480, 272);
    arrow(SIG_D_OUT, 480, 272, 1, 0);
    WIRE(ALU_Y, 398, 388, 480, 388);
    arrow(SIG_ALU_Y, 480, 388, 1, 0);
    bool over = ui->mouse_x >= ox + 480 && ui->mouse_x < ox + 640 && ui->mouse_y >= oy + 220 && ui->mouse_y < oy + 440;
    Color fill = over ? C_ACTIVE : C_WHITE;
    shape(4, (int[]){ 480, 222, 640, 282, 640, 332, 508, 332 }, fill, fill);
    shape(4, (int[]){ 508, 328, 640, 328, 640, 378, 480, 438 }, fill, fill);
    hit_add(ox + 480, oy + 222, 160, 216, HIT_VIEW, VIEW_ALU);
    text(ox + 552, oy + 296, LARGE, C_BACK, "ALU");
    text(ox + 494, oy + 252, SMALL, C_BACK, "x");
    text(ox + 496, oy + 398, SMALL, C_BACK, "y");
    bits(SIG_D_OUT, 332, 252, "x");
    bits(SIG_ALU_Y, 404, 456, "y");
    bits(SIG_ALU_OUT, 542, 200, "out");
    text(ox + 542, oy + 214, SMALL, C_DIM, "= %d", word(val(SIG_ALU_OUT)));
    static const SignalId control[] = { SIG_ZX, SIG_NX, SIG_ZY, SIG_NY, SIG_F, SIG_NO };
    static const char *const names[] = { "zx", "nx", "zy", "ny", "f", "no" };
    for (int i = 0; i < 6; i++) {
        int x = 516 + i * 20;
        lamp(control[i], x, 336, NULL, 1);
        text(ox + x - 7 * (int)strlen(names[i]) / 2, oy + 346, SMALL, C_BACK, "%s", names[i]);
    }
    lamp(SIG_ZR, 572, 424, "zr", 1);
    lamp(SIG_NG, 624, 424, "ng", 1);

    memory_block(364, 490, VIEW_MEMORY);
    bits(SIG_ALU_OUT, 440, 640, "in (outM)");

    /* PC and ROM */
    box(24, 470, 230, 116, "PC", VIEW_PC);
    bits(SIG_PC, 34, 510, NULL);
    text(ox + 190, oy + 508, SMALL, C_DIM, "%d", val(SIG_PC));
    lamp(SIG_JUMP, 43, 540, "load (jump)", 1);
    lamp(SIG_ZR, 43, 566, "zr", 1);
    lamp(SIG_NG, 93, 566, "ng", 1);
    text(ox + 134, oy + 559, SMALL, C_DIM, "j = %d%d%d", val(SIG_INSTRUCTION) >> 2 & 1,
         val(SIG_INSTRUCTION) >> 1 & 1, val(SIG_INSTRUCTION) & 1);
    WIRE(PC, 130, 586, 130, 622);
    arrow(SIG_PC, 130, 622, 0, 1);
    wall = C_BLUE;
    box(24, 622, 230, 74, "ROM32K", -1);
    wall = C_PINK;
    bits(SIG_INSTRUCTION, 34, 662, "instruction");
    WIRE(INSTRUCTION, 24, 660, 10, 660, 10, 104, 36, 104);
    junction(SIG_INSTRUCTION, 36, 104);
}

/* ---- ALU -------------------------------------------------------------------- */

/* one of the two input conditioners, around the centre x */
static void condition(int x, SignalId in, SignalId z, SignalId zeroed, SignalId n, SignalId negated,
                      SignalId out, const char *const *names, int side)
{
    bits(in, x - 76, 58, names[0]);
    wire(in, 3, (int[]){ x - 30, 72, x - 30, 90, x - 30, 96 });
    text(ox + x + 27, oy + 80, SMALL, C_DIM, "0");
    mux_down(x, 96, val(z), zeroed, false);
    lamp(z, x + side * 62, 109, names[1], side);
    wire(zeroed, 2, (int[]){ x, 122, x, 134 });
    bits(zeroed, x - 76, 148, NULL);
    name_wire(x, 132, names[2]);
    wire(zeroed, 2, (int[]){ x - 30, 161, x - 30, 206 });
    wire(zeroed, 2, (int[]){ x + 30, 161, x + 30, 172 });
    not_down(x + 30, 172);
    wire(negated, 2, (int[]){ x + 30, 194, x + 30, 206 });
    text(ox + x + 44, oy + 177, SMALL, C_DIM, "not16");
    mux_down(x, 206, val(n), out, false);
    lamp(n, x + side * 62, 219, names[3], side);
    wire(out, 2, (int[]){ x, 232, x, 244 });
    bits(out, x - 76, 258, NULL);
    name_wire(x, 242, names[4]);
}

static void view_alu(void)
{
    title("ALU", "rtl/chapter_2/alu.v");
    condition(170, SIG_D_OUT, SIG_ZX, SIG_ZEROED_X, SIG_NX, SIG_NEGATED_X, SIG_ARBITRATED_X,
              (const char *const[]){ "x  (D)", "zx", "zeroed_x", "nx", "arbitrated_x" }, -1);
    condition(550, SIG_ALU_Y, SIG_ZY, SIG_ZEROED_Y, SIG_NY, SIG_NEGATED_Y, SIG_ARBITRATED_Y,
              (const char *const[]){ val(SIG_INSTRUCTION) & 0x1000 ? "y  (M)" : "y  (A)", "zy", "zeroed_y", "ny",
                                     "arbitrated_y" }, 1);

    /* both operands go to the adder and to the and gates */
    WIRE(ARBITRATED_X, 170, 272, 170, 330);
    WIRE(ARBITRATED_X, 170, 290, 460, 290, 460, 330);
    WIRE(ARBITRATED_Y, 550, 272, 550, 330);
    WIRE(ARBITRATED_Y, 550, 308, 260, 308, 260, 330);
    junction(SIG_ARBITRATED_X, 170, 290);
    junction(SIG_ARBITRATED_Y, 550, 308);
    arrow(SIG_ARBITRATED_X, 170, 332, 0, 1);
    arrow(SIG_ARBITRATED_X, 460, 332, 0, 1);
    arrow(SIG_ARBITRATED_Y, 550, 332, 0, 1);
    arrow(SIG_ARBITRATED_Y, 260, 332, 0, 1);
    box(130, 332, 170, 44, NULL, VIEW_ADDER);
    text(ox + 166, oy + 342, LARGE, C_TEXT, "+ add16");
    box(420, 332, 170, 44, NULL, -1);
    text(ox + 456, oy + 342, LARGE, C_TEXT, "& and16");
    bits(SIG_X_ADDED_Y, 139, 402, "x_added_y");
    bits(SIG_X_AND_Y, 429, 402, "x_and_y");
    WIRE(X_ADDED_Y, 215, 416, 215, 432, 330, 432, 330, 444);
    WIRE(X_AND_Y, 505, 416, 505, 432, 390, 432, 390, 444);
    mux_down(360, 444, val(SIG_F), SIG_FUNCTION_OUT, true);
    lamp(SIG_F, 298, 457, "f", -1);
    WIRE(FUNCTION_OUT, 360, 470, 360, 482);
    bits(SIG_FUNCTION_OUT, 284, 496, NULL);
    name_wire(360, 480, "function_out");
    WIRE(FUNCTION_OUT, 330, 509, 330, 554);
    WIRE(FUNCTION_OUT, 390, 509, 390, 520);
    not_down(390, 520);
    WIRE(NEGATED_OUT, 390, 542, 390, 554);
    text(ox + 404, oy + 525, SMALL, C_DIM, "not16");
    mux_down(360, 554, val(SIG_NO), SIG_ALU_OUT, false);
    lamp(SIG_NO, 298, 567, "no", -1);
    WIRE(ALU_OUT, 360, 580, 360, 592);
    bits(SIG_ALU_OUT, 284, 606, NULL);
    name_wire(360, 590, "out");

    /* flags */
    WIRE(ALU_OUT, 446, 612, 474, 612, 474, 650);
    WIRE(ALU_OUT, 474, 612, 474, 572, 490, 572);
    WIRE(ALU_OUT, 474, 612, 490, 612);
    junction(SIG_ALU_OUT, 474, 612);
    box(490, 558, 66, 28, NULL, -1);
    text(ox + 497, oy + 565, SMALL, C_TEXT, "or8way");
    box(490, 598, 66, 28, NULL, -1);
    text(ox + 497, oy + 605, SMALL, C_TEXT, "or8way");
    text(ox + 492, oy + 543, SMALL, C_DIM, "out[7:0]");
    text(ox + 492, oy + 628, SMALL, C_DIM, "out[15:8]");
    WIRE(LOWER_ANY, 556, 572, 574, 572, 574, 586, 587, 586);
    WIRE(UPPER_ANY, 556, 612, 574, 612, 574, 598, 587, 598);
    gate(606, 592, "or");
    WIRE(ANY_SET, 625, 592, 637, 592);
    gate(656, 592, "not");
    WIRE(ZR, 675, 592, 696, 592);
    lamp(SIG_ZR, 700, 592, NULL, 1);
    text(ox + 693, oy + 604, SMALL, C_DIM, "zr");
    lamp(SIG_NG, 474, 658, "ng = out[15]", 1);

    /* in words */
    char buf[40];
    const char *s = hack_disasm(val(SIG_INSTRUCTION), buf, sizeof buf);
    if (!(val(SIG_INSTRUCTION) & 0x8000)) s = "(A-instruction: result unused)";
    text(ox + 14, oy + 650, MEDIUM, C_CHANGE, "%s", s ? s : "");
    int x = word(val(SIG_ARBITRATED_X)), y = word(val(SIG_ARBITRATED_Y)), out = word(val(SIG_ALU_OUT));
    const char *op = val(SIG_F) ? "+" : "&";
    if (val(SIG_NO)) text(ox + 14, oy + 674, LARGE, C_TEXT, "!(%d %s %d) = %d", x, op, y, out);
    else text(ox + 14, oy + 674, LARGE, C_TEXT, "%d %s %d = %d", x, op, y, out);
}

/* ---- adder ------------------------------------------------------------------ */

static float part(SignalId s, int b) { return ui->chips.high[s][b]; }

static Color level(float high, float change) { return gfx_mix(gfx_mix(C_ZERO, C_ONE, high), C_CHANGE, change * .75f); }

static void node(int x, int y, int value, Color c, const char *name)
{
    disc((float)(ox + x), (float)(oy + y), 10, c);
    text(ox + x - 3, oy + y - 7, SMALL, value ? C_BACK : C_TEXT, "%d", value);
    if (name) text(ox + x - text_width(SMALL, name) / 2, oy + y - 25, SMALL, C_DIM, "%s", name);
}

static void seg(Color c, int n, const int *p)
{
    for (int i = 0; i + 1 < n; i++)
        line((float)(ox + p[2 * i]), (float)(oy + p[2 * i + 1]), (float)(ox + p[2 * i + 2]), (float)(oy + p[2 * i + 3]), 2.5f, c);
}
#define SEG(c, ...) seg(c, (int)(sizeof((int[]){__VA_ARGS__}) / sizeof(int) / 2), (int[]){__VA_ARGS__})

static void view_adder(void)
{
    title("16-bit adder", "rtl/chapter_2/add16.v: the carry ripples from bit 0 to bit 15");
    uint16_t a = val(SIG_ARBITRATED_X), b = val(SIG_ARBITRATED_Y), sum = val(SIG_X_ADDED_Y), c = val(SIG_CARRY);
    text(ox + 14, oy + 58, SMALL, C_DIM, "a = arbitrated_x    b = arbitrated_y    click a bit to magnify it");
    for (int i = 0; i < 16; i++) {
        int x = 662 - i * 43;
        bool sel = i == ui->adder_bit;
        text(ox + x + 14 - (i > 9) * 4, oy + 84, SMALL, sel ? C_YELLOW : C_FAINT, "%d", i);
        node(x + 8, 122, a >> i & 1, level(part(SIG_ARBITRATED_X, i), ui->chips.change[SIG_ARBITRATED_X][i]), "a");
        node(x + 30, 122, b >> i & 1, level(part(SIG_ARBITRATED_Y, i), ui->chips.change[SIG_ARBITRATED_Y][i]), "b");
        SEG(bit_color(SIG_ARBITRATED_X, i), x + 8, 132, x + 8, 150);
        SEG(bit_color(SIG_ARBITRATED_Y, i), x + 30, 132, x + 30, 150);
        walls(ox + x, oy + 150, 38, 50, 4, sel ? C_YELLOW : C_PINK, C_BACK);
        text(ox + x + 11, oy + 162, MEDIUM, C_TEXT, i ? "FA" : "HA");
        SEG(bit_color(SIG_X_ADDED_Y, i), x + 19, 200, x + 19, 220);
        node(x + 19, 230, sum >> i & 1, bit_color(SIG_X_ADDED_Y, i), NULL);
        /* carry to the next bit */
        Color k = bit_color(SIG_CARRY, i);
        line((float)(ox + x), (float)(oy + 188), (float)(ox + x - 5), (float)(oy + 188), 4, k);
        text(ox + x + 7, oy + 180, SMALL, c >> i & 1 ? C_ONE : C_FAINT, "%d", c >> i & 1);
        hit_add(ox + x, oy + 100, 40, 145, HIT_ADDER_BIT, i);
    }
    text(ox + 14, oy + 256, MEDIUM, C_TEXT, "%d + %d = %d", word(a), word(b), word(sum));
    int length = 0, longest = 0;
    for (int i = 0; i < 16; i++) {
        length = c >> i & 1 ? length + 1 : 0;
        if (length > longest) longest = length;
    }
    text(ox + 330, oy + 258, SMALL, C_DIM, "longest carry chain: %d%s", longest, c >> 15 ? ", carry out of bit 15 is dropped" : "");

    /* the chosen bit, down to gates */
    int i = ui->adder_bit;
    int A = a >> i & 1, B = b >> i & 1, C = i ? c >> (i - 1) & 1 : 0, S = sum >> i & 1, K = c >> i & 1;
    int ab = A ^ B, ab_carry = A & B, c_carry = ab & C;
#define L(v) level((float)(v), 0)
    text(ox + 14, oy + 300, LARGE, C_YELLOW, "bit %d", i);
    text(ox + 120, oy + 308, SMALL, C_FAINT, "rtl/chapter_2/%s.v", i ? "full_adder" : "half_adder");
    walls(ox + 100, oy + 350, i ? 190 : 440, 210, 4, C_PINK, C_BACK);
    text(ox + 110, oy + 356, SMALL, C_DIM, i ? "half_adder first_half" : "half_adder lsb_add");
    node(50, 420, A, L(A), "a");
    node(50, 500, B, L(B), "b");
    SEG(L(A), 60, 420, 150, 420, 150, 408, 181, 408);
    SEG(L(B), 60, 500, 130, 500, 130, 424, 181, 424);
    SEG(L(A), 150, 420, 150, 502, 181, 502);
    SEG(L(B), 130, 500, 130, 518, 181, 518);
    gate(200, 416, "xor");
    gate(200, 510, "and");
    if (!i) {
        SEG(L(S), 219, 416, 600, 416);
        SEG(L(K), 219, 510, 600, 510);
        node(610, 416, S, L(S), "sum");
        node(610, 510, K, L(K), "carry");
        return;
    }
    walls(ox + 330, oy + 350, 190, 210, 4, C_PINK, C_BACK);
    text(ox + 340, oy + 356, SMALL, C_DIM, "half_adder second_half");
    node(50, 600, C, L(C), "carry in");
    SEG(L(ab), 219, 416, 380, 416, 380, 408, 411, 408);
    SEG(L(ab), 380, 416, 380, 462, 411, 462);
    SEG(L(C), 60, 600, 310, 600, 310, 478, 411, 478);
    SEG(L(C), 360, 478, 360, 424, 411, 424);
    gate(430, 416, "xor");
    gate(430, 470, "and");
    SEG(L(S), 449, 416, 640, 416);
    node(650, 416, S, L(S), "sum");
    SEG(L(c_carry), 449, 470, 550, 470, 550, 502, 566, 502);
    SEG(L(ab_carry), 219, 510, 250, 510, 250, 580, 550, 580, 550, 518, 566, 518);
    gate(585, 510, "or");
    SEG(L(K), 604, 510, 640, 510);
    node(650, 510, K, L(K), "carry");
    text(ox + 240, oy + 398, SMALL, C_DIM, "ab_sum");
    text(ox + 262, oy + 562, SMALL, C_DIM, "ab_carry");
    text(ox + 456, oy + 452, SMALL, C_DIM, "c_carry");
    text(ox + 14, oy + 650, MEDIUM, C_TEXT, "%d + %d + %d = %d%d (binary)", A, B, C, K, S);
}

/* ---- PC ----------------------------------------------------------------------- */

static void view_pc_chip(void)
{
    title("Program counter", "rtl/chapter_3/pc.v, and the jump logic of cpu.v");
    /* the loop */
    WIRE(PC, 170, 630, 30, 630, 30, 82, 96, 82);
    arrow(SIG_PC, 96, 82, 1, 0);
    bits(SIG_PC, 104, 76, "q");
    WIRE(PC, 150, 90, 150, 160);
    WIRE(PC, 210, 90, 210, 104);
    box(182, 104, 60, 30, NULL, -1);
    text(ox + 192, oy + 111, SMALL, C_TEXT, "inc16");
    WIRE(INCREMENTED, 212, 134, 212, 160, 210, 160);
    text(ox + 250, oy + 112, SMALL, C_DIM, "%04x incremented", val(SIG_INCREMENTED));
    mux_down(180, 160, 1, SIG_AFTER_INC, false);
    WIRE(AFTER_INC, 180, 186, 180, 200);
    text(ox + 240, oy + 166, SMALL, C_DIM, "inc = 1");
    bits(SIG_AFTER_INC, 104, 214, NULL);
    name_wire(180, 199, "after_inc");
    WIRE(AFTER_INC, 150, 228, 150, 270);
    bits(SIG_A_OUT, 280, 236, "in (A)");
    WIRE(A_OUT, 330, 250, 330, 256, 210, 256, 210, 270);
    mux_down(180, 270, val(SIG_JUMP), SIG_AFTER_LOAD, false);
    lamp(SIG_JUMP, 242, 283, "load", 1);
    WIRE(AFTER_LOAD, 180, 296, 180, 310);
    bits(SIG_AFTER_LOAD, 104, 324, NULL);
    name_wire(180, 309, "after_load");
    WIRE(AFTER_LOAD, 180, 338, 180, 370);
    box(130, 370, 100, 34, NULL, -1);
    text(ox + 158, oy + 379, SMALL, C_TEXT, "and16");
    text(ox + 240, oy + 379, SMALL, C_DIM, "reset = 0");
    WIRE(NEXT, 180, 404, 180, 430);
    bits(SIG_NEXT, 104, 446, NULL);
    name_wire(180, 431, "next");
    WIRE(NEXT, 180, 460, 180, 500);
    arrow(SIG_NEXT, 180, 500, 0, 1);
    box(80, 500, 200, 84, "register16", -1);
    bits(SIG_PC, 90, 544, NULL);
    text(ox + 90, oy + 562, SMALL, C_DIM, "loads at every clock");
    WIRE(PC, 170, 584, 170, 630);
    text(ox + 184, oy + 618, SMALL, C_DIM, "out -> ROM32K address");

    /* jump logic */
    int x = 400;
    box(x, 330, 310, 270, "jump logic", -1);
    WIRE(JUMP, 555, 330, 555, 283, 312, 283);
    arrow(SIG_JUMP, 300, 283, -1, 0);
    uint16_t in = val(SIG_INSTRUCTION);
    static const char *const cond[] = { "<0", "=0", ">0" };
    static const SignalId flags[] = { SIG_NG, SIG_ZR, SIG_POS }, outs[] = { SIG_JLT, SIG_JEQ, SIG_JGT };
    static const char *const names[] = { "ng", "zr", "pos" };
    for (int i = 0; i < 3; i++) {
        int y = 390 + i * 74, bit = 2 - i;
        Color c = bit_color(SIG_INSTRUCTION, bit);
        SEG(c, 450, y - 12, 500, y - 12, 500, y - 6, 516, y - 6);
        wire(flags[i], 4, (int[]){ 450, y + 16, 500, y + 16, 500, y + 6, 516, y + 6 });
        disc((float)(ox + 446), (float)(oy + y - 12), 8, c);
        text(ox + 443, oy + y - 19, SMALL, in >> bit & 1 ? C_BACK : C_TEXT, "%d", in >> bit & 1);
        text(ox + 414, oy + y - 19, SMALL, C_DIM, "%s", cond[i]);
        lamp(flags[i], 446, y + 16, names[i], -1);
        gate(535, y, "and");
        wire(outs[i], 4, (int[]){ 554, y, 580, y, 580, 464 + (i - 1) * 7, 596, 464 + (i - 1) * 7 });
    }
    gate(615, 464, "or");
    WIRE(JUMP_COND, 634, 464, 652, 464);
    gate(671, 464, "and");
    WIRE(JUMP, 690, 464, 700, 464, 700, 352, 555, 352, 555, 330);
    SEG(bit_color(SIG_INSTRUCTION, 15), 671, 500, 671, 476);
    disc((float)(ox + 671), (float)(oy + 508), 8, bit_color(SIG_INSTRUCTION, 15));
    text(ox + 668, oy + 501, SMALL, in >> 15 ? C_BACK : C_TEXT, "%d", in >> 15);
    text(ox + 610, oy + 522, SMALL, C_DIM, "C-instruction");
    bits(SIG_ALU_OUT, 410, 630, "ALU out");
    text(ox + 410, oy + 646, SMALL, C_DIM, "= %d", word(val(SIG_ALU_OUT)));
    char buf[40];
    const char *s = hack_disasm(in, buf, sizeof buf);
    text(ox + 400, oy + 76, LARGE, C_CHANGE, "%s", s ? s : "");
    text(ox + 400, oy + 104, MEDIUM, C_TEXT, "%s", val(SIG_JUMP) ? "jumps" : in & 0x8000 && in & 7 ? "does not jump" : "goes on");
    text(ox + 400, oy + 124, MEDIUM, C_TEXT, "%d -> %d", val(SIG_PC), val(SIG_NEXT));
}

/* ---- memory ----------------------------------------------------------------- */

static Color cell_color(uint32_t a)
{
    Color c = ui->cpu->ram[a] ? C_USED : C_UNUSED;
    c = gfx_mix(c, C_READ, (float)ui->read_heat[a] / 255);
    return gfx_mix(c, C_WRITE, (float)ui->write_heat[a] / 255);
}

static void view_memory(void)
{
    title("Memory", "rtl/chapter_5/memory.v");
    /* 128 words in a row, 5 x 3 pixels each */
    enum { X = 62, RAM_Y = 58, SCREEN_Y = 462, ROM_Y = 676 };
    text(ox + X + 500, oy + RAM_Y - 16, SMALL, C_USED, "in use");
    text(ox + X + 550, oy + RAM_Y - 16, SMALL, C_READ, "read");
    text(ox + X + 588, oy + RAM_Y - 16, SMALL, C_WRITE, "written");
    uint16_t sp = ui->cpu->ram[0];
    for (int a = 0; a < HACK_SCREEN; a++) fill_rect(ox + X + a % 128 * 5, oy + RAM_Y + a / 128 * 3, 5, 3, cell_color((uint32_t)a));
    for (int a = 0; a < HACK_KBD - HACK_SCREEN; a++)
        fill_rect(ox + X + a % 128 * 5, oy + SCREEN_Y + a / 128 * 3, 5, 3, cell_color((uint32_t)(HACK_SCREEN + a)));
    for (int a = 0; a < 128; a += 32) {
        text(ox + 14, oy + RAM_Y - 4 + a * 3, SMALL, C_FAINT, "%5d", a * 128);
        if (a < 64) text(ox + 14, oy + SCREEN_Y - 4 + a * 3, SMALL, C_FAINT, "%5d", HACK_SCREEN + a * 128);
    }
    text(ox + X, oy + RAM_Y - 16, SMALL, C_DIM, "RAM16K");
    if (sp >= 256 && sp < HACK_SCREEN) {
        int x = ox + X + sp % 128 * 5, y = oy + RAM_Y + sp / 128 * 3;
        frame_rect(x - 3, y - 3, 11, 9, C_YELLOW);
        text(sp % 128 > 100 ? x - 24 : x + 12, y - 5, SMALL, C_YELLOW, "SP");
    }
    text(ox + X, oy + SCREEN_Y - 15, SMALL, C_DIM, "SCREEN");
    text(ox + X + 560, oy + SCREEN_Y - 15, SMALL, C_DIM, "KBD");
    fill_rect(ox + X + 588, oy + SCREEN_Y - 13, 52, 10, cell_color(HACK_KBD));

    /* where the program runs */
    text(ox + X, oy + ROM_Y - 15, SMALL, C_DIM, "ROM32K: %u words used, bright where instructions run", ui->cpu->rom_len);
    for (int i = 0; i < 640; i++) {
        int first = i * HACK_ROM_WORDS / 640, end = (i + 1) * HACK_ROM_WORDS / 640, hot = 0;
        for (int a = first; a < end; a++) if (ui->rom_heat[a] > hot) hot = ui->rom_heat[a];
        fill_rect(ox + X + i, oy + ROM_Y, 1, 24,
                  gfx_mix((uint32_t)first < ui->cpu->rom_len ? C_USED : C_UNUSED, C_CHANGE, (float)hot / 255));
    }

    /* the word under the mouse */
    int mx = ui->mouse_x - ox - X, my = ui->mouse_y - oy, a = -1;
    if (mx >= 0 && mx < 640 && my >= RAM_Y && my < RAM_Y + 384) a = (my - RAM_Y) / 3 * 128 + mx / 5;
    else if (mx >= 0 && mx < 640 && my >= SCREEN_Y && my < SCREEN_Y + 192) a = HACK_SCREEN + (my - SCREEN_Y) / 3 * 128 + mx / 5;
    else if (mx >= 588 && mx < 640 && my >= SCREEN_Y - 13 && my < SCREEN_Y) a = HACK_KBD;
    if (a >= 0) {
        const char *name = NULL;
        int off = 0;
        for (; ui->map && !name && off < 256 && off <= a; off++) name = hackmap_var_at(ui->map, (uint16_t)(a - off));
        char where[200] = "";
        if (name && a < HACK_SCREEN && a >= 16)
            snprintf(where, sizeof where, off > 1 ? "  %s+%d" : "  %s", hackmap_c_name(name), off - 1);
        text(ox + X, oy + ROM_Y + 32, SMALL, C_TEXT, "RAM[%d] = %d (0x%04x)%s", a, word(ui->cpu->ram[a]), ui->cpu->ram[a], where);
    }
}

/* ---- controller --------------------------------------------------------------- */

static void view_pad(void)
{
    title("Controller", "all buttons in one character of the keyboard: RAM[24576]");
    static const struct { int x, y, r; Color c; } place[B_COUNT] = {
        [B_B] = {540, 262, 22, C_YELLOW}, [B_Y] = {490, 218, 22, C_PINK}, [B_A] = {592, 218, 22, C_RED},
        [B_X] = {542, 174, 22, C_BLUE}, [B_SELECT] = {310, 232, 14, C_FAINT}, [B_START] = {372, 232, 14, C_FAINT},
        [B_UP] = {174, 178, 18, C_BACK}, [B_DOWN] = {174, 258, 18, C_BACK}, [B_LEFT] = {134, 218, 18, C_BACK},
        [B_RIGHT] = {214, 218, 18, C_BACK}, [B_L] = {174, 104, 18, C_DIM}, [B_R] = {540, 104, 18, C_DIM},
    };
    for (int s = 0; s < 2; s++) {
        int b = s ? B_R : B_L;
        bool on = ui->pad >> b & 1;
        fill_rect(ox + place[b].x - 60, oy + 92, 120, 50, ui->pad_learning == b ? C_YELLOW : on ? C_ORANGE : C_DIM);
        text(ox + place[b].x - 4, oy + 94, MEDIUM, C_BACK, s ? "R" : "L");
        hit_add(ox + place[b].x - 60, oy + 92, 120, 26, HIT_PAD_BUTTON, b);
    }
    fill_rect(ox + 174, oy + 113, 366, 172, C_WHITE);
    disc((float)(ox + 174), (float)(oy + 218), 105, C_WHITE);
    disc((float)(ox + 540), (float)(oy + 218), 105, C_WHITE);
    disc((float)(ox + 540), (float)(oy + 218), 82, 0xD4D4D8);
    fill_rect(ox + 154, oy + 158, 40, 120, C_BACK);
    fill_rect(ox + 114, oy + 198, 120, 40, C_BACK);
    for (int b = 0; b < B_COUNT; b++) {
        if (b == B_L || b == B_R) continue;
        float x = (float)(ox + place[b].x), y = (float)(oy + place[b].y), r = (float)place[b].r;
        bool on = ui->pad >> b & 1;
        Color c = on ? C_ORANGE : place[b].c;
        if (ui->pad_learning == b) c = place[b].c == C_YELLOW ? C_WHITE : C_YELLOW;
        if (b == B_SELECT || b == B_START) line(x - 14, y, x + 14, y, 15, c);
        else if (b >= B_UP && b <= B_RIGHT) fill_rect((int)x - 17, (int)y - 17, 34, 34, c);
        else disc(x, y, r, c);
        const char *n = b >= B_UP && b <= B_RIGHT ? (const char *const[]){ "^", "v", "<", ">" }[b - B_UP] : pad_button_name[b];
        if (b == B_SELECT || b == B_START) text((int)x - text_width(SMALL, n) / 2, (int)y + 12, SMALL, C_BACK, "%s", n);
        else text((int)x - 4, (int)y - 8, MEDIUM, b >= B_UP && b <= B_RIGHT && !on ? C_WHITE : C_BACK, "%s", n);
        hit_add((int)(x - r), (int)(y - r), (int)(2 * r), (int)(2 * r), HIT_PAD_BUTTON, b);
    }

    uint16_t ch = pad_character(ui->pad);
    text(ox + 14, oy + 364, MEDIUM, C_TEXT, "character");
    for (int b = 15; b >= 0; b--) {
        int x = 14 + (15 - b) * 43;
        bool on = ch >> b & 1, unused = b < 15 && b > 11;
        fill_rect(ox + x, oy + 388, 40, 34, on ? C_ONE : unused ? C_UNUSED : C_ZERO);
        text(ox + x + 16, oy + 396, MEDIUM, on ? C_BACK : unused ? C_FAINT : C_TEXT, "%d", on);
        const char *n = b == 15 ? "PAD" : unused ? "" : pad_button_name[b];
        text(ox + x + 20 - text_width(SMALL, n) * 3 / 7 - 1, oy + 426, SMALL, C_DIM, "%.6s", n);
    }
    text(ox + 14, oy + 454, LARGE, ch ? C_ORANGE : C_DIM, "0x%04x = %d", ch, word(ch));
    int y = 500;
    text(ox + 14, oy + y, MEDIUM, C_TEXT, "%s", ui->pad_name ? ui->pad_name : "No controller is plugged in.");
    if (ui->pad_learning >= 0)
        text(ox + 14, oy + y + 24, MEDIUM, C_CHANGE, "Press %s on the controller now...", pad_button_name[ui->pad_learning]);
    else if (ui->pad_name)
        text(ox + 14, oy + y + 24, SMALL, C_DIM, "Wrong button? Click it in the picture, then press it on the controller.");
    text(ox + 14, oy + y + 60, SMALL, C_DIM, "Ctrl+K lets the keyboard play the controller, combinations included:");
    text(ox + 14, oy + y + 78, SMALL, C_DIM, "arrows,  Z = B  X = A  A = Y  S = X,  Q = L  W = R,  Enter = START,  right Shift = SELECT");
    text(ox + 14, oy + y + 108, CODE, C_DIM, "In C:         #include <hackpad.h>   if (hack_pad() & PAD_A) ...");
    text(ox + 14, oy + y + 126, CODE, C_DIM, "In assembly:  @KBD  D=M  @PAD  D;JLT   (only the controller gives negative characters)");
}

void draw_view(Ui *u, int x, int y, int w, int h)
{
    static void (*const views[])(void) = { view_cpu, view_alu, view_adder, view_pc_chip, view_memory, view_pad };
    ui = u; ox = x; oy = y + 24; stage_w = w;
    gfx_clip(x, y, w, h);
    views[u->view]();
    gfx_clip(0, 0, 0, 0);
}
