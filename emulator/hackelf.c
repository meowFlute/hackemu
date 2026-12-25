#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "hackelf.h"
#include "hack.h"
#include "hackvar.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------- DWARF numbers */

enum {
    DW_TAG_array_type = 0x01, DW_TAG_formal_parameter = 0x05, DW_TAG_lexical_block = 0x0b,
    DW_TAG_member = 0x0d, DW_TAG_pointer_type = 0x0f, DW_TAG_compile_unit = 0x11,
    DW_TAG_structure_type = 0x13, DW_TAG_subroutine_type = 0x15, DW_TAG_union_type = 0x17,
    DW_TAG_subrange_type = 0x21, DW_TAG_base_type = 0x24, DW_TAG_subprogram = 0x2e,
    DW_TAG_variable = 0x34,

    DW_AT_location = 0x02, DW_AT_name = 0x03, DW_AT_byte_size = 0x0b, DW_AT_bit_size = 0x0d,
    DW_AT_stmt_list = 0x10, DW_AT_low_pc = 0x11, DW_AT_high_pc = 0x12, DW_AT_language = 0x13,
    DW_AT_comp_dir = 0x1b, DW_AT_producer = 0x25, DW_AT_prototyped = 0x27,
    DW_AT_upper_bound = 0x2f, DW_AT_count = 0x37, DW_AT_data_member_location = 0x38,
    DW_AT_decl_file = 0x3a, DW_AT_decl_line = 0x3b, DW_AT_declaration = 0x3c,
    DW_AT_encoding = 0x3e, DW_AT_external = 0x3f, DW_AT_frame_base = 0x40, DW_AT_type = 0x49,
    DW_AT_ranges = 0x55, DW_AT_data_bit_offset = 0x6b,

    DW_FORM_addr = 0x01, DW_FORM_block2 = 0x03, DW_FORM_block4 = 0x04, DW_FORM_data2 = 0x05,
    DW_FORM_data4 = 0x06, DW_FORM_data8 = 0x07, DW_FORM_string = 0x08, DW_FORM_block = 0x09,
    DW_FORM_block1 = 0x0a, DW_FORM_data1 = 0x0b, DW_FORM_flag = 0x0c, DW_FORM_sdata = 0x0d,
    DW_FORM_strp = 0x0e, DW_FORM_udata = 0x0f, DW_FORM_ref_addr = 0x10, DW_FORM_ref1 = 0x11,
    DW_FORM_ref2 = 0x12, DW_FORM_ref4 = 0x13, DW_FORM_ref8 = 0x14, DW_FORM_ref_udata = 0x15,
    DW_FORM_sec_offset = 0x17, DW_FORM_exprloc = 0x18, DW_FORM_flag_present = 0x19,

    DW_ATE_float = 0x04, DW_ATE_signed = 0x05, DW_ATE_signed_char = 0x06,
    DW_ATE_unsigned = 0x07, DW_ATE_unsigned_char = 0x08,

    DW_OP_addr = 0x03, DW_OP_reg0 = 0x50, DW_OP_fbreg = 0x91, DW_OP_piece = 0x93,
    DW_OP_call_frame_cfa = 0x9c, DW_OP_implicit_value = 0x9e, DW_OP_GNU_uninit = 0xf0,

    DW_LNS_copy = 1, DW_LNS_advance_pc, DW_LNS_advance_line, DW_LNS_set_file, DW_LNS_set_column,
    DW_LNS_negate_stmt, DW_LNS_set_basic_block, DW_LNS_const_add_pc, DW_LNS_fixed_advance_pc,
    DW_LNE_end_sequence = 1, DW_LNE_set_address = 2,

    DW_CFA_nop = 0, DW_CFA_set_loc = 0x01, DW_CFA_advance_loc1 = 0x02, DW_CFA_advance_loc2 = 0x03,
    DW_CFA_advance_loc4 = 0x04, DW_CFA_def_cfa = 0x0c, DW_CFA_def_cfa_register = 0x0d,
    DW_CFA_def_cfa_offset = 0x0e, DW_CFA_offset_extended_sf = 0x11,
    DW_CFA_def_cfa_offset_sf = 0x13, DW_CFA_advance_loc = 0x40, DW_CFA_offset = 0x80,
    DW_CFA_restore = 0xc0,

    DW_LANG_C89 = 0x0001, DW_LANG_Mips_Assembler = 0x8001,

    REG_PC = 18, REG_SP = 19
};

static bool oops(char *err, size_t errlen, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
    return false;
}

/* --------------------------------------------------------------- output */

typedef struct { uint8_t *p; size_t n, cap; bool failed; } Buf;

static void put(Buf *b, const void *data, size_t n)
{
    if (b->failed) return;
    if (b->n + n > b->cap) {
        size_t cap = (b->n + n) * 2 + 256;
        uint8_t *p = realloc(b->p, cap);
        if (!p) { b->failed = true; return; }
        b->p = p;
        b->cap = cap;
    }
    if (n) memcpy(b->p + b->n, data, n);
    b->n += n;
}

static void put8(Buf *b, unsigned v) { uint8_t x = (uint8_t)v; put(b, &x, 1); }
static void put16(Buf *b, unsigned v) { put8(b, v >> 8); put8(b, v); }
static void put32(Buf *b, uint32_t v) { put16(b, v >> 16); put16(b, v & 0xFFFF); }
static void putstr(Buf *b, const char *s) { put(b, s, strlen(s) + 1); }
static void patch32(Buf *b, size_t at, uint32_t v)
{
    for (int i = 0; i < 4 && !b->failed; i++) b->p[at + (size_t)i] = (uint8_t)(v >> (24 - 8 * i));
}

static void uleb(Buf *b, uint32_t v)
{
    do {
        put8(b, (v & 0x7F) | (v > 0x7F ? 0x80 : 0));
        v >>= 7;
    } while (v);
}

static void sleb(Buf *b, int32_t v)
{
    for (bool more = true; more; ) {
        unsigned c = (unsigned)v & 0x7F;
        v = v < 0 ? ~(~v >> 7) : v >> 7;
        more = !((v == 0 && !(c & 0x40)) || (v == -1 && (c & 0x40)));
        put8(b, c | (more ? 0x80 : 0));
    }
}

static uint32_t rom_addr(uint32_t word) { return word * 2; }
static uint32_t ram_addr(uint32_t word) { return HACKELF_RAM + word * 2; }

/* ----------------------------------------------------------- file writer */

/* Sections without a leading null section; .shstrtab is added here. */
static bool write_file(const char *path, const ElfSection *sec, int nsec, char *err, size_t errlen)
{
    Buf f = {0}, names = {0};
    uint32_t *name_at = calloc((size_t)nsec + 1, sizeof *name_at);
    uint32_t *offset = calloc((size_t)nsec + 1, sizeof *offset);
    if (!name_at || !offset) { free(name_at); free(offset); return oops(err, errlen, "out of memory"); }
    int nseg = 0;
    for (int i = 0; i < nsec; i++) nseg += (sec[i].flags & SHF_ALLOC) != 0;

    static const uint8_t ident[16] = { 0x7F, 'E', 'L', 'F', 1, 2, 1 };  /* 32 bits, big-endian */
    put(&f, ident, sizeof ident);
    put16(&f, 2);                       /* ET_EXEC */
    put16(&f, EM_HACK);
    put32(&f, 1);
    put32(&f, 0);                       /* entry point */
    put32(&f, 52);
    size_t shoff_at = f.n;
    put32(&f, 0);
    put32(&f, 0);
    put16(&f, 52); put16(&f, 32); put16(&f, (unsigned)nseg);
    put16(&f, 40); put16(&f, (unsigned)nsec + 2); put16(&f, (unsigned)nsec + 1);
    size_t phdr_at = f.n;
    for (int i = 0; i < nseg * 8; i++) put32(&f, 0);

    put8(&names, 0);
    for (int i = 0; i < nsec; i++) {
        name_at[i] = (uint32_t)names.n;
        putstr(&names, sec[i].name);
        while (sec[i].align > 1 && f.n % sec[i].align) put8(&f, 0);
        offset[i] = (uint32_t)f.n;
        if (sec[i].type != SHT_NOBITS) put(&f, sec[i].data, sec[i].size);
    }
    name_at[nsec] = (uint32_t)names.n;
    putstr(&names, ".shstrtab");
    offset[nsec] = (uint32_t)f.n;
    put(&f, names.p, names.n);
    while (f.n % 4) put8(&f, 0);

    size_t ph = phdr_at;
    for (int i = 0; i < nsec; i++) {
        const ElfSection *s = &sec[i];
        if (!(s->flags & SHF_ALLOC)) continue;
        uint32_t w[8] = { 1, offset[i], s->addr, s->addr,
                          s->type == SHT_NOBITS ? 0 : s->size, s->size,
                          s->flags & SHF_EXEC ? 5 : 6, s->align };
        for (int k = 0; k < 8; k++) patch32(&f, ph + 4 * (size_t)k, w[k]);
        ph += 32;
    }
    patch32(&f, shoff_at, (uint32_t)f.n);
    for (int i = 0; i < 10; i++) put32(&f, 0);
    for (int i = 0; i < nsec; i++) {
        const ElfSection *s = &sec[i];
        put32(&f, name_at[i]); put32(&f, s->type); put32(&f, s->flags); put32(&f, s->addr);
        put32(&f, offset[i]); put32(&f, s->size); put32(&f, s->link); put32(&f, s->info);
        put32(&f, s->align); put32(&f, s->entsize);
    }
    put32(&f, name_at[nsec]); put32(&f, SHT_STRTAB); put32(&f, 0); put32(&f, 0);
    put32(&f, offset[nsec]); put32(&f, (uint32_t)names.n); put32(&f, 0); put32(&f, 0);
    put32(&f, 1); put32(&f, 0);

    bool ok = !f.failed && !names.failed;
    if (!ok) oops(err, errlen, "out of memory");
    FILE *out = ok ? fopen(path, "wb") : NULL;
    if (ok && !out) ok = oops(err, errlen, "%s: %s", path, strerror(errno));
    if (out) {
        ok = fwrite(f.p, 1, f.n, out) == f.n;
        if (fclose(out) || !ok) ok = oops(err, errlen, "%s: write error", path);
    }
    free(f.p); free(names.p); free(name_at); free(offset);
    return ok;
}

