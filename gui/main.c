/* hackgui -- the Hack computer in a window: screen, keyboard, controllers and
 * live diagrams of its chips.  Drop a .hex, .hack or .elf file on it to run it. */
#include "pad.h"
#include "ui.h"
#include "hackelf.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the stage with the diagram, and a column of panels to its right */
enum {
    TOP = 28, SIDE_X = 735, SIDE_W = UI_W - 1 - SIDE_X, SCREEN_X = SIDE_X + 16, SCREEN_Y = TOP + 22,
    GAUGES_Y = SCREEN_Y + HACK_SCREEN_H + 12, REGISTERS_Y = GAUGES_Y + 136, CODE_Y = REGISTERS_Y + 86, FPS = 60
};

typedef enum { CMD_RUN, CMD_STEP, CMD_RESET, CMD_SLOWER, CMD_FASTER, CMD_FULL, CMD_KEYS_ARE_PAD } Command;

static const double speeds[] = { 1, 3, 10, 30, 100, 1e3, 1e4, 1e5, 1e6, 3e6, 1e7, 3e7, 1e8, 0 };  /* 0: no limit */
enum { NSPEEDS = sizeof speeds / sizeof speeds[0], SPEED_DEFAULT = 10 };

static Ui       ui = { .pad_learning = -1, .adder_bit = 1, .mouse_x = -1, .mouse_y = -1 };
static uint32_t pixels[UI_W * UI_H];
static char     program[1024], message[700];
static int      speed = SPEED_DEFAULT;
static bool     running, full, keys_are_pad;
static HackStatus status = HACK_OK;
static double   debt;                   /* instructions still to run */
static double   measured;               /* instructions per second   */
static uint16_t key_down;               /* character of the key that is held */
static uint16_t key_buttons;            /* controller buttons held on the keyboard */

/* ---- hits ------------------------------------------------------------------- */

static Hit hits[128];
static int nhits;

void hit_clear(void) { nhits = 0; }

void hit_add(int x, int y, int w, int h, HitKind kind, int arg)
{
    if (nhits < (int)(sizeof hits / sizeof hits[0])) hits[nhits++] = (Hit){ x, y, w, h, kind, arg };
}

Hit hit_at(int x, int y)
{
    for (int i = nhits - 1; i >= 0; i--)
        if (x >= hits[i].x && x < hits[i].x + hits[i].w && y >= hits[i].y && y < hits[i].y + hits[i].h) return hits[i];
    return (Hit){ .kind = HIT_NONE };
}

/* ---- machine ---------------------------------------------------------------- */

static void reset(void)
{
    hack_reset(ui.cpu);
    memset(ui.read_heat, 0, sizeof ui.read_heat);
    memset(ui.write_heat, 0, sizeof ui.write_heat);
    memset(ui.rom_heat, 0, sizeof ui.rom_heat);
    chips_reset(&ui.chips, ui.cpu);
    status = HACK_OK;
    debt = 0;
}

static bool load(const char *path)
{
    char err[600], map[1100];
    size_t n = strlen(path);
    int size = n > 4 && !strcmp(path + n - 4, ".bin") ? hack_load_binary_file(ui.cpu, path, err, sizeof err)
                                                      : hack_load_file(ui.cpu, path, err, sizeof err);
    if (size < 0) {
        snprintf(message, sizeof message, "%s", err);
        return false;
    }
    if (ui.map) hackmap_free(ui.map);
    snprintf(map, sizeof map, "%s%s", path, hackelf_is(path) ? "" : ".map");
    ui.map = hackmap_load(map, err, sizeof err);
    if (path != program) snprintf(program, sizeof program, "%s", path);
    message[0] = 0;
    memset(ui.cpu->ram, 0, HACK_RAM_WORDS * sizeof *ui.cpu->ram);
    reset();
    return true;
}

/* samples of the program counter, for the profile */
static uint16_t trail[256];
static int      ntrail;

/* Run n instructions, or for some milliseconds.  The diagrams show the wires after
 * the first ones, that is during the instruction that is next. */
