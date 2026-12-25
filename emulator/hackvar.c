#define _POSIX_C_SOURCE 200809L
#include "hackvar.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define JMP_ALWAYS 0xEA87

static uint16_t ram(const Hack *h, uint32_t a)
{
    return a <= HACK_KBD ? h->ram[a] : 0;
}

/* ---------------------------------------------------------------- frames */

#define UNKNOWN (-2)

/* Words pushed since the entry of the function at pc, or UNKNOWN.  It is -1 when
 * the return address has just been popped.  In a caller, pc is a return address.
 * A function made with -Os removes its arguments as it returns; so there are two
 * depths at that address, and until then the first is right. */
static int stack_depth(const HackMap *m, uint16_t pc, bool caller)
{
    const HackSym *fn = hackmap_func(m, pc);
    int depth = UNKNOWN;
    if (!fn) return UNKNOWN;
    for (int i = 0; i < m->nevents && m->events[i].addr <= pc; i++)
        if (m->events[i].addr >= fn->addr && m->events[i].var < 0) {
            depth = m->events[i].depth;
            if (caller && m->events[i].addr == pc) break;
        }
    return depth;
}

static bool set_frame(const HackMap *m, HackFrame *f, uint16_t pc, uint16_t sp, bool caller)
{
    int depth = stack_depth(m, pc, caller);
    if (depth == UNKNOWN || sp > HACK_KBD || sp < 16 + depth) return false;
    f->pc = pc;
    f->func = hackmap_func(m, pc);
    f->entry = (uint16_t)(sp - depth);
    return true;
}

bool hackframe_top(const HackMap *m, const Hack *h, HackFrame *f)
{
    for (int i = 0; i < 16; i++) f->cell[i] = (uint16_t)i;
    return m && set_frame(m, f, h->pc, h->ram[0], false);
}

bool hackframe_caller(const HackMap *m, const Hack *h, const HackFrame *f, HackFrame *caller)
{
    if (!strcmp(f->func->name, "main")) return false;
    int depth = stack_depth(m, f->pc, false);
    uint16_t ret = ram(h, f->entry - 1u);
    if (!ret || ret >= h->rom_len || h->rom[ret - 1] != JMP_ALWAYS) return false;
    HackFrame up = *f;
    for (int i = 0; i < m->nsaves; i++) {
        const HackSave *s = &m->saves[i];
        if (s->func == f->func->addr && s->offset < depth && s->cell < 16)
            up.cell[s->cell] = (uint16_t)(f->entry + s->offset);
    }
    if (!set_frame(m, &up, ret, (uint16_t)(f->entry - 1), true)) return false;
    *caller = up;
    return true;
}

/* ----------------------------------------------------------------- types */

static const HackStruct *find_struct(const HackMap *m, const char *type)
{
    size_t n = strcspn(type + 1, "}");
    for (int i = 0; i < m->nstructs; i++)
        if (strlen(m->structs[i].id) == n && !strncmp(m->structs[i].id, type + 1, n))
            return &m->structs[i];
    return NULL;
}

/* "[N]T": the element type, and N */
static const char *element(const char *type, long long *count)
{
    char *end;
    *count = strtoll(type + 1, &end, 10);
    return *end == ']' ? end + 1 : "v";
}

int hackvar_size(const HackMap *m, const char *type)
{
    switch (*type) {
    case 'l': case 'L': case 'f': return 2;
    case 'd': case 'q': case 'Q': return 4;
    case '[': {
        long long n;
        const char *e = element(type, &n);
        long long size = n * hackvar_size(m, e);
        return size > 0 && size <= HACK_KBD ? (int)size : 1;
    }
    case '{': {
        const HackStruct *s = find_struct(m, type);
        return s ? s->size : 1;
    }
    default: return 1;
    }
}

static bool is_scalar(const char *type) { return *type != '[' && *type != '{' && *type != 'v'; }
static bool is_integer(const char *type) { return strchr("cChHiIlLqQ", *type) != NULL; }

static void in_memory(const HackMap *m, HackValue *v, const char *type, uint32_t addr)
{
    memset(v, 0, sizeof *v);
    snprintf(v->type, sizeof v->type, "%s", type);
    int n = is_scalar(type) ? hackvar_size(m, type) : 1;
    for (int i = 0; i < n; i++) v->addr[i] = (uint16_t)(addr + (uint32_t)i);
}

