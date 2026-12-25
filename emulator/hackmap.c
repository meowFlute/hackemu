#define _POSIX_C_SOURCE 200809L
#include "hackmap.h"
#include "hack.h"
#include "hackelf.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void *hackmap_push(void *arr, int *n, size_t size)
{
    char **a = arr;
    if (*n % 64 == 0) {
        char *p = realloc(*a, (size_t)(*n + 64) * size);
        if (!p) return NULL;
        *a = p;
    }
    void *e = *a + (size_t)*n * size;
    memset(e, 0, size);
    (*n)++;
    return e;
}

#define push hackmap_push

const char *hackmap_file_name(const char *path)
{
    const char *name = path;
    for (; *path; path++) if (*path == '/' || *path == '\\') name = path + 1;
    return name;
}

/* /... or, on Windows, C:\... */
static bool absolute(const char *path)
{
    return path[0] == '/' || (isalpha((unsigned char)path[0]) && path[1] == ':' && path[2] && strchr("/\\", path[2]));
}

static bool push_sym(HackSym **arr, int *n, const char *name, uint16_t addr)
{
    HackSym *p = push(arr, n, sizeof *p);
    if (!p) return false;
    p->name = strdup(name);
    p->addr = addr;
    return p->name != NULL;
}

/* The records about C variables.  Returns 0 if malformed, -1 if it is none. */
static int variable_record(HackMap *m, char *line, const char *dir)
{
    if (!strncmp(line, "unit ", 5)) {
        int off = 0;
        unsigned addr;
        if (sscanf(line + 5, "%u %n", &addr, &off) != 1 || !line[5 + off]) return 0;
        const char *p = line + 5 + off;
        HackUnit *u = push(&m->units, &m->nunits, sizeof *u);
        if (!u) return 0;
        u->addr = (uint16_t)addr;
        if (strcmp(p, "-")) {
            char full[8192];
            snprintf(full, sizeof full, "%s%s", absolute(p) ? "" : dir, p);
            u->path = strdup(full);
        }
        return 1;
    }
    int unit = m->nunits - 1;
    char *w[8] = {0}, *save = NULL;
    int n = 0;
    for (char *t = strtok_r(line, " ", &save); t && n < 8; t = strtok_r(NULL, " ", &save)) w[n++] = t;
    if (!n) return -1;
#define NUM(i) atoi(w[i])
    if (!strcmp(w[0], "lvar")) {
        HackLocal *l = n >= 5 ? push(&m->locals, &m->nlocals, sizeof *l) : NULL;
        if (!l) return 0;
        *l = (HackLocal){ (uint16_t)NUM(1), NUM(2), strdup(w[3]), strdup(w[4]), w[5] ? strdup(w[5]) : NULL };
    } else if (!strcmp(w[0], "save")) {
        HackSave *s = n >= 4 ? push(&m->saves, &m->nsaves, sizeof *s) : NULL;
        if (!s) return 0;
        *s = (HackSave){ (uint16_t)NUM(1), NUM(2), NUM(3) };
    } else if (!strcmp(w[0], "sp")) {
        HackEvent *e = n >= 3 ? push(&m->events, &m->nevents, sizeof *e) : NULL;
        if (!e) return 0;
        *e = (HackEvent){ (uint16_t)NUM(1), -1, NUM(2), NULL };
    } else if (!strcmp(w[0], "lv")) {
        HackEvent *e = n >= 4 ? push(&m->events, &m->nevents, sizeof *e) : NULL;
        if (!e) return 0;
        *e = (HackEvent){ (uint16_t)NUM(1), NUM(2), 0, strdup(w[3]) };
    } else if (!strcmp(w[0], "gvar")) {
        HackGlobal *g = n >= 3 ? push(&m->globals, &m->nglobals, sizeof *g) : NULL;
        if (!g) return 0;
        *g = (HackGlobal){ strdup(w[1]), strdup(w[2]), unit };
    } else if (!strcmp(w[0], "ftype")) {
        HackGlobal *g = n >= 3 ? push(&m->ftypes, &m->nftypes, sizeof *g) : NULL;
        if (!g) return 0;
        *g = (HackGlobal){ strdup(w[1]), strdup(w[2]), unit };
    } else if (!strcmp(w[0], "struct")) {
        HackStruct *s = n >= 5 ? push(&m->structs, &m->nstructs, sizeof *s) : NULL;
        if (!s) return 0;
        s->id = strdup(w[1]);
        s->size = NUM(2);
        s->unit = unit;
        s->is_union = *w[3] == 'u';
        s->tag = strdup(w[4]);
    } else if (!strcmp(w[0], "member")) {
        HackStruct *s = NULL;
        for (int i = 0; n >= 7 && i < m->nstructs; i++)
            if (!strcmp(m->structs[i].id, w[1])) s = &m->structs[i];
        HackMember *mb = s ? push(&s->members, &s->nmembers, sizeof *mb) : NULL;
        if (!mb) return 0;
        *mb = (HackMember){ NUM(2), NUM(4), NUM(5), strdup(w[3]), strdup(w[6]) };
    } else {
        return -1;
    }
#undef NUM
    return 1;
}