static uint64_t run(uint64_t n, uint32_t ms)
{
    enum { SHOWN = 96 };
    Hack *h = ui.cpu;
    const uint32_t start = SDL_GetTicks();
    uint64_t done = 0;
    while (done < n && status == HACK_OK) {
        if ((done & 0x3FFF) == 0 && done && SDL_GetTicks() - start >= ms) break;
        const uint16_t in = h->rom[h->pc], a = h->a, pc = h->pc;
        status = hack_step(h);
        if (status != HACK_OK && status != HACK_STOP_HALT) break;
        ui.rom_heat[pc] = 255;
        if (done % 1021 == 0) trail[ntrail++ & 255] = pc;
        if ((in & 0x9000) == 0x9000) ui.read_heat[a] = 255;
        if (h->wr.valid) ui.write_heat[h->wr.addr] = 255;
        if (done++ < SHOWN) chips_sample(&ui.chips, h);
    }
    if (status != HACK_OK) running = false;
    return done;
}

static void fade(uint8_t *heat, int n)
{
    for (int i = 0; i < n; i++) heat[i] = (uint8_t)(heat[i] - (heat[i] + 15) / 16);
}

/* one picture's worth of instructions */
static void frame(double seconds)
{
    static double time;
    static uint64_t count;
    uint64_t done = 0;
    if (running) {
        double hz = speeds[speed];
        debt += hz * seconds;
        if (hz == 0) done = run(UINT64_MAX, 1000 / FPS - 5);
        else if (debt >= 1) {
            done = run((uint64_t)debt, 1000 / FPS - 3);
            debt -= (double)done;
            if (debt > hz / 10 + 1) debt = 0;       /* too slow: do not try to catch up */
        }
    }
    chips_frame(&ui.chips);
    fade(ui.read_heat, HACK_RAM_WORDS);
    fade(ui.write_heat, HACK_RAM_WORDS);
    fade(ui.rom_heat, HACK_ROM_WORDS);
    time += seconds;
    count += done;
    if (time >= .5) {
        measured = (double)count / time;
        time = 0;
        count = 0;
    }
}

static void step(void)
{
    if (status == HACK_STOP_HALT) status = HACK_OK;
    running = false;
    run(1, 1000);
    chips_frame(&ui.chips);
}

/* ---- pictures ----------------------------------------------------------------- */

static void draw_screen(int x, int y, int scale)
{
    for (int j = 0; j < HACK_SCREEN_H * scale; j++) {
        uint32_t *p = &pixels[(y + j) * UI_W + x];
        for (int i = 0; i < HACK_SCREEN_W; i++)
            for (int k = 0; k < scale; k++) *p++ = hack_pixel(ui.cpu, i, j / scale) ? C_BACK : C_WHITE;
    }
}

/* A part of the window: a line around it, shared with its neighbours, and a title. */
static void panel(int x, int y, int w, int h, const char *title)
{
    frame_rect(x, y, w + 1, h + 1, C_GRID);
    if (title) text(x + (w - text_width(MEDIUM, title)) / 2, y + 2, MEDIUM, C_TEXT, "%s", title);
}

/* A cell of the strip on top; returns the x of the next. */
static int button(int x, const char *label, HitKind kind, int arg, bool lit)
{
    int w = text_width(MEDIUM, label) + 18;
    bool over = ui.mouse_x >= x && ui.mouse_x < x + w && ui.mouse_y < TOP;
    if (lit) fill_rect(x, 0, w, TOP, C_WHITE);
    text(x + 9, 5, MEDIUM, lit ? C_BACK : over ? C_ACTIVE : C_TEXT, "%s", label);
    fill_rect(x + w, 0, 1, TOP, C_GRID);
    hit_add(x, 0, w, TOP, kind, arg);
    return x + w + 1;
}

static const char *hertz(double hz, char *buf, size_t len)
{
    if (hz >= 1e6) snprintf(buf, len, "%.3g MHz", hz / 1e6);
    else if (hz >= 1e3) snprintf(buf, len, "%.3g kHz", hz / 1e3);
    else snprintf(buf, len, "%.3g Hz", hz);
    return buf;
}