/* ---------------------------------------------------------- DWARF writer */

enum {
    AB_CU = 1, AB_FUNC, AB_VOID_FUNC, AB_PARAM, AB_LOCAL, AB_STATIC, AB_GLOBAL, AB_BLOCK, AB_BASE,
    AB_POINTER, AB_VOID_POINTER, AB_ARRAY, AB_RANGE, AB_STRUCT, AB_UNION, AB_ANON_STRUCT,
    AB_ANON_UNION, AB_INCOMPLETE, AB_MEMBER, AB_BITFIELD, AB_FUNCTYPE
};

static const uint16_t abbrevs[] = {     /* code, tag, children, (attribute, form)..., 0 */
    AB_CU, DW_TAG_compile_unit, 1, DW_AT_producer, DW_FORM_string, DW_AT_language, DW_FORM_data2,
        DW_AT_name, DW_FORM_string, DW_AT_comp_dir, DW_FORM_string, DW_AT_low_pc, DW_FORM_addr,
        DW_AT_high_pc, DW_FORM_data4, DW_AT_stmt_list, DW_FORM_sec_offset, 0,
    AB_FUNC, DW_TAG_subprogram, 1, DW_AT_external, DW_FORM_flag, DW_AT_name, DW_FORM_string,
        DW_AT_decl_file, DW_FORM_udata, DW_AT_decl_line, DW_FORM_udata, DW_AT_low_pc, DW_FORM_addr,
        DW_AT_high_pc, DW_FORM_data4, DW_AT_frame_base, DW_FORM_exprloc, DW_AT_type, DW_FORM_ref4, 0,
    AB_VOID_FUNC, DW_TAG_subprogram, 1, DW_AT_external, DW_FORM_flag, DW_AT_name, DW_FORM_string,
        DW_AT_decl_file, DW_FORM_udata, DW_AT_decl_line, DW_FORM_udata, DW_AT_low_pc, DW_FORM_addr,
        DW_AT_high_pc, DW_FORM_data4, DW_AT_frame_base, DW_FORM_exprloc, 0,
    AB_PARAM, DW_TAG_formal_parameter, 0, DW_AT_name, DW_FORM_string, DW_AT_type, DW_FORM_ref4,
        DW_AT_location, DW_FORM_sec_offset, 0,
    AB_LOCAL, DW_TAG_variable, 0, DW_AT_name, DW_FORM_string, DW_AT_type, DW_FORM_ref4,
        DW_AT_location, DW_FORM_sec_offset, 0,
    AB_STATIC, DW_TAG_variable, 0, DW_AT_name, DW_FORM_string, DW_AT_type, DW_FORM_ref4,
        DW_AT_location, DW_FORM_exprloc, 0,
    AB_GLOBAL, DW_TAG_variable, 0, DW_AT_name, DW_FORM_string, DW_AT_type, DW_FORM_ref4,
        DW_AT_location, DW_FORM_exprloc, DW_AT_external, DW_FORM_flag_present, 0,
    AB_BLOCK, DW_TAG_lexical_block, 1, DW_AT_ranges, DW_FORM_sec_offset, 0,
    AB_BASE, DW_TAG_base_type, 0, DW_AT_name, DW_FORM_string, DW_AT_byte_size, DW_FORM_data1,
        DW_AT_encoding, DW_FORM_data1, 0,
    AB_POINTER, DW_TAG_pointer_type, 0, DW_AT_byte_size, DW_FORM_data1, DW_AT_type, DW_FORM_ref4, 0,
    AB_VOID_POINTER, DW_TAG_pointer_type, 0, DW_AT_byte_size, DW_FORM_data1, 0,
    AB_ARRAY, DW_TAG_array_type, 1, DW_AT_type, DW_FORM_ref4, 0,
    AB_RANGE, DW_TAG_subrange_type, 0, DW_AT_count, DW_FORM_udata, 0,
    AB_STRUCT, DW_TAG_structure_type, 1, DW_AT_name, DW_FORM_string, DW_AT_byte_size, DW_FORM_udata, 0,
    AB_UNION, DW_TAG_union_type, 1, DW_AT_name, DW_FORM_string, DW_AT_byte_size, DW_FORM_udata, 0,
    AB_ANON_STRUCT, DW_TAG_structure_type, 1, DW_AT_byte_size, DW_FORM_udata, 0,
    AB_ANON_UNION, DW_TAG_union_type, 1, DW_AT_byte_size, DW_FORM_udata, 0,
    AB_INCOMPLETE, DW_TAG_structure_type, 0, DW_AT_declaration, DW_FORM_flag_present, 0,
    AB_MEMBER, DW_TAG_member, 0, DW_AT_name, DW_FORM_string, DW_AT_type, DW_FORM_ref4,
        DW_AT_data_member_location, DW_FORM_udata, 0,
    AB_BITFIELD, DW_TAG_member, 0, DW_AT_name, DW_FORM_string, DW_AT_type, DW_FORM_ref4,
        DW_AT_bit_size, DW_FORM_udata, DW_AT_data_bit_offset, DW_FORM_udata, 0,
    AB_FUNCTYPE, DW_TAG_subroutine_type, 0, 0,
};

static const struct { char code; const char *name; int size, encoding; } base_types[] = {
    {'c', "char", 2, DW_ATE_signed_char}, {'C', "unsigned char", 2, DW_ATE_unsigned_char},
    {'h', "short", 2, DW_ATE_signed}, {'H', "unsigned short", 2, DW_ATE_unsigned},
    {'i', "int", 2, DW_ATE_signed}, {'I', "unsigned int", 2, DW_ATE_unsigned},
    {'l', "long", 4, DW_ATE_signed}, {'L', "unsigned long", 4, DW_ATE_unsigned},
    {'q', "long long", 8, DW_ATE_signed}, {'Q', "unsigned long long", 8, DW_ATE_unsigned},
    {'f', "float", 4, DW_ATE_float}, {'d', "double", 8, DW_ATE_float},
};
#define NBASE (int)(sizeof base_types / sizeof base_types[0])

typedef struct { char *type; uint32_t die; } TypeDie;
typedef struct { size_t at; int type; } TypeRef;
typedef struct { uint16_t from, to; const char *state; } Span;      /* from <= addr < to */

typedef struct {
    const HackMap *m;
    uint32_t rom_len;
    Buf      info, line, loc, ranges, frame;
    /* current unit */
    size_t   cu;                        /* its offset in info */
    uint32_t cu_low;
    int     *file_number;               /* [map file] -> number in the line table */
    TypeDie *types;  int ntypes;
    TypeRef *refs;   int nrefs;
} Dwarf;

static bool is_static(const char *symbol) { return hackmap_c_name(symbol) != symbol; }

/* The name in the symbol table; compiler-made data keeps its number. */
static const char *elf_name(const char *symbol)
{
    const char *name = hackmap_c_name(symbol);
    return name != symbol && *name == '.' ? symbol + 15 : name;
}

static void type_ref(Dwarf *d, const char *type)
{
    int t = 0;
    while (t < d->ntypes && strcmp(d->types[t].type, type)) t++;
    if (t == d->ntypes) {
        TypeDie *n = hackmap_push(&d->types, &d->ntypes, sizeof *n);
        if (!n) { d->info.failed = true; return; }
        n->type = strdup(type);
    }
    TypeRef *r = hackmap_push(&d->refs, &d->nrefs, sizeof *r);
    if (!r) { d->info.failed = true; return; }
    r->at = d->info.n;
    r->type = t;
    put32(&d->info, 0);
}

static void type_die(Dwarf *d, int t)
{
    char type[200];
    Buf *b = &d->info;
    snprintf(type, sizeof type, "%s", d->types[t].type);
    d->types[t].die = (uint32_t)(b->n - d->cu);
    for (int i = 0; i < NBASE; i++)
        if (*type == base_types[i].code) {
            uleb(b, AB_BASE);
            putstr(b, base_types[i].name);
            put8(b, (unsigned)base_types[i].size);
            put8(b, (unsigned)base_types[i].encoding);
            return;
        }
    if (*type == '*') {
        uleb(b, type[1] == 'v' ? AB_VOID_POINTER : AB_POINTER);
        put8(b, 2);
        if (type[1] != 'v') type_ref(d, type + 1);
    } else if (*type == '[') {
        char *end;
        long n = strtol(type + 1, &end, 10);
        uleb(b, AB_ARRAY);
        type_ref(d, *end == ']' ? end + 1 : "i");
        uleb(b, AB_RANGE);
        uleb(b, (uint32_t)(n < 0 ? 0 : n));
        put8(b, 0);
    } else if (*type == '{') {
        const HackStruct *s = NULL;
        for (int i = 0; i < d->m->nstructs; i++)
            if (!strncmp(d->m->structs[i].id, type + 1, strlen(type) - 2) &&
                strlen(d->m->structs[i].id) == strlen(type) - 2) s = &d->m->structs[i];
        if (!s) { uleb(b, AB_INCOMPLETE); return; }
        bool anon = !strcmp(s->tag, "-");
        uleb(b, anon ? (s->is_union ? AB_ANON_UNION : AB_ANON_STRUCT)
                     : (s->is_union ? AB_UNION : AB_STRUCT));
        if (!anon) putstr(b, s->tag);
        uleb(b, (uint32_t)s->size * 2);
        for (int i = 0; i < s->nmembers; i++) {
            const HackMember *m = &s->members[i];
            uleb(b, m->bits ? AB_BITFIELD : AB_MEMBER);
            putstr(b, m->name);
            type_ref(d, m->type);
            if (m->bits) {          /* counted from the high end, as this is big-endian */
                uleb(b, (uint32_t)m->bits);
                /* From the top of the word, as this is a big-endian machine. A field of
                 * several words, the low one first, has no such number: from the bottom. */
                uleb(b, (uint32_t)(m->offset * 16 + (m->bitoff + m->bits > 16 ? m->bitoff :
                                                     16 - m->bitoff - m->bits)));
            } else {
                uleb(b, (uint32_t)m->offset * 2);
            }
        }
        put8(b, 0);
    } else {
        uleb(b, AB_FUNCTYPE);
    }
}

