/* hackdbg.c -- TUI debugger for the Hack CPU.
 *
 *   hackdbg [-m map] prog.hack
 *
 * A GDB-inspired ncurses interface with registers, ROM disassembly, source
 * code, and a command prompt.  Reuses hack.c (CPU core) and hackmap.c (debug
 * map reader) from the headless emulator.
 */
#define _POSIX_C_SOURCE 200809L

#include "hack.h"
#include "hackmap.h"
#include "hackvar.h"
#include "hackelf.h"

#include <ctype.h>
#include <locale.h>
#include <ncurses.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

/* ---------------------------------------------------------------- config */

#define CONTINUE_CHUNK   10000    /* instructions per poll/check chunk        */
#define LIVE_KEY_HOLD_MS 350      /* auto-release live key after idle ms      */
#define MSG_MAX          128      /* ring buffer of command output lines      */
#define MSG_LEN          256
#define HIST_MAX         64       /* command history depth                    */
#define CMD_LEN          256
#define MAX_WATCH        64       /* maximum RAM watchpoints                  */

/* ---------------------------------------------------------------- colors */

enum {
    CP_TITLE = 1,
    CP_CHANGED,
    CP_CURLINE,
    CP_BREAKPT,
    CP_ERROR,
    CP_PROMPT,
    CP_STATUS,
    CP_LABEL,
    CP_BIN_OP,
    CP_BIN_VAL,
    CP_BIN_ABIT,
    CP_BIN_COMP,
    CP_BIN_DEST,
    CP_BIN_JUMP,
};

/* ---------------------------------------------------------- disassembler */

static const char *comp_mne[128];
static const char *dest_mne[8] = { "", "M", "D", "MD", "A", "AM", "AD", "AMD" };
static const char *jump_mne[8] = { "", "JGT", "JEQ", "JGE", "JLT", "JNE", "JLE", "JMP" };

static void init_comp_table(void)
{
    memset(comp_mne, 0, sizeof comp_mne);
    /* a=0 entries */
    comp_mne[0x2A] = "0";      comp_mne[0x3F] = "1";
    comp_mne[0x3A] = "-1";     comp_mne[0x0C] = "D";
    comp_mne[0x30] = "A";      comp_mne[0x0D] = "!D";
    comp_mne[0x31] = "!A";     comp_mne[0x0F] = "-D";
    comp_mne[0x33] = "-A";     comp_mne[0x1F] = "D+1";
    comp_mne[0x37] = "A+1";    comp_mne[0x0E] = "D-1";
    comp_mne[0x32] = "A-1";    comp_mne[0x02] = "D+A";
    comp_mne[0x13] = "D-A";    comp_mne[0x07] = "A-D";
    comp_mne[0x00] = "D&A";    comp_mne[0x15] = "D|A";
    /* a=1 entries (M replaces A) */
    comp_mne[0x70] = "M";      comp_mne[0x71] = "!M";
    comp_mne[0x73] = "-M";     comp_mne[0x77] = "M+1";
    comp_mne[0x72] = "M-1";    comp_mne[0x42] = "D+M";
    comp_mne[0x53] = "D-M";    comp_mne[0x47] = "M-D";
    comp_mne[0x40] = "D&M";    comp_mne[0x55] = "D|M";
}

/* Disassemble a single 16-bit word into buf.  Returns buf.
 * If next_is_jump is true, an A-instruction prefers label symbols; otherwise
 * it prefers variable / predefined RAM symbols. */
static char *disasm(uint16_t w, char *buf, size_t len, const HackMap *map,
                    bool next_is_jump)
{
    if (!(w & 0x8000)) {
        const char *sym = NULL;
        if (map) {
            if (next_is_jump) {
                sym = hackmap_label_at(map, w);
            } else {
                sym = hackmap_var_at(map, w);
            }
        }
        if (!sym && !next_is_jump) {
            if (w < 16) { snprintf(buf, len, "@R%d", w); return buf; }
            if (w == HACK_SCREEN) { snprintf(buf, len, "@SCREEN"); return buf; }
            if (w == HACK_KBD)    { snprintf(buf, len, "@KBD"); return buf; }
        }
        if (sym) snprintf(buf, len, "@%s", hackmap_c_name(sym));
        else     snprintf(buf, len, "@%d", w);
        return buf;
    }
    if ((w & 0x6000) != 0x6000) {
        snprintf(buf, len, "<invalid>");
        return buf;
    }
    unsigned ac = ((w >> 6) & 0x3F) | (((w >> 12) & 1) << 6);
    unsigned d  = (w >> 3) & 7;
    unsigned j  = w & 7;
    const char *c = comp_mne[ac];
    if (!c) { snprintf(buf, len, "<invalid>"); return buf; }

    char *p = buf;
    char *end = buf + len - 1;
    if (d && p < end) {
        int n = snprintf(p, (size_t)(end - p), "%s=", dest_mne[d]);
        p += n;
    }
    if (p < end) {
        int n = snprintf(p, (size_t)(end - p), "%s", c);
        p += n;
    }
    if (j && p < end) {
        snprintf(p, (size_t)(end - p), ";%s", jump_mne[j]);
    }
    return buf;
}

/* ----------------------------------------------------- source file cache */

typedef struct {
    char  *path;
    char **lines;        /* 1-indexed: lines[1] is the first line */
    int    nlines;       /* total line count */
} SrcFile;

static SrcFile *srcfiles;
static int      nsrcfiles;

/* Copy a source line with tabs expanded, so that it can be cut to the pane. */
static char *expand_tabs(const char *s)
{
    size_t n = 0, col = 0;
    for (const char *p = s; *p; p++) n += *p == '\t' ? 8 : 1;
    char *out = malloc(n + 1);
    if (!out) return NULL;
    for (; *s; s++) {
        if (*s != '\t') { out[col++] = *s; continue; }
        do out[col++] = ' '; while (col % 8);
    }
    out[col] = '\0';
    return out;
}

static SrcFile *load_source(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return NULL;

    /* grow the srcfiles array */
    SrcFile *sf = realloc(srcfiles, (size_t)(nsrcfiles + 1) * sizeof *sf);
    if (!sf) { fclose(f); return NULL; }
    srcfiles = sf;
    sf = &srcfiles[nsrcfiles++];
    memset(sf, 0, sizeof *sf);
    sf->path = strdup(path);

    /* read all lines (1-indexed: lines[0] is unused) */
    int cap = 256, n = 0;
    sf->lines = malloc((size_t)cap * sizeof *sf->lines);
    sf->lines[n++] = strdup("");  /* placeholder for index 0 */

    char line[4096];
    while (fgets(line, (int)sizeof line, f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (n >= cap) { cap *= 2; sf->lines = realloc(sf->lines, (size_t)cap * sizeof *sf->lines); }
        sf->lines[n++] = expand_tabs(line);
    }
    fclose(f);
    sf->nlines = n - 1;  /* line count (1..nlines are valid) */
    return sf;
}

static SrcFile *find_source(const char *path)
{
    for (int i = 0; i < nsrcfiles; i++)
        if (!strcmp(srcfiles[i].path, path)) return &srcfiles[i];
    return load_source(path);
}

/* ------------------------------------------------------- global state    */

static Hack    *cpu;
static HackMap *map;

/* Find a static C symbol by the name it has in the source. */
static bool find_static(const HackSym *syms, int n, const char *name, uint16_t *addr)
{
    int found = 0;
    for (int i = 0; i < n; i++) {
        const char *c = hackmap_c_name(syms[i].name);
        if (c == syms[i].name || strcmp(c, name)) continue;
        *addr = syms[i].addr;
        found++;
    }
    return found == 1;      /* ambiguous names need the full symbol */
}

/* The stack frame that the source and variable panes show: 0 is the running
 * function, 1 its caller, and so on.  Reset whenever the program runs. */
static int sel_frame;

static bool get_frame(int n, HackFrame *f)
{
    if (!map || !hackframe_top(map, cpu, f)) return false;
    while (n--) {
        HackFrame up;
        if (!hackframe_caller(map, cpu, f, &up)) return false;
        *f = up;
    }
    return true;
}

/* An address on the line that a frame is at: for a caller, the call. */
static uint16_t frame_line_pc(int n, const HackFrame *f)
{
    return n ? (uint16_t)(f->pc - 1) : f->pc;
}

static uint16_t view_pc(void)
{
    HackFrame f;
    return sel_frame && get_frame(sel_frame, &f) ? frame_line_pc(sel_frame, &f) : cpu->pc;
}

/* " in main at prog.c:12" for a ROM address of a C program, else "" */
static const char *where(uint16_t addr)
{
    static char buf[160];
    const char *file;
    uint32_t line;
    buf[0] = '\0';
    if (map && map->nfuncs && hackmap_line(map, addr, &file, &line)) {
        const HackSym *fn = hackmap_func(map, addr);
        snprintf(buf, sizeof buf, " in %.60s at %.60s:%u", fn ? hackmap_c_name(fn->name) : "?",
                 hackmap_file_name(file), line);
    }
    return buf;
}

/* Previous register & RAM snapshot for change highlighting */
static struct {
    uint16_t pc, a, d, m, kbd;
    uint16_t r[16];           /* R0..R15 (R0..R4 = SP, LCL, ARG, THIS, THAT) */
    uint64_t cycles;
} prev;
static uint16_t prev_ram[HACK_RAM_WORDS];

static void save_prev(void)
{
    prev.pc  = cpu->pc;
    prev.a   = cpu->a;
    prev.d   = cpu->d;
    prev.m   = (cpu->a <= HACK_KBD) ? cpu->ram[cpu->a] : 0;
    prev.kbd = cpu->ram[HACK_KBD];
    for (int i = 0; i < 16; i++) prev.r[i] = cpu->ram[i];
    prev.cycles = cpu->cycles;
    memcpy(prev_ram, cpu->ram, sizeof prev_ram);
}

/* RAM watchpoints */
typedef struct {
    uint16_t addr;
    uint16_t last_val;
    char     label[64];
} Watchpoint;

static Watchpoint watches[MAX_WATCH];
static int        nwatches;

/* RAM pane & Screen pane state */
static uint16_t ram_view_addr;
static uint32_t last_scr_gen = UINT32_MAX;
static bool     show_src = true;
static bool     show_ram = true;
static bool     show_loc = true;
enum { SCR_AUTO = 0, SCR_OFF, SCR_ON, SCR_ZOOM };
static int      scr_mode = SCR_AUTO;

/* Command messages ring buffer */
static char msgbuf[MSG_MAX][MSG_LEN];
static int  msg_count;
static int  msg_scroll;  /* lines scrolled up from bottom (0 = latest) */

static void msg(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msgbuf[msg_count % MSG_MAX], MSG_LEN, fmt, ap);
    va_end(ap);
    msg_count++;
    msg_scroll = 0;
}

