# hackemu — notes for agents

Emulators and a debugger for the Hack computer of nand2tetris, in **C** (C11; the owner's
preference, also for new work here). Tests are in Python.

| | |
|---|---|
| `emulator/hack.c`, `.h` | the machine: `Hack`, `hack_step()`, `hack_run()`, `hack_load_file()`, breakpoints. No I/O, no UI; everything else uses it |
| `emulator/hackmap.c` | debug information from `.hack.map`; **the format is described in `hackmap.h`** |
| `emulator/hackelf.c` | the same from and to ELF/DWARF 4; conventions in `hackelf.h` |
| `emulator/hackvar.c` | call frames, C variables, expressions |
| `emulator/hackemu.c` | command line emulator |
| `emulator/hackdbg.c` | debugger in the terminal (ncurses); [manual](emulator/README.md) |
| `gui/main.c` | hackgui: window, events, clock (SDL2); [manual](gui/README.md) |
| `gui/chips.c`, `.h` | the value of every wire in the diagrams, by its name in the Verilog |
| `packaging/` | `build.sh` makes the package for the system it runs on, `check.py` tries one. `windows.h` has what Windows lacks of POSIX; keep that out of the sources |
| `.github/workflows/` | `packages.yml`: tests and packages after every push; `release.yml`: see below |
| `gui/diagrams.c`, `gfx.c`, `pad.c` | the drawings, primitives and font, controllers |

Needs, for the tests, [hackcc](https://github.com/meowFlute/hackcc) in `../hackcc` or where
`HACKCC` says. All repositories are submodules of nand2tetris_verilog, side by side; its
`rtl/` (or `HACK_RTL`) is what the GUI tests compare the diagrams with, else that test is
skipped.

```sh
make                                   # libncurses-dev, libsdl2-dev
make test                              # about a minute
make -C emulator test TESTFLAGS='-k step'      # only some
HACKEMU_FUZZ=5000 make -C emulator test        # more random programs
emulator/hackemu -t -n 50 prog.hack    # trace; -d A:B memory, -b LABEL, -k KEY, -p screen.pbm
gui/hackgui --shot out.ppm --cycles 3000000 prog.hex   # look at the GUI without a display
```

Exit codes of hackemu: 0 halted, 1 usage, 2 cycle limit (`-n`, 1,000,000 unless given),
3 breakpoint, 4 end of program, 5 bad instruction, 6 bad address.

## Behaviour to keep

- As in the hardware, `M` and the target of a jump use A as it was *before* the
  instruction (`AM=M+1`). Jumps compare the ALU's output as signed. The keyboard word
  is read-only.
- A program has halted when it jumps to itself, or to an `@X` just before that names it.
- `hackdbg` runs in chunks of 10,000 instructions while continuing, so that the screen
  stays live and Ctrl+C works. Everything is in one terminal; panes disappear when it is
  narrow.
- Look: hackgui is flat, 8-bit, on black, after AngeTheGreat's Engine Simulator. Colours
  are in `ui.h`. The default clock is 10 MHz; HackOS and Invaders rely on it.

## Tests

- `emulator/tests/test_emu.py`: programs, every computation and jump, loader, maps, and random
  programs against a model in Python.
- `emulator/tests/test_hackdbg.py`: hackdbg in a pseudo terminal with C programs at every
  optimization level, from `.hack` and ELF files. It needs hackcc to be right, too:
  `hackcc/toolchain/tests/fuzz/locals.py` tests variables much more thoroughly.
- `gui/tests/test_gui.py`: wires against Icarus Verilog, and pictures without a display.
  After changing a diagram, look at one (`--shot`).

## Releases

As in hackcc:

1. Write the new number in `VERSION` and push. `packages.yml` tests and packages it.
2. On GitHub: Actions, *release*, *Run workflow*. It makes a draft release of the packages
   of that run, without building again. It refuses a commit that has not passed.
3. Edit the draft and publish it. Only then does GitHub make the tag, `v` and the number.

`release.yml` is the same file in both repositories.

## Rules

- `hackelf`, `hackmap` and `hackvar` (`.c`, `.h`) are identical to those in hackcc's
  `binutils/lib/`. Change both. `hack.c` differs: hackcc has only the part that loads
  and disassembles.
- `gui/vendor/` may hold SDL2 headers for a machine without its development package. It
  is ignored by git.
- Single branch, `main`. After pushing here, nand2tetris_verilog needs a commit with the
  new revision (`make update` there).

## Ideas, in the order the owner listed them

1. Reverse stepping in hackdbg: a log of undo records (`HackWrite` has the old value).
2. Drive the Verilog CPU from the same debugger.
