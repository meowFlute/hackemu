/* Print every wire of the diagrams for N clock cycles, or, without a program, a
 * Verilog test bench that prints the same.  Used by test_gui.py. */
#include "chips.h"

#include <stdio.h>
#include <stdlib.h>

static void bench(void)
{
    printf("`timescale 1ns/1ps\nmodule wires;\n"
           "  reg clk = 0, reset = 1; reg [15:0] key = 16'd%d; integer i, n;\n"
           "  computer dut (.clk(clk), .reset(reset), .key(key));\n"
           "  always #5 clk = ~clk;\n"
           "  event clear; genvar b;\n"
           "  generate for (b = 0; b < 16; b = b + 1) begin : regs\n"
           "    always @(clear) begin\n"
           "      dut.cpu0.reg_a.bit_registers[b].single_bit.internal_dff.out = 0;\n"
           "      dut.cpu0.reg_d.bit_registers[b].single_bit.internal_dff.out = 0;\n"
           "    end\n  end endgenerate\n"
           "  initial begin\n    if (!$value$plusargs(\"cycles=%%d\", n)) n = 10;\n"
           "    repeat (2) @(posedge clk);\n    #1 reset = 0; -> clear;\n"
           "    for (i = 0; i < 16384; i = i + 1) dut.mem.ram.mem[i] = 0;\n"
           "    for (i = 0; i < 4096; i = i + 1) begin dut.mem.scr.ram_lo.mem[i] = 0; dut.mem.scr.ram_hi.mem[i] = 0; end\n"
           "    repeat (n) begin\n      #1;\n", 65);
    for (int s = 0; s < SIG_COUNT; s++) printf("      $write(\"%%h \", {16'b0 | dut.%s});\n", signal_wire[s]);
    printf("      $write(\"\\n\");\n      @(posedge clk); #1;\n    end\n    $finish;\n  end\nendmodule\n");
}

int main(int argc, char **argv)
{
    char err[600];
    if (argc < 3) { bench(); return 0; }
    Hack *h = hack_new(NULL);
    if (!h || hack_load_file(h, argv[1], err, sizeof err) < 0) return 1;
    hack_set_key(h, 65);
    for (int i = atoi(argv[2]); i > 0; i--) {
        uint16_t v[SIG_COUNT];
        chips_eval(h, v);
        for (int s = 0; s < SIG_COUNT; s++) printf("%04x ", v[s]);
        printf("\n");
        if (hack_step(h) > HACK_STOP_HALT) return 2;
    }
    return 0;
}