static uint16_t word(const Hack *h, const HackValue *v, int i)
{
    return v->kind == HV_CONST ? v->word[i] : ram(h, v->addr[i]);
}

static long long integer(const Hack *h, const HackValue *v)
{
    uint16_t lo = word(h, v, 0);
    if (v->bits) {
        uint64_t x = 0;
        for (int i = (v->bitoff + v->bits - 1) / 16; i >= 0; i--)
            x = x << 16 | (i < 4 ? word(h, v, i) : 0);
        x = x << (64 - v->bits - v->bitoff) >> (64 - v->bits);
        if (islower((unsigned char)*v->type) && x >> (v->bits - 1)) x |= ~0ULL << (v->bits - 1);
        return (long long)x;
    }
    switch (*v->type) {
    case 'l': return (int32_t)(lo | (uint32_t)word(h, v, 1) << 16);
    case 'L': return (long long)(lo | (uint32_t)word(h, v, 1) << 16);
    case 'q': case 'Q':
        return (long long)(lo | (uint64_t)word(h, v, 1) << 16 | (uint64_t)word(h, v, 2) << 32 |
                      (uint64_t)word(h, v, 3) << 48);
    case 'c': case 'h': case 'i': return (int16_t)lo;
    default: return lo;
    }
}

/* ------------------------------------------------------------- variables */

/* Decode the state of a variable: see hackmap.h. */
static bool decode(const HackMap *m, const HackFrame *f, const HackLocal *l,
                   const char *state, HackValue *v)
{
    int n[4] = {0};
    in_memory(m, v, l->type, 0);
    switch (*state) {
    case 'g': {
        uint16_t addr = 0;
        bool is_label;
        if (!l->sym || !hackmap_lookup(m, l->sym, &addr, &is_label)) { v->kind = HV_GONE; return true; }
        in_memory(m, v, l->type, addr);
        return true;
    }
    case 's':
        in_memory(m, v, l->type, (uint32_t)(f->entry + atoi(state + 1)));
        return true;
    case 'r':
        for (int i = 0; i < 2; i++) {               /* 5 or s12, each word */
            const char *p = state + 1;
            if (i && (p = strchr(p, ',')) != NULL) p++;
            if (!p) break;
            v->addr[i] = *p == 's' ? (uint16_t)(f->entry + atoi(p + 1))
                                   : f->cell[atoi(p) & 15];
        }
        return true;
    case 'c':
        sscanf(state + 1, "%d,%d,%d,%d", &n[0], &n[1], &n[2], &n[3]);
        v->kind = HV_CONST;
        for (int i = 0; i < 4; i++) v->word[i] = (uint16_t)n[i];
        return true;
    case 'u': v->kind = HV_UNSET; return true;
    case 'o': v->kind = HV_GONE; return true;
    default: return false;
    }
}

bool hackvar_local(const HackMap *m, const Hack *h, const HackFrame *f, int n,
                   const char **name, HackValue *v, bool *visible)
{
    (void)h;
    const HackLocal *l = NULL;
    for (int i = 0; i < m->nlocals && !l; i++)
        if (m->locals[i].func == f->func->addr && m->locals[i].index == n) l = &m->locals[i];
    if (!l) return false;
    const char *state = "-";
    for (int i = 0; i < m->nevents && m->events[i].addr <= f->pc; i++)
        if (m->events[i].addr >= f->func->addr && m->events[i].var == n)
            state = m->events[i].state;
    *name = l->name;
    *visible = decode(m, f, l, state, v);
    return true;
}

static bool find_variable(const HackMap *m, const Hack *h, const HackFrame *f,
                          const char *name, HackValue *v)
{
    /* inner variables come last */
    bool found = false;
    HackValue x;
    const char *id;
    bool visible;
    for (int n = 0; f && hackvar_local(m, h, f, n, &id, &x, &visible); n++)
        if (visible && !strcmp(id, name)) { *v = x; found = true; }
    if (found) return true;
    int hits = 0;
    for (int pass = 0; pass < 2 && !hits; pass++)
        for (int i = 0; i < m->nglobals; i++) {
            const char *sym = m->globals[i].name;
            uint16_t addr;
            bool is_label;
            /* a static of a function is no file scope name */
            if (strcmp(pass ? hackmap_c_name(sym) : sym, name)) continue;
            if (!hackmap_lookup(m, sym, &addr, &is_label)) continue;
            in_memory(m, v, m->globals[i].type, addr);
            hits++;
        }
    return hits == 1;
}