/* Command history */
static char history[HIST_MAX][CMD_LEN];
static int  hist_count;

/* Last command for repeat on empty Enter */
static char last_cmd[CMD_LEN];

/* Signal flag for Ctrl-C during continue */
static volatile sig_atomic_t interrupted;
static void sigint_handler(int sig) { (void)sig; interrupted = 1; }

static bool running = true;             /* main loop flag */

/* ------------------------------------------------------------ pane data  */

typedef struct {
    WINDOW *win;
    int y, x, h, w;
} Pane;

static Pane reg_pane, rom_pane, src_pane, loc_pane, ram_pane, scr_pane, cmd_pane;
static bool has_colors_;

static void pane_create(Pane *p, int h, int w, int y, int x)
{
    if (p->win) { delwin(p->win); p->win = NULL; }
    p->y = y; p->x = x; p->h = h; p->w = w;
    if (h > 0 && w > 0) {
        p->win = newwin(h, w, y, x);
        keypad(p->win, TRUE);
    }
}

static void draw_title(Pane *p, const char *title)
{
    wattron(p->win, A_REVERSE);
    wmove(p->win, 0, 0);
    for (int i = 0; i < p->w; i++) waddch(p->win, ' ');
    mvwprintw(p->win, 0, 1, " %.*s ", p->w > 4 ? p->w - 4 : 0, title);
    wattroff(p->win, A_REVERSE);
}

/* Pick the smallest integer downscale s >= 1 whose braille screen fits in w x h */
static int screen_scale_for(int avail_w, int avail_h)
{
    for (int s = 1; s <= 16; s++) {
        int bw = (HACK_SCREEN_W + 2 * s - 1) / (2 * s);
        int bh = (HACK_SCREEN_H + 4 * s - 1) / (4 * s);
        if (bw <= avail_w && bh <= avail_h) return s;
    }
    return 16;
}

static void do_layout(void)
{
    int rows = LINES, cols = COLS;

    int reg_h = (rows >= 18) ? 4 : 3;    /* title + 2 or 3 register lines */
    int cmd_h = rows / 5;
    if (cmd_h < 6) cmd_h = 6;
    if (cmd_h > 10) cmd_h = 10;
    int mid_h = rows - reg_h - cmd_h;
    if (mid_h < 4) {
        cmd_h = rows - reg_h - 4;
        if (cmd_h < 3) cmd_h = 3;
        mid_h = rows - reg_h - cmd_h;
        if (mid_h < 2) mid_h = 2;
    }

    int rom_w = 0, src_w = 0, right_w = 0, ram_h = 0, scr_h = 0;
    bool want_scr = (scr_mode == SCR_ON || scr_mode == SCR_ZOOM ||
                     (scr_mode == SCR_AUTO && cols >= 120 && rows >= 28));

    if (scr_mode == SCR_ZOOM && cols >= 40 && mid_h >= 6) {
        /* Zoomed screen fills the middle area (with ROM beside it on ultra-wide) */
        if (cols >= 180) {
            rom_w = 50;
            right_w = cols - rom_w;
        } else {
            right_w = cols;
        }
        scr_h = mid_h;
    } else {
        rom_w = cols * 42 / 100;
        if (rom_w < 48) rom_w = 48;
        if (rom_w > 58) rom_w = 58;
        if (rom_w > cols) rom_w = cols;

        if (want_scr) {
            if (cols >= 152)      right_w = 66;  /* 64x16 braille (1:4) */
            else if (cols >= 100) right_w = 46;  /* 43x11 braille (1:6) */
            else if (cols >= 78 && scr_mode == SCR_ON) right_w = cols / 2;
            else want_scr = false;
        }
        if (!want_scr && show_ram && cols >= 82)
            right_w = (cols >= 120) ? 36 : 32;

        /* Ensure ROM + right column fit cleanly */
        if (rom_w + right_w > cols) {
            if (cols >= 78) rom_w = cols - right_w;
            else { right_w = 0; want_scr = false; rom_w = cols; }
        }

        int rem = cols - rom_w - right_w;
        if (show_src && rem < 24 && map && map->nfuncs && scr_mode != SCR_ON &&
            cols - rom_w >= 24) {
            right_w = 0;    /* C source matters more than the RAM pane */
            rem = cols - rom_w;
        }
        if (show_src && rem >= 24) {
            src_w = rem;
        } else {
            /* Collapse source pane; give slack to ROM */
            src_w = 0;
            rom_w = cols - right_w;
        }

        if (right_w > 0) {
            if (want_scr && show_ram) {
                int s = screen_scale_for(right_w - 2, mid_h / 2 + 2);
                int bh = (HACK_SCREEN_H + 4 * s - 1) / (4 * s);
                scr_h = bh + 1;
                if (scr_h > mid_h - 5) scr_h = mid_h / 2;
                if (scr_h < 4) scr_h = 0;
                ram_h = mid_h - scr_h;
            } else if (want_scr) {
                scr_h = mid_h;
                ram_h = 0;
            } else if (show_ram) {
                ram_h = mid_h;
                scr_h = 0;
            }
        }
    }

    pane_create(&reg_pane, reg_h, cols, 0, 0);
    pane_create(&rom_pane, mid_h, rom_w, reg_h, 0);
    int loc_h = 0;
    if (show_loc && src_w > 0 && map && map->nlocals && mid_h >= 10) {
        loc_h = mid_h / 3;
        if (loc_h > 12) loc_h = 12;
    }
    pane_create(&src_pane, mid_h - loc_h, src_w, reg_h, rom_w);
    pane_create(&loc_pane, loc_h, src_w, reg_h + mid_h - loc_h, rom_w);
    pane_create(&ram_pane, ram_h, right_w, reg_h, rom_w + src_w);
    pane_create(&scr_pane, scr_h, right_w, reg_h + ram_h, rom_w + src_w);
    pane_create(&cmd_pane, cmd_h, cols, reg_h + mid_h, 0);
    last_scr_gen = UINT32_MAX;  /* force screen redraw after layout */
}

/* -------------------------------------------------------- drawing helpers */

static bool is_jump_instr(uint16_t w)
{
    return (w & 0xE000) == 0xE000 && (w & 7) != 0;
}

/* Print a register value, highlighted if changed from previous */
static void draw_reg(WINDOW *win, int max_w, int y, int x, const char *name,
                     int16_t val, int16_t prev_val)
{
    if (x + 10 > max_w) return;
    bool changed = (val != prev_val);
    if (changed && has_colors_)
        wattron(win, COLOR_PAIR(CP_CHANGED) | A_BOLD);
    else if (changed)
        wattron(win, A_BOLD);
    mvwprintw(win, y, x, "%s:%-6d", name, val);
    wattroff(win, COLOR_PAIR(CP_CHANGED) | A_BOLD);
}

/* ---- Register pane ---- */
static void draw_registers(void)
{
    Pane *p = &reg_pane;
    if (!p->win) return;
    werase(p->win);
    draw_title(p, "Registers");

    int16_t ma = (cpu->a <= HACK_KBD) ? (int16_t)cpu->ram[cpu->a] : 0;

    draw_reg(p->win, p->w, 1, 1,  "PC",   (int16_t)cpu->pc,   (int16_t)prev.pc);
    draw_reg(p->win, p->w, 1, 12, "A",    (int16_t)cpu->a,     (int16_t)prev.a);
    draw_reg(p->win, p->w, 1, 23, "D",    (int16_t)cpu->d,     (int16_t)prev.d);
    draw_reg(p->win, p->w, 1, 34, "M[A]", ma,                  (int16_t)prev.m);

    if (48 + 14 <= p->w) {
        bool cyc_changed = (cpu->cycles != prev.cycles);
        if (cyc_changed) wattron(p->win, A_BOLD);
        mvwprintw(p->win, 1, 48, "cyc:%-10llu", (unsigned long long)cpu->cycles);
        wattroff(p->win, A_BOLD);
    }

    /* disassemble current instruction */
    if (cpu->pc < cpu->rom_len && 65 < p->w) {
        char dis_buf[32];
        bool next_jmp = ((uint32_t)cpu->pc + 1 < cpu->rom_len) &&
                        is_jump_instr(cpu->rom[cpu->pc + 1]);
        disasm(cpu->rom[cpu->pc], dis_buf, sizeof dis_buf, map, next_jmp);
        mvwprintw(p->win, 1, 63, "| %-14.*s", p->w - 65, dis_buf);
    }

    /* show KBD when a key is active or changed */
    if ((cpu->ram[HACK_KBD] != 0 || prev.kbd != 0) && 82 < p->w) {
        draw_reg(p->win, p->w, 1, 80, "KBD",
                 (int16_t)cpu->ram[HACK_KBD], (int16_t)prev.kbd);
    }

    static const char *rn[16] = {
        "SP", "LCL", "ARG", "THIS", "THAT", "R5", "R6", "R7",
        "R8", "R9", "R10", "R11", "R12", "R13", "R14", "R15"
    };
    int step = (p->w >= 96) ? 12 : 11;
    for (int i = 0; i < 8; i++)
        draw_reg(p->win, p->w, 2, 1 + i * step, rn[i],
                 (int16_t)cpu->ram[i], (int16_t)prev.r[i]);

    if (p->h >= 4) {
        for (int i = 8; i < 16; i++)
            draw_reg(p->win, p->w, 3, 1 + (i - 8) * step, rn[i],
                     (int16_t)cpu->ram[i], (int16_t)prev.r[i]);
    }

    wnoutrefresh(p->win);
}

/* Print a 16-bit instruction word as color-coded split binary fields
 * (matching `hackasm.py dis -S`), padded to 20 columns. */