static void draw_bar(void)
{
    char buf[40], what[40];
    int x = button(0, running ? "Pause" : "Run", HIT_COMMAND, CMD_RUN, running);
    x = button(x, "Step", HIT_COMMAND, CMD_STEP, false);
    x = button(x, "Reset", HIT_COMMAND, CMD_RESET, false);
    x = button(x, "Screen", HIT_COMMAND, CMD_FULL, full);
    x = button(x, "Keys=pad", HIT_COMMAND, CMD_KEYS_ARE_PAD, keys_are_pad);
    x = button(x, "-", HIT_COMMAND, CMD_SLOWER, false);
    snprintf(buf, sizeof buf, "no limit");
    if (speeds[speed]) hertz(speeds[speed], buf, sizeof buf);
    text(x + (90 - text_width(MEDIUM, buf)) / 2, 5, MEDIUM, C_YELLOW, "%s", buf);
    fill_rect(x + 90, 0, 1, TOP, C_GRID);
    x = button(x + 91, "+", HIT_COMMAND, CMD_FASTER, false);
    snprintf(what, sizeof what, "%s", !*program ? "no program" : running ? "running" : status == HACK_STOP_HALT ? "halted"
             : status == HACK_OK ? "paused" : hack_status_str(status));
    text(x + 12, 5, MEDIUM, status > HACK_STOP_MAX ? C_RED : C_DIM, "%s", what);
    x = UI_W;
    for (int v = 0; v < VIEW_COUNT; v++) x -= text_width(MEDIUM, view_name[v]) + 19;
    fill_rect(x - 1, 0, 1, TOP, C_GRID);
    for (int v = 0; v < VIEW_COUNT; v++) x = button(x, view_name[v], HIT_VIEW, v, !full && v == (int)ui.view);
    fill_rect(0, TOP, UI_W, 1, C_GRID);
}

typedef struct { float from, to; Color c; } Zone;

/* A dial over three quarters of a circle; the needle has some inertia. */
static void gauge(int n, int x, const char *title, float value, int marks, const Zone *zones, int nzones,
                  const char *reading, float mark)
{
    static float needle[4] = { -1, -1, -1, -1 };
    const int w = SIDE_W / 4, y = GAUGES_Y;
    const float cx = (float)x + (float)w / 2, cy = (float)y + 74, r = 46, first = 3.92699f, sweep = 4.71239f;
    panel(x, y, w, REGISTERS_Y - y, title);
    value = value < 0 ? 0 : value > 1 ? 1 : value;
    needle[n] = needle[n] < 0 ? value : needle[n] + (value - needle[n]) * .15f;
    for (int i = 0; i <= marks; i++) {
        float a = first - sweep * (float)i / (float)marks, l = i % 4 ? 3 : 6;
        line(cx + (r - l) * cosf(a), cy - (r - l) * sinf(a), cx + r * cosf(a), cy - r * sinf(a), 1, C_WHITE);
    }
    for (int i = 0; i < nzones; i++)
        arc(cx, cy, r + 3, first - sweep * zones[i].from, first - sweep * zones[i].to, 1.5f, zones[i].c);
    if (mark >= 0) {                    /* what is wanted */
        float a = first - sweep * mark;
        line(cx + (r - 9) * cosf(a), cy - (r - 9) * sinf(a), cx + (r + 1) * cosf(a), cy - (r + 1) * sinf(a), 2.5f, C_YELLOW);
    }
    float a = first - sweep * needle[n];
    line(cx - 5 * cosf(a), cy + 5 * sinf(a), cx + (r - 12) * cosf(a), cy - (r - 12) * sinf(a), 2, C_RED);
    text(x + (w - text_width(MEDIUM, reading)) / 2 + 1, y + 111, MEDIUM, C_TEXT, "%s", reading);
}

/* 1 Hz to 100 MHz */
static float decades(double hz) { return hz > 1 ? (float)log10(hz) / 8 : 0; }

static void draw_gauges(void)
{
    char buf[40];
    const int w = SIDE_W / 4;
    const Ui *u = &ui;
    double hz = running ? measured : 0;
    gauge(0, SIDE_X, "Clock", decades(hz), 32, (const Zone[]){{0, .25f, C_WHITE}, {.875f, 1, C_RED}}, 2,
          hertz(hz, buf, sizeof buf), speeds[speed] ? decades(speeds[speed]) : 1);
    float jumps = u->chips.high[SIG_JUMP][0], writes = u->chips.high[SIG_WRITE_M][0];
    snprintf(buf, sizeof buf, "%.0f %%", 100 * (double)jumps);
    gauge(1, SIDE_X + w, "Jumps", jumps * 2, 20, (const Zone[]){{0, .5f, C_BLUE}}, 1, buf, -1);
    snprintf(buf, sizeof buf, "%.0f %%", 100 * (double)writes);
    gauge(2, SIDE_X + 2 * w, "Writes", writes * 2, 20, (const Zone[]){{0, .6f, C_PINK}, {.6f, .8f, C_YELLOW}}, 2, buf, -1);
    uint16_t sp = ui.cpu->ram[0];
    snprintf(buf, sizeof buf, "%u", sp);
    gauge(3, SIDE_X + 3 * w, "Stack SP", (float)sp / HACK_SCREEN, 16,
          (const Zone[]){{.8f, .9f, C_ORANGE}, {.9f, 1, C_RED}}, 2, buf, -1);
}

