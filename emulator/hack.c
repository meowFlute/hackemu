#include "hack.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

Hack *hack_new(uint16_t *shared_ram)
{
    Hack *h = calloc(1, sizeof *h);
    if (!h) return NULL;
    if (shared_ram) {
        h->ram = shared_ram;
    } else {
        h->ram = calloc(HACK_RAM_WORDS, sizeof *h->ram);
        if (!h->ram) { free(h); return NULL; }
        h->ram_owned = true;
    }
    return h;
}

void hack_free(Hack *h)
{
    if (!h) return;
    if (h->ram_owned) free(h->ram);
    free(h);
}

void hack_reset(Hack *h)
{
    uint16_t key = h->ram[HACK_KBD];
    memset(h->ram, 0, HACK_RAM_WORDS * sizeof *h->ram);
    h->ram[HACK_KBD] = key;
    h->pc = h->a = h->d = 0;
    h->cycles = 0;
    h->wr.valid = false;
    h->screen_gen++;
}

void hack_set_bp(Hack *h, uint16_t addr, bool on)
{
    addr &= 0x7FFF;
    if (on) h->bp[addr >> 3] |= (uint8_t)(1u << (addr & 7));
    else    h->bp[addr >> 3] &= (uint8_t)~(1u << (addr & 7));
}

bool hack_has_bp(const Hack *h, uint16_t addr)
{
    addr &= 0x7FFF;
    return (h->bp[addr >> 3] >> (addr & 7)) & 1;
}

static uint32_t be(const uint8_t *p, int bytes)
{
    uint32_t v = 0;
    while (bytes--) v = v << 8 | *p++;
    return v;
}

/* The loadable segments of an ELF file that are in ROM. */
static int load_elf(FILE *f, const char *path, uint16_t *rom, char *err, size_t errlen)
{
    uint8_t head[52], ph[32];
    uint32_t n = 0;
    if (fseek(f, 0, SEEK_SET) || fread(head, 1, sizeof head, f) != sizeof head ||
        head[4] != 1 || head[5] != 2 || be(head + 18, 2) != 0x4841) {
        snprintf(err, errlen, "%s: not a Hack ELF file", path);
        return -1;
    }
    uint32_t count = be(head + 44, 2);
    if (be(head + 16, 2) != 2 || !count) {
        snprintf(err, errlen, "%s: not an executable", path);
        return -1;
    }
    for (uint32_t i = 0; i < count; i++) {
        if (fseek(f, (long)(be(head + 28, 4) + 32 * i), SEEK_SET) ||
            fread(ph, 1, sizeof ph, f) != sizeof ph) goto damaged;
        uint32_t addr = be(ph + 8, 4), size = be(ph + 16, 4);
        if (be(ph, 4) != 1 || !size || addr >= 0x800000) continue;
        if (addr % 2 || size % 2 || size > 2 * HACK_ROM_WORDS || addr > 2 * HACK_ROM_WORDS - size ||
            fseek(f, (long)be(ph + 4, 4), SEEK_SET)) goto damaged;
        for (uint32_t w = addr / 2; w < (addr + size) / 2; w++) {
            uint8_t b[2];
            if (fread(b, 1, 2, f) != 2) goto damaged;
            rom[w] = (uint16_t)be(b, 2);
        }
        if ((addr + size) / 2 > n) n = (addr + size) / 2;
    }
    return (int)n;
damaged:
    snprintf(err, errlen, "%s: damaged ELF file", path);
    return -1;
}

static int load_ihex(FILE *f, const char *path, uint16_t *rom, char *err, size_t errlen)
{
    char line[600];
    unsigned lineno = 0;
    uint32_t base = 0, end = 0;
    const char *problem;
    rewind(f);
    while (fgets(line, sizeof line, f)) {
        uint8_t rec[260];
        int n = 0;
        unsigned sum = 0, b;
        lineno++;
        char *p = line;
        while (isspace((unsigned char)*p)) p++;
        if (!*p) continue;
        problem = "expected an Intel HEX record";
        if (*p++ != ':') goto bad;
        for (; n < 260 && isxdigit((unsigned char)p[0]) && isxdigit((unsigned char)p[1]); p += 2) {
            sscanf(p, "%2x", &b);
            rec[n++] = (uint8_t)b;
            sum += b;
        }
        while (isspace((unsigned char)*p)) p++;
        if (*p || n < 5 || n != rec[0] + 5) goto bad;
        problem = "wrong checksum";
        if (sum & 0xFF) goto bad;
        switch (rec[3]) {
        case 0:
            for (int i = 0; i < rec[0]; i++) {
                uint32_t a = base + be(rec + 1, 2) + (uint32_t)i;
                problem = "address outside the ROM";
                if (a >= 2 * HACK_ROM_WORDS) goto bad;
                rom[a / 2] = (uint16_t)(a % 2 ? (rom[a / 2] & 0xFF00) | rec[4 + i]
                                              : (rom[a / 2] & 0x00FF) | rec[4 + i] << 8);
                if (a / 2 + 1 > end) end = a / 2 + 1;
            }
            break;
        case 1: return (int)end;
        case 2: base = be(rec + 4, 2) << 4; break;
        case 4: base = be(rec + 4, 2) << 16; break;
        case 3: case 5: break;                          /* start address */
        default: problem = "unknown record type"; goto bad;
        }
    }
    problem = "no end-of-file record";
bad:
    snprintf(err, errlen, "%s:%u: %s", path, lineno, problem);
    return -1;
}