static void draw_bin_fields(WINDOW *win, int y, int x, uint16_t w, int max_x)
{
    char bits[17];
    for (int i = 0; i < 16; i++)
        bits[i] = ((w >> (15 - i)) & 1) ? '1' : '0';
    bits[16] = '\0';

    typedef struct { int start, len, cp; } BinField;
    BinField fields[5];
    int nf;
    if (!(w & 0x8000)) {
        fields[0] = (BinField){ 0,  1, CP_BIN_OP  };
        fields[1] = (BinField){ 1, 15, CP_BIN_VAL };
        nf = 2;
    } else if ((w & 0x6000) == 0x6000) {
        fields[0] = (BinField){  0, 3, CP_BIN_OP   };
        fields[1] = (BinField){  3, 1, CP_BIN_ABIT };
        fields[2] = (BinField){  4, 6, CP_BIN_COMP };
        fields[3] = (BinField){ 10, 3, CP_BIN_DEST };
        fields[4] = (BinField){ 13, 3, CP_BIN_JUMP };
        nf = 5;
    } else {
        fields[0] = (BinField){ 0, 16, CP_BREAKPT };
        nf = 1;
    }

    int cx = x;
    for (int i = 0; i < nf && cx < max_x; i++) {
        if (i > 0 && cx < max_x) mvwaddch(win, y, cx++, ' ');
        if (has_colors_) wattron(win, COLOR_PAIR(fields[i].cp));
        for (int k = 0; k < fields[i].len && cx < max_x; k++)
            mvwaddch(win, y, cx++, bits[fields[i].start + k]);
        if (has_colors_) wattroff(win, COLOR_PAIR(fields[i].cp));
    }
}

/* ---- ROM pane ---- */
static void draw_rom(void)
{
    Pane *p = &rom_pane;
    if (!p->win) return;
    werase(p->win);
    draw_title(p, "ROM");

    int visible = p->h - 1;  /* subtract title */
    int center  = (int)cpu->pc;
    int top     = center - visible / 2;
    if (top < 0) top = 0;
    int max_top = (int)cpu->rom_len - visible;
    if (max_top < 0) max_top = 0;
    if (top > max_top) top = max_top;

    for (int row = 0; row < visible; row++) {
        int addr = top + row;
        if (addr < 0 || (uint32_t)addr >= cpu->rom_len) continue;

        int y = row + 1;
        bool is_pc = ((uint16_t)addr == cpu->pc);
        bool is_bp = hack_has_bp(cpu, (uint16_t)addr);

        /* markers */
        if (is_pc && is_bp) {
            if (has_colors_) wattron(p->win, COLOR_PAIR(CP_BREAKPT) | A_BOLD);
            mvwprintw(p->win, y, 1, "=>*");
            if (has_colors_) wattroff(p->win, COLOR_PAIR(CP_BREAKPT) | A_BOLD);
        } else if (is_pc) {
            wattron(p->win, A_BOLD);
            mvwprintw(p->win, y, 1, "=>");
            wattroff(p->win, A_BOLD);
        } else if (is_bp) {
            if (has_colors_) wattron(p->win, COLOR_PAIR(CP_BREAKPT));
            mvwprintw(p->win, y, 2, "*");
            if (has_colors_) wattroff(p->win, COLOR_PAIR(CP_BREAKPT));
        }

        /* address (0000:) */
        if (5 + 5 <= p->w) {
            wattron(p->win, A_DIM);
            mvwprintw(p->win, y, 5, "%04d:", addr);
            wattroff(p->win, A_DIM);
        }

        /* split color-coded binary fields (cols 12..31) */
        if (12 < p->w)
            draw_bin_fields(p->win, y, 12, cpu->rom[addr], p->w - 1);

        /* // disassembly */
        if (34 + 3 < p->w) {
            wattron(p->win, A_DIM);
            mvwprintw(p->win, y, 34, "//");
            wattroff(p->win, A_DIM);

            char dis_buf[32];
            bool next_jmp = ((uint32_t)addr + 1 < cpu->rom_len) &&
                            is_jump_instr(cpu->rom[addr + 1]);
            disasm(cpu->rom[addr], dis_buf, sizeof dis_buf, map, next_jmp);
            int avail = p->w - 37 - 1;
            if (avail > 0)
                mvwprintw(p->win, y, 37, "%.*s", avail, dis_buf);

            /* label, if any and room allows */
            if (map) {
                const char *lab = hackmap_label_at(map, (uint16_t)addr);
                if (lab) {
                    int lx = 37 + (int)strlen(dis_buf) + 2;
                    if (lx < 48) lx = 48;
                    if (lx + 3 < p->w) {
                        if (has_colors_) wattron(p->win, COLOR_PAIR(CP_LABEL));
                        mvwprintw(p->win, y, lx, "<%.*s>", p->w - lx - 3, hackmap_c_name(lab));
                        if (has_colors_) wattroff(p->win, COLOR_PAIR(CP_LABEL));
                    }
                }
            }
        }

        /* highlight current line */
        if (is_pc)
            mvwchgat(p->win, y, 0, p->w,
                     has_colors_ ? A_BOLD : A_REVERSE,
                     has_colors_ ? CP_CURLINE : 0, NULL);
    }

    wnoutrefresh(p->win);
}

/* ---- Source pane ---- */
static void draw_source(void)
{
    Pane *p = &src_pane;
    if (!p->win || p->w <= 0) return;
    werase(p->win);
    const char *file = NULL;
    uint32_t cur_line = 0;
    uint16_t pc = view_pc();
    if (map) hackmap_line(map, pc, &file, &cur_line);

    if (file) {
        const char *base = hackmap_file_name(file);
        const HackSym *fn = hackmap_func(map, pc);
        char title[256], frame[32] = "";
        if (sel_frame) snprintf(frame, sizeof frame, "  (frame %d)", sel_frame);
        snprintf(title, sizeof title, "Source: %.120s%s%.80s%s", base,
                 fn ? "  " : "", fn ? hackmap_c_name(fn->name) : "", frame);
        draw_title(p, title);
    } else {
        draw_title(p, "Source");
    }

    if (!map) {
        mvwprintw(p->win, 1, 2, "(no map file loaded)");
        mvwprintw(p->win, 2, 2, "use -m to load a .hack.map");
        wnoutrefresh(p->win);
        return;
    }

    if (!file || !cur_line) {
        mvwprintw(p->win, 1, 2, "(no source for PC=%d)", pc);
        if (map->nfuncs)
            mvwprintw(p->win, 2, 2, "s: run to the next C line");
        wnoutrefresh(p->win);
        return;
    }

    SrcFile *sf = find_source(file);
    if (!sf) {
        mvwprintw(p->win, 1, 2, "cannot open:");
        mvwprintw(p->win, 2, 2, "%.*s", p->w > 3 ? p->w - 3 : 0, file);
        wnoutrefresh(p->win);
        return;
    }

    int visible = p->h - 1;
    int center  = (int)cur_line;
    int top     = center - visible / 2;
    if (top < 1) top = 1;
    int max_top = sf->nlines - visible + 1;
    if (max_top < 1) max_top = 1;
    if (top > max_top) top = max_top;

    /* lines on screen that have a breakpoint */
    bool has_bp[visible > 0 ? visible : 1];
    memset(has_bp, 0, sizeof has_bp);
    for (uint32_t a = 0; a < cpu->rom_len; a++) {
        const char *f;
        uint32_t ln;
        if (hack_has_bp(cpu, (uint16_t)a) && hackmap_line(map, (uint16_t)a, &f, &ln) &&
            f == file && ln >= (uint32_t)top && ln < (uint32_t)(top + visible))
            has_bp[ln - (uint32_t)top] = true;
    }

    int num_w = 1;
    { int n = sf->nlines; while (n >= 10) { num_w++; n /= 10; } }

    for (int row = 0; row < visible; row++) {
        int ln = top + row;
        if (ln < 1 || ln > sf->nlines) continue;

        int y = row + 1;
        bool is_cur = ((uint32_t)ln == cur_line);

        /* line number and marker */
        char marker = is_cur ? '>' : ' ';
        mvwprintw(p->win, y, 1, "%c%*d: ", marker, num_w, ln);
        if (has_bp[row]) {
            if (has_colors_) wattron(p->win, COLOR_PAIR(CP_BREAKPT) | A_BOLD);
            mvwaddch(p->win, y, 0, '*');
            if (has_colors_) wattroff(p->win, COLOR_PAIR(CP_BREAKPT) | A_BOLD);
        }

        /* source text (truncate to fit) */
        int text_start = 1 + 1 + num_w + 2;
        int text_avail = p->w - text_start - 1;
        if (text_avail > 0) {
            mvwprintw(p->win, y, text_start, "%.*s", text_avail, sf->lines[ln]);
        }

        if (is_cur)
            mvwchgat(p->win, y, 0, p->w,
                     has_colors_ ? A_BOLD : A_REVERSE,
                     has_colors_ ? CP_CURLINE : 0, NULL);
    }

    wnoutrefresh(p->win);
}

/* ---- Locals pane ---- */
#define MAX_LOCALS 200
static struct { uint16_t func; char text[80]; } loc_now[MAX_LOCALS], loc_prev[MAX_LOCALS];

/* The variables of the selected frame that are in scope.  An inner variable
 * hides outer ones of the same name. */
static void draw_locals(void)
{
    Pane *p = &loc_pane;
    if (!p->win || p->h <= 0) return;
    werase(p->win);
    draw_title(p, "Locals");
    HackFrame f;
    if (!get_frame(sel_frame, &f)) {
        mvwprintw(p->win, 1, 2, "(not in a C function)");
        wnoutrefresh(p->win);
        return;
    }
    int y = 1, more = 0;
    const char *name;
    HackValue v;
    bool visible;
    for (int n = 0; n < MAX_LOCALS && hackvar_local(map, cpu, &f, n, &name, &v, &visible); n++) {
        if (!visible) { loc_now[n].text[0] = '\0'; continue; }
        char text[512];
        hackvar_format(map, cpu, &v, false, text, sizeof text);
        loc_now[n].func = f.func->addr;
        snprintf(loc_now[n].text, sizeof loc_now[n].text, "%.79s", text);
        if (y >= p->h) { more++; continue; }
        bool dim = v.kind == HV_UNSET || v.kind == HV_GONE;
        bool changed = !dim && loc_prev[n].func == f.func->addr && loc_prev[n].text[0] &&
                       strcmp(loc_prev[n].text, loc_now[n].text);
        int attr = dim ? A_DIM : changed ? A_BOLD | (has_colors_ ? COLOR_PAIR(CP_CHANGED) : 0) : 0;
        char line[700];
        snprintf(line, sizeof line, "%s = %s", name, text);
        wattron(p->win, attr);
        mvwprintw(p->win, y, 2, "%.*s", p->w - 3, line);
        wattroff(p->win, attr);
        y++;
    }
    if (y == 1) mvwprintw(p->win, 1, 2, "(no local variables)");
    if (more) mvwprintw(p->win, p->h - 1, p->w > 14 ? p->w - 13 : 0, " +%d: locals ", more);
    wnoutrefresh(p->win);
}

static int max_msg_scroll(void)
{
    int msg_area = cmd_pane.h - 2;
    if (msg_area <= 0) return 0;
    int avail = msg_count < MSG_MAX ? msg_count : MSG_MAX;
    return avail > msg_area ? avail - msg_area : 0;
}