static uint16_t find_var(const HackMap *m, const char *symbol)
{
    for (int i = 0; i < m->nvars; i++)
        if (!strcmp(m->vars[i].name, symbol)) return m->vars[i].addr;
    return 0;
}

static void static_location(Dwarf *d, const char *symbol)
{
    put8(&d->info, 5);
    put8(&d->info, DW_OP_addr);
    put32(&d->info, ram_addr(find_var(d->m, symbol)));
}

/* The states of variable n of the function at [from, to), as spans. */
static int variable_spans(const HackMap *m, int n, uint16_t from, uint16_t to, Span **out)
{
    int count = 0;
    *out = NULL;
    for (int i = 0; i < m->nevents; i++) {
        const HackEvent *e = &m->events[i];
        if (e->var != n || e->addr < from || e->addr >= to) continue;
        if (count && !strcmp((*out)[count - 1].state, e->state)) continue;
        if (count && (*out)[count - 1].from == e->addr) {
            (*out)[count - 1].state = e->state;         /* the last one holds */
            continue;
        }
        Span *s = hackmap_push(out, &count, sizeof *s);
        if (!s) return 0;
        *s = (Span){ e->addr, to, e->state };
        if (count > 1) (*out)[count - 2].to = e->addr;
    }
    return count;
}

static void location_entry(Dwarf *d, const Span *s)
{
    Buf x = {0};
    int n[4] = {0}, count = 0;
    bool stack[4] = {false};                    /* a word of an `r` state */
    for (const char *p = s->state + 1; *p && count < 4; count++) {
        char *end;
        if (*p == 's') { stack[count] = true; p++; }
        n[count] = (int)strtol(p, &end, 10);
        if (end == p) break;
        p = *end == ',' ? end + 1 : end;
    }
    switch (*s->state) {
    case 's':
        put8(&x, DW_OP_fbreg);
        sleb(&x, n[0] * 2);
        break;
    case 'r':
        for (int i = 0; i < count; i++) {
            if (stack[i]) { put8(&x, DW_OP_fbreg); sleb(&x, n[i] * 2); }
            else put8(&x, DW_OP_reg0 + (unsigned)n[i]);
            if (count > 1) { put8(&x, DW_OP_piece); uleb(&x, 2); }
        }
        break;
    case 'c':
        put8(&x, DW_OP_implicit_value);
        uleb(&x, (uint32_t)count * 2);
        for (int i = 0; i < count; i++) put16(&x, (unsigned)n[i] & 0xFFFF);
        break;
    case 'u': put8(&x, DW_OP_GNU_uninit); break;
    default: return;                                    /* optimized out: a gap */
    }
    put32(&d->loc, rom_addr(s->from) - d->cu_low);
    put32(&d->loc, rom_addr(s->to) - d->cu_low);
    put16(&d->loc, (unsigned)x.n);
    put(&d->loc, x.p, x.n);
    free(x.p);
}

typedef struct {
    const HackLocal *l;
    Span *spans;     int nspans;
    int   scope;                        /* index of the variable whose block it shares */
    bool  param, done;
} LocalInfo;

/* same or larger scope? */
static bool scope_contains(const LocalInfo *a, const LocalInfo *b)
{
    for (int i = 0; i < b->nspans; i++) {
        if (*b->spans[i].state == '-') continue;
        for (int k = 0; k < a->nspans; k++)
            if (*a->spans[k].state == '-' && a->spans[k].from < b->spans[i].to &&
                b->spans[i].from < a->spans[k].to) return false;
        if (!a->nspans || a->spans[0].from > b->spans[i].from) return false;
    }
    return true;
}

static void local_die(Dwarf *d, const LocalInfo *v)
{
    bool fixed = v->l->sym != NULL;
    uleb(&d->info, v->param ? AB_PARAM : fixed ? AB_STATIC : AB_LOCAL);
    putstr(&d->info, v->l->name);
    type_ref(d, v->l->type);
    if (fixed) { static_location(d, v->l->sym); return; }
    put32(&d->info, (uint32_t)d->loc.n);
    for (int i = 0; i < v->nspans; i++) location_entry(d, &v->spans[i]);
    put32(&d->loc, 0);
    put32(&d->loc, 0);
}

/* The variables of one block, and the blocks in it. */
static void block_dies(Dwarf *d, LocalInfo *v, int n, int parent)
{
    if (parent >= 0)
        for (int i = 0; i < n; i++)
            if (!v[i].param && v[i].scope == parent) { local_die(d, &v[i]); v[i].done = true; }
    for (int i = 0; i < n; i++) {
        if (v[i].param || v[i].done || v[i].scope != i) continue;
        if (parent >= 0 && !scope_contains(&v[parent], &v[i])) continue;
        bool nested = false;            /* in a block that is not written yet */
        for (int k = 0; k < n && !nested; k++)
            nested = k != i && !v[k].param && !v[k].done && v[k].scope == k &&
                     scope_contains(&v[k], &v[i]);
        if (nested) continue;
        uleb(&d->info, AB_BLOCK);
        put32(&d->info, (uint32_t)d->ranges.n);
        for (int s = 0; s < v[i].nspans; s++) {
            if (*v[i].spans[s].state == '-') continue;
            uint32_t from = v[i].spans[s].from, to = v[i].spans[s].to;
            while (s + 1 < v[i].nspans && *v[i].spans[s + 1].state != '-') to = v[i].spans[++s].to;
            put32(&d->ranges, rom_addr(from) - d->cu_low);
            put32(&d->ranges, rom_addr(to) - d->cu_low);
        }
        put32(&d->ranges, 0);
        put32(&d->ranges, 0);
        block_dies(d, v, n, i);
        put8(&d->info, 0);
    }
}

static uint32_t function_end(const HackMap *m, int f, uint32_t rom_len)
{
    uint32_t end = f + 1 < m->nfuncs ? m->funcs[f + 1].addr : rom_len;
    for (int i = 0; i < m->nlabels; i++)        /* startup and exit code of hack-cc */
        if (*m->labels[i].name == '$' && m->labels[i].addr > m->funcs[f].addr &&
            m->labels[i].addr < end) end = m->labels[i].addr;
    return end;
}

static void function_die(Dwarf *d, int f)
{
    const HackMap *m = d->m;
    const HackSym *fn = &m->funcs[f];
    uint32_t end = function_end(m, f, d->rom_len);
    const char *type = "v", *file;
    for (int i = 0; i < m->nftypes; i++)
        if (!strcmp(m->ftypes[i].name, fn->name)) type = m->ftypes[i].type;
    uint32_t line = 0;
    int number = 1;
    if (hackmap_line(m, fn->addr, &file, &line)) number = d->file_number[m->line_file[fn->addr]];

    uleb(&d->info, *type == 'v' ? AB_VOID_FUNC : AB_FUNC);
    put8(&d->info, !is_static(fn->name));
    putstr(&d->info, hackmap_c_name(fn->name));
    uleb(&d->info, (uint32_t)number);
    uleb(&d->info, line);
    put32(&d->info, rom_addr(fn->addr));
    put32(&d->info, rom_addr(end - fn->addr));
    put8(&d->info, 1);
    put8(&d->info, DW_OP_call_frame_cfa);
    if (*type != 'v') type_ref(d, type);

    LocalInfo *v = NULL;
    int n = 0;
    for (int i = 0; i < m->nlocals; i++) {
        if (m->locals[i].func != fn->addr) continue;
        LocalInfo *x = hackmap_push(&v, &n, sizeof *x);
        if (!x) { d->info.failed = true; return; }
        x->l = &m->locals[i];
        x->nspans = variable_spans(m, x->l->index, fn->addr, (uint16_t)end, &x->spans);
        x->param = x->nspans && x->spans[0].from == fn->addr && !strncmp(x->spans[0].state, "s-", 2);
        x->scope = n - 1;
        for (int k = 0; k < n - 1 && !x->param; k++)
            if (!v[k].param && scope_contains(&v[k], x) && scope_contains(x, &v[k])) {
                x->scope = v[k].scope;
                break;
            }
    }
    for (int i = 0; i < n; i++)
        if (v[i].param) local_die(d, &v[i]);
    block_dies(d, v, n, -1);
    for (int i = 0; i < n; i++) free(v[i].spans);
    free(v);
    put8(&d->info, 0);
}