static void draw_registers(void)
{
    static const struct { const char *name; SignalId s; } regs[] = {
        {"A", SIG_A_OUT}, {"D", SIG_D_OUT}, {"M", SIG_IN_M}, {"PC", SIG_PC}, {"KBD", SIG_KBD_OUT},
    };
    panel(SIDE_X, REGISTERS_Y, SIDE_W, CODE_Y - REGISTERS_Y, "Registers");
    for (int i = 0; i < 5; i++) {
        int x = SIDE_X + 10 + i / 3 * 270, y = REGISTERS_Y + 22 + i % 3 * 20;
        SignalId s = regs[i].s;
        text(x, y, SMALL, C_TEXT, "%s", regs[i].name);
        for (int b = signal_width[s] - 1; b >= 0; b--)
            disc((float)(x + 28 + (15 - b) * 9 + (15 - b) / 4 * 4), (float)y + 6.5f, 3.2f, bit_shade(&ui, s, b));
        text(x + 184, y, SMALL, C_DIM, "%04x", ui.chips.value[s]);
        text(x + 208, y, SMALL, C_TEXT, "%6d", (int16_t)ui.chips.value[s]);
    }
    text(SIDE_X + 280, REGISTERS_Y + 62, SMALL, C_DIM, "cycles %llu", (unsigned long long)ui.cpu->cycles);
}

typedef struct { const char *path; char **line; int n; } Source;

static const Source *source(const char *path)
{
    static Source s;
    char buf[1000];
    if (s.path == path) return &s;
    for (int i = 0; i < s.n; i++) free(s.line[i]);
    s.n = 0;
    s.path = path;
    FILE *f = fopen(path, "r");
    while (f && fgets(buf, sizeof buf, f)) {
        char **l = hackmap_push(&s.line, &s.n, sizeof *l), *to;
        if (!l || !(*l = to = malloc(400))) break;
        for (const char *c = buf; *c && *c != '\n' && *c != '\r' && to - *l < 390; c++) {
            if (*c != '\t') { *to++ = *c; continue; }
            do *to++ = ' '; while ((to - *l) % 4);
        }
        *to = 0;
    }
    if (f) fclose(f);
    return &s;
}

/* Which functions take the time, for when single instructions fly by. */
static void draw_profile(int x, int y, int h)
{
    static float share[HACK_ROM_WORDS];     /* per function, smoothed */
    const HackMap *m = ui.map;
    unsigned total = 0;
    int nsyms = m->nfuncs ? m->nfuncs : m->nlabels;
    const HackSym *syms = m->nfuncs ? m->funcs : m->labels;
    static unsigned count[HACK_ROM_WORDS];
    memset(count, 0, sizeof *count * (size_t)nsyms);
    if (ntrail > 256) ntrail = 256;
    for (int i = 0; i < ntrail; i++) {
        int best = -1;
        for (int k = 0; k < nsyms; k++)
            if (syms[k].addr <= trail[i] && (best < 0 || syms[k].addr >= syms[best].addr)) best = k;
        if (best >= 0) { count[best]++; total++; }
    }
    ntrail = 0;
    float sum = 0;
    for (int k = 0; k < nsyms; k++)
        share[k] = share[k] * .97f + (total ? .03f * (float)count[k] / (float)total : 0);
    for (int k = 0; k < nsyms; k++) sum += share[k];
    bool shown[HACK_ROM_WORDS / 8] = {0};
    for (int row = 0; row < h / 16; row++) {
        int best = -1;
        for (int k = 0; k < nsyms && k < (int)sizeof shown; k++)
            if (!shown[k] && share[k] > .002f * sum && (best < 0 || share[k] > share[best])) best = k;
        if (best < 0) break;
        shown[best] = true;
        float part = share[best] / sum;
        int Y = y + row * 16;
        fill_rect(x + 200, Y + 2, 270, 9, C_UNUSED);
        fill_rect(x + 200, Y + 2, (int)(part * 270), 9, part > .5f ? C_ORANGE : part > .1f ? C_YELLOW : C_BLUE);
        text(x + 10, Y, CODE, C_TEXT, "%.26s", hackmap_c_name(syms[best].name));
        text(x + 486, Y, SMALL, C_DIM, "%5.1f%%", 100 * (double)part);
    }
}