static int by_addr(const void *a, const void *b)
{
    return (int)((const HackSym *)a)->addr - (int)((const HackSym *)b)->addr;
}

HackMap *hackmap_new(void)
{
    HackMap *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    m->line_file = calloc(HACK_ROM_WORDS, sizeof *m->line_file);
    m->line_no   = calloc(HACK_ROM_WORDS, sizeof *m->line_no);
    if (!m->line_file || !m->line_no) { hackmap_free(m); return NULL; }
    return m;
}

void hackmap_sort(HackMap *m)
{
    if (m->nfuncs) qsort(m->funcs, (size_t)m->nfuncs, sizeof *m->funcs, by_addr);
}

HackMap *hackmap_load(const char *path, char *err, size_t errlen)
{
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(err, errlen, "%s: %s", path, strerror(errno)); return NULL; }
    char magic[4] = "";
    if (fread(magic, 1, 4, f) == 4 && !memcmp(magic, "\177ELF", 4)) {
        fclose(f);
        return hackelf_map(path, err, errlen);
    }
    rewind(f);

    HackMap *m = hackmap_new();
    if (!m) { fclose(f); snprintf(err, errlen, "out of memory"); return NULL; }

    char dir[4096] = "";
    size_t n = (size_t)(hackmap_file_name(path) - path);
    if (n < sizeof dir) { memcpy(dir, path, n); dir[n] = 0; }

    char line[4352];
    unsigned lineno = 0;
    while (fgets(line, sizeof line, f)) {
        lineno++;
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[0] == '#') continue;

        if (!strncmp(line, "file ", 5)) {
            int idx, off = 0;
            if (sscanf(line + 5, "%d %n", &idx, &off) != 1 || idx < 0 || idx > 255 || !line[5 + off])
                goto bad;
            if (idx >= m->nfiles) {
                char **nf = realloc(m->files, (size_t)(idx + 1) * sizeof *nf);
                if (!nf) goto bad;
                for (int i = m->nfiles; i <= idx; i++) nf[i] = NULL;
                m->files = nf;
                m->nfiles = idx + 1;
            }
            const char *p = line + 5 + off;
            char full[8192];
            snprintf(full, sizeof full, "%s%s", absolute(p) ? "" : dir, p);
            free(m->files[idx]);
            m->files[idx] = strdup(full);
        } else if (!strncmp(line, "line ", 5)) {
            unsigned a, fi, ln;
            if (sscanf(line + 5, "%u %u %u", &a, &fi, &ln) != 3 || a >= HACK_ROM_WORDS) goto bad;
            m->line_file[a] = (uint16_t)fi;
            m->line_no[a] = ln;
        } else if (!strncmp(line, "func ", 5)) {
            char name[512];
            unsigned a;
            if (sscanf(line + 5, "%511s %u", name, &a) != 2 || a >= HACK_ROM_WORDS ||
                !push_sym(&m->funcs, &m->nfuncs, name, (uint16_t)a)) goto bad;
        } else if (!strncmp(line, "label ", 6) || !strncmp(line, "var ", 4)) {
            bool is_label = line[0] == 'l';
            char name[512];
            unsigned a;
            if (sscanf(line + (is_label ? 6 : 4), "%511s %u", name, &a) != 2 || a > 0xFFFF) goto bad;
            bool ok = is_label ? push_sym(&m->labels, &m->nlabels, name, (uint16_t)a)
                               : push_sym(&m->vars, &m->nvars, name, (uint16_t)a);
            if (!ok) goto bad;
        }
        else if (!variable_record(m, line, dir)) goto bad;
        /* unknown record types are ignored for forward compatibility */
    }
    fclose(f);
    hackmap_sort(m);
    return m;

bad:
    snprintf(err, errlen, "%s:%u: malformed map line", path, lineno);
    fclose(f);
    hackmap_free(m);
    return NULL;
}