static void end_sequence(Buf *b, uint32_t words)
{
    put8(b, DW_LNS_advance_pc);
    uleb(b, words);
    put8(b, 0); uleb(b, 1); put8(b, DW_LNE_end_sequence);
}

/* The line table of [low, high); fills in d->file_number. */
static void line_program(Dwarf *d, uint32_t low, uint32_t high)
{
    const HackMap *m = d->m;
    Buf *b = &d->line;
    enum { LINE_BASE = -5, LINE_RANGE = 14, OPCODE_BASE = 13 };
    int nfiles = 0;
    size_t start = b->n;
    put32(b, 0);
    put16(b, 4);
    size_t header = b->n;
    put32(b, 0);
    put8(b, 2);                         /* bytes in an instruction */
    put8(b, 1);
    put8(b, 1);
    put8(b, (unsigned)LINE_BASE);
    put8(b, LINE_RANGE);
    put8(b, OPCODE_BASE);
    static const uint8_t lengths[OPCODE_BASE - 1] = { 0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1 };
    put(b, lengths, sizeof lengths);
    put8(b, 0);
    for (int i = 0; i < m->nfiles; i++) d->file_number[i] = 0;
    for (uint32_t a = low; a < high; a++) {
        const char *file;
        if (!hackmap_line(m, (uint16_t)a, &file, NULL) || d->file_number[m->line_file[a]]) continue;
        d->file_number[m->line_file[a]] = ++nfiles;
        char *full = realpath(file, NULL);
        putstr(b, full ? full : file);
        free(full);
        put8(b, 0); put8(b, 0); put8(b, 0);
    }
    put8(b, 0);
    patch32(b, header, (uint32_t)(b->n - header - 4));

    bool open = false;
    uint32_t at = 0, line = 1;
    int file = 1;
    for (uint32_t a = low; a < high; a++) {
        uint32_t ln = m->line_no[a];
        if (!ln) {
            if (open) end_sequence(b, a - at);
            open = false;
            continue;
        }
        int fi = d->file_number[m->line_file[a]];
        if (!open) {
            put8(b, 0); uleb(b, 5); put8(b, DW_LNE_set_address); put32(b, rom_addr(a));
            at = a; line = 1; file = 1;
        } else if (ln == line && fi == file) {
            continue;
        }
        if (fi != file) { put8(b, DW_LNS_set_file); uleb(b, (uint32_t)fi); file = fi; }
        int32_t step = (int32_t)(ln - line);
        if (step < LINE_BASE || step >= LINE_BASE + LINE_RANGE) {
            put8(b, DW_LNS_advance_line);
            sleb(b, step);
            step = 0;
        }
        uint32_t opcode = (uint32_t)(step - LINE_BASE) + LINE_RANGE * (a - at) + OPCODE_BASE;
        if (opcode > 255) {
            put8(b, DW_LNS_advance_pc);
            uleb(b, a - at);
            opcode = (uint32_t)(step - LINE_BASE) + OPCODE_BASE;
        }
        put8(b, opcode);
        at = a; line = ln; open = true;
    }
    if (open) end_sequence(b, high - at);
    patch32(b, start, (uint32_t)(b->n - start - 4));
}

static void unit_dies(Dwarf *d, int unit, const char *path, uint32_t low, uint32_t high)
{
    const HackMap *m = d->m;
    char *dir = realpath(".", NULL), *full = realpath(path, NULL);
    d->cu = d->info.n;
    d->cu_low = rom_addr(low);
    d->ntypes = d->nrefs = 0;
    put32(&d->info, 0);
    put16(&d->info, 4);
    put32(&d->info, 0);                 /* .debug_abbrev */
    put8(&d->info, 4);
    uleb(&d->info, AB_CU);
    putstr(&d->info, m->nfuncs ? "hackcc" : "hackasm");
    put16(&d->info, m->nfuncs ? DW_LANG_C89 : DW_LANG_Mips_Assembler);
    putstr(&d->info, full ? full : path);
    putstr(&d->info, dir ? dir : ".");
    put32(&d->info, d->cu_low);
    put32(&d->info, rom_addr(high - low));
    put32(&d->info, (uint32_t)d->line.n);
    free(dir);
    free(full);
    line_program(d, low, high);
    for (int f = 0; f < m->nfuncs; f++)
        if (m->funcs[f].addr >= low && m->funcs[f].addr < high) function_die(d, f);
    for (int i = 0; i < m->nglobals; i++) {
        const HackGlobal *g = &m->globals[i];
        bool local = false;             /* a static of a function has its own DIE */
        for (int k = 0; k < m->nlocals && !local; k++)
            local = m->locals[k].sym && !strcmp(m->locals[k].sym, g->name);
        if (local || (unit >= 0 && g->unit != unit)) continue;
        uleb(&d->info, is_static(g->name) ? AB_STATIC : AB_GLOBAL);
        putstr(&d->info, hackmap_c_name(g->name));
        type_ref(d, g->type);
        static_location(d, g->name);
    }
    for (int t = 0; t < d->ntypes; t++) type_die(d, t);
    put8(&d->info, 0);
    for (int i = 0; i < d->nrefs; i++) patch32(&d->info, d->refs[i].at, d->types[d->refs[i].type].die);
    for (int t = 0; t < d->ntypes; t++) free(d->types[t].type);
    patch32(&d->info, d->cu, (uint32_t)(d->info.n - d->cu - 4));
}

static void advance_loc(Buf *b, uint32_t words)
{
    if (!words) return;
    if (words < 64) put8(b, DW_CFA_advance_loc | words);
    else if (words < 256) { put8(b, DW_CFA_advance_loc1); put8(b, words); }
    else { put8(b, DW_CFA_advance_loc2); put16(b, words); }
}

static void finish_entry(Buf *b, size_t start)
{
    while ((b->n - start) % 4) put8(b, DW_CFA_nop);
    patch32(b, start, (uint32_t)(b->n - start - 4));
}

static void frame_info(Dwarf *d)
{
    const HackMap *m = d->m;
    Buf *b = &d->frame;
    size_t start = b->n;
    put32(b, 0);
    put32(b, 0xFFFFFFFF);
    put8(b, 4);
    put8(b, 0);                         /* augmentation */
    put8(b, 4);
    put8(b, 0);
    uleb(b, 2);                         /* code and data alignment */
    sleb(b, 2);
    uleb(b, REG_PC);
    put8(b, DW_CFA_def_cfa); uleb(b, REG_SP); uleb(b, 0);
    put8(b, DW_CFA_offset_extended_sf); uleb(b, REG_PC); sleb(b, -1);
    finish_entry(b, start);
    for (int f = 0; f < m->nfuncs; f++) {
        uint16_t addr = m->funcs[f].addr;
        uint32_t end = function_end(m, f, d->rom_len), at = addr;
        bool any = false;
        int depth = 0;
        for (int i = 0; i < m->nevents; i++) {
            const HackEvent *e = &m->events[i];
            if (e->var >= 0 || e->addr < addr || e->addr >= end) continue;
            if (!any) {
                start = b->n;
                put32(b, 0);
                put32(b, 0);
                put32(b, rom_addr(addr));
                put32(b, rom_addr(end - addr));
                any = true;
            }
            if (e->depth == depth) continue;
            advance_loc(b, e->addr - at);
            at = e->addr;
            put8(b, DW_CFA_def_cfa_offset_sf);
            sleb(b, -e->depth);
            for (int k = 0; k < m->nsaves; k++) {
                const HackSave *s = &m->saves[k];
                if (s->func != addr || s->cell > 15) continue;
                if (s->offset >= depth && s->offset < e->depth) {
                    put8(b, DW_CFA_offset | (unsigned)s->cell);
                    uleb(b, (uint32_t)s->offset);
                } else if (s->offset < depth && s->offset >= e->depth) {
                    put8(b, DW_CFA_restore | (unsigned)s->cell);
                }
            }
            depth = e->depth;
        }
        if (any) finish_entry(b, start);
    }
}

/* ---------------------------------------------------------------- symbols */

typedef struct { Buf sym, str; uint32_t locals; } Symtab;

static void add_symbol(Symtab *t, const char *name, uint32_t value, uint32_t size,
                       int bind, int type, unsigned shndx)
{
    uint32_t at = 0;
    if (*name) { at = (uint32_t)t->str.n; putstr(&t->str, name); }
    put32(&t->sym, at);
    put32(&t->sym, value);
    put32(&t->sym, size);
    put8(&t->sym, (unsigned)(bind << 4 | type));
    put8(&t->sym, 0);
    put16(&t->sym, shndx);
}

enum { SEC_TEXT = 1, SEC_BSS = 2 };

static uint32_t static_end(const HackMap *m)
{
    uint32_t end = 16;
    for (int i = 0; i < m->nvars; i++)
        if (m->vars[i].addr >= end && m->vars[i].addr < HACK_SCREEN) end = m->vars[i].addr + 1u;
    for (int i = 0; i < m->nglobals; i++) {
        uint32_t e = find_var(m, m->globals[i].name) + (uint32_t)hackvar_size(m, m->globals[i].type);
        if (e > end && e < HACK_SCREEN) end = e;
    }
    return end;
}

static uint32_t var_size(const HackMap *m, int i, uint32_t end)
{
    for (int g = 0; g < m->nglobals; g++)
        if (!strcmp(m->globals[g].name, m->vars[i].name)) return (uint32_t)hackvar_size(m, m->globals[g].type);
    uint32_t next = m->vars[i].addr < end ? end : m->vars[i].addr + 1u;
    for (int k = 0; k < m->nvars; k++)
        if (m->vars[k].addr > m->vars[i].addr && m->vars[k].addr < next) next = m->vars[k].addr;
    return next - m->vars[i].addr;
}