static void draw_code(void)
{
    enum { ROW = 12 };
    const int x = SIDE_X, y = CODE_Y + 22, h = UI_H - 1 - y, rows = h / ROW;
    const char *file;
    uint32_t at;
    const bool profile = running && (speeds[speed] == 0 || speeds[speed] > 100) && ui.map &&
                         (ui.map->nfuncs || ui.map->nlabels);
    panel(x, CODE_Y, SIDE_W, UI_H - 1 - CODE_Y, !ui.cpu->rom_len ? "No program" : profile ? "Time by function" : "Program");
    gfx_clip(x + 1, y, SIDE_W - 1, h);
    if (!ui.cpu->rom_len) {
        text(x + 70, y + 60, MEDIUM, C_TEXT, "Drop a .hex, .hack, .elf or .bin file here");
        text(x + 137, y + 90, CODE, C_DIM, "scripts/hack-cc prog.c -o prog.hex");
    } else if (profile) {
        draw_profile(x, y, h);
    } else {
        bool has_source = ui.map && hackmap_line(ui.map, ui.cpu->pc, &file, &at);
        int half = has_source ? rows * 2 / 5 : rows;
        int first = (int)ui.cpu->pc - half / 2;
        if (first > (int)ui.cpu->rom_len - half) first = (int)ui.cpu->rom_len - half;
        if (first < 0) first = 0;
        for (int i = 0; i < half && first + i < (int)ui.cpu->rom_len; i++) {
            char buf[40];
            int a = first + i, Y = y + i * ROW;
            bool here = a == ui.cpu->pc;
            if (here) fill_rect(x + 1, Y, SIDE_W - 1, ROW, C_YELLOW);
            const char *d = hack_disasm(ui.cpu->rom[a], buf, sizeof buf);
            const char *label = ui.map ? hackmap_label_at(ui.map, (uint16_t)a) : NULL;
            text(x + 10, Y - 1, CODE, here ? C_BACK : C_FAINT, "%5d  %04x", a, ui.cpu->rom[a]);
            text(x + 104, Y - 1, CODE, here ? C_BACK : C_TEXT, "%s", d ? d : "?");
            if (label) text(x + 240, Y - 1, CODE, here ? C_BACK : C_BLUE, "%.40s", hackmap_c_name(label));
        }
        if (has_source) {
            const Source *src = source(file);
            int top = y + 4 + half * ROW, n = rows - half - 2;
            const char *base = strrchr(file, '/');
            fill_rect(x, top, SIDE_W, 1, C_GRID);
            text(x + 10, top + 3, CODE, C_BLUE, "%s:%u", base ? base + 1 : file, at);
            int from = (int)at - n / 2;
            if (from > src->n - n + 1) from = src->n - n + 1;
            if (from < 1) from = 1;
            for (int i = 0; i < n && from + i <= src->n; i++) {
                int Y = top + 18 + i * ROW;
                bool here = from + i == (int)at;
                if (here) fill_rect(x + 1, Y, SIDE_W - 1, ROW, C_YELLOW);
                text(x + 10, Y - 1, CODE, here ? C_BACK : C_FAINT, "%4d", from + i);
                text(x + 46, Y - 1, CODE, here ? C_BACK : C_TEXT, "%s", src->line[from + i - 1]);
            }
        }
    }
    gfx_clip(0, 0, 0, 0);
}

static void draw(void)
{
    gfx_target(pixels, UI_W, UI_H);
    hit_clear();
    fill_rect(0, 0, UI_W, UI_H, C_BACK);
    draw_bar();
    if (full) {
        const int x = (UI_W - 2 * HACK_SCREEN_W) / 2, y = TOP + (UI_H - TOP - 2 * HACK_SCREEN_H) / 2;
        frame_rect(x - 9, y - 9, 2 * HACK_SCREEN_W + 18, 2 * HACK_SCREEN_H + 18, C_GRID);
        draw_screen(x, y, 2);
    } else {
        draw_view(&ui, 0, TOP + 1, SIDE_X, UI_H - TOP - 1);
        panel(SIDE_X, TOP, SIDE_W, GAUGES_Y - TOP, "Screen");
        draw_screen(SCREEN_X, SCREEN_Y, 1);
        draw_gauges();
        draw_registers();
        draw_code();
    }
    if (*message) {
        int w = text_width(MEDIUM, message) + 24;
        if (w > UI_W - 40) w = UI_W - 40;
        fill_rect((UI_W - w) / 2, UI_H - 50, w, 30, C_RED);
        text((UI_W - w) / 2 + 12, UI_H - 44, MEDIUM, C_WHITE, "%s", message);
    }
}

/* ---- input ------------------------------------------------------------------- */