/* ---- Command pane ---- */
static void draw_cmd(void)
{
    Pane *p = &cmd_pane;
    if (!p->win) return;
    werase(p->win);

    int max_scr = max_msg_scroll();
    if (msg_scroll > max_scr) msg_scroll = max_scr;
    if (msg_scroll < 0) msg_scroll = 0;

    if (msg_scroll > 0) {
        char title[64];
        snprintf(title, sizeof title, "Command [-%d lines, PgUp/PgDn]", msg_scroll);
        draw_title(p, title);
    } else {
        draw_title(p, "Command");
    }

    int msg_area = p->h - 2;  /* title line + input line */
    if (msg_area > 0) {
        int end   = msg_count - msg_scroll;
        int start = end - msg_area;
        int oldest = msg_count > MSG_MAX ? msg_count - MSG_MAX : 0;
        if (start < oldest) start = oldest;
        for (int i = start; i < end; i++) {
            int y = 1 + (i - start);
            if (y >= p->h - 1) break;
            mvwprintw(p->win, y, 1, "%.*s", p->w - 2, msgbuf[i % MSG_MAX]);
        }
    }

    wnoutrefresh(p->win);
}

static int watch_find(uint16_t addr)
{
    for (int i = 0; i < nwatches; i++)
        if (watches[i].addr == addr) return i;
    return -1;
}

static const char *ram_sym_name(uint16_t a, char *tmp, size_t tmplen)
{
    static const char *pre5[] = { "SP", "LCL", "ARG", "THIS", "THAT" };
    if (a < 5) return pre5[a];
    if (a < 16) { snprintf(tmp, tmplen, "R%u", a); return tmp; }
    if (map) {
        const char *var = hackmap_var_at(map, a);
        if (var) return hackmap_c_name(var);
    }
    if (a == HACK_SCREEN) return "SCREEN";
    if (a == HACK_KBD)    return "KBD";
    return "";
}

/* ---- RAM pane ---- */
static void draw_ram(void)
{
    Pane *p = &ram_pane;
    if (!p->win || p->w <= 0 || p->h <= 0) return;
    werase(p->win);

    char title[64];
    snprintf(title, sizeof title, "RAM @%u", ram_view_addr);
    draw_title(p, title);

    int visible = p->h - 1;
    for (int row = 0; row < visible; row++) {
        uint32_t addr32 = (uint32_t)ram_view_addr + (uint32_t)row;
        if (addr32 > HACK_KBD) break;
        uint16_t a = (uint16_t)addr32;
        int y = row + 1;

        bool watched = (watch_find(a) >= 0);
        bool written = (cpu->wr.valid && cpu->wr.addr == a);
        bool changed = (cpu->ram[a] != prev_ram[a]);

        if (watched) {
            if (has_colors_) wattron(p->win, COLOR_PAIR(CP_BREAKPT) | A_BOLD);
            mvwaddch(p->win, y, 1, 'W');
            if (has_colors_) wattroff(p->win, COLOR_PAIR(CP_BREAKPT) | A_BOLD);
        } else if (written) {
            if (has_colors_) wattron(p->win, COLOR_PAIR(CP_CHANGED) | A_BOLD);
            mvwaddch(p->win, y, 1, '>');
            if (has_colors_) wattroff(p->win, COLOR_PAIR(CP_CHANGED) | A_BOLD);
        }

        if (changed && has_colors_)
            wattron(p->win, COLOR_PAIR(CP_CHANGED) | A_BOLD);
        else if (changed)
            wattron(p->win, A_BOLD);

        char tmp[16];
        const char *sym = ram_sym_name(a, tmp, sizeof tmp);
        int16_t sv = (int16_t)cpu->ram[a];
        if (p->w >= 34) {
            mvwprintw(p->win, y, 3, "%5u %-8.8s %6d %04X",
                      a, sym, sv, cpu->ram[a]);
        } else if (p->w >= 24) {
            mvwprintw(p->win, y, 3, "%5u %-5.5s %6d", a, sym, sv);
        } else {
            mvwprintw(p->win, y, 3, "%5u %6d", a, sv);
        }

        wattroff(p->win, COLOR_PAIR(CP_CHANGED) | A_BOLD);
    }

    wnoutrefresh(p->win);
}