int hack_load_file(Hack *h, const char *path, char *err, size_t errlen)
{
    size_t length = strlen(path);
    if (length > 4 && !strcmp(path + length - 4, ".bin"))
        return hack_load_binary_file(h, path, err, errlen);

    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(err, errlen, "%s: %s", path, strerror(errno)); return -1; }

    char line[512];
    unsigned lineno = 0;
    uint32_t n = 0;
    static uint16_t tmp[HACK_ROM_WORDS];

    size_t got = fread(line, 1, 4, f);
    bool elf = got == 4 && !memcmp(line, "\177ELF", 4);
    if (elf || (got && line[0] == ':')) {
        memset(tmp, 0, sizeof tmp);
        int size = elf ? load_elf(f, path, tmp, err, errlen) : load_ihex(f, path, tmp, err, errlen);
        fclose(f);
        if (size < 0) return -1;
        memcpy(h->rom, tmp, sizeof tmp);
        h->rom_len = (uint32_t)size;
        return size;
    }
    rewind(f);

    while (fgets(line, sizeof line, f)) {
        lineno++;
        char *p = strstr(line, "//");
        if (p) *p = 0;
        p = line;
        while (isspace((unsigned char)*p)) p++;
        if (!*p || *p == '(') continue;              /* blank or (LABEL) */

        char *q = p;                                  /* optional "addr:" */
        while (isxdigit((unsigned char)*q)) q++;
        if (q > p && *q == ':') p = q + 1;

        uint32_t w = 0;
        int nbits = 0;
        bool bad = false;
        for (; *p; p++) {
            if (*p == '0' || *p == '1') { w = (w << 1) | (uint32_t)(*p - '0'); nbits++; }
            else if (!isspace((unsigned char)*p)) { bad = true; break; }
        }
        if (bad || nbits != 16) {
            snprintf(err, errlen, "%s:%u: expected 16 binary digits", path, lineno);
            fclose(f);
            return -1;
        }
        if (n >= HACK_ROM_WORDS) {
            snprintf(err, errlen, "%s:%u: program exceeds %d instructions",
                     path, lineno, HACK_ROM_WORDS);
            fclose(f);
            return -1;
        }
        tmp[n++] = (uint16_t)w;
    }
    fclose(f);
    memset(h->rom, 0, sizeof h->rom);
    memcpy(h->rom, tmp, n * sizeof tmp[0]);
    h->rom_len = n;
    return (int)n;
}

int hack_load_binary_file(Hack *h, const char *path, char *err, size_t errlen)
{
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(err, errlen, "%s: %s", path, strerror(errno)); return -1; }

    static uint16_t tmp[HACK_ROM_WORDS];
    uint8_t bytes[2];
    uint32_t n = 0;
    for (;;) {
        size_t got = fread(bytes, 1, sizeof bytes, f);
        if (got == 0) {
            if (ferror(f)) {
                snprintf(err, errlen, "%s: read error", path);
                fclose(f);
                return -1;
            }
            break;
        }
        if (n >= HACK_ROM_WORDS) {
            snprintf(err, errlen, "%s: program exceeds %d instructions",
                     path, HACK_ROM_WORDS);
            fclose(f);
            return -1;
        }
        if (got != sizeof bytes) {
            snprintf(err, errlen, "%s: odd byte count; expected 16-bit words", path);
            fclose(f);
            return -1;
        }
        tmp[n++] = (uint16_t)(((uint16_t)bytes[0] << 8) | bytes[1]);
    }
    fclose(f);
    memset(h->rom, 0, sizeof h->rom);
    memcpy(h->rom, tmp, n * sizeof tmp[0]);
    h->rom_len = n;
    return (int)n;
}

/* The Hack ALU, as the six control bits zx nx zy ny f no (c1..c6). */
static inline uint16_t alu(uint16_t x, uint16_t y, unsigned c)
{
    if (c & 0x20) x = 0;
    if (c & 0x10) x = (uint16_t)~x;
    if (c & 0x08) y = 0;
    if (c & 0x04) y = (uint16_t)~y;
    uint16_t out = (c & 0x02) ? (uint16_t)(x + y) : (uint16_t)(x & y);
    if (c & 0x01) out = (uint16_t)~out;
    return out;
}