/* ----------------------------------------------------------- expressions */

typedef struct {
    const HackMap   *m;
    const Hack      *h;
    const HackFrame *f;
    const char      *p;
    char            *err;
    size_t           errlen;
    int              depth;
} Parser;

static bool fail(Parser *ps, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(ps->err, ps->errlen, fmt, ap);
    va_end(ap);
    return false;
}

static void skip(Parser *ps) { while (*ps->p == ' ') ps->p++; }

static bool parse_unary(Parser *ps, HackValue *v);

static bool need_value(Parser *ps, const HackValue *v)
{
    if (v->kind == HV_UNSET) return fail(ps, "a variable is not set yet");
    if (v->kind == HV_GONE)  return fail(ps, "a variable is optimized out");
    return true;
}

/* v[index] or *v */
static bool deref(Parser *ps, HackValue *v, long long index)
{
    char type[sizeof v->type];
    long long n, base;
    if (!need_value(ps, v)) return false;
    if (*v->type == '[') {
        snprintf(type, sizeof type, "%s", element(v->type, &n));
        base = v->addr[0];
    } else if (*v->type == '*' && v->type[1] != 'v' && v->type[1] != 'F') {
        snprintf(type, sizeof type, "%s", v->type + 1);
        base = word(ps->h, v, 0);
    } else {
        return fail(ps, "not an array or a pointer to an object");
    }
    long long addr = base + index * hackvar_size(ps->m, type);
    if (addr < 0 || addr > HACK_KBD) return fail(ps, "address %lld is outside RAM", addr);
    in_memory(ps->m, v, type, (uint32_t)addr);
    return true;
}

static bool member(Parser *ps, HackValue *v, const char *name)
{
    if (!need_value(ps, v)) return false;
    const HackStruct *s = *v->type == '{' ? find_struct(ps->m, v->type) : NULL;
    if (!s) return fail(ps, "not a struct or union");
    for (int i = 0; i < s->nmembers; i++) {
        const HackMember *mb = &s->members[i];
        if (strcmp(mb->name, name)) continue;
        in_memory(ps->m, v, mb->type, (uint32_t)(v->addr[0] + mb->offset));
        v->bits = mb->bits;
        v->bitoff = mb->bitoff;
        return true;
    }
    return fail(ps, "no member '%s'", name);
}

static bool parse_name(Parser *ps, char *name, size_t len)
{
    size_t n = 0;
    skip(ps);
    if (!isalpha((unsigned char)*ps->p) && *ps->p != '_') return fail(ps, "expected a name");
    while (isalnum((unsigned char)*ps->p) || *ps->p == '_') {
        if (n + 1 < len) name[n++] = *ps->p;
        ps->p++;
    }
    name[n] = '\0';
    return true;
}

static bool parse_primary(Parser *ps, HackValue *v)
{
    char name[128];
    skip(ps);
    if (*ps->p == '(') {
        ps->p++;
        if (!parse_unary(ps, v)) return false;
        skip(ps);
        if (*ps->p++ != ')') return fail(ps, "expected ')'");
    } else if (isdigit((unsigned char)*ps->p) || *ps->p == '-') {
        char *end;
        long long n = strtoll(ps->p, &end, 0);
        if (end == ps->p) return fail(ps, "bad number");
        ps->p = end;
        in_memory(ps->m, v, "l", 0);
        v->kind = HV_CONST;
        v->word[0] = (uint16_t)n;
        v->word[1] = (uint16_t)(n >> 16);
    } else {
        if (!parse_name(ps, name, sizeof name)) return false;
        if (!find_variable(ps->m, ps->h, ps->f, name, v))
            return fail(ps, "no variable '%s' here", name);
    }
    for (;;) {
        skip(ps);
        if (*ps->p == '[') {
            HackValue index;
            ps->p++;
            if (!parse_unary(ps, &index) || !need_value(ps, &index)) return false;
            if (!is_integer(index.type)) return fail(ps, "the index is not an integer");
            skip(ps);
            if (*ps->p++ != ']') return fail(ps, "expected ']'");
            if (!deref(ps, v, integer(ps->h, &index))) return false;
        } else if (*ps->p == '.' || (ps->p[0] == '-' && ps->p[1] == '>')) {
            bool arrow = *ps->p == '-';
            ps->p += arrow ? 2 : 1;
            if (!parse_name(ps, name, sizeof name) || (arrow && !deref(ps, v, 0)) ||
                !member(ps, v, name))
                return false;
        } else {
            return true;
        }
    }
}