/* ---- Screen pane (Unicode braille, U+2800..U+28FF) ---- */
static void draw_screen(void)
{
    Pane *p = &scr_pane;
    if (!p->win || p->w < 6 || p->h < 3) return;
    werase(p->win);

    int avail_w = p->w - 2;
    int avail_h = p->h - 1;
    int s = screen_scale_for(avail_w, avail_h);
    int bw = (HACK_SCREEN_W + 2 * s - 1) / (2 * s);
    int bh = (HACK_SCREEN_H + 4 * s - 1) / (4 * s);

    char title[64];
    if (cpu->ram[HACK_KBD])
        snprintf(title, sizeof title, "Screen 1:%d [KBD:%u]", s, cpu->ram[HACK_KBD]);
    else
        snprintf(title, sizeof title, "Screen 512x256 (1:%d)", s);
    draw_title(p, title);

    static const uint8_t braille_dot[4][2] = {
        {0x01, 0x08},
        {0x02, 0x10},
        {0x04, 0x20},
        {0x40, 0x80},
    };

    int x0 = 1 + (avail_w - bw) / 2;
    bool border = (x0 >= 1 && x0 + bw < p->w);
    if (border) {
        wattron(p->win, A_DIM);
        for (int cy = 0; cy < bh && 1 + cy < p->h; cy++) {
            mvwaddch(p->win, 1 + cy, x0 - 1, ACS_VLINE);
            mvwaddch(p->win, 1 + cy, x0 + bw, ACS_VLINE);
        }
        if (1 + bh < p->h) {
            mvwaddch(p->win, 1 + bh, x0 - 1, ACS_LLCORNER);
            for (int cx = 0; cx < bw; cx++) mvwaddch(p->win, 1 + bh, x0 + cx, ACS_HLINE);
            mvwaddch(p->win, 1 + bh, x0 + bw, ACS_LRCORNER);
        }
        wattroff(p->win, A_DIM);
    }

    for (int cy = 0; cy < bh && 1 + cy < p->h; cy++) {
        char line[256 * 3 + 1];
        int pos = 0;
        for (int cx = 0; cx < bw && pos + 4 < (int)sizeof line; cx++) {
            uint8_t mask = 0;
            for (int dy = 0; dy < 4; dy++) {
                int py0 = (cy * 4 + dy) * s;
                if (py0 >= HACK_SCREEN_H) break;
                for (int dx = 0; dx < 2; dx++) {
                    int px0 = (cx * 2 + dx) * s;
                    if (px0 >= HACK_SCREEN_W) continue;
                    bool on = false;
                    for (int sy = 0; sy < s && !on && py0 + sy < HACK_SCREEN_H; sy++) {
                        for (int sx = 0; sx < s && px0 + sx < HACK_SCREEN_W; sx++) {
                            if (hack_pixel(cpu, px0 + sx, py0 + sy)) { on = true; break; }
                        }
                    }
                    if (on) mask |= braille_dot[dy][dx];
                }
            }
            if (mask == 0) {
                line[pos++] = ' ';
            } else {
                unsigned cp = 0x2800u | mask;
                line[pos++] = (char)(0xE0 | (cp >> 12));
                line[pos++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                line[pos++] = (char)(0x80 | (cp & 0x3F));
            }
        }
        line[pos] = '\0';
        mvwaddstr(p->win, 1 + cy, x0, line);
    }

    last_scr_gen = cpu->screen_gen;
    wnoutrefresh(p->win);
}

static void draw_all(void)
{
    draw_registers();
    draw_rom();
    draw_source();
    draw_locals();
    draw_ram();
    draw_screen();
    draw_cmd();
    doupdate();
}

/* ------------------------------------------------- address/sym resolvers */

static bool parse_num(const char *s, long long *out)
{
    if (!s || !*s) return false;
    char *end;
    int base = (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) ? 16 : 10;
    long long v = strtoll(s, &end, base);
    if (end == s || *end) return false;
    *out = v;
    return true;
}

static bool eval(const char *expr, HackValue *v, char *err, size_t errlen)
{
    HackFrame f;
    return hackvar_eval(map, cpu, get_frame(sel_frame, &f) ? &f : NULL, expr, v, err, errlen);
}

/* Resolve a RAM address: a number, R0-R15, SP etc., or a C variable in memory;
 * or (rom) a ROM address: a number or a label. */
static bool resolve_addr(const char *s, uint16_t *out, bool rom)
{
    static const struct { const char *n; uint16_t v; } pre[] = {
        {"SP", 0}, {"LCL", 1}, {"ARG", 2}, {"THIS", 3}, {"THAT", 4},
        {"SCREEN", HACK_SCREEN}, {"KBD", HACK_KBD},
    };
    long long v;
    if (parse_num(s, &v)) {
        if (v < 0 || v > 0xFFFF) return false;
        *out = (uint16_t)v;
        return true;
    }
    if ((s[0] == 'R' || s[0] == 'r') && isdigit((unsigned char)s[1]) &&
        parse_num(s + 1, &v) && v >= 0 && v <= 15) {
        *out = (uint16_t)v; return true;
    }
    for (size_t i = 0; i < sizeof pre / sizeof pre[0]; i++)
        if (!strcasecmp(s, pre[i].n)) { *out = pre[i].v; return true; }
    if (!map) return false;
    bool is_label;
    if (rom)
        return (hackmap_lookup(map, s, out, &is_label) && is_label) ||
               find_static(map->funcs, map->nfuncs, s, out);
    HackValue x;
    char err[100];
    if (eval(s, &x, err, sizeof err)) {
        /* registers are shared by all functions, so they are no address */
        if (x.kind != HV_MEMORY || x.addr[0] < 16) return false;
        *out = x.addr[0];
        return true;
    }
    return hackmap_lookup(map, s, out, &is_label) ||
           find_static(map->vars, map->nvars, s, out);
}

/* ------------------------------------------------- command handlers      */

typedef struct {
    bool     hit;
    uint16_t addr, old_val, new_val;
    char     label[64];
} WatchHit;

static bool check_watch(WatchHit *wh)
{
    if (!nwatches || !cpu->wr.valid || cpu->wr.val == cpu->wr.old) return false;
    int idx = watch_find(cpu->wr.addr);
    if (idx < 0) return false;
    watches[idx].last_val = cpu->wr.val;
    if (wh) {
        wh->hit = true;
        wh->addr = cpu->wr.addr;
        wh->old_val = cpu->wr.old;
        wh->new_val = cpu->wr.val;
        snprintf(wh->label, sizeof wh->label, "%s", watches[idx].label);
    }
    return true;
}

static HackStatus run_with_watch(uint64_t max_steps, WatchHit *wh)
{
    for (uint64_t i = 0; i < max_steps; i++) {
        HackStatus st = hack_step(cpu);
        if (st != HACK_OK) return st;
        if (check_watch(wh)) return HACK_OK;
        if (hack_has_bp(cpu, cpu->pc)) return HACK_STOP_BREAK;
    }
    return HACK_STOP_MAX;
}

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static uint16_t map_ncurses_key(int ch)
{
    if (ch >= 32 && ch <= 126) return (uint16_t)ch;
    switch (ch) {
    case '\n': case '\r': case KEY_ENTER: return 128;
    case KEY_BACKSPACE: case 127: case 8: return 129;
    case KEY_LEFT:  return 130;
    case KEY_UP:    return 131;
    case KEY_RIGHT: return 132;
    case KEY_DOWN:  return 133;
    case KEY_HOME:  return 134;
    case KEY_END:   return 135;
    case KEY_PPAGE: return 136;
    case KEY_NPAGE: return 137;
    case KEY_IC:    return 138;
    case KEY_DC:    return 139;
    case 27:        return 140;
    default:
        if (ch >= KEY_F(1) && ch <= KEY_F(12))
            return (uint16_t)(141 + (ch - KEY_F(1)));
        return 0;
    }
}

/* ---- running ---- */

typedef HackStatus (*RunFn)(uint64_t max_steps, WatchHit *wh, void *ctx);

typedef enum { RUN_DONE, RUN_WATCH, RUN_USER, RUN_STOPPED } RunEnd;

/* Call fn in chunks until it stops, keeping the UI alive. Keys go to KBD once
 * the "running" message is up: at once for 'continue', else after a moment. */
static RunEnd run_live(RunFn fn, void *ctx, bool announce, WatchHit *wh, HackStatus *st)
{
    RunEnd end;
    bool live_key_active = false;
    long long live_key_until = 0;
    long long start = now_ms(), last_draw = start;
    bool announced = false;

    interrupted = 0;
    nodelay(cmd_pane.win, TRUE);

    while (1) {
        if (!announced && (announce || now_ms() - start >= 200)) {
            announced = true;
            msg("running... (typing forwards to KBD, Ctrl-C to interrupt)");
            draw_all();
        }
        *st = fn(CONTINUE_CHUNK, wh, ctx);
        if (wh->hit)              { end = RUN_WATCH;   break; }
        if (*st == HACK_OK)       { end = RUN_DONE;    break; }
        if (*st != HACK_STOP_MAX) { end = RUN_STOPPED; break; }
        if (interrupted)          { end = RUN_USER;    break; }
        if (!announced) continue;

        int ch;
        bool user_break = false;
        while ((ch = wgetch(cmd_pane.win)) != ERR) {
            if (ch == 3) { user_break = true; break; }
            if (ch == KEY_RESIZE) {
                do_layout();
                nodelay(cmd_pane.win, TRUE);
                draw_all();
                last_draw = now_ms();
                continue;
            }
            uint16_t k = map_ncurses_key(ch);
            if (k) {
                hack_set_key(cpu, k);
                live_key_active = true;
                live_key_until = now_ms() + LIVE_KEY_HOLD_MS;
            }
        }
        if (user_break || interrupted) { end = RUN_USER; break; }

        long long t = now_ms();
        if (live_key_active && t >= live_key_until) {
            hack_set_key(cpu, 0);
            live_key_active = false;
        }
        if (t - last_draw >= 33) {
            draw_registers();
            draw_ram();
            if (cpu->screen_gen != last_scr_gen) draw_screen();
            doupdate();
            last_draw = t;
        }
    }

    if (live_key_active) hack_set_key(cpu, 0);
    nodelay(cmd_pane.win, FALSE);
    interrupted = 0;
    return end;
}

static void report_stop(RunEnd end, HackStatus st, const WatchHit *wh)
{
    unsigned long long cycles = (unsigned long long)cpu->cycles;
    const char *at = where(cpu->pc);
    if (end == RUN_WATCH)
        msg("watchpoint hit: RAM[%u]%s%s%s: %d -> %d at PC=%d%s, Cycles=%llu",
            wh->addr, wh->label[0] ? " (" : "", wh->label, wh->label[0] ? ")" : "",
            (int16_t)wh->old_val, (int16_t)wh->new_val, cpu->pc, at, cycles);
    else if (end == RUN_USER)
        msg("interrupted at PC=%d%s, Cycles=%llu", cpu->pc, at, cycles);
    else if (end == RUN_STOPPED)
        msg("stopped: %s, PC=%d%s, Cycles=%llu", hack_status_str(st), cpu->pc, at, cycles);
}

/* The current source line, for when the source pane does not show it. */
static void show_line(void)
{
    const char *file;
    uint32_t line;
    if (src_pane.w > 0 || !map || !map->nfuncs || !hackmap_line(map, view_pc(), &file, &line))
        return;
    SrcFile *sf = find_source(file);
    if (sf && line <= (uint32_t)sf->nlines) msg("%u\t%s", line, sf->lines[line]);
}

/* Stepping by source line. An assembly program has one instruction per line,
 * so there it is the same as stepping by instruction. */
typedef struct {
    bool        over;       /* do not stop in called functions   */
    const char *file;       /* where the step began; NULL: no line */
    uint32_t    line;
    bool        in_call;    /* running a call that is skipped ... */
    uint16_t    ret, sp;    /* ... until it returns here, popped below sp */
} LineStep;

/* Was the C function at PC just called from prev?  The caller has pushed the
 * return address.  A loop back to a function without a prologue is no call. */
static bool entered_function(uint16_t prev)
{
    const HackSym *fn = map ? hackmap_func(map, cpu->pc) : NULL;
    if (!fn || fn->addr != cpu->pc || !hackmap_line(map, cpu->pc, NULL, NULL)) return false;
    uint16_t sp = cpu->ram[0];
    if (sp == 0 || sp > HACK_KBD) return false;
    return cpu->ram[sp - 1] == (uint16_t)(prev + 1) || hackmap_func(map, prev) != fn;
}

static HackStatus line_step_chunk(uint64_t max_steps, WatchHit *wh, void *ctx)
{
    LineStep *ls = ctx;
    for (uint64_t i = 0; i < max_steps; i++) {
        uint16_t prev = cpu->pc;
        HackStatus st = hack_step(cpu);
        if (st != HACK_OK) return st;
        if (check_watch(wh)) return HACK_OK;
        if (hack_has_bp(cpu, cpu->pc)) return HACK_STOP_BREAK;
        if (ls->in_call) {
            if (cpu->pc != ls->ret || cpu->ram[0] >= ls->sp) continue;
            ls->in_call = false;
        }
        const char *file;
        uint32_t line;
        if (!map) return HACK_OK;
        if (!hackmap_line(map, cpu->pc, &file, &line)) continue;
        if (entered_function(prev)) {
            if (!ls->over || !ls->file) return HACK_OK;
            ls->in_call = true;
            ls->sp  = cpu->ram[0];
            ls->ret = cpu->ram[ls->sp - 1];
        } else if (file != ls->file || line != ls->line) {
            return HACK_OK;
        }
    }
    return HACK_STOP_MAX;
}

typedef struct { uint16_t sp, ret; bool known; } Finish;

/* Run until the current function returns.  If its return address is not known: that
 * is then popped, so it is just above the stack, which is lower than before. */
static HackStatus finish_chunk(uint64_t max_steps, WatchHit *wh, void *ctx)
{
    const Finish *f = ctx;
    for (uint64_t i = 0; i < max_steps; i++) {
        uint16_t instr = cpu->pc < cpu->rom_len ? cpu->rom[cpu->pc] : 0;
        HackStatus st = hack_step(cpu);
        if (st != HACK_OK) return st;
        if (check_watch(wh)) return HACK_OK;
        if (hack_has_bp(cpu, cpu->pc)) return HACK_STOP_BREAK;
        if (instr == 0xEA87 /* 0;JMP */ && cpu->ram[0] < f->sp &&
            (f->known ? cpu->pc == f->ret : cpu->ram[cpu->ram[0]] == cpu->pc))
            return HACK_OK;
    }
    return HACK_STOP_MAX;
}

static HackStatus continue_chunk(uint64_t max_steps, WatchHit *wh, void *ctx)
{
    (void)ctx;
    return nwatches ? run_with_watch(max_steps, wh) : hack_run(cpu, max_steps);
}

static bool step_count(const char *arg, const char *usage, long long *n)
{
    *n = 1;
    if (!arg || !*arg || (parse_num(arg, n) && *n >= 1)) return true;
    msg("usage: %s [N]", usage);
    return false;
}

/* s / n */
static void cmd_step(const char *arg, bool over)
{
    long long n;
    if (!step_count(arg, over ? "next" : "step", &n)) return;
    while (n--) {
        LineStep ls = { .over = over };
        if (map) hackmap_line(map, cpu->pc, &ls.file, &ls.line);
        WatchHit wh = {0};
        HackStatus st;
        RunEnd end = run_live(line_step_chunk, &ls, false, &wh, &st);
        if (end != RUN_DONE) { report_stop(end, st, &wh); break; }
    }
    show_line();
}

static void cmd_stepi(const char *arg)
{
    long long n;
    if (!step_count(arg, "stepi", &n)) return;
    HackStatus st = HACK_OK;
    WatchHit wh = {0};
    for (long long i = 0; i < n; i++) {
        st = hack_step(cpu);
        if (st != HACK_OK) break;
        if (check_watch(&wh)) break;
        if (i < n - 1 && hack_has_bp(cpu, cpu->pc)) {
            st = HACK_STOP_BREAK;
            break;
        }
    }
    if (wh.hit) report_stop(RUN_WATCH, st, &wh);
    else if (st != HACK_OK) report_stop(RUN_STOPPED, st, &wh);
    show_line();
}

static void cmd_finish(void)
{
    if (!map || !map->nfuncs || !hackmap_line(map, cpu->pc, NULL, NULL)) {
        msg("not in a C function");
        return;
    }
    Finish f = { .sp = cpu->ram[0] };
    HackFrame here, up;
    if (hackframe_top(map, cpu, &here) && hackframe_caller(map, cpu, &here, &up))
        f = (Finish){ .sp = here.entry, .ret = up.pc, .known = true };
    WatchHit wh = {0};
    HackStatus st;
    RunEnd end = run_live(finish_chunk, &f, false, &wh, &st);
    if (end == RUN_DONE) msg("returned to PC=%d%s", cpu->pc, where(cpu->pc));
    else report_stop(end, st, &wh);
    show_line();
}

static void cmd_continue(void)
{
    WatchHit wh = {0};
    HackStatus st;
    RunEnd end = run_live(continue_chunk, NULL, true, &wh, &st);
    report_stop(end, st, &wh);
    show_line();
}

/* Resolve a breakpoint location: [file]:line, or a ROM address or symbol. */
static bool resolve_code(const char *arg, uint16_t *addr)
{
    const char *colon = strrchr(arg, ':');
    long long line;
    if (!colon || !parse_num(colon + 1, &line) || line < 1) {
        if (resolve_addr(arg, addr, true) && *addr < cpu->rom_len) return true;
        msg("cannot resolve '%s' as a ROM address", arg);
        return false;
    }
    char name[CMD_LEN];
    const char *file = name;
    snprintf(name, sizeof name, "%.*s", (int)(colon - arg), arg);
    if (!map) { msg("no map file loaded"); return false; }
    if (!name[0]) {
        /* the current file, or the one with main */
        uint16_t at = cpu->pc;
        bool is_label;
        if (!hackmap_line(map, at, &file, NULL) &&
            (!hackmap_lookup(map, "main", &at, &is_label) ||
             !hackmap_line(map, at, &file, NULL))) {
            msg("no current source file; use file:line");
            return false;
        }
    }
    uint32_t ln = (uint32_t)line;
    if (!hackmap_find_line(map, file, &ln, addr)) {
        msg("no code at or after line %lld of '%s'", line, file);
        return false;
    }
    if (ln != (uint32_t)line) msg("no code on line %lld, using line %u", line, ln);
    return true;
}

static void cmd_reset(void)
{
    hack_reset(cpu);
    for (int i = 0; i < nwatches; i++)
        watches[i].last_val = cpu->ram[watches[i].addr];
    save_prev();
    msg("CPU reset");
}

static void cmd_break(const char *arg)
{
    if (!arg || !*arg) {
        /* list breakpoints */
        int n = 0;
        for (uint32_t i = 0; i < cpu->rom_len; i++) {
            if (hack_has_bp(cpu, (uint16_t)i)) {
                const char *lab = map ? hackmap_label_at(map, (uint16_t)i) : NULL;
                msg("  breakpoint at %d%s%s%s%s", i,
                    lab ? " (" : "", lab ? hackmap_c_name(lab) : "", lab ? ")" : "",
                    where((uint16_t)i));
                n++;
            }
        }
        if (!n) msg("no breakpoints set");
        return;
    }
    uint16_t addr;
    if (!resolve_code(arg, &addr)) return;
    hack_set_bp(cpu, addr, true);
    const char *lab = map ? hackmap_label_at(map, addr) : NULL;
    msg("breakpoint set at %d%s%s%s%s", addr,
        lab ? " (" : "", lab ? hackmap_c_name(lab) : "", lab ? ")" : "", where(addr));
}

static void cmd_delete(const char *arg)
{
    if (!arg || !*arg) {
        msg("usage: delete <addr|label|file:line|all>");
        return;
    }
    if (!strcmp(arg, "all") || !strcmp(arg, "*")) {
        memset(cpu->bp, 0, sizeof cpu->bp);
        msg("all breakpoints deleted");
        return;
    }
    uint16_t addr;
    if (!resolve_code(arg, &addr)) return;
    if (!hack_has_bp(cpu, addr)) {
        msg("no breakpoint at %d", addr);
        return;
    }
    hack_set_bp(cpu, addr, false);
    msg("breakpoint at %d deleted", addr);
}

static void cmd_key(const char *arg)
{
    if (!arg || !*arg) {
        msg("KBD = %d (0x%04X)", cpu->ram[HACK_KBD], cpu->ram[HACK_KBD]);
        return;
    }
    if (!strcmp(arg, "off") || !strcmp(arg, "none")) {
        hack_set_key(cpu, 0);
        msg("key released (KBD = 0)");
        return;
    }
    /* quoted character: 'A' or '0' */
    if (arg[0] == '\'' && arg[1] && arg[2] == '\'' && !arg[3]) {
        uint16_t code = (uint16_t)(unsigned char)arg[1];
        hack_set_key(cpu, code);
        msg("KBD = %d ('%c')", code, arg[1]);
        return;
    }
    /* numeric code (check before single-char so "0".."9" are numbers) */
    long long v;
    if (parse_num(arg, &v) && v >= 0 && v <= 0xFFFF) {
        hack_set_key(cpu, (uint16_t)v);
        msg("KBD = %d (0x%04X)", (int)v, (unsigned)v);
        return;
    }
    /* single printable non-digit character */
    if (arg[0] && !arg[1] && isprint((unsigned char)arg[0])) {
        uint16_t code = (uint16_t)(unsigned char)arg[0];
        hack_set_key(cpu, code);
        msg("KBD = %d ('%c')", code, arg[0]);
        return;
    }
    msg("usage: key <code|char|'c'|off>");
}

static void cmd_examine(const char *arg)
{
    if (!arg || !*arg) {
        msg("usage: x [/N] <addr|sym>");
        return;
    }
    int count = 1;
    const char *p = arg;
    if (*p == '/') {
        p++;
        long long v;
        char *end;
        v = strtoll(p, &end, 10);
        if (end == p || v < 1 || v > 1000) { msg("bad count"); return; }
        count = (int)v;
        p = end;
        while (*p == ' ') p++;
        if (!*p) { msg("usage: x [/N] <addr|sym>"); return; }
    }
    uint16_t addr;
    if (!resolve_addr(p, &addr, false)) {
        msg("cannot resolve '%s'", p);
        return;
    }
    for (int i = 0; i < count && addr + i <= HACK_KBD; i++) {
        uint16_t a = (uint16_t)(addr + i);
        int16_t v = (int16_t)cpu->ram[a];
        const char *name = "";
        char rname[8];
        if (a < 16) { snprintf(rname, sizeof rname, "R%d", a); name = rname; }
        else if (map) {
            const char *var = hackmap_var_at(map, a);
            if (var) name = hackmap_c_name(var);
        }
        if (a == HACK_SCREEN) name = "SCREEN";
        if (a == HACK_KBD)    name = "KBD";
        msg("  RAM[%5d] = %6d  0x%04X  %s", a, v, (uint16_t)v, name);
    }
}

static bool set_variable(const char *name, long long val);

static void cmd_set(const char *arg)
{
    if (!arg || !*arg) {
        msg("usage: set <what>=<val>  (A, D, PC, RAM addr or variable)");
        return;
    }
    char lhs[64];
    const char *eq = strchr(arg, '=');
    if (!eq) { msg("expected '=', e.g. set A=100"); return; }
    size_t llen = (size_t)(eq - arg);
    while (llen > 0 && arg[llen - 1] == ' ') llen--;
    if (llen == 0 || llen >= sizeof lhs) { msg("bad target"); return; }
    memcpy(lhs, arg, llen); lhs[llen] = '\0';

    const char *rhs = eq + 1;
    while (*rhs == ' ') rhs++;
    long long val;
    if (!parse_num(rhs, &val) || val < -2147483647LL - 1 || val > 4294967295LL) {
        msg("bad value '%s'", rhs);
        return;
    }
    uint16_t v = (uint16_t)val;

    /* special registers */
    if (!strcasecmp(lhs, "A"))  { cpu->a = v; msg("A = %d", (int16_t)v); return; }
    if (!strcasecmp(lhs, "D"))  { cpu->d = v; msg("D = %d", (int16_t)v); return; }
    if (!strcasecmp(lhs, "PC")) { cpu->pc = v; msg("PC = %d", v); return; }

    if (set_variable(lhs, val)) return;

    /* RAM address */
    uint16_t addr;
    if (resolve_addr(lhs, &addr, false) && addr <= HACK_KBD) {
        cpu->ram[addr] = v;
        msg("RAM[%d] = %d", addr, (int16_t)v);
        return;
    }
    msg("unknown register or address '%s'", lhs);
}

static void cmd_watch(const char *arg)
{
    if (!arg || !*arg) {
        if (!nwatches) { msg("no watchpoints set"); return; }
        for (int i = 0; i < nwatches; i++) {
            uint16_t a = watches[i].addr;
            msg("  watch RAM[%u]%s%s%s = %d (0x%04X)", a,
                watches[i].label[0] ? " (" : "", watches[i].label,
                watches[i].label[0] ? ")" : "",
                (int16_t)cpu->ram[a], cpu->ram[a]);
        }
        return;
    }
    uint16_t addr;
    if (!resolve_addr(arg, &addr, false) || addr > HACK_KBD) {
        msg("cannot resolve '%s' as a RAM address", arg);
        return;
    }
    if (watch_find(addr) >= 0) {
        msg("already watching RAM[%u]", addr);
        return;
    }
    if (nwatches >= MAX_WATCH) {
        msg("too many watchpoints (max %d)", MAX_WATCH);
        return;
    }
    char tmp[16];
    const char *sym = ram_sym_name(addr, tmp, sizeof tmp);
    Watchpoint *w = &watches[nwatches++];
    w->addr = addr;
    w->last_val = cpu->ram[addr];
    snprintf(w->label, sizeof w->label, "%s", sym);
    msg("watchpoint set on RAM[%u]%s%s%s (currently %d)", addr,
        sym[0] ? " (" : "", sym, sym[0] ? ")" : "", (int16_t)w->last_val);
}

static void cmd_unwatch(const char *arg)
{
    if (!arg || !*arg) {
        msg("usage: unwatch <addr|sym|all>");
        return;
    }
    if (!strcmp(arg, "all") || !strcmp(arg, "*")) {
        nwatches = 0;
        msg("all watchpoints removed");
        return;
    }
    uint16_t addr;
    if (!resolve_addr(arg, &addr, false) || addr > HACK_KBD) {
        msg("cannot resolve '%s'", arg);
        return;
    }
    int idx = watch_find(addr);
    if (idx < 0) {
        msg("no watchpoint on RAM[%u]", addr);
        return;
    }
    for (int i = idx; i < nwatches - 1; i++) watches[i] = watches[i + 1];
    nwatches--;
    msg("watchpoint on RAM[%u] removed", addr);
}

static void cmd_ram(const char *arg)
{
    if (!arg || !*arg) {
        show_ram = !show_ram;
        do_layout();
        msg("RAM pane %s (base=%u)", show_ram ? "shown" : "hidden", ram_view_addr);
        return;
    }
    if (arg[0] == '+' || arg[0] == '-') {
        long long delta;
        if (!parse_num(arg, &delta)) { msg("bad offset '%s'", arg); return; }
        long long next = (long long)ram_view_addr + delta;
        if (next < 0) next = 0;
        if (next > HACK_KBD) next = HACK_KBD;
        ram_view_addr = (uint16_t)next;
    } else {
        uint16_t addr;
        if (!resolve_addr(arg, &addr, false) || addr > HACK_KBD) {
            msg("cannot resolve '%s' as a RAM address", arg);
            return;
        }
        ram_view_addr = addr;
        show_ram = true;
        do_layout();
    }
    msg("RAM view at %u (0x%04X)", ram_view_addr, ram_view_addr);
}

static void cmd_screen(const char *arg)
{
    if (!arg || !*arg) {
        if (scr_mode == SCR_OFF)       scr_mode = SCR_ON;
        else if (scr_mode == SCR_ON)   scr_mode = SCR_ZOOM;
        else if (scr_mode == SCR_ZOOM) scr_mode = SCR_OFF;
        else /* SCR_AUTO */            scr_mode = scr_pane.win ? SCR_OFF : SCR_ON;
    } else if (!strcasecmp(arg, "on")) {
        scr_mode = SCR_ON;
    } else if (!strcasecmp(arg, "off")) {
        scr_mode = SCR_OFF;
    } else if (!strcasecmp(arg, "zoom") || !strcasecmp(arg, "big")) {
        scr_mode = SCR_ZOOM;
    } else if (!strcasecmp(arg, "auto")) {
        scr_mode = SCR_AUTO;
    } else {
        msg("usage: scr [on|off|zoom|auto]");
        return;
    }
    do_layout();
    const char *m = scr_mode == SCR_ZOOM ? "zoom"
                  : scr_mode == SCR_ON   ? "on"
                  : scr_mode == SCR_OFF  ? "off" : "auto";
    msg("screen pane: %s", m);
}

static void cmd_src(void)
{
    show_src = !show_src;
    do_layout();
    msg("source pane %s", show_src ? "shown" : "hidden");
}

/* ---- frames and variables ---- */

static void show_frame(int n, const HackFrame *f, const char *mark)
{
    uint16_t pc = frame_line_pc(n, f);
    const char *at = where(pc);
    if (*at) msg("%s#%d %s  (PC=%u)", mark, n, at + 4, f->pc);
    else     msg("%s#%d %s  (PC=%u)", mark, n, hackmap_c_name(f->func->name), f->pc);
}

static void cmd_backtrace(void)
{
    HackFrame f;
    if (!get_frame(0, &f)) {
        msg("the callers are not known here (PC=%d is not in a C function)", cpu->pc);
        return;
    }
    for (int n = 0; n < 100; n++) {
        HackFrame up;
        show_frame(n, &f, n == sel_frame ? "=> " : "   ");
        if (!hackframe_caller(map, cpu, &f, &up)) return;
        f = up;
    }
    msg("   ...");
}

static void cmd_frame(long long n)
{
    HackFrame f;
    if (n < 0)                       msg("this is the innermost function");
    else if (!get_frame((int)n, &f)) msg("no frame %lld", n);
    else {
        sel_frame = (int)n;
        memset(loc_prev, 0, sizeof loc_prev);
        show_frame(sel_frame, &f, "");
        show_line();
    }
}

static void cmd_print(const char *arg, bool hex)
{
    if (!arg || !*arg) { msg("usage: p[/x] <expression>, e.g. p *list->next, p a[i]"); return; }
    HackValue v;
    char err[160], text[MSG_LEN * 4];
    if (!eval(arg, &v, err, sizeof err)) { msg("%s", err); return; }
    hackvar_format(map, cpu, &v, hex, text, sizeof text);
    int n = snprintf(NULL, 0, "%s = ", arg);
    msg("%s = %.*s", arg, MSG_LEN - 1 - n > 0 ? MSG_LEN - 1 - n : 0, text);
    int width = MSG_LEN - 3;
    for (size_t at = (size_t)(MSG_LEN - 1 - n); n < MSG_LEN - 1 && at < strlen(text); at += (size_t)width)
        msg("  %.*s", width, text + at);
}

static void cmd_locals(const char *arg)
{
    if (arg && (!strcmp(arg, "on") || !strcmp(arg, "off"))) {
        show_loc = !strcmp(arg, "on");
        do_layout();
        return;
    }
    HackFrame f;
    if (!get_frame(sel_frame, &f)) { msg("not in a C function"); return; }
    const char *name;
    HackValue v;
    bool visible, any = false;
    for (int n = 0; hackvar_local(map, cpu, &f, n, &name, &v, &visible); n++) {
        if (!visible) continue;
        char text[MSG_LEN];
        hackvar_format(map, cpu, &v, false, text, sizeof text);
        msg("  %.60s = %.180s", name, text);
        any = true;
    }
    if (!any) msg("no local variables");
}

/* set VARIABLE=N for integers and pointers; false if there is no such variable */
static bool set_variable(const char *name, long long val)
{
    HackValue v;
    char err[160];
    if (!eval(name, &v, err, sizeof err)) return false;
    if (v.kind != HV_MEMORY)
        msg("%s has no storage now", name);
    else if (!strchr("cChHiIlL*", *v.type) || v.bits)
        msg("only integers and pointers can be set");
    else {
        char text[100];
        cpu->ram[v.addr[0]] = (uint16_t)val;
        if (hackvar_size(map, v.type) == 2) cpu->ram[v.addr[1]] = (uint16_t)(val >> 16);
        hackvar_format(map, cpu, &v, false, text, sizeof text);
        msg("%s = %s", name, text);
    }
    return true;
}

static void cmd_help(void)
{
    msg("Commands:");
    msg("  s [N]          step N source lines, into functions");
    msg("  n [N]          step N source lines, over functions");
    msg("  si [N]         step N instructions");
    msg("  fin            run until the current C function returns");
    msg("  c              continue (keys -> KBD, Ctrl-C breaks)");
    msg("  r              reset CPU (keep ROM, bps, watches)");
    msg("  b [where]      set breakpoint (or list all):");
    msg("                 ROM addr, function, file:line or :line");
    msg("  del <addr>     delete breakpoint (del all = clear)");
    msg("  watch [addr]   watch RAM addr on change (or list)");
    msg("  unwatch <addr> remove watchpoint (or 'all')");
    msg("  ram [addr|+N]  jump/scroll/toggle RAM pane");
    msg("  scr [mode]     toggle/zoom screen (on|off|zoom|auto)");
    msg("  src            toggle Source pane");
    msg("  key <k>        set KBD (char, code, 'c', or 'off')");
    msg("  x [/N] addr    examine RAM (e.g. x/8 R0)");
    msg("  set what=val   set A, D, PC, RAM or a C variable");
    msg("  p[/x] expr     print a C expression: p a[i], p *q->next");
    msg("  locals         print local variables (on|off: pane)");
    msg("  bt             show the calls that led here");
    msg("  up / down      look at the caller / back");
    msg("  frame N        look at frame N of bt");
    msg("  PgUp / PgDn    scroll command output");
    msg("  q              quit");
    msg("  Enter          repeat last command");
}

/* less-style pager when a command produces more lines than fit in cmd_pane */
static void pager_loop(int top_scroll)
{
    int max_scr = max_msg_scroll();
    if (top_scroll > max_scr) top_scroll = max_scr;
    msg_scroll = top_scroll;

    for (;;) {
        draw_all();
        Pane *p = &cmd_pane;
        int prompt_y = p->h - 1;
        wmove(p->win, prompt_y, 0);
        wclrtoeol(p->win);
        wattron(p->win, A_REVERSE);
        if (msg_scroll > 0)
            mvwprintw(p->win, prompt_y, 1,
                      " -- More (%d below) [Space/j/PgDn, k/PgUp, g/G, q] -- ",
                      msg_scroll);
        else
            mvwprintw(p->win, prompt_y, 1,
                      " -- (END) [k/PgUp: up, Space/Enter/q: prompt] -- ");
        wattroff(p->win, A_REVERSE);
        wrefresh(p->win);

        int ch = wgetch(p->win);
        int page = (p->h - 2 > 1) ? p->h - 3 : 1;

        if (ch == 'q' || ch == 'Q' || ch == 27 || ch == 3) {
            msg_scroll = 0;
            return;
        } else if (ch == ' ' || ch == KEY_NPAGE || ch == 'f') {
            if (msg_scroll == 0) return;
            msg_scroll -= page;
            if (msg_scroll < 0) msg_scroll = 0;
        } else if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            if (msg_scroll == 0) return;
            msg_scroll--;
        } else if (ch == 'j' || ch == KEY_DOWN) {
            if (msg_scroll > 0) msg_scroll--;
        } else if (ch == 'k' || ch == KEY_UP) {
            if (msg_scroll < top_scroll) msg_scroll++;
        } else if (ch == 'b' || ch == KEY_PPAGE) {
            msg_scroll += page;
            if (msg_scroll > top_scroll) msg_scroll = top_scroll;
        } else if (ch == 'g') {
            msg_scroll = top_scroll;
        } else if (ch == 'G') {
            msg_scroll = 0;
        } else if (ch == KEY_RESIZE) {
            do_layout();
            int msg_area = cmd_pane.h - 2;
            int total = top_scroll + msg_area;
            (void)total;
        }
    }
}