static void symbols(Symtab *t, const HackMap *m, uint32_t rom_len, uint32_t end)
{
    put8(&t->str, 0);
    add_symbol(t, "", 0, 0, STB_LOCAL, STT_NOTYPE, SHN_UNDEF);
    add_symbol(t, "", 0, 0, STB_LOCAL, STT_SECTION, SEC_TEXT);
    add_symbol(t, "", ram_addr(16), 0, STB_LOCAL, STT_SECTION, SEC_BSS);
    for (int pass = STB_LOCAL; pass <= STB_GLOBAL; pass++) {
        if (pass == STB_GLOBAL) t->locals = (uint32_t)(t->sym.n / 16);
        for (int i = 0; i < m->nfuncs; i++) {
            const char *name = m->funcs[i].name;
            if (is_static(name) == (pass == STB_GLOBAL)) continue;
            add_symbol(t, elf_name(name), rom_addr(m->funcs[i].addr),
                       rom_addr(function_end(m, i, rom_len) - m->funcs[i].addr), pass, STT_FUNC, SEC_TEXT);
        }
        for (int i = 0; i < m->nlabels; i++) {
            const char *name = m->labels[i].name;
            bool function = false;
            for (int f = 0; f < m->nfuncs && !function; f++) function = !strcmp(m->funcs[f].name, name);
            /* the numbered labels of the compiler are of no use */
            if (function || (m->nfuncs && *name != '$') ||
                (m->nfuncs ? pass == STB_GLOBAL : pass == STB_LOCAL)) continue;
            add_symbol(t, name, rom_addr(m->labels[i].addr), 0, pass, STT_NOTYPE, SEC_TEXT);
        }
        for (int i = 0; i < m->nvars; i++) {
            const char *name = m->vars[i].name;
            if (is_static(name) == (pass == STB_GLOBAL)) continue;
            uint16_t a = m->vars[i].addr;
            add_symbol(t, elf_name(name), ram_addr(a), 2 * var_size(m, i, end), pass, STT_OBJECT,
                       a >= 16 && a < end ? SEC_BSS : SHN_ABS);
        }
    }
}

bool hackelf_write(const char *path, const uint16_t *rom, uint32_t n, const HackMap *m,
                   char *err, size_t errlen)
{
    Buf text = {0}, abbrev = {0}, aranges = {0};
    Dwarf d = { .m = m, .rom_len = n };
    Symtab st = {0};
    ElfSection sec[16];
    int nsec = 0;
    for (uint32_t i = 0; i < n; i++) put16(&text, rom[i]);
    sec[nsec++] = (ElfSection){ .name = ".text", .type = SHT_PROGBITS, .flags = SHF_ALLOC | SHF_EXEC,
                                .size = (uint32_t)text.n, .align = 2, .data = text.p };
    uint32_t end = m ? static_end(m) : 16;
    sec[nsec++] = (ElfSection){ .name = ".bss", .type = SHT_NOBITS, .flags = SHF_ALLOC | SHF_WRITE,
                                .addr = ram_addr(16), .size = 2 * (end - 16), .align = 2 };
    if (m) {
        symbols(&st, m, n, end);
        d.file_number = calloc((size_t)m->nfiles + 1, sizeof *d.file_number);
        if (!d.file_number) text.failed = true;
        for (size_t i = 0; i < sizeof abbrevs / sizeof abbrevs[0]; i++) {
            uleb(&abbrev, abbrevs[i++]);
            uleb(&abbrev, abbrevs[i++]);
            put8(&abbrev, abbrevs[i++]);
            for (; abbrevs[i]; i++) uleb(&abbrev, abbrevs[i]);
            put16(&abbrev, 0);
        }
        put8(&abbrev, 0);
        for (int u = 0; u < (m->nunits ? m->nunits : 1) && !text.failed; u++) {
            const char *name = m->nunits ? m->units[u].path : m->nfiles ? m->files[0] : NULL;
            uint32_t low = m->nunits ? m->units[u].addr : 0;
            uint32_t high = u + 1 < m->nunits ? m->units[u + 1].addr : n;
            if (!name || (high <= low && m->nunits == 0)) continue;
            size_t cu = d.info.n, at = aranges.n;
            unit_dies(&d, m->nunits ? u : -1, name, low, high);
            put32(&aranges, 0);
            put16(&aranges, 2);
            put32(&aranges, (uint32_t)cu);
            put8(&aranges, 4);
            put8(&aranges, 0);
            put32(&aranges, 0);         /* padding */
            put32(&aranges, rom_addr(low));
            put32(&aranges, rom_addr(high - low));
            put32(&aranges, 0);
            put32(&aranges, 0);
            patch32(&aranges, at, (uint32_t)(aranges.n - at - 4));
        }
        frame_info(&d);
        struct { const char *name; Buf *b; } debug[] = {
            {".debug_info", &d.info}, {".debug_abbrev", &abbrev}, {".debug_line", &d.line},
            {".debug_loc", &d.loc}, {".debug_ranges", &d.ranges}, {".debug_frame", &d.frame},
            {".debug_aranges", &aranges},
        };
        for (size_t i = 0; i < sizeof debug / sizeof debug[0]; i++) {
            if (debug[i].b->failed) text.failed = true;
            if (debug[i].b->n)
                sec[nsec++] = (ElfSection){ .name = debug[i].name, .type = SHT_PROGBITS,
                                            .size = (uint32_t)debug[i].b->n, .align = 1, .data = debug[i].b->p };
        }
        if (st.sym.failed || st.str.failed) text.failed = true;
        sec[nsec] = (ElfSection){ .name = ".symtab", .type = SHT_SYMTAB, .size = (uint32_t)st.sym.n,
                                  .link = (uint32_t)nsec + 2, .info = st.locals, .align = 4,
                                  .entsize = 16, .data = st.sym.p };
        nsec++;
        sec[nsec++] = (ElfSection){ .name = ".strtab", .type = SHT_STRTAB, .size = (uint32_t)st.str.n,
                                    .align = 1, .data = st.str.p };
    }
    bool ok = text.failed ? oops(err, errlen, "out of memory") : write_file(path, sec, nsec, err, errlen);
    free(text.p); free(abbrev.p); free(aranges.p); free(st.sym.p); free(st.str.p);
    free(d.info.p); free(d.line.p); free(d.loc.p); free(d.ranges.p); free(d.frame.p);
    free(d.file_number); free(d.types); free(d.refs);
    return ok;
}

bool hackelf_strip(const ElfFile *e, const char *path, bool strip_all, char *err, size_t errlen)
{
    ElfSection *sec = calloc((size_t)e->nsections + 1, sizeof *sec);
    int n = 0;
    if (!sec) return oops(err, errlen, "out of memory");
    for (int i = 1; i < e->nsections; i++) {
        const ElfSection *s = &e->sections[i];
        bool symbols = !strcmp(s->name, ".symtab") || !strcmp(s->name, ".strtab");
        if (!strncmp(s->name, ".debug", 6) || !strcmp(s->name, ".shstrtab") || (symbols && strip_all))
            continue;
        sec[n] = *s;
        if (s->type == SHT_SYMTAB) sec[n].link = (uint32_t)n + 2;       /* .strtab follows it */
        n++;
    }
    bool ok = write_file(path, sec, n, err, errlen);
    free(sec);
    return ok;
}

/* ----------------------------------------------------------- file reader */

/* A position in untrusted data; reads beyond the end give 0 and set bad. */
typedef struct { const uint8_t *p, *end; bool bad; } Cur;

static uint32_t get(Cur *c, int bytes)
{
    uint32_t v = 0;
    if (c->end - c->p < bytes) { c->bad = true; c->p = c->end; return 0; }
    while (bytes--) v = v << 8 | *c->p++;
    return v;
}

static uint32_t get_uleb(Cur *c)
{
    uint32_t v = 0;
    for (int shift = 0; ; shift += 7) {
        uint32_t b = get(c, 1);
        if (shift < 32) v |= (b & 0x7F) << shift;
        if (!(b & 0x80)) return v;
    }
}

static int32_t get_sleb(Cur *c)
{
    uint32_t v = 0, b;
    int shift = 0;
    do {
        b = get(c, 1);
        if (shift < 32) v |= (b & 0x7F) << shift;
        shift += 7;
    } while (b & 0x80);
    if (shift < 32 && (b & 0x40)) v |= ~0u << shift;
    return (int32_t)v;
}

static const char *get_str(Cur *c)
{
    const uint8_t *start = c->p;
    const uint8_t *nul = memchr(start, 0, (size_t)(c->end - start));
    if (!nul) { c->bad = true; c->p = c->end; return ""; }
    c->p = nul + 1;
    return (const char *)start;
}

static Cur sub(Cur *c, uint32_t n)
{
    Cur s = *c;
    if ((size_t)(c->end - c->p) < n) { c->bad = true; n = (uint32_t)(c->end - c->p); }
    s.end = c->p + n;
    c->p += n;
    return s;
}

static Cur at_offset(const ElfSection *s, uint32_t off)
{
    if (!s || !s->data) return (Cur){ NULL, NULL, true };
    if (off > s->size) return (Cur){ s->data + s->size, s->data + s->size, true };
    return (Cur){ s->data + off, s->data + s->size, false };
}

const ElfSection *hackelf_section(const ElfFile *e, const char *name)
{
    for (int i = 0; i < e->nsections; i++)
        if (!strcmp(e->sections[i].name, name)) return &e->sections[i];
    return NULL;
}

void hackelf_close(ElfFile *e)
{
    if (!e) return;
    free(e->image); free(e->sections); free(e->segments); free(e->symbols);
    free(e);
}