static uint16_t special_key(SDL_Keycode k)
{
    if (k >= SDLK_F1 && k <= SDLK_F12) return (uint16_t)(141 + (k - SDLK_F1));
    switch (k) {
    case SDLK_RETURN: case SDLK_KP_ENTER: return 128;
    case SDLK_BACKSPACE: return 129;
    case SDLK_LEFT: return 130;
    case SDLK_UP: return 131;
    case SDLK_RIGHT: return 132;
    case SDLK_DOWN: return 133;
    case SDLK_HOME: return 134;
    case SDLK_END: return 135;
    case SDLK_PAGEUP: return 136;
    case SDLK_PAGEDOWN: return 137;
    case SDLK_INSERT: return 138;
    case SDLK_DELETE: return 139;
    case SDLK_ESCAPE: return 140;
    case SDLK_TAB: return 9;
    }
    return 0;
}

static int key_button(SDL_Scancode s)
{
    static const struct { SDL_Scancode s; int b; } keys[] = {
        {SDL_SCANCODE_UP, B_UP}, {SDL_SCANCODE_DOWN, B_DOWN}, {SDL_SCANCODE_LEFT, B_LEFT},
        {SDL_SCANCODE_RIGHT, B_RIGHT}, {SDL_SCANCODE_Z, B_B}, {SDL_SCANCODE_X, B_A}, {SDL_SCANCODE_A, B_Y},
        {SDL_SCANCODE_S, B_X}, {SDL_SCANCODE_Q, B_L}, {SDL_SCANCODE_W, B_R}, {SDL_SCANCODE_RETURN, B_START},
        {SDL_SCANCODE_RSHIFT, B_SELECT}, {SDL_SCANCODE_BACKSPACE, B_SELECT},
    };
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++) if (keys[i].s == s) return keys[i].b;
    return -1;
}

static void command(Command c)
{
    switch (c) {
    case CMD_RUN:
        if (!ui.cpu->rom_len) break;
        if (status != HACK_OK) reset();
        running = !running;
        debt = 0;
        break;
    case CMD_STEP: if (ui.cpu->rom_len) step(); break;
    case CMD_RESET: reset(); break;
    case CMD_SLOWER: if (speed) speed--; debt = 0; break;
    case CMD_FASTER: if (speed < NSPEEDS - 1) speed++; debt = 0; break;
    case CMD_FULL: full = !full; break;
    case CMD_KEYS_ARE_PAD: keys_are_pad = !keys_are_pad; key_buttons = 0; key_down = 0; break;
    }
}

static SDL_Scancode held;               /* the key that key_down belongs to */

static void key(const SDL_KeyboardEvent *e)
{
    if (e->type == SDL_KEYDOWN && e->keysym.mod & (KMOD_CTRL | KMOD_GUI)) {
        SDL_Keycode k = e->keysym.sym;
        if (k >= SDLK_1 && k < SDLK_1 + VIEW_COUNT) { ui.view = (View)(k - SDLK_1); full = false; return; }
        switch (k) {
        case SDLK_c: case SDLK_d:       /* the characters 3 and 4, as in a terminal */
            if (!(e->keysym.mod & KMOD_CTRL) || e->repeat) break;
            held = e->keysym.scancode;
            key_down = (uint16_t)(k - SDLK_a + 1);
            break;
        case SDLK_p: command(CMD_RUN); break;
        case SDLK_n: command(CMD_STEP); break;
        case SDLK_r: command(CMD_RESET); break;
        case SDLK_f: command(CMD_FULL); break;
        case SDLK_k: command(CMD_KEYS_ARE_PAD); break;
        case SDLK_l: if (*program) { bool was = running; load(program); running = was; } break;
        case SDLK_MINUS: case SDLK_DOWN: command(CMD_SLOWER); break;
        case SDLK_EQUALS: case SDLK_PLUS: case SDLK_UP: command(CMD_FASTER); break;
        }
        return;
    }
    if (keys_are_pad) {
        int b = key_button(e->keysym.scancode);
        if (b < 0) return;
        if (e->type == SDL_KEYDOWN) key_buttons |= (uint16_t)(1 << b);
        else key_buttons &= (uint16_t)~(1 << b);
        return;
    }
    if (e->type == SDL_KEYDOWN) {
        if (e->repeat) return;
        if (!running && *program && e->keysym.sym == SDLK_SPACE) { step(); return; }
        held = e->keysym.scancode;
        key_down = special_key(e->keysym.sym);      /* others: SDL_TEXTINPUT follows */
    } else if (e->keysym.scancode == held) {
        key_down = 0;
    }
}