/* ---- command dispatch ---- */

static void execute_command(const char *line)
{
    /* skip leading whitespace */
    while (*line == ' ') line++;
    if (!*line) {
        /* empty line: repeat last command */
        if (last_cmd[0])
            line = last_cmd;
        else
            return;
    } else {
        snprintf(last_cmd, sizeof last_cmd, "%s", line);
    }

    /* split command and argument */
    char cmd[CMD_LEN] = {0};
    const char *arg = NULL;
    const char *sp = strchr(line, ' ');
    if (sp) {
        size_t clen = (size_t)(sp - line);
        if (clen >= sizeof cmd) clen = sizeof cmd - 1;
        memcpy(cmd, line, clen); cmd[clen] = '\0';
        arg = sp + 1;
        while (*arg == ' ') arg++;
        if (!*arg) arg = NULL;
    } else {
        snprintf(cmd, sizeof cmd, "%s", line);
    }

    save_prev();
    memcpy(loc_prev, loc_now, sizeof loc_prev);
    memset(loc_now, 0, sizeof loc_now);
    int before_msgs = msg_count;
    uint64_t before_cycles = cpu->cycles;
    uint16_t before_pc = cpu->pc;

    if (!strcmp(cmd, "s") || !strcmp(cmd, "step"))
        cmd_step(arg, false);
    else if (!strcmp(cmd, "n") || !strcmp(cmd, "next"))
        cmd_step(arg, true);
    else if (!strcmp(cmd, "si") || !strcmp(cmd, "stepi"))
        cmd_stepi(arg);
    else if (!strcmp(cmd, "fin") || !strcmp(cmd, "finish"))
        cmd_finish();
    else if (!strcmp(cmd, "c") || !strcmp(cmd, "continue"))
        cmd_continue();
    else if (!strcmp(cmd, "r") || !strcmp(cmd, "reset"))
        cmd_reset();
    else if (!strcmp(cmd, "b") || !strcmp(cmd, "break"))
        cmd_break(arg);
    else if (!strcmp(cmd, "d") || !strcmp(cmd, "del") || !strcmp(cmd, "delete"))
        cmd_delete(arg);
    else if (!strcmp(cmd, "w") || !strcmp(cmd, "watch"))
        cmd_watch(arg);
    else if (!strcmp(cmd, "unwatch") || !strcmp(cmd, "uw"))
        cmd_unwatch(arg);
    else if (!strcmp(cmd, "ram"))
        cmd_ram(arg);
    else if (!strcmp(cmd, "scr") || !strcmp(cmd, "screen"))
        cmd_screen(arg);
    else if (!strcmp(cmd, "src") || !strcmp(cmd, "source"))
        cmd_src();
    else if (!strcmp(cmd, "key"))
        cmd_key(arg);
    else if (!strcmp(cmd, "x") || !strcmp(cmd, "examine"))
        cmd_examine(arg);
    else if (cmd[0] == 'x' && cmd[1] == '/') {
        char combined[CMD_LEN];
        snprintf(combined, sizeof combined, "%s%s%s",
                 cmd + 1, arg ? " " : "", arg ? arg : "");
        cmd_examine(combined);
    }
    else if (!strcmp(cmd, "set"))
        cmd_set(arg);
    else if (!strcmp(cmd, "p") || !strcmp(cmd, "print") || !strcmp(cmd, "p/x"))
        cmd_print(arg, cmd[1] == '/');
    else if (!strcmp(cmd, "locals"))
        cmd_locals(arg);
    else if (!strcmp(cmd, "bt") || !strcmp(cmd, "backtrace"))
        cmd_backtrace();
    else if (!strcmp(cmd, "up"))
        cmd_frame(sel_frame + 1L);
    else if (!strcmp(cmd, "down"))
        cmd_frame(sel_frame - 1L);
    else if (!strcmp(cmd, "frame") || !strcmp(cmd, "f")) {
        long long n = sel_frame;
        if (arg && !parse_num(arg, &n)) msg("usage: frame [N]");
        else cmd_frame(n);
    }
    else if (!strcmp(cmd, "q") || !strcmp(cmd, "quit"))
        running = false;
    else if (!strcmp(cmd, "h") || !strcmp(cmd, "help") || !strcmp(cmd, "?"))
        cmd_help();
    else
        msg("unknown command: '%s'  (type 'h' for help)", cmd);

    if (cpu->cycles != before_cycles || cpu->pc != before_pc) sel_frame = 0;

    int added = msg_count - before_msgs;
    int msg_area = cmd_pane.h - 2;
    if (running && msg_area > 0 && added > msg_area)
        pager_loop(added - msg_area);
}