void hackmap_free(HackMap *m)
{
    if (!m) return;
    for (int i = 0; i < m->nfiles; i++) free(m->files[i]);
    free(m->files);
    for (int i = 0; i < m->nlabels; i++) free(m->labels[i].name);
    for (int i = 0; i < m->nvars; i++) free(m->vars[i].name);
    for (int i = 0; i < m->nfuncs; i++) free(m->funcs[i].name);
    free(m->funcs);
    for (int i = 0; i < m->nlocals; i++) {
        free(m->locals[i].type); free(m->locals[i].name); free(m->locals[i].sym);
    }
    for (int i = 0; i < m->nevents; i++) free(m->events[i].state);
    for (int i = 0; i < m->nglobals; i++) { free(m->globals[i].name); free(m->globals[i].type); }
    for (int i = 0; i < m->nstructs; i++) {
        HackStruct *s = &m->structs[i];
        for (int k = 0; k < s->nmembers; k++) { free(s->members[k].type); free(s->members[k].name); }
        free(s->members); free(s->id); free(s->tag);
    }
    for (int i = 0; i < m->nftypes; i++) { free(m->ftypes[i].name); free(m->ftypes[i].type); }
    for (int i = 0; i < m->nunits; i++) free(m->units[i].path);
    free(m->ftypes); free(m->units);
    free(m->locals); free(m->saves); free(m->events); free(m->globals); free(m->structs);
    free(m->labels);
    free(m->vars);
    free(m->line_file);
    free(m->line_no);
    free(m);
}

bool hackmap_line(const HackMap *m, uint16_t a, const char **file, uint32_t *line)
{
    if (a >= HACK_ROM_WORDS || !m->line_no[a]) return false;
    uint16_t fi = m->line_file[a];
    if (fi >= m->nfiles || !m->files[fi]) return false;
    if (file) *file = m->files[fi];
    if (line) *line = m->line_no[a];
    return true;
}

/* hack-cc renames a static symbol to __hu<10 hex digits>_name.N. Return its
 * name in the source, valid for the next few calls. */
const char *hackmap_c_name(const char *name)
{
    static char bufs[4][128];
    static int next;
    if (strncmp(name, "__hu", 4) || strspn(name + 4, "0123456789abcdef") < 10 ||
        name[14] != '_')
        return name;
    name += 15;
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name) return name;       /* a compiler label */
    char *buf = bufs[next = (next + 1) % 4];
    snprintf(buf, sizeof bufs[0], "%.*s", (int)(dot - name), name);
    return buf;
}

/* does path end in the components of name? */
static bool file_matches(const char *path, const char *name)
{
    size_t np = strlen(path), nn = strlen(name);
    return nn && nn <= np && !strcmp(path + np - nn, name) &&
           (nn == np || strchr("/\\", path[np - nn - 1]));
}

bool hackmap_find_line(const HackMap *m, const char *file, uint32_t *line, uint16_t *rom_addr)
{
    uint32_t best = 0;
    for (uint32_t a = 0; a < HACK_ROM_WORDS; a++) {
        const char *f;
        uint32_t ln;
        if (!hackmap_line(m, (uint16_t)a, &f, &ln) || ln < *line || (best && ln >= best))
            continue;
        if (!file_matches(f, file)) continue;
        best = ln;
        *rom_addr = (uint16_t)a;
    }
    if (!best) return false;
    *line = best;
    return true;
}

const HackSym *hackmap_func(const HackMap *m, uint16_t a)
{
    int lo = 0, hi = m->nfuncs;     /* last function that starts at or before a */
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (m->funcs[mid].addr <= a) lo = mid + 1; else hi = mid;
    }
    return lo ? &m->funcs[lo - 1] : NULL;
}

const char *hackmap_label_at(const HackMap *m, uint16_t a)
{
    for (int i = 0; i < m->nlabels; i++)
        if (m->labels[i].addr == a) return m->labels[i].name;
    return NULL;
}

const char *hackmap_var_at(const HackMap *m, uint16_t a)
{
    for (int i = 0; i < m->nvars; i++)
        if (m->vars[i].addr == a) return m->vars[i].name;
    return NULL;
}

bool hackmap_lookup(const HackMap *m, const char *name, uint16_t *addr, bool *is_label)
{
    for (int i = 0; i < m->nlabels; i++)
        if (!strcmp(m->labels[i].name, name)) {
            *addr = m->labels[i].addr; if (is_label) *is_label = true; return true;
        }
    for (int i = 0; i < m->nvars; i++)
        if (!strcmp(m->vars[i].name, name)) {
            *addr = m->vars[i].addr; if (is_label) *is_label = false; return true;
        }
    return false;
}
