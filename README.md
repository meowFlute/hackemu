# hackemu

Emulators for the Hack computer of [nand2tetris](https://www.nand2tetris.org/), in C.

| | |
|---|---|
| `emulator/hackemu` | on the command line: runs, traces, dumps memory and the screen |
| `emulator/hackdbg` | debugger in the terminal (ncurses), for assembly and C, with GDB's commands; see [emulator/README.md](emulator/README.md) |
| `gui/hackgui` | in a window (SDL2): screen, live chip diagrams, game controllers; see [gui/README.md](gui/README.md) |

They read ELF, Intel HEX, `.hack` and `.bin` files.

![hackgui](gui/screenshot.png)

## Packages

[Releases](https://github.com/meowFlute/hackemu/releases) have them built:

- **Linux** (Debian 12, Ubuntu 22.04 or newer; amd64, arm64): `sudo apt install ./hackemu_*.deb`
- **macOS** (Apple silicon): unpack the `.tar.gz`. The programs are not signed: first run
  `xattr -dr com.apple.quarantine` on the directory.
- **Windows** (x64): unpack the `.zip`. They are not signed here either, so Windows may
  ask before it runs them.

SDL2 and ncurses need not be installed.

## Building

    sudo apt install libncurses-dev libsdl2-dev
    make
    emulator/hackemu -d 0:15 prog.hack
    emulator/hackdbg prog.elf
    gui/hackgui prog.hex

To work on them, see [AGENTS.md](AGENTS.md). `make test` needs the assembler and compiler from
[hackcc](https://github.com/meowFlute/hackcc), in `../hackcc` or where `HACKCC` says.
The tests that compare the diagrams with the hardware also need the Verilog sources of
[nand2tetris_verilog](https://github.com/meowFlute/nand2tetris_verilog), which
includes this repository.