/* --------------------------------------------------- input handling      */

static int read_command(char *buf, int maxlen)
{
    Pane *p = &cmd_pane;
    int len = 0;
    int hist_browse = hist_count;
    buf[0] = '\0';

    /* show prompt on the last line of the command pane */
    int prompt_y = p->h - 1;

    for (;;) {
        /* redraw prompt line */
        wmove(p->win, prompt_y, 0);
        wclrtoeol(p->win);
        wattron(p->win, A_BOLD);
        mvwprintw(p->win, prompt_y, 1, "(hack) ");
        wattroff(p->win, A_BOLD);
        mvwprintw(p->win, prompt_y, 8, "%s", buf);
        wrefresh(p->win);

        int ch = wgetch(p->win);

        if (ch == ERR) {
            if (interrupted) {
                interrupted = 0;
                buf[0] = '\0'; len = 0;
            }
            continue;
        }
        if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            msg_scroll = 0;
            if (len > 0) {
                snprintf(history[hist_count % HIST_MAX], CMD_LEN, "%s", buf);
                hist_count++;
            }
            return len;
        }
        else if (ch == KEY_PPAGE || ch == KEY_SR) {
            int step = (ch == KEY_SR) ? 1 : ((p->h - 2 > 1) ? p->h - 3 : 1);
            int max_scr = max_msg_scroll();
            msg_scroll += step;
            if (msg_scroll > max_scr) msg_scroll = max_scr;
            draw_cmd();
            doupdate();
        }
        else if (ch == KEY_NPAGE || ch == KEY_SF) {
            int step = (ch == KEY_SF) ? 1 : ((p->h - 2 > 1) ? p->h - 3 : 1);
            msg_scroll -= step;
            if (msg_scroll < 0) msg_scroll = 0;
            draw_cmd();
            doupdate();
        }
        else if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
            if (len > 0) buf[--len] = '\0';
        }
        else if (ch == KEY_UP) {
            if (hist_browse > 0 && hist_browse > hist_count - HIST_MAX) {
                hist_browse--;
                snprintf(buf, maxlen, "%s", history[hist_browse % HIST_MAX]);
                len = (int)strlen(buf);
            }
        }
        else if (ch == KEY_DOWN) {
            if (hist_browse < hist_count - 1) {
                hist_browse++;
                snprintf(buf, maxlen, "%s", history[hist_browse % HIST_MAX]);
                len = (int)strlen(buf);
            } else {
                hist_browse = hist_count;
                buf[0] = '\0'; len = 0;
            }
        }
        else if (ch == KEY_RESIZE) {
            do_layout();
            draw_all();
            prompt_y = p->h - 1;
        }
        else if (ch == 4) {  /* Ctrl-D */
            if (len == 0) { running = false; return -1; }
        }
        else if (ch == 3) {  /* Ctrl-C */
            buf[0] = '\0'; len = 0;
        }
        else if (ch >= 32 && ch < 127 && len < maxlen - 1) {
            buf[len++] = (char)ch;
            buf[len] = '\0';
        }
    }
}

