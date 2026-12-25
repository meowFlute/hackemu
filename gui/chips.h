/* chips.h -- the value of every wire that the diagrams show.
 *
 * Each signal has the name of the wire in rtl/, so the test bench in tests/ can
 * compare them with a simulation of the Verilog.
 */
#ifndef CHIPS_H
#define CHIPS_H

#include "hack.h"

/*      name           width  wire, seen from the module computer */
#define SIGNALS(S) \
    S(PC,              15, "pc") \
    S(INSTRUCTION,     16, "instruction") \
    S(IN_M,            16, "mem_out") \
    S(A_IN,            16, "cpu0.a_in") \
    S(A_OUT,           16, "cpu0.a_out") \
    S(D_OUT,           16, "cpu0.d_out") \
    S(ALU_Y,           16, "cpu0.alu_y") \
    S(ALU_OUT,         16, "cpu0.alu_out") \
    S(IS_A_INSTR,       1, "cpu0.is_a_instr") \
    S(LOAD_A,           1, "cpu0.load_a") \
    S(LOAD_D,           1, "cpu0.load_d") \
    S(WRITE_M,          1, "write_m") \
    S(ZR,               1, "cpu0.zr") \
    S(NG,               1, "cpu0.ng") \
    S(ZR_OR_NG,         1, "cpu0.zr_or_ng") \
    S(POS,              1, "cpu0.pos") \
    S(JLT,              1, "cpu0.jlt") \
    S(JEQ,              1, "cpu0.jeq") \
    S(JGT,              1, "cpu0.jgt") \
    S(JLE,              1, "cpu0.jle") \
    S(JUMP_COND,        1, "cpu0.jump_cond") \
    S(JUMP,             1, "cpu0.jump") \
    S(ZX,               1, "cpu0.alu0.zx") \
    S(NX,               1, "cpu0.alu0.nx") \
    S(ZY,               1, "cpu0.alu0.zy") \
    S(NY,               1, "cpu0.alu0.ny") \
    S(F,                1, "cpu0.alu0.f") \
    S(NO,               1, "cpu0.alu0.no") \
    S(ZEROED_X,        16, "cpu0.alu0.zeroed_x") \
    S(NEGATED_X,       16, "cpu0.alu0.negated_x") \
    S(ARBITRATED_X,    16, "cpu0.alu0.arbitrated_x") \
    S(ZEROED_Y,        16, "cpu0.alu0.zeroed_y") \
    S(NEGATED_Y,       16, "cpu0.alu0.negated_y") \
    S(ARBITRATED_Y,    16, "cpu0.alu0.arbitrated_y") \
    S(X_ADDED_Y,       16, "cpu0.alu0.x_added_y") \
    S(X_AND_Y,         16, "cpu0.alu0.x_and_y") \
    S(CARRY,           16, "cpu0.alu0.add_xy.c") \
    S(FUNCTION_OUT,    16, "cpu0.alu0.function_out") \
    S(NEGATED_OUT,     16, "cpu0.alu0.negated_out") \
    S(LOWER_ANY,        1, "cpu0.alu0.lower_any") \
    S(UPPER_ANY,        1, "cpu0.alu0.upper_any") \
    S(ANY_SET,          1, "cpu0.alu0.any_set") \
    S(INCREMENTED,     16, "cpu0.pc0.incremented") \
    S(AFTER_INC,       16, "cpu0.pc0.after_inc") \
    S(AFTER_LOAD,      16, "cpu0.pc0.after_load") \
    S(NEXT,            16, "cpu0.pc0.next") \
    S(RAM_LOAD,         1, "mem.ram_load") \
    S(OTHER_LOAD,       1, "mem.other_load") \
    S(SCREEN_LOAD,      1, "mem.screen_load") \
    S(RAM_OUT,         16, "mem.ram_out") \
    S(SCREEN_OUT,      16, "mem.screen_out") \
    S(KBD_OUT,         16, "mem.kbd_out")

typedef enum {
#define S(name, width, wire) SIG_##name,
    SIGNALS(S)
#undef S
    SIG_COUNT
} SignalId;

extern const char *const signal_wire[SIG_COUNT];
extern const int         signal_width[SIG_COUNT];

/* The wires during the instruction at PC, before the clock edge that ends it. */
void chips_eval(const Hack *h, uint16_t v[SIG_COUNT]);

/* What the diagrams show: one instruction, or the average of a number of them. */
typedef struct {
    uint16_t value[SIG_COUNT];
    float    high[SIG_COUNT][16];       /* part of the time that a bit is 1       */
    float    change[SIG_COUNT][16];     /* part of the clock cycles in which it changes */
    int      samples;
    /* sums of the frame that is being sampled */
    uint16_t last[SIG_COUNT];
    unsigned ones[SIG_COUNT][16], toggles[SIG_COUNT][16];
    int      n;
} Chips;

void chips_sample(Chips *c, const Hack *h);     /* the instruction that is next */
void chips_frame(Chips *c);                     /* average the samples; none: keep the picture */
/* Forget the last instruction, so the next does not count as a change. */
void chips_reset(Chips *c, const Hack *h);

#endif
