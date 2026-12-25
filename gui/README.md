# hackgui

The Hack computer in a window (SDL2, C): its screen, and live diagrams of the CPU,
ALU, adder, PC, memory and controller.

![hackgui running Invaders](screenshot.png)

    sudo apt install libsdl2-dev            # macOS: brew install sdl2; Windows: MSYS2
    make && ./hackgui prog.hex

Drop a `.hex`, `.elf` or `.hack` file into the window to flash and start it.

| Keys | |
|---|---|
| Ctrl+1 ... 6 | diagram |
| Ctrl+P, Ctrl+N | pause or run, one instruction (also space while paused) |
| Ctrl+plus, minus | clock; slow it down to watch the wires |
| Ctrl+R, Ctrl+L | reset, load the file again |
| Ctrl+F | screen only |
| Ctrl+K | the keyboard acts as the controller, with combinations |
| Ctrl+C, Ctrl+D | sent to the program as characters 3 and 4 |

In the diagrams a bit is white for 1 and grey for 0, and turns orange the more often it
changes. The gauges show the clock (the yellow mark is the chosen speed), the part of
the instructions that jump and that write to memory, and the stack pointer.
The signals are named after the wires in nand2tetris_verilog's `rtl/`, and the tests compare each of them
with the Verilog simulation.

**Controllers.** Common USB SNES pads are known. For another, open the PAD view,
click a button there and press the one on the pad. hackcc's `toolchain/include/hackpad.h`
describes how all twelve buttons are put into one character.

`./hackgui --shot out.ppm --cycles N [--key CODE] program` draws one picture without
a window. `make test` needs no display.