static bool parse_unary(Parser *ps, HackValue *v)
{
    if (++ps->depth > 50) return fail(ps, "expression too complex");
    skip(ps);
    if (*ps->p == '*') {
        ps->p++;
        return parse_unary(ps, v) && deref(ps, v, 0);
    }
    if (*ps->p == '&') {
        char type[sizeof v->type];
        ps->p++;
        if (!parse_unary(ps, v) || !need_value(ps, v)) return false;
        if (v->kind != HV_MEMORY || v->addr[0] < 16 || v->bits)
            return fail(ps, "that has no address");
        snprintf(type, sizeof type, "*%.*s", (int)sizeof type - 2, v->type);
        uint16_t addr = v->addr[0];
        in_memory(ps->m, v, type, 0);
        v->kind = HV_CONST;
        v->word[0] = addr;
        return true;
    }
    return parse_primary(ps, v);
}

bool hackvar_eval(const HackMap *m, const Hack *h, const HackFrame *f, const char *expr,
                  HackValue *v, char *err, size_t errlen)
{
    Parser ps = { m, h, f, expr, err, errlen, 0 };
    if (!m) return fail(&ps, "no map file loaded");
    if (!parse_unary(&ps, v)) return false;
    skip(&ps);
    if (*ps.p) return fail(&ps, "cannot understand '%s'", ps.p);
    return true;
}

/* ------------------------------------------------------------ formatting */

typedef struct { char *buf; size_t len, n; } Out;

static void put(Out *o, const char *fmt, ...)
{
    va_list ap;
    if (o->n + 1 >= o->len) return;
    va_start(ap, fmt);
    int k = vsnprintf(o->buf + o->n, o->len - o->n, fmt, ap);
    va_end(ap);
    o->n += k > 0 ? (size_t)k : 0;
    if (o->n >= o->len) o->n = o->len - 1;
}

static void put_char(Out *o, unsigned c, char quote)
{
    if (c == '\n') put(o, "\\n");
    else if (c == '\t') put(o, "\\t");
    else if (c == '\r') put(o, "\\r");
    else if (c == (unsigned char)quote || c == '\\') put(o, "\\%c", c);
    else if (c >= 32 && c < 127) put(o, "%c", c);
    else put(o, "\\x%x", c);
}

/* A string, if the words at addr look like one; max < 0: up to a NUL. */
static bool put_string(Out *o, const Hack *h, uint32_t addr, long long max)
{
    long long n = 0, limit = max < 0 ? 200 : max;
    while (n < limit && ram(h, addr + (uint32_t)n)) {
        unsigned c = ram(h, addr + (uint32_t)n);
        if (c > 126 || (c < 32 && !(c >= 7 && c <= 13) && c != 27)) return false;
        n++;
    }
    for (long long i = n; i < max; i++)      /* only NULs after it */
        if (ram(h, addr + (uint32_t)i)) return false;
    put(o, "\"");
    for (long long i = 0; i < n; i++) put_char(o, ram(h, addr + (uint32_t)i), '"');
    put(o, max < 0 && n == limit ? "\"..." : "\"");
    return true;
}

/* The shortest text that reads back as the same value. */
static void put_float(Out *o, double x, bool is_double)
{
    char text[40];
    for (int digits = is_double ? 15 : 6; digits <= 17; digits++) {
        snprintf(text, sizeof text, "%.*g", digits, x);
        if (is_double ? strtod(text, NULL) == x : strtof(text, NULL) == (float)x) break;
    }
    if (isnan(x)) put(o, "nan");
    else put(o, "%s%s", text, strpbrk(text, ".en") ? "" : ".0");
}