bool hackelf_is(const char *path)
{
    char magic[4];
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    bool is = fread(magic, 1, 4, f) == 4 && !memcmp(magic, "\177ELF", 4);
    fclose(f);
    return is;
}

/* a string at an offset of a string table that ends in a null byte */
static const char *string_at(const ElfSection *s, uint32_t off)
{
    return s && s->data && off < s->size && !s->data[s->size - 1] ? (const char *)s->data + off : "";
}

ElfFile *hackelf_open(const char *path, char *err, size_t errlen)
{
    ElfFile *e = calloc(1, sizeof *e);
    FILE *f = fopen(path, "rb");
    if (!f || !e) { oops(err, errlen, "%s: %s", path, strerror(errno)); if (f) fclose(f); free(e); return NULL; }
    long size = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
    rewind(f);
    const char *problem = "not an ELF file";
    if (size < 52 || size > 1 << 28 || !(e->image = malloc((size_t)size)) ||
        fread(e->image, 1, (size_t)size, f) != (size_t)size || memcmp(e->image, "\177ELF", 4)) goto bad;
    e->image_size = (size_t)size;
    problem = "not a Hack ELF file";
    if (e->image[4] != 1 || e->image[5] != 2) goto bad;
    Cur c = { e->image + 16, e->image + size, false };
    e->type = (uint16_t)get(&c, 2);
    e->machine = (uint16_t)get(&c, 2);
    get(&c, 4);
    e->entry = get(&c, 4);
    if (e->machine != EM_HACK) goto bad;
    uint32_t phoff = get(&c, 4), shoff = get(&c, 4);
    get(&c, 4);
    get(&c, 4);
    e->nsegments = (int)get(&c, 2);
    uint32_t shentsize = get(&c, 2);
    e->nsections = (int)get(&c, 2);
    uint32_t names = get(&c, 2);
    problem = "damaged ELF file";
    if ((e->nsections && shentsize != 40) || phoff > (uint32_t)size || shoff > (uint32_t)size) goto bad;
    e->segments = calloc((size_t)e->nsegments + 1, sizeof *e->segments);
    e->sections = calloc((size_t)e->nsections + 1, sizeof *e->sections);
    if (!e->segments || !e->sections) goto bad;
    c.p = e->image + phoff;
    for (int i = 0; i < e->nsegments; i++) {
        ElfSegment *s = &e->segments[i];
        s->type = get(&c, 4); s->offset = get(&c, 4); s->vaddr = get(&c, 4); s->paddr = get(&c, 4);
        s->filesz = get(&c, 4); s->memsz = get(&c, 4); s->flags = get(&c, 4); s->align = get(&c, 4);
        if (c.bad || s->offset > (uint32_t)size || s->filesz > (uint32_t)size - s->offset) goto bad;
    }
    c.p = e->image + shoff;
    for (int i = 0; i < e->nsections; i++) {
        ElfSection *s = &e->sections[i];
        s->info = get(&c, 4);           /* the name, for now */
        s->type = get(&c, 4); s->flags = get(&c, 4); s->addr = get(&c, 4);
        s->offset = get(&c, 4); s->size = get(&c, 4); s->link = get(&c, 4);
        uint32_t info = get(&c, 4);
        s->align = get(&c, 4); s->entsize = get(&c, 4);
        s->name = (const char *)(uintptr_t)s->info;
        s->info = info;
        if (c.bad) goto bad;
        if (s->type != SHT_NOBITS && s->type != SHT_NULL) {
            if (s->offset > (uint32_t)size || s->size > (uint32_t)size - s->offset) goto bad;
            s->data = e->image + s->offset;
        }
    }
    for (int i = 0; i < e->nsections; i++)
        e->sections[i].name = string_at(names < (uint32_t)e->nsections ? &e->sections[names] : NULL,
                                        (uint32_t)(uintptr_t)e->sections[i].name);
    const ElfSection *symtab = hackelf_section(e, ".symtab");
    if (symtab && symtab->data) {
        const ElfSection *str = symtab->link < (uint32_t)e->nsections ? &e->sections[symtab->link] : NULL;
        e->nsymbols = (int)(symtab->size / 16);
        e->symbols = calloc((size_t)e->nsymbols + 1, sizeof *e->symbols);
        if (!e->symbols) goto bad;
        Cur y = at_offset(symtab, 0);
        for (int i = 0; i < e->nsymbols; i++) {
            ElfSymbol *s = &e->symbols[i];
            s->name = string_at(str, get(&y, 4));
            s->value = get(&y, 4);
            s->size = get(&y, 4);
            uint32_t info = get(&y, 1);
            s->bind = (int)(info >> 4);
            s->type = (int)(info & 15);
            get(&y, 1);
            s->shndx = (uint16_t)get(&y, 2);
        }
    }
    fclose(f);
    return e;
bad:
    oops(err, errlen, "%s: %s", path, problem);
    fclose(f);
    hackelf_close(e);
    return NULL;
}

/* ---------------------------------------------------------- DWARF reader */

typedef struct { uint32_t num, str_off; const char *str; Cur block; bool present; } Attr;

typedef struct {                        /* the attributes that matter here */
    uint32_t offset;                    /* of the DIE in .debug_info */
    uint32_t tag;                       /* 0: end of a list of children */
    bool     children;
    Attr     name, type, location, low, high, byte_size, bit_size, member, bit_offset, count,
             upper, ranges, encoding, stmt_list, external, declaration;
} Die;

typedef struct {
    const ElfFile *e;
    const ElfSection *info, *abbrev, *str, *loc, *rng;
    HackMap  *m;
    uint32_t  cu, cu_end, cu_low, abbrev_off;
    int       addr_size;
    uint32_t *done; int ndone;          /* struct DIEs already in the map */
} Reader;

static Attr get_attr(Reader *r, Cur *c, uint32_t form)
{
    Attr a = { .present = true };
    switch (form) {
    case DW_FORM_addr: a.num = get(c, 4); break;
    case DW_FORM_data1: case DW_FORM_flag: a.num = get(c, 1); break;
    case DW_FORM_data2: a.num = get(c, 2); break;
    case DW_FORM_data4: case DW_FORM_sec_offset: case DW_FORM_ref_addr: a.num = get(c, 4); break;
    case DW_FORM_data8: case DW_FORM_ref8: get(c, 4); a.num = get(c, 4); break;
    case DW_FORM_udata: a.num = get_uleb(c); break;
    case DW_FORM_sdata: a.num = (uint32_t)get_sleb(c); break;
    case DW_FORM_ref1: a.num = r->cu + get(c, 1); break;
    case DW_FORM_ref2: a.num = r->cu + get(c, 2); break;
    case DW_FORM_ref4: a.num = r->cu + get(c, 4); break;
    case DW_FORM_ref_udata: a.num = r->cu + get_uleb(c); break;
    case DW_FORM_string: a.str = get_str(c); break;
    case DW_FORM_strp: a.str = string_at(r->str, get(c, 4)); break;
    case DW_FORM_flag_present: a.num = 1; break;
    case DW_FORM_exprloc: case DW_FORM_block: a.block = sub(c, get_uleb(c)); break;
    case DW_FORM_block1: a.block = sub(c, get(c, 1)); break;
    case DW_FORM_block2: a.block = sub(c, get(c, 2)); break;
    case DW_FORM_block4: a.block = sub(c, get(c, 4)); break;
    default: c->bad = true; break;
    }
    return a;
}

static bool read_die(Reader *r, Cur *c, Die *d)
{
    memset(d, 0, sizeof *d);
    d->offset = (uint32_t)(c->p - r->info->data);
    uint32_t code = get_uleb(c);
    if (c->bad) return false;
    if (!code) return true;
    Cur a = at_offset(r->abbrev, r->abbrev_off);
    for (;;) {
        uint32_t have = get_uleb(&a);
        if (!have || a.bad) return false;
        uint32_t tag = get_uleb(&a), children = get(&a, 1);
        if (have == code) { d->tag = tag; d->children = children != 0; break; }
        while (get_uleb(&a) | get_uleb(&a)) if (a.bad) return false;
    }
    for (;;) {
        uint32_t at = get_uleb(&a), form = get_uleb(&a);
        if (a.bad) return false;
        if (!at && !form) break;
        Attr v = get_attr(r, c, form);
        if (c->bad) return false;
        switch (at) {
        case DW_AT_name: d->name = v; break;
        case DW_AT_type: d->type = v; break;
        case DW_AT_location: d->location = v; break;
        case DW_AT_low_pc: d->low = v; break;
        case DW_AT_high_pc:
            d->high = v;
            if (form != DW_FORM_addr) d->high.num += d->low.num;
            break;
        case DW_AT_byte_size: d->byte_size = v; break;
        case DW_AT_bit_size: d->bit_size = v; break;
        case DW_AT_data_member_location: d->member = v; break;
        case DW_AT_data_bit_offset: d->bit_offset = v; break;
        case DW_AT_count: d->count = v; break;
        case DW_AT_upper_bound: d->upper = v; break;
        case DW_AT_ranges: d->ranges = v; break;
        case DW_AT_encoding: d->encoding = v; break;
        case DW_AT_stmt_list: d->stmt_list = v; break;
        case DW_AT_external: d->external = v; break;
        case DW_AT_declaration: d->declaration = v; break;
        }
    }
    return true;
}

static void add_text(char *out, size_t len, const char *fmt, ...)
{
    size_t n = strlen(out);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(out + n, len - n, fmt, ap);
    va_end(ap);
}

static void read_struct(Reader *r, Cur c, const Die *d, int depth);

