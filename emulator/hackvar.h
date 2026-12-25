/* hackvar.h -- call frames and C variables of a compiled program.
 *
 * Works on the variable records of the debug map (see hackmap.h).
 */
#ifndef HACKVAR_H
#define HACKVAR_H

#include "hack.h"
#include "hackmap.h"

/* A function that is running or waiting for a call to return. */
typedef struct {
    uint16_t       pc;          /* next instruction in this function           */
    uint16_t       entry;       /* SP when it was entered, above the return address */
    const HackSym *func;
    uint16_t       cell[16];    /* where the function's RAM[0..15] now are     */
} HackFrame;

bool hackframe_top(const HackMap *m, const Hack *h, HackFrame *f);
bool hackframe_caller(const HackMap *m, const Hack *h, const HackFrame *f, HackFrame *caller);

typedef enum {
    HV_MEMORY,                  /* in RAM: a stack slot, static data or register cells */
    HV_CONST,                   /* known value without storage                 */
    HV_UNSET,                   /* nothing assigned yet                        */
    HV_GONE                     /* optimized out                               */
} HackVarKind;

typedef struct {
    HackVarKind kind;
    char        type[128];
    uint16_t    addr[4];        /* of each word; aggregates: only addr[0]      */
    uint16_t    word[4];        /* HV_CONST                                    */
    int         bits, bitoff;   /* bit-field, if bits != 0                     */
} HackValue;

/* The n-th variable of the function; false after the last.  *visible: in scope. */
bool hackvar_local(const HackMap *m, const Hack *h, const HackFrame *f, int n,
                   const char **name, HackValue *v, bool *visible);
/* Evaluate name, *e, &e, e[i], e.m, e->m and combinations.  f may be NULL. */
bool hackvar_eval(const HackMap *m, const Hack *h, const HackFrame *f, const char *expr,
                  HackValue *v, char *err, size_t errlen);
void hackvar_format(const HackMap *m, const Hack *h, const HackValue *v, bool hex,
                    char *buf, size_t len);
/* Size of a type in words. */
int  hackvar_size(const HackMap *m, const char *type);

#endif
