/* hackmap.h -- reader for the debug map written by `hackasm.py asm -g`.
 *
 *   # hackmap 1
 *   file <idx> <path, relative to the map file>
 *   line <rom addr> <file idx> <source line>
 *   func <name> <rom addr>            (compiled programs only)
 *   label <name> <rom addr>
 *   var <name> <ram addr>
 *
 * and for the variables of C programs, where a function is given by its address:
 *
 *   unit <rom addr> <path>          code and data of a C file from here on; -: none
 *   ftype <func> <type>              what a function returns
 *   lvar <func> <n> <type> <name> [<symbol>]   variable n of a function; symbol: static
 *   save <func> <cell> <offset>                RAM[cell] is saved there while that is
 *                                              below the current stack depth
 *   sp <rom addr> <depth>                      words on the stack since function entry
 *   lv <rom addr> <n> <state>                  where variable n is from here on
 *   gvar <symbol> <type>                       static data
 *   struct <id> <size> s|u <tag>
 *   member <id> <offset> <type> <bits> <bit offset> <name>
 *
 * sp and lv hold until the next such record or the end of the function.
 * Offsets are relative to SP at function entry. Types: c C i I l L q Q f d v as
 * char, unsigned char, int, unsigned, long, unsigned long, long long, unsigned long long,
 * float, double and void;
 * *T pointer, [n]T array, {id} struct or union, F function. States:
 *   s<offset>       on the stack
 *   r<w>[,<w>]      its words, low one first: <n> in RAM[n], s<offset> on the stack
 *   c<v>[,<v>...]   nowhere, but it has this value
 *   g               static: at its symbol
 *   u  o  -         not set yet; optimized out; not in scope
 */
#ifndef HACKMAP_H
#define HACKMAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct { char *name; uint16_t addr; } HackSym;

typedef struct { uint16_t func; int index; char *type, *name, *sym; } HackLocal;
typedef struct { uint16_t func; int cell, offset; } HackSave;
typedef struct { uint16_t addr; int var, depth; char *state; } HackEvent;   /* var -1: sp */
/* unit: index of the C file it is from, or -1 */
typedef struct { char *name, *type; int unit; } HackGlobal;
typedef struct { uint16_t addr; char *path; } HackUnit;             /* path NULL: none */
typedef struct { int offset, bits, bitoff; char *type, *name; } HackMember;
typedef struct { char *id, *tag; int size, unit; bool is_union; HackMember *members; int nmembers; } HackStruct;

typedef struct HackMap {
    char    **files;          /* paths already resolved against the map's directory */
    int       nfiles;
    uint16_t *line_file;      /* [rom addr] -> file index                           */
    uint32_t *line_no;        /* [rom addr] -> 1-based source line, 0 = none        */
    HackSym  *labels;  int nlabels;
    HackSym  *vars;    int nvars;
    HackSym  *funcs;   int nfuncs;    /* in address order                          */
    HackLocal  *locals;  int nlocals;
    HackSave   *saves;   int nsaves;
    HackEvent  *events;  int nevents;   /* in address order */
    HackGlobal *globals; int nglobals;
    HackStruct *structs; int nstructs;
    HackUnit   *units;   int nunits;    /* in address order */
    HackGlobal *ftypes;  int nftypes;   /* return types of functions */
} HackMap;

/* Also loads the debug information of an ELF file. */
HackMap *hackmap_load(const char *path, char *err, size_t errlen);
/* path without its directories, which / or \ may separate */
const char *hackmap_file_name(const char *path);
void     hackmap_free(HackMap *m);
/* For building a map: an empty one; a zeroed element appended to one of its
 * arrays (NULL: out of memory), as in hackmap_push(&m->saves, &m->nsaves, size). */
HackMap *hackmap_new(void);
void    *hackmap_push(void *array, int *count, size_t size);
void     hackmap_sort(HackMap *m);

/* source location of a ROM address */
bool        hackmap_line(const HackMap *m, uint16_t rom_addr, const char **file, uint32_t *line);
/* First ROM address of a source line, or of the next line that has code; *line
 * is updated. The file matches by its last path components. */
bool        hackmap_find_line(const HackMap *m, const char *file, uint32_t *line, uint16_t *rom_addr);
/* function containing a ROM address, or NULL */
const HackSym *hackmap_func(const HackMap *m, uint16_t rom_addr);
/* first label / variable at an address, or NULL */
const char *hackmap_label_at(const HackMap *m, uint16_t rom_addr);
const char *hackmap_var_at(const HackMap *m, uint16_t ram_addr);
/* The name a symbol has in the C source.  Static symbols are renamed by hack-cc;
 * the result is valid for the next few calls. */
const char *hackmap_c_name(const char *symbol);
/* look a user symbol up by name; *is_label tells which table it came from */
bool        hackmap_lookup(const HackMap *m, const char *name, uint16_t *addr, bool *is_label);

#endif