static void ram_write(Hack *h, uint16_t addr, uint16_t v)
{
    if (addr == HACK_KBD) return;                     /* keyboard is read-only */
    h->wr.valid = true;
    h->wr.addr = addr;
    h->wr.old = h->ram[addr];
    h->wr.val = v;
    if (addr >= HACK_SCREEN && h->ram[addr] != v) h->screen_gen++;
    h->ram[addr] = v;
}

HackStatus hack_step(Hack *h)
{
    if (h->pc >= h->rom_len) return HACK_STOP_END;

    const uint16_t pc = h->pc;
    const uint16_t ins = h->rom[pc];
    h->wr.valid = false;

    if (!(ins & 0x8000)) {                            /* A-instruction */
        h->a = ins;
        h->pc = (uint16_t)((pc + 1) & 0x7FFF);
        h->cycles++;
        return HACK_OK;
    }
    if ((ins & 0x6000) != 0x6000) return HACK_ERR_BAD_INSTR;

    const unsigned c = (ins >> 6) & 0x3F;
    const unsigned dest = (ins >> 3) & 7;
    const unsigned jmp = ins & 7;
    const bool use_m = (ins & 0x1000) != 0;
    const uint16_t old_a = h->a;

    if ((use_m || (dest & 1)) && old_a > HACK_KBD) return HACK_ERR_BAD_ADDR;

    const uint16_t y = use_m ? h->ram[old_a] : old_a;
    const uint16_t out = alu(h->d, y, c);

    if (dest & 1) ram_write(h, old_a, out);
    if (dest & 2) h->d = out;
    if (dest & 4) h->a = out;

    const int16_t s = (int16_t)out;
    const bool taken = ((jmp & 4) && s < 0) || ((jmp & 2) && s == 0) || ((jmp & 1) && s > 0);
    const uint16_t target = old_a & 0x7FFF;
    h->pc = taken ? target : (uint16_t)((pc + 1) & 0x7FFF);
    h->cycles++;

    /* "(END) @END / 0;JMP": the jump lands on the A-instruction right before it */
    if (jmp == 7 && (target == pc ||
                     (target + 1u == pc && target < h->rom_len && h->rom[target] == target)))
        return HACK_STOP_HALT;
    return HACK_OK;
}

HackStatus hack_run(Hack *h, uint64_t max_steps)
{
    for (uint64_t i = 0; i < max_steps; i++) {
        HackStatus st = hack_step(h);
        if (st != HACK_OK) return st;
        if (hack_has_bp(h, h->pc)) return HACK_STOP_BREAK;
    }
    return HACK_STOP_MAX;
}

const char *hack_status_str(HackStatus s)
{
    switch (s) {
    case HACK_OK:            return "ok";
    case HACK_STOP_HALT:     return "halted (infinite loop)";
    case HACK_STOP_BREAK:    return "breakpoint";
    case HACK_STOP_MAX:      return "cycle limit reached";
    case HACK_STOP_END:      return "ran past the end of the program";
    case HACK_ERR_BAD_INSTR: return "invalid instruction";
    case HACK_ERR_BAD_ADDR:  return "M access with A beyond the keyboard word";
    }
    return "?";
}

const char *hack_disasm(uint16_t w, char *buf, size_t len)
{
    static const struct { uint8_t c; const char *a, *m; } comps[] = {
        {0x2A, "0", 0}, {0x3F, "1", 0}, {0x3A, "-1", 0}, {0x0C, "D", 0}, {0x0D, "!D", 0},
        {0x0F, "-D", 0}, {0x1F, "D+1", 0}, {0x0E, "D-1", 0},
        {0x30, "A", "M"}, {0x31, "!A", "!M"}, {0x33, "-A", "-M"}, {0x37, "A+1", "M+1"},
        {0x32, "A-1", "M-1"}, {0x02, "D+A", "D+M"}, {0x13, "D-A", "D-M"}, {0x07, "A-D", "M-D"},
        {0x00, "D&A", "D&M"}, {0x15, "D|A", "D|M"},
    };
    static const char *const jumps[] = { "", ";JGT", ";JEQ", ";JGE", ";JLT", ";JNE", ";JLE", ";JMP" };
    if (!(w & 0x8000)) {
        snprintf(buf, len, "@%u", w);
        return buf;
    }
    if ((w & 0xE000) != 0xE000) return NULL;
    for (size_t i = 0; i < sizeof comps / sizeof comps[0]; i++) {
        const char *comp = w & 0x1000 ? comps[i].m : comps[i].a;
        if (comps[i].c != ((w >> 6) & 0x3F) || !comp) continue;
        snprintf(buf, len, "%s%s%s%s%s%s", w & 32 ? "A" : "", w & 8 ? "M" : "", w & 16 ? "D" : "",
                 w & 56 ? "=" : "", comp, jumps[w & 7]);
        return buf;
    }
    return NULL;
}
