#include "chips.h"

#include <string.h>

const char *const signal_wire[SIG_COUNT] = {
#define S(name, width, wire) wire,
    SIGNALS(S)
#undef S
};
const int signal_width[SIG_COUNT] = {
#define S(name, width, wire) width,
    SIGNALS(S)
#undef S
};

void chips_eval(const Hack *h, uint16_t v[SIG_COUNT])
{
#define V(name) v[SIG_##name]
#define SET(name, value) (V(name) = (uint16_t)(value))
#define MUX(a, b, sel) ((sel) ? (b) : (a))
    const uint16_t in = h->rom[h->pc & 0x7FFF], a = h->a, d = h->d;
    const int c_instr = in >> 15;
#define BIT(n) (in >> (n) & 1)
    SET(PC, h->pc);
    SET(INSTRUCTION, in);
    SET(A_OUT, a);
    SET(D_OUT, d);

    /* memory */
    SET(RAM_OUT, h->ram[a & 0x3FFF]);
    SET(SCREEN_OUT, h->ram[HACK_SCREEN + (a & 0x1FFF)]);
    SET(KBD_OUT, h->ram[HACK_KBD]);
    SET(IN_M, !(a & 0x4000) ? V(RAM_OUT) : !(a & 0x2000) ? V(SCREEN_OUT) : V(KBD_OUT));
    SET(WRITE_M, c_instr & BIT(3));
    SET(RAM_LOAD, V(WRITE_M) && !(a & 0x4000));
    SET(OTHER_LOAD, V(WRITE_M) && (a & 0x4000));
    SET(SCREEN_LOAD, V(OTHER_LOAD) && !(a & 0x2000));

    /* ALU */
    SET(ALU_Y, MUX(a, V(IN_M), BIT(12)));
    SET(ZX, BIT(11)); SET(NX, BIT(10)); SET(ZY, BIT(9));
    SET(NY, BIT(8));  SET(F, BIT(7));   SET(NO, BIT(6));
    SET(ZEROED_X, MUX(d, 0, V(ZX)));
    SET(NEGATED_X, ~V(ZEROED_X));
    SET(ARBITRATED_X, MUX(V(ZEROED_X), V(NEGATED_X), V(NX)));
    SET(ZEROED_Y, MUX(V(ALU_Y), 0, V(ZY)));
    SET(NEGATED_Y, ~V(ZEROED_Y));
    SET(ARBITRATED_Y, MUX(V(ZEROED_Y), V(NEGATED_Y), V(NY)));
    const uint32_t x = V(ARBITRATED_X), y = V(ARBITRATED_Y), sum = x + y;
    SET(X_ADDED_Y, sum);
    SET(CARRY, (x ^ y ^ sum) >> 1);             /* carry out of each bit */
    SET(X_AND_Y, x & y);
    SET(FUNCTION_OUT, MUX(V(X_AND_Y), V(X_ADDED_Y), V(F)));
    SET(NEGATED_OUT, ~V(FUNCTION_OUT));
    SET(ALU_OUT, MUX(V(FUNCTION_OUT), V(NEGATED_OUT), V(NO)));
    SET(LOWER_ANY, (V(ALU_OUT) & 0xFF) != 0);
    SET(UPPER_ANY, (V(ALU_OUT) >> 8) != 0);
    SET(ANY_SET, V(LOWER_ANY) | V(UPPER_ANY));
    SET(ZR, !V(ANY_SET));
    SET(NG, V(ALU_OUT) >> 15);

    /* registers */
    SET(A_IN, MUX(in, V(ALU_OUT), c_instr));
    SET(IS_A_INSTR, !c_instr);
    SET(LOAD_A, V(IS_A_INSTR) | BIT(5));
    SET(LOAD_D, c_instr & BIT(4));

    /* jump */
    SET(ZR_OR_NG, V(ZR) | V(NG));
    SET(POS, !V(ZR_OR_NG));
    SET(JLT, BIT(2) & V(NG));
    SET(JEQ, BIT(1) & V(ZR));
    SET(JGT, BIT(0) & V(POS));
    SET(JLE, V(JLT) | V(JEQ));
    SET(JUMP_COND, V(JLE) | V(JGT));
    SET(JUMP, c_instr & V(JUMP_COND));
    SET(INCREMENTED, h->pc + 1);
    SET(AFTER_INC, V(INCREMENTED));
    SET(AFTER_LOAD, MUX(V(AFTER_INC), a, V(JUMP)));
    SET(NEXT, V(AFTER_LOAD));
}

void chips_reset(Chips *c, const Hack *h)
{
    memset(c, 0, sizeof *c);
    chips_eval(h, c->last);
    chips_sample(c, h);
    chips_frame(c);
}

void chips_sample(Chips *c, const Hack *h)
{
    uint16_t now[SIG_COUNT];
    chips_eval(h, now);
    for (int s = 0; s < SIG_COUNT; s++) {
        uint16_t changed = now[s] ^ c->last[s];
        for (int b = 0; b < signal_width[s]; b++) {
            c->ones[s][b] += now[s] >> b & 1;
            c->toggles[s][b] += changed >> b & 1;
        }
    }
    memcpy(c->last, now, sizeof now);
    c->n++;
}

void chips_frame(Chips *c)
{
    if (!c->n) return;
    memcpy(c->value, c->last, sizeof c->value);
    for (int s = 0; s < SIG_COUNT; s++)
        for (int b = 0; b < 16; b++) {
            c->high[s][b] = (float)c->ones[s][b] / (float)c->n;
            c->change[s][b] = (float)c->toggles[s][b] / (float)c->n;
        }
    c->samples = c->n;
    memset(c->ones, 0, sizeof c->ones);
    memset(c->toggles, 0, sizeof c->toggles);
    c->n = 0;
}