static void put_value(Out *o, const HackMap *m, const Hack *h, const HackValue *v,
                      bool hex, int level)
{
    HackValue e;
    if (v->kind == HV_UNSET) { put(o, "<not set yet>"); return; }
    if (v->kind == HV_GONE)  { put(o, "<optimized out>"); return; }

    switch (*v->type) {
    case 'f': {
        uint32_t w = word(h, v, 0) | (uint32_t)word(h, v, 1) << 16;
        float x;
        memcpy(&x, &w, sizeof x);
        if (hex) put(o, "0x%08llx", (unsigned long long)w); else put_float(o, x, false);
        return;
    }
    case 'd': {
        uint64_t w = 0;
        double x;
        for (int i = 3; i >= 0; i--) w = w << 16 | word(h, v, i);
        memcpy(&x, &w, sizeof x);
        if (hex) put(o, "0x%016llx", (unsigned long long)w); else put_float(o, x, true);
        return;
    }
    case '*': {
        uint16_t p = word(h, v, 0);
        if (!p) { put(o, "NULL"); return; }
        if (v->type[1] == 'F') {        /* ROM address + 1 */
            const HackSym *fn = hackmap_func(m, (uint16_t)(p - 1));
            if (fn && fn->addr == p - 1) put(o, "<%s>", hackmap_c_name(fn->name));
            else put(o, "@%u", p);
            return;
        }
        put(o, hex ? "0x%x" : "@%u", p);
        const char *name = p >= 16 ? hackmap_var_at(m, p) : NULL;
        if (name && *hackmap_c_name(name) != '.') put(o, " <%s>", hackmap_c_name(name));
        if (tolower((unsigned char)v->type[1]) == 'c' && p <= HACK_KBD) {
            size_t n = o->n;
            put(o, " ");
            if (!put_string(o, h, p, -1)) { o->n = n; o->buf[n] = '\0'; }
        }
        return;
    }
    case '[': {
        long long n;
        const char *type = element(v->type, &n);
        int size = hackvar_size(m, type);
        if (!hex && tolower((unsigned char)*type) == 'c' && put_string(o, h, v->addr[0], n)) return;
        if (level > 4) { put(o, "{...}"); return; }
        put(o, "{");
        for (long long i = 0; i < n; i++) {
            if (i == 32) { put(o, ", ..."); break; }
            in_memory(m, &e, type, (uint32_t)(v->addr[0] + i * size));
            if (i) put(o, ", ");
            put_value(o, m, h, &e, hex, level + 1);
        }
        put(o, "}");
        return;
    }
    case '{': {
        const HackStruct *s = find_struct(m, v->type);
        if (!s || level > 4) { put(o, s ? "{...}" : "<incomplete type>"); return; }
        put(o, "{");
        for (int i = 0; i < s->nmembers; i++) {
            const HackMember *mb = &s->members[i];
            in_memory(m, &e, mb->type, (uint32_t)(v->addr[0] + mb->offset));
            e.bits = mb->bits;
            e.bitoff = mb->bitoff;
            put(o, "%s%s = ", i ? ", " : "", mb->name);
            put_value(o, m, h, &e, hex, level + 1);
        }
        put(o, "}");
        return;
    }
    case 'F': case 'v':
        put(o, "@%u", v->addr[0]);
        return;
    default: {
        long long x = integer(h, v);
        if (hex) {
            put(o, "0x%llx", (unsigned long long)x & 
                (hackvar_size(m, v->type) == 4 ? ~0ul : hackvar_size(m, v->type) == 2 ? 0xFFFFFFFFul : 0xFFFFul));
            return;
        }
        put(o, *v->type == 'Q' ? "%llu" : "%lld", x);
        if (tolower((unsigned char)*v->type) == 'c' && x > 0 && x < 127) {
            put(o, " '");
            put_char(o, (unsigned)x, '\'');
            put(o, "'");
        }
    }
    }
}

void hackvar_format(const HackMap *m, const Hack *h, const HackValue *v, bool hex,
                    char *buf, size_t len)
{
    Out o = { buf, len, 0 };
    buf[0] = '\0';
    put_value(&o, m, h, v, hex, 0);
}