/* ----------------------------------------------------------------- main  */

static void usage(void)
{
    fprintf(stderr,
        "usage: hackdbg [-m map.hack.map] prog.hack|prog.elf|prog.hex\n"
        "\n"
        "  -m, --map FILE   load a debug map (symbols, source lines)\n"
        "      --version\n"
        "  -h, --help       show this help\n");
}

int main(int argc, char **argv)
{
    const char *mapfile = NULL;
    const char *progfile = NULL;

    /* simple arg parsing */
    for (int i = 1; i < argc; i++) {
        if ((!strcmp(argv[i], "-m") || !strcmp(argv[i], "--map")) && i + 1 < argc)
            mapfile = argv[++i];
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help"))
            { usage(); return 0; }
        else if (!strcmp(argv[i], "--version"))
            { puts("hackdbg " VERSION); return 0; }
        else if (argv[i][0] == '-')
            { fprintf(stderr, "unknown option: %s\n", argv[i]); usage(); return 1; }
        else
            progfile = argv[i];
    }
    if (!progfile) { usage(); return 1; }

    /* load program */
    char err[512];
    cpu = hack_new(NULL);
    if (!cpu) { fprintf(stderr, "out of memory\n"); return 1; }
    int ninstr = hack_load_file(cpu, progfile, err, sizeof err);
    if (ninstr < 0) { fprintf(stderr, "error: %s\n", err); return 1; }

    /* load map (optional) */
    if (mapfile) {
        map = hackmap_load(mapfile, err, sizeof err);
        if (!map) { fprintf(stderr, "warning: %s\n", err); }
    } else {
        /* try progfile + ".map" automatically */
        char auto_map[4096];
        snprintf(auto_map, sizeof auto_map, "%s%s", progfile, hackelf_is(progfile) ? "" : ".map");
        map = hackmap_load(auto_map, err, sizeof err);
        /* silently ignore if not found */
    }

    /* pre-load source files referenced in the map */
    if (map) {
        for (int i = 0; i < map->nfiles; i++)
            if (map->files[i]) find_source(map->files[i]);
    }

    save_prev();
    init_comp_table();

    /* init curses */
    setlocale(LC_ALL, "");
    initscr();
    set_escdelay(25);
    cbreak();
    noecho();
    intrflush(stdscr, FALSE);

    has_colors_ = has_colors();
    if (has_colors_) {
        start_color();
        use_default_colors();
        init_pair(CP_TITLE,    COLOR_WHITE,   COLOR_BLUE);
        init_pair(CP_CHANGED,  COLOR_YELLOW,  -1);
        init_pair(CP_CURLINE,  COLOR_WHITE,   COLOR_BLUE);
        init_pair(CP_BREAKPT,  COLOR_RED,     -1);
        init_pair(CP_ERROR,    COLOR_RED,     -1);
        init_pair(CP_PROMPT,   COLOR_GREEN,   -1);
        init_pair(CP_STATUS,   COLOR_CYAN,    -1);
        init_pair(CP_LABEL,    COLOR_CYAN,    -1);
        init_pair(CP_BIN_OP,   COLOR_MAGENTA, -1);
        init_pair(CP_BIN_VAL,  COLOR_CYAN,    -1);
        init_pair(CP_BIN_ABIT, COLOR_YELLOW,  -1);
        init_pair(CP_BIN_COMP, COLOR_GREEN,   -1);
        init_pair(CP_BIN_DEST, COLOR_BLUE,    -1);
        init_pair(CP_BIN_JUMP, COLOR_RED,     -1);
    }

    /* Ctrl-C handler: only used during 'continue' */
    struct sigaction sa = {0};
    sa.sa_handler = sigint_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, NULL);

    do_layout();

    msg("hackdbg: loaded %s (%d instructions)", progfile, ninstr);
    if (map) {
        msg("  map: %d labels, %d variables", map->nlabels, map->nvars);
    }
    msg("type 'h' for help");

    /* main loop */
    while (running) {
        draw_all();
        char cmdbuf[CMD_LEN];
        if (read_command(cmdbuf, CMD_LEN) < 0) break;
        execute_command(cmdbuf);
    }

    endwin();

    /* free resources */
    hack_free(cpu);
    if (map) hackmap_free(map);
    for (int i = 0; i < nsrcfiles; i++) {
        free(srcfiles[i].path);
        for (int j = 0; j <= srcfiles[i].nlines; j++) free(srcfiles[i].lines[j]);
        free(srcfiles[i].lines);
    }
    free(srcfiles);

    return 0;
}
