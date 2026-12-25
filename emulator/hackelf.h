/* hackelf.h -- ELF executables with DWARF 4 debug information for the Hack.
 *
 * Both are big-endian, ELF32, and use byte addresses, as the formats expect:
 *   ROM word n    0x000000 + 2n
 *   RAM word n    0x800000 + 2n
 * so that readelf, objdump and addr2line of the host work on the files. The
 * machine number is not registered. Numbers in the program, such as the value of
 * a pointer, still are word addresses.
 *
 * DWARF registers: 0-15 are RAM[0..15], 16 A, 17 D, 18 PC, and 19 is a virtual
 * register, the stack pointer RAM[0] as a byte address. It gives the canonical
 * frame address, which is the stack pointer at function entry (the stack grows
 * upwards). char has 2 bytes; the words of a long are stored low word first.
 * DW_OP_GNU_uninit alone stands for a variable that is not set yet.
 */
#ifndef HACKELF_H
#define HACKELF_H

#include "hackmap.h"

#define EM_HACK       0x4841            /* "HA" */
#define HACKELF_RAM   0x800000u

enum { SHT_NULL, SHT_PROGBITS, SHT_SYMTAB, SHT_STRTAB, SHT_NOBITS = 8 };
enum { SHF_WRITE = 1, SHF_ALLOC = 2, SHF_EXEC = 4, SHF_MERGE = 16, SHF_STRINGS = 32 };
enum { STT_NOTYPE, STT_OBJECT, STT_FUNC, STT_SECTION, STT_FILE };
enum { STB_LOCAL, STB_GLOBAL, STB_WEAK };
enum { SHN_UNDEF = 0, SHN_ABS = 0xFFF1 };

typedef struct {
    const char    *name;
    uint32_t       type, flags, addr, offset, size, link, info, align, entsize;
    const uint8_t *data;                /* NULL for SHT_NOBITS */
} ElfSection;

typedef struct { uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align; } ElfSegment;

typedef struct {
    const char *name;
    uint32_t    value, size;
    int         type, bind;
    uint16_t    shndx;
} ElfSymbol;

typedef struct {
    uint8_t    *image;                  /* the whole file */
    size_t      image_size;
    uint32_t    entry;
    uint16_t    type, machine;
    ElfSection *sections;  int nsections;
    ElfSegment *segments;  int nsegments;
    ElfSymbol  *symbols;   int nsymbols;
} ElfFile;

bool     hackelf_is(const char *path);  /* does it look like an ELF file? */
/* Read and check a Hack ELF file; NULL with a message in err if it is none. */
ElfFile *hackelf_open(const char *path, char *err, size_t errlen);
void     hackelf_close(ElfFile *e);
const ElfSection *hackelf_section(const ElfFile *e, const char *name);

/* The debug information as a map, for hackdbg and the tools. */
HackMap *hackelf_map(const char *path, char *err, size_t errlen);

/* Write a program, with symbols and DWARF if m is not NULL. */
bool hackelf_write(const char *path, const uint16_t *rom, uint32_t n, const HackMap *m,
                   char *err, size_t errlen);

/* Copy a file without its debug sections, and without symbols if strip_all. */
bool hackelf_strip(const ElfFile *e, const char *path, bool strip_all, char *err, size_t errlen);

/* ROM or RAM word address of a byte address; *ram tells which. */
static inline uint32_t hackelf_word(uint32_t addr, bool *ram)
{
    *ram = addr >= HACKELF_RAM;
    return (*ram ? addr - HACKELF_RAM : addr) / 2;
}

#endif
