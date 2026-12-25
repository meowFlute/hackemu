# hackemu and hackdbg

## hackemu

Runs a program (`.elf`, `.hex`, `.hack` or `.bin`) until it halts, then prints what was asked for.

    ./hackemu prog.elf                      # up to 1,000,000 instructions; -n for more
    ./hackemu -t -n 50 prog.hack            # trace
    ./hackemu -r R0=3 -r R1=4 -d R2 Mult.hack       # set RAM, print RAM
    ./hackemu -b LOOP -d 0:15 prog.hack     # stop at a label
    ./hackemu -k 65 -p screen.pbm Fill.hack # hold a key, save the screen

`--help` lists the options. It exits with 0 halted, 1 usage, 2 instruction limit, 3 breakpoint,
4 end of the program, 5 bad instruction, 6 bad address.

## hackdbg

A debugger in the terminal with GDB's commands. For source lines and variables give it an
`.elf` file, or a `.hack` file with its `.hack.map` beside it (or `-m FILE`).

| Command | |
|---|---|
| `s [N]`, `n [N]` | N source lines; `n` steps over calls |
| `si [N]` | N instructions |
| `fin` | until the C function returns |
| `c` | continue; keys go to the program, Ctrl+C stops |
| `r` | reset the CPU |
| `b [WHERE]`, `del WHERE` | breakpoint: ROM address, label or function, `file:line`, `:line` |
| `watch [WHERE]`, `unwatch WHERE` | stop when a word of RAM changes |
| `p[/x] EXPR` | a C expression: `p a[i]`, `p *q->next` |
| `locals [on\|off]` | local variables; as a pane |
| `bt`, `up`, `down`, `frame N` | callers |
| `set WHAT=VALUE` | A, D, PC, a word of RAM or a C variable |
| `x[/N] ADDRESS`, `ram [ADDRESS]` | RAM |
| `scr [on\|off\|zoom\|auto]`, `src` | the screen, in braille; the source |
| `key K` | hold a key: character, code or `off` |
| Enter | the last command again |
| PgUp, PgDn | scroll the output |

Optimized C code can be debugged. A variable that is nowhere at the moment is shown as
`<optimized out>`.