/* Append the map's notation for the type DIE at an offset. */
static void read_type(Reader *r, uint32_t offset, char *out, size_t len, int depth)
{
    Cur c = at_offset(r->info, offset);
    Die d;
    if (offset < r->cu || offset >= r->cu_end || depth > 40 || !read_die(r, &c, &d)) {
        add_text(out, len, "v");
        return;
    }
    switch (d.tag) {
    case DW_TAG_base_type:
        for (int i = 0; i < NBASE; i++)
            if (d.name.str && !strcmp(base_types[i].name, d.name.str)) {
                add_text(out, len, "%c", base_types[i].code);
                return;
            }
        add_text(out, len, "i");
        break;
    case DW_TAG_pointer_type:
        add_text(out, len, "*");
        if (d.type.present) read_type(r, d.type.num, out, len, depth + 1);
        else add_text(out, len, "v");
        break;
    case DW_TAG_array_type: {
        Die range;
        while (d.children && read_die(r, &c, &range) && range.tag)
            if (range.tag == DW_TAG_subrange_type)
                add_text(out, len, "[%u]", range.count.present ? range.count.num
                                         : range.upper.present ? range.upper.num + 1 : 0);
        read_type(r, d.type.num, out, len, depth + 1);
        break;
    }
    case DW_TAG_structure_type:
    case DW_TAG_union_type:
        add_text(out, len, "{x%x}", offset);
        if (!d.declaration.present) read_struct(r, c, &d, depth);
        break;
    case DW_TAG_subroutine_type: add_text(out, len, "F"); break;
    default: add_text(out, len, "v"); break;
    }
}

static void read_struct(Reader *r, Cur c, const Die *d, int depth)
{
    for (int i = 0; i < r->ndone; i++) if (r->done[i] == d->offset) return;
    uint32_t *done = hackmap_push(&r->done, &r->ndone, sizeof *done);
    HackMap *m = r->m;
    HackStruct *s = done ? hackmap_push(&m->structs, &m->nstructs, sizeof *s) : NULL;
    if (!s) return;
    *done = d->offset;
    char id[24];
    snprintf(id, sizeof id, "x%x", d->offset);
    s->id = strdup(id);
    s->tag = strdup(d->name.str ? d->name.str : "-");
    s->size = (int)d->byte_size.num / 2;
    s->is_union = d->tag == DW_TAG_union_type;
    s->unit = m->nunits - 1;
    int index = m->nstructs - 1;
    Die k;
    while (d->children && read_die(r, &c, &k) && k.tag) {
        if (k.tag != DW_TAG_member) continue;
        char type[200] = "";
        read_type(r, k.type.num, type, sizeof type, depth + 1);
        s = &m->structs[index];         /* others may have been added */
        HackMember *mb = hackmap_push(&s->members, &s->nmembers, sizeof *mb);
        if (!mb) return;
        mb->type = strdup(type);
        mb->name = strdup(k.name.str ? k.name.str : "?");
        mb->offset = (int)k.member.num / 2;
        if (k.bit_size.present) {
            mb->bits = (int)k.bit_size.num;
            mb->offset = (int)k.bit_offset.num / 16;
            mb->bitoff = 16 - (int)k.bit_offset.num % 16 - mb->bits;
            if (mb->bitoff < 0) mb->bitoff = (int)k.bit_offset.num % 16;
        }
    }
}

/* One name per object, in the form of hack-cc's names for static symbols. */
static char *static_name(uint32_t addr, const char *name)
{
    char buf[600];
    snprintf(buf, sizeof buf, "__hu%010x_%s.0", addr, name);
    return strdup(buf);
}

static bool read_expression(Cur c, char *out, size_t len)
{
    int regs = 0;
    *out = 0;
    while (c.p < c.end && !c.bad) {
        uint32_t op = get(&c, 1);
        if (op == DW_OP_fbreg) {
            int at = get_sleb(&c) / 2;
            if (c.p < c.end && *c.p == DW_OP_piece)
                add_text(out, len, "%ss%d", regs++ ? "," : "r", at);
            else
                snprintf(out, len, "s%d", at);
        } else if (op >= DW_OP_reg0 && op < DW_OP_reg0 + 16) {
            add_text(out, len, "%s%u", regs++ ? "," : "r", op - DW_OP_reg0);
        } else if (op == DW_OP_piece) {
            get_uleb(&c);
        } else if (op == DW_OP_implicit_value) {
            uint32_t n = get_uleb(&c) / 2;
            for (uint32_t i = 0; i < n && !c.bad; i++)
                add_text(out, len, "%s%u", i ? "," : "c", get(&c, 2));
        } else if (op == DW_OP_GNU_uninit) {
            snprintf(out, len, "u");
        } else {
            return false;
        }
    }
    return *out && !c.bad;
}

typedef struct { uint32_t *from, *to; int n; } Ranges;

static void add_event(HackMap *m, uint32_t addr, int var, int depth, const char *state)
{
    HackEvent *e = hackmap_push(&m->events, &m->nevents, sizeof *e);
    if (e) *e = (HackEvent){ (uint16_t)(addr / 2), var, depth, state ? strdup(state) : NULL };
}

static void read_variable(Reader *r, const Die *d, const Die *fn, const Ranges *scope, int index)
{
    HackMap *m = r->m;
    char type[200] = "", state[100];
    read_type(r, d->type.num, type, sizeof type, 0);
    const char *name = d->name.str ? d->name.str : "?";
    uint32_t addr = 0;
    bool fixed = d->location.block.p != NULL;
    if (fixed) {
        Cur c = d->location.block;
        if (get(&c, 1) != DW_OP_addr || (addr = get(&c, 4)) < HACKELF_RAM || c.bad) return;
    }
    char *symbol = fixed ? d->external.present ? strdup(name) : static_name(addr, name) : NULL;
    if (fixed) {
        HackGlobal *g = hackmap_push(&m->globals, &m->nglobals, sizeof *g);
        if (!g || !symbol) { free(symbol); return; }
        *g = (HackGlobal){ strdup(symbol), strdup(type), m->nunits - 1 };
        bool known = false;
        for (int i = 0; i < m->nvars && !known; i++) known = !strcmp(m->vars[i].name, symbol);
        HackSym *v = known ? NULL : hackmap_push(&m->vars, &m->nvars, sizeof *v);
        if (v) *v = (HackSym){ strdup(symbol), (uint16_t)((addr - HACKELF_RAM) / 2) };
    }
    if (!fn) { free(symbol); return; }
    HackLocal *l = hackmap_push(&m->locals, &m->nlocals, sizeof *l);
    if (!l) { free(symbol); return; }
    *l = (HackLocal){ (uint16_t)(fn->low.num / 2), index, strdup(type), strdup(name), symbol };
    /* In scope, but not in the location list: optimized out. */
    for (int i = 0; i < scope->n; i++) {
        uint32_t at = scope->from[i], to = scope->to[i];
        if (fixed) {
            add_event(m, at, index, 0, "g");
        } else {
            Cur c = at_offset(r->loc, d->location.num);
            while (!c.bad) {
                uint32_t from = get(&c, 4), end = get(&c, 4);
                if (c.bad || (!from && !end)) break;
                Cur expr = sub(&c, get(&c, 2));
                from += r->cu_low;
                end += r->cu_low;
                if (end <= at || from >= to || !read_expression(expr, state, sizeof state)) continue;
                if (from > at) add_event(m, at, index, 0, "o");
                add_event(m, from > at ? from : at, index, 0, state);
                at = end;
            }
            if (at < to) add_event(m, at, index, 0, "o");
        }
        if (to < fn->high.num) add_event(m, to, index, 0, "-");
    }
}

/* The children of a function or block. */
static void read_block(Reader *r, Cur *c, const Die *fn, const Ranges *scope, int *index, int depth)
{
    Die d;
    while (!c->bad && read_die(r, c, &d) && d.tag) {
        if (d.tag == DW_TAG_formal_parameter || d.tag == DW_TAG_variable) {
            read_variable(r, &d, fn, scope, (*index)++);
        } else if (d.tag == DW_TAG_lexical_block && d.children && depth < 100) {
            Ranges block = {0};
            int nf = 0, nt = 0;
            Cur g = at_offset(r->rng, d.ranges.num);
            while (d.ranges.present && !g.bad) {
                uint32_t from = get(&g, 4), to = get(&g, 4);
                if (g.bad || (!from && !to)) break;
                uint32_t *pf = hackmap_push(&block.from, &nf, sizeof *pf);
                uint32_t *pt = hackmap_push(&block.to, &nt, sizeof *pt);
                if (!pf || !pt) break;
                *pf = from + r->cu_low;
                *pt = to + r->cu_low;
                block.n++;
            }
            read_block(r, c, fn, &block, index, depth + 1);
            free(block.from);
            free(block.to);
        } else if (d.children && depth < 100) {
            int skip = 0;
            Ranges none = {0};
            read_block(r, c, fn, &none, &skip, depth + 1);
        }
    }
}