static bool handle(const SDL_Event *e)
{
    pad_event(e);
    switch (e->type) {
    case SDL_QUIT: return false;
    case SDL_KEYDOWN: case SDL_KEYUP: key(&e->key); break;
    case SDL_TEXTINPUT:
        if (!keys_are_pad && !(SDL_GetModState() & KMOD_CTRL) && (running || e->text.text[0] != ' ') &&
            e->text.text[0] > 0 && !e->text.text[1] && SDL_GetKeyboardState(NULL)[held])
            key_down = (uint16_t)e->text.text[0];
        break;
    case SDL_WINDOWEVENT:
        if (e->window.event == SDL_WINDOWEVENT_FOCUS_LOST) key_down = key_buttons = 0;
        break;
    case SDL_MOUSEMOTION: ui.mouse_x = e->motion.x; ui.mouse_y = e->motion.y; break;
    case SDL_MOUSEBUTTONDOWN: {
        Hit h = hit_at(e->button.x, e->button.y);
        message[0] = 0;
        if (h.kind == HIT_VIEW) ui.view = (View)h.arg;
        else if (h.kind == HIT_ADDER_BIT) ui.adder_bit = h.arg;
        else if (h.kind == HIT_COMMAND) command((Command)h.arg);
        else if (h.kind == HIT_PAD_BUTTON && pad_count()) pad_learn(pad_learning() == h.arg ? -1 : h.arg);
        break;
    }
    case SDL_DROPFILE:
        running = load(e->drop.file);
        SDL_free(e->drop.file);
        break;
    }
    return true;
}

static void update_input(void)
{
    ui.pad = pad_buttons() | key_buttons;
    ui.pad_name = pad_name();
    ui.pad_learning = pad_learning();
    uint16_t ch = ui.pad ? pad_character(ui.pad) : key_down;
    if (ui.cpu->ram[HACK_KBD] != ch) hack_set_key(ui.cpu, ch);
}

/* ---- */

static void usage(FILE *f)
{
    fprintf(f,
        "usage: hackgui [options] [PROGRAM.hex|.hack|.elf|.bin]\n"
        "  -s HZ       clock: instructions per second, 0 for no limit (default 1e7)\n"
        "  -v VIEW     CPU, ALU, ADDER, PC, MEMORY or PAD\n"
        "  -f          large screen instead of the diagrams\n"
        "  -p          start paused\n"
        "  -k          the keyboard plays the controller\n"
        "without a window:\n"
        "  --shot FILE.ppm --cycles N [--key CODE]\n"
        "              write the window's contents after N instructions\n"
        "in the window, with Ctrl:\n"
        "  1-6 view   P run or pause   N step   R reset   L load again   F large screen\n"
        "  K keyboard as controller   + and - clock\n");
}

static int shot(const char *path, uint64_t cycles, uint16_t key_code)
{
    hack_set_key(ui.cpu, key_code);
    ui.pad = key_code & 0x8000 ? key_code & 0xFFF : 0;
    while (cycles > 96 && status == HACK_OK) {
        uint64_t n = cycles - 96 < 100000 ? cycles - 96 : 100000;
        uint64_t done = run(n, 100000);
        cycles -= done;
        chips_frame(&ui.chips);
        fade(ui.read_heat, HACK_RAM_WORDS); fade(ui.write_heat, HACK_RAM_WORDS); fade(ui.rom_heat, HACK_ROM_WORDS);
    }
    for (; cycles && status == HACK_OK; cycles--) { run(1, 100000); chips_frame(&ui.chips); }
    measured = speeds[speed] ? speeds[speed] : 1e8;
    draw();
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); return 1; }
    fprintf(f, "P6 %d %d 255\n", UI_W, UI_H);
    for (int i = 0; i < UI_W * UI_H; i++) {
        uint8_t rgb[3] = { (uint8_t)(pixels[i] >> 16), (uint8_t)(pixels[i] >> 8), (uint8_t)pixels[i] };
        fwrite(rgb, 1, 3, f);
    }
    return fclose(f) ? 1 : 0;
}