static void read_lines(HackMap *m, const ElfSection *sec, uint32_t off)
{
    Cur c = at_offset(sec, off);
    c = sub(&c, get(&c, 4));
    uint32_t version = get(&c, 2);
    if (version < 2 || version > 4) return;
    uint32_t header = get(&c, 4);
    Cur program = c;
    sub(&program, header);
    uint32_t min_length = get(&c, 1);
    if (version >= 4) get(&c, 1);
    get(&c, 1);
    int line_base = (int8_t)get(&c, 1);
    uint32_t line_range = get(&c, 1), opcode_base = get(&c, 1);
    uint8_t operands[256] = {0};
    for (uint32_t i = 1; i < opcode_base; i++) operands[i] = (uint8_t)get(&c, 1);
    while (*get_str(&c)) ;
    int first = m->nfiles, nfiles = 0;
    while (!c.bad) {
        const char *name = get_str(&c);
        if (!*name) break;
        get_uleb(&c); get_uleb(&c); get_uleb(&c);
        char **files = realloc(m->files, (size_t)(m->nfiles + 1) * sizeof *files);
        if (!files) return;
        m->files = files;
        m->files[m->nfiles++] = strdup(name);
        nfiles++;
    }
    if (c.bad || !line_range) return;
    c = program;
    uint32_t addr = 0, line = 1, file = 1, from = 0, from_line = 0, from_file = 1;
    while (c.p < c.end && !c.bad) {
        uint32_t op = get(&c, 1);
        bool row = false, end = false;
        if (op >= opcode_base) {
            addr += (op - opcode_base) / line_range * min_length;
            line += (uint32_t)(line_base + (int)((op - opcode_base) % line_range));
            row = true;
        } else if (!op) {
            Cur x = sub(&c, get_uleb(&c));
            uint32_t ext = get(&x, 1);
            if (ext == DW_LNE_set_address) addr = get(&x, 4);
            if (ext == DW_LNE_end_sequence) row = end = true;
        } else switch (op) {
            case DW_LNS_copy: row = true; break;
            case DW_LNS_advance_pc: addr += get_uleb(&c) * min_length; break;
            case DW_LNS_advance_line: line += (uint32_t)get_sleb(&c); break;
            case DW_LNS_set_file: file = get_uleb(&c); break;
            case DW_LNS_const_add_pc: addr += (255 - opcode_base) / line_range * min_length; break;
            case DW_LNS_fixed_advance_pc: addr += get(&c, 2); break;
            default: for (int i = 0; i < operands[op]; i++) get_uleb(&c); break;
        }
        if (!row) continue;
        for (uint32_t a = from / 2; from_line && a < addr / 2 && a < HACK_ROM_WORDS; a++) {
            m->line_no[a] = from_line;
            m->line_file[a] = (uint16_t)(first + (int)(from_file >= 1 && from_file <= (uint32_t)nfiles ? from_file - 1 : 0));
        }
        from = addr;
        from_line = end ? 0 : line;
        from_file = file;
        if (end) { addr = 0; line = 1; file = 1; }
    }
}

static void read_units(Reader *r)
{
    const ElfSection *lines = hackelf_section(r->e, ".debug_line");
    Cur c = at_offset(r->info, 0);
    while (c.p < c.end && !c.bad) {
        r->cu = (uint32_t)(c.p - r->info->data);
        Cur u = sub(&c, get(&c, 4));
        r->cu_end = (uint32_t)(u.end - r->info->data);
        uint32_t version = get(&u, 2);
        r->abbrev_off = get(&u, 4);
        r->addr_size = (int)get(&u, 1);
        Die d;
        if (version < 2 || version > 4 || r->addr_size != 4 || !read_die(r, &u, &d) ||
            d.tag != DW_TAG_compile_unit) continue;
        r->cu_low = d.low.num;
        HackUnit *unit = hackmap_push(&r->m->units, &r->m->nunits, sizeof *unit);
        if (!unit) return;
        *unit = (HackUnit){ (uint16_t)(d.low.num / 2), strdup(d.name.str ? d.name.str : "?") };
        if (d.stmt_list.present && lines) read_lines(r->m, lines, d.stmt_list.num);
        Die k;
        while (d.children && !u.bad && read_die(r, &u, &k) && k.tag) {
            if (k.tag == DW_TAG_subprogram && k.children) {
                int index = 0;
                Ranges whole = { &k.low.num, &k.high.num, 1 };
                char type[200] = "";
                if (k.type.present) read_type(r, k.type.num, type, sizeof type, 0);
                HackGlobal *t = hackmap_push(&r->m->ftypes, &r->m->nftypes, sizeof *t);
                const char *name = k.name.str ? k.name.str : "?";
                if (t) *t = (HackGlobal){ k.external.num ? strdup(name) : static_name(k.low.num, name),
                                          strdup(*type ? type : "v"), r->m->nunits - 1 };
                read_block(r, &u, &k, &whole, &index, 0);
            } else if (k.tag == DW_TAG_variable) {
                read_variable(r, &k, NULL, NULL, 0);
            } else if (k.children) {
                int skip = 0;
                Ranges none = {0};
                read_block(r, &u, &k, &none, &skip, 0);
            }
        }
    }
}

static void read_frames(HackMap *m, const ElfSection *sec)
{
    Cur c = at_offset(sec, 0);
    while (c.p < c.end && !c.bad) {
        Cur x = sub(&c, get(&c, 4));
        if (get(&x, 4) == 0xFFFFFFFF) continue;     /* all CIEs are the one written above */
        uint32_t addr = get(&x, 4), func = addr;
        get(&x, 4);
        add_event(m, addr, -1, 0, NULL);
        while (x.p < x.end && !x.bad) {
            uint32_t op = get(&x, 1), low = op & 0x3F;
            if ((op & 0xC0) == DW_CFA_advance_loc) { addr += low * 2; continue; }
            if ((op & 0xC0) == DW_CFA_restore) continue;
            if ((op & 0xC0) == DW_CFA_offset) {
                int offset = (int)get_uleb(&x);
                bool known = false;
                for (int i = 0; i < m->nsaves && !known; i++)
                    known = m->saves[i].func == func / 2 && m->saves[i].cell == (int)low &&
                            m->saves[i].offset == offset;
                HackSave *s = known ? NULL : hackmap_push(&m->saves, &m->nsaves, sizeof *s);
                if (s) *s = (HackSave){ (uint16_t)(func / 2), (int)low, offset };
                continue;
            }
            switch (op) {
            case DW_CFA_nop: break;
            case DW_CFA_set_loc: addr = get(&x, 4); break;
            case DW_CFA_advance_loc1: addr += get(&x, 1) * 2; break;
            case DW_CFA_advance_loc2: addr += get(&x, 2) * 2; break;
            case DW_CFA_advance_loc4: addr += get(&x, 4) * 2; break;
            case DW_CFA_def_cfa_offset_sf: add_event(m, addr, -1, -get_sleb(&x), NULL); break;
            default: x.bad = true; break;
            }
        }
    }
}

typedef struct { HackEvent e; int order; } Sorted;

static int by_event(const void *a, const void *b)
{
    const Sorted *x = a, *y = b;
    return x->e.addr != y->e.addr ? (x->e.addr < y->e.addr ? -1 : 1) : x->order - y->order;
}

static void sort_events(HackMap *m)
{
    Sorted *s = m->nevents ? malloc((size_t)m->nevents * sizeof *s) : NULL;
    if (!s) return;
    for (int i = 0; i < m->nevents; i++) s[i] = (Sorted){ m->events[i], i };
    qsort(s, (size_t)m->nevents, sizeof *s, by_event);
    for (int i = 0; i < m->nevents; i++) m->events[i] = s[i].e;
    free(s);
}

static bool add_name(HackSym **a, int *n, char *name, uint32_t addr)
{
    HackSym *s = name ? hackmap_push(a, n, sizeof *s) : NULL;
    if (s) *s = (HackSym){ name, (uint16_t)addr };
    return s != NULL;
}

HackMap *hackelf_map(const char *path, char *err, size_t errlen)
{
    ElfFile *e = hackelf_open(path, err, errlen);
    if (!e) return NULL;
    HackMap *m = hackmap_new();
    if (!m) { hackelf_close(e); oops(err, errlen, "out of memory"); return NULL; }
    for (int i = 0; i < e->nsymbols; i++) {
        const ElfSymbol *s = &e->symbols[i];
        bool ram;
        uint32_t w = hackelf_word(s->value, &ram);
        if (!*s->name || s->type == STT_FILE || s->type == STT_SECTION) continue;
        bool local = s->bind == STB_LOCAL && s->type != STT_NOTYPE;
        if (s->type == STT_FUNC)
            add_name(&m->funcs, &m->nfuncs, local ? static_name(s->value, s->name) : strdup(s->name), w);
        if (ram) {
            if (*s->name == '.' || hackelf_section(e, ".debug_info") == NULL || !local)
                add_name(&m->vars, &m->nvars, local ? static_name(s->value, s->name) : strdup(s->name), w);
        } else {
            add_name(&m->labels, &m->nlabels, local ? static_name(s->value, s->name) : strdup(s->name), w);
        }
    }
    Reader r = { .e = e, .m = m, .info = hackelf_section(e, ".debug_info"),
                 .abbrev = hackelf_section(e, ".debug_abbrev"), .str = hackelf_section(e, ".debug_str"),
                 .loc = hackelf_section(e, ".debug_loc"), .rng = hackelf_section(e, ".debug_ranges") };
    if (r.info && r.abbrev) read_units(&r);
    const ElfSection *frames = hackelf_section(e, ".debug_frame");
    if (frames) read_frames(m, frames);
    /* what the DWARF does not cover, such as statics of the runtime */
    for (int i = 0; i < e->nsymbols; i++) {
        const ElfSymbol *s = &e->symbols[i];
        bool ram, known = false;
        uint32_t w = hackelf_word(s->value, &ram);
        if (s->type != STT_OBJECT || !ram) continue;
        for (int k = 0; k < m->nvars && !known; k++) known = m->vars[k].addr == w;
        if (!known) add_name(&m->vars, &m->nvars, static_name(s->value, s->name), w);
    }
    sort_events(m);
    hackmap_sort(m);
    free(r.done);
    hackelf_close(e);
    return m;
}