/* Fill the window with sharp pixels: enlarge to a whole multiple, then shrink that. */
static void show(SDL_Renderer *renderer, SDL_Texture *texture)
{
    static SDL_Texture *large;
    static int large_by;
    int w = UI_W, h = UI_H;
    SDL_GetRendererOutputSize(renderer, &w, &h);
    const float scale = fminf((float)w / UI_W, (float)h / UI_H);
    int by = (int)ceilf(scale - .001f);
    by = by < 1 ? 1 : by > 4 ? 4 : by;
    if (by != large_by) {
        if (large) SDL_DestroyTexture(large);
        large = by == 1 ? NULL : SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB888, SDL_TEXTUREACCESS_TARGET, by * UI_W, by * UI_H);
        if (large) SDL_SetTextureScaleMode(large, SDL_ScaleModeLinear);
        large_by = by;
    }
    SDL_SetTextureScaleMode(texture, large ? SDL_ScaleModeNearest : SDL_ScaleModeLinear);
    if (large) {
        SDL_SetRenderTarget(renderer, large);
        SDL_RenderCopy(renderer, texture, NULL, NULL);
        SDL_SetRenderTarget(renderer, NULL);
    }
    SDL_RenderClear(renderer);
    SDL_RenderCopy(renderer, large ? large : texture, NULL, NULL);
    SDL_RenderPresent(renderer);
}

int main(int argc, char **argv)
{
    const char *shot_path = NULL, *path = NULL;
    uint64_t cycles = 0;
    uint16_t key_code = 0;
    bool paused = false;
    ui.cpu = hack_new(NULL);
    if (!ui.cpu) return 1;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *next = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "-h") || !strcmp(a, "--help")) { usage(stdout); return 0; }
        else if (!strcmp(a, "-f")) full = true;
        else if (!strcmp(a, "-p")) paused = true;
        else if (!strcmp(a, "-k")) keys_are_pad = true;
        else if (*a != '-') path = a;
        else if (!next) { usage(stderr); return 1; }
        else if (!strcmp(a, "-s")) {
            double hz = atof(next);
            for (speed = 0; speed < NSPEEDS - 1 && (hz == 0 || speeds[speed] < hz); speed++) {}
            i++;
        } else if (!strcmp(a, "-v")) {
            int v = 0;
            while (v < VIEW_COUNT && SDL_strcasecmp(view_name[v], next)) v++;
            if (v == VIEW_COUNT) { usage(stderr); return 1; }
            ui.view = (View)v;
            i++;
        }
        else if (!strcmp(a, "--shot")) { shot_path = next; i++; }
        else if (!strcmp(a, "--cycles")) { cycles = strtoull(next, NULL, 0); i++; }
        else if (!strcmp(a, "--key")) { key_code = (uint16_t)strtoul(next, NULL, 0); i++; }
        else { usage(stderr); return 1; }
    }
    if (path && load(path)) running = !paused;
    else if (path) {
        fprintf(stderr, "hackgui: %s\n", message);
        if (shot_path) return 1;
    }
    if (shot_path) return shot(shot_path, cycles, key_code);

    SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER)) {
        fprintf(stderr, "hackgui: %s\n", SDL_GetError());
        return 1;
    }
    char *dir = SDL_GetPrefPath("nand2tetris", "hackgui"), settings[1100];
    snprintf(settings, sizeof settings, "%scontrollers.txt", dir ? dir : "");
    pad_init(dir ? settings : NULL);
    SDL_free(dir);
    SDL_Window *window = SDL_CreateWindow("Hack computer", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                          UI_W, UI_H, SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    SDL_Renderer *renderer = window ? SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC) : NULL;
    if (!renderer && window) renderer = SDL_CreateRenderer(window, -1, 0);
    SDL_Texture *texture = renderer ? SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB888, SDL_TEXTUREACCESS_STREAMING,
                                                        UI_W, UI_H) : NULL;
    if (!texture) {
        fprintf(stderr, "hackgui: %s\n", SDL_GetError());
        return 1;
    }
    SDL_RenderSetLogicalSize(renderer, UI_W, UI_H);     /* keeps the proportions, also for the mouse */
    SDL_StartTextInput();

    uint64_t last = SDL_GetPerformanceCounter();
    for (bool on = true; on;) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) on &= handle(&e);
        update_input();
        uint64_t now = SDL_GetPerformanceCounter();
        double seconds = (double)(now - last) / (double)SDL_GetPerformanceFrequency();
        if (seconds < 1. / FPS - .001) {                /* a faster display than needed */
            SDL_Delay(1);
            continue;
        }
        last = now;
        frame(seconds > .1 ? .1 : seconds);
        draw();
        SDL_UpdateTexture(texture, NULL, pixels, UI_W * sizeof *pixels);
        show(renderer, texture);
    }
    pad_quit();
    SDL_Quit();
    hackmap_free(ui.map);
    hack_free(ui.cpu);
    return 0;
}
