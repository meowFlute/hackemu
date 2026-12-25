#!/usr/bin/env python3
"""Source-level debugging: hackdbg driven through a pseudo terminal."""
import fcntl
import functools
import os
import pty
import re
import select
import signal
import struct
import subprocess
import tempfile
import termios
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HACKCC = Path(os.environ.get("HACKCC") or ROOT.parent / "hackcc")
HACK_CC = HACKCC / "scripts" / "hack-cc"
HACKASM = HACKCC / "scripts" / "hackasm.py"
HACKDBG = ROOT / "emulator" / "hackdbg"

HEADER = """\
static int twice(int x)
{
\treturn x + x;
}
"""
PROGRAM = """\
#include "twice.h"
int g;

static int square(int x)
{
\treturn x * x;
}

int fact(int n)
{
\tif (n < 2)
\t\treturn 1;
\treturn n * fact(n - 1);
}

void spin(void)
{
\tfor (;;)
\t\tg++;
}

int main(void)
{
\tint (*f)(int) = square;
\tdouble d = 1.5;

\tg = square(3);
\tg += fact(4);
\tif (g > 100)
\t\tg = 0;
\telse
\t\tg = twice(g);
\td = d * d;
\tg = f(2)
\t    + (int)d;
\tspin();
\treturn 0;
}
"""


def line_of(text, source=PROGRAM):
    lines = [i for i, line in enumerate(source.splitlines(), 1)
             if text in line]
    assert len(lines) == 1, text
    return lines[0]


class Screen:
    """The part of a VT100 that ncurses uses."""
    TOKEN = re.compile(r"\x1b\[([?0-9;]*)([A-Za-z])|\x1b[()][A-Z0-9]|\x1b."
                       r"|[\x00-\x1f]|[^\x00-\x1f\x1b]", re.S)

    def __init__(self, rows, cols):
        self.rows, self.cols = rows, cols
        self.cells = [[" "] * cols for _ in range(rows)]
        self.y = self.x = 0
        self.top, self.bottom = 0, rows - 1
        self.saved = 0, 0
        self.pending = ""

    def feed(self, text):
        text = self.pending + text
        self.pending = ""
        cut = re.search(r"\x1b(\[[?0-9;]*|[()])?$", text)
        if cut:
            text, self.pending = text[:cut.start()], cut.group()
        for match in self.TOKEN.finditer(text):
            token, kind = match.group(), match.group(2)
            if kind:
                self.control(kind, [int(n) if n.isdigit() else 0
                                    for n in match.group(1).split(";")])
            elif token == "\r":
                self.x = 0
            elif token == "\n":
                self.scroll(1)
            elif token == "\x1bM":
                self.scroll(-1)
            elif token == "\x1b7":
                self.saved = self.y, self.x
            elif token == "\x1b8":
                self.y, self.x = self.saved
            elif token == "\b":
                self.x = max(min(self.x, self.cols - 1) - 1, 0)
            elif token == "\t":
                self.x = min(self.x // 8 * 8 + 8, self.cols - 1)
            elif token >= " ":
                if self.x == self.cols:     # the wrap is delayed
                    self.x = 0
                    self.scroll(1)
                self.cells[self.y][self.x] = token
                self.x += 1

    def scroll(self, step):
        """Move down or up a line; at the edge, scroll the region."""
        if self.y != (self.bottom if step > 0 else self.top):
            self.y = min(max(self.y + step, 0), self.rows - 1)
            return
        old, new = ((self.top, self.bottom) if step > 0 else
                    (self.bottom, self.top))
        del self.cells[old]
        self.cells.insert(new, [" "] * self.cols)

    def control(self, kind, args):
        n = max(args[0], 1)
        self.x = min(self.x, self.cols - 1)
        if kind == "H":
            self.y = min(n, self.rows) - 1
            self.x = max(args[1] if len(args) > 1 else 1, 1) - 1
        elif kind == "A":
            self.y = max(self.y - n, 0)
        elif kind == "B":
            self.y = min(self.y + n, self.rows - 1)
        elif kind == "C":
            self.x = min(self.x + n, self.cols - 1)
        elif kind == "D":
            self.x = max(self.x - n, 0)
        elif kind == "r":
            self.top = n - 1
            self.bottom = (args[1:] or [0])[0] or self.rows
            self.bottom -= 1
            self.y = self.x = 0
        elif kind == "K":
            start, end = [(self.x, self.cols), (0, self.x + 1),
                          (0, self.cols)][args[0]]
            for x in range(start, min(end, self.cols)):
                self.cells[self.y][x] = " "
        elif kind == "J":
            if args[0] == 0:
                self.control("K", [0])
            for y in range(0 if args[0] else self.y + 1, self.rows):
                self.cells[y] = [" "] * self.cols

    def text(self):
        return "\n".join("".join(row).rstrip() for row in self.cells)


class Debugger:
    def __init__(self, rom, rows=40, cols=150):
        self.screen = Screen(rows, cols)
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            time.sleep(0.1)     # until the size is set
            os.environ.update(TERM="vt100", LC_ALL="C.UTF-8")
            for name in ("LINES", "COLUMNS"):
                os.environ.pop(name, None)
            os.execv(HACKDBG, [str(HACKDBG), str(rom)])
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ,
                    struct.pack("HHHH", rows, cols, 0, 0))
        self.wait(lambda: "(hack)" in self.screen.text())

    def pump(self, timeout):
        if not select.select([self.fd], [], [], timeout)[0]:
            return False
        try:
            data = os.read(self.fd, 65536)
        except OSError:
            data = b""
        self.screen.feed(data.decode("utf-8", "replace"))
        return bool(data)

    def wait(self, condition, timeout=10, settle=True):
        """Until the condition holds and, with settle, output has stopped."""
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if self.pump(0.05) and settle:
                continue
            if condition():
                return
        raise AssertionError("timeout; screen:\n" + self.screen.text())

    def send(self, text):
        os.write(self.fd, text.encode())

    def command(self, text):
        self.send(text + "\n")
        self.wait(lambda: re.search(r"^ \(hack\)$", self.screen.text(), re.M))
        return self.screen.text()

    def line(self):
        """The current line of the source pane, or None."""
        match = re.search(r"[ *]>\s*(\d+): ", self.screen.text())
        return int(match.group(1)) if match else None

    def close(self):
        os.kill(self.pid, signal.SIGKILL)
        os.waitpid(self.pid, 0)
        os.close(self.fd)


def every_level(test):
    """Run a test with a debugger for the program at each -O level."""
    @functools.wraps(test)
    def run(self):
        for level, rom in self.roms.items():
            with self.subTest(level=level):
                test(self, self.debug(rom))
    return run


VARIABLES = """struct node { int v; char *name; struct node *next;
\tunsigned lo : 3, hi : 5; };
int total;
static int sum(int *a, int n)
{
\tint i, s = 0;
\tfor (i = 0; i < n; i++)
\t\ts += a[i];
\ttotal = s;
\treturn s;
}
int main(void)
{
\tstatic int calls;
\tint v[3], k = 4;
\tstruct node p;
\tdouble d = 1.5;
\tlong big;
\tv[0] = 1; v[1] = 2; v[2] = k;
\tp.v = 3; p.next = &p; p.name = "bob"; p.lo = 5; p.hi = 9;
\tcalls++;
\tbig = 100000L * v[0];
\ttotal = sum(v, 3);
\tk = 7;
\tbig += total;
\td = d * total;
\t{
\t\tint k = total + 1;
\t\ttotal = k * 2;
\t}
\treturn (int)d + (int)big + sum(&p.v, 1) + calls;
}
"""


class HackdbgTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        subprocess.run(["make", "-s", "-C", str(ROOT / "emulator"),
                        "hackdbg"], check=True)
        cls.scratch = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.scratch.cleanup)
        work = Path(cls.scratch.name)
        source = work / "my prog.c"
        source.write_text(PROGRAM)
        (work / "twice.h").write_text(HEADER)
        cls.roms = {}
        for level in ("-O0", "-O1", "-O2", "-Os"):
            cls.roms[level] = work / f"prog{level}.hack"
            subprocess.run([str(HACK_CC), level, "-I", str(work), str(source),
                            "-o", str(cls.roms[level])], check=True)

        (work / "vars.c").write_text(VARIABLES)
        cls.vars = {}
        for level in ("-O0", "-O1", "-O2", "-Os"):
            cls.vars[level] = work / f"vars{level}.hack"
            subprocess.run([str(HACK_CC), level, str(work / "vars.c"),
                            "-o", str(cls.vars[level])], check=True)

    def variables(self, at, **size):
        """Debuggers stopped at a line of VARIABLES, at each level."""
        for level, rom in self.vars.items():
            dbg = self.debug(rom, **{"rows": 54, **size})
            dbg.command(at if at.startswith("b ") else
                        f"b :{line_of(at, VARIABLES)}")
            dbg.command("c")
            yield level, dbg

    def test_elf_file(self):
        objcopy = HACKCC / "binutils" / "hack-objcopy"
        subprocess.run(["make", "-s", "-C", str(objcopy.parent)], check=True)
        for level, rom in self.vars.items():
            with self.subTest(level=level):
                elf = rom.with_suffix(".elf")
                subprocess.run([str(objcopy), str(rom), str(elf)], check=True)
                dbg = self.debug(elf, rows=54)
                dbg.command("b sum")
                dbg.command("c")
                call = line_of("total = sum(v, 3)", VARIABLES)
                self.assertRegex(dbg.command("bt"), rf"#1 main at vars.c:{call} ")
                self.assertIn("v = {1, 2, 4}", dbg.command("up"))
                self.assertIn("111 'o'", dbg.command("p p.next->name[1]"))
                self.assertIn(" calls = 1", dbg.command("p calls"))
                dbg.command("fin")
                self.assertEqual(dbg.line(), call)

    def assertAtStart(self, dbg, function):
        """At the `{`, or at the first statement: the `{` may need no code."""
        self.assertIn(dbg.line() - line_of(function), (1, 2))

    def debug(self, rom, **size):
        debugger = Debugger(rom, **size)
        self.addCleanup(debugger.close)
        return debugger

    @every_level
    def test_next_follows_main_and_skips_calls(self, dbg):
        dbg.command("b main")
        dbg.command("c")
        self.assertIn("my prog.c  main", dbg.screen.text())
        last = line_of("\tspin();")
        visited = [dbg.line()]
        while visited[-1] != last and len(visited) < 20:
            dbg.command("n")
            visited.append(dbg.line())
        # -O2 may drop lines, but never enters a function
        self.assertEqual(visited, sorted(visited))
        self.assertGreater(visited[0], line_of("int main"))
        for text in ("g = square(3)", "g += fact(4)", "if (g > 100)",
                     "g = twice(g)", "g = f(2)", "\tspin();"):
            self.assertIn(line_of(text), visited)
        self.assertNotIn(line_of("\t\tg = 0;"), visited)

    @every_level
    def test_first_step_runs_to_main(self, dbg):
        self.assertIsNone(dbg.line())
        dbg.command("s")
        self.assertEqual(dbg.line(), line_of("int main") + 1)

    @every_level
    def test_step_into_and_finish(self, dbg):
        dbg.command(f"b :{line_of('g = square(3)')}")
        dbg.command("c")
        dbg.command("s")
        self.assertAtStart(dbg, "static int square")
        self.assertIn("my prog.c  square", dbg.screen.text())
        screen = dbg.command("fin")
        self.assertEqual(dbg.line(), line_of("g = square(3)"))
        self.assertRegex(screen, r"returned to PC=\d+ in main at my prog")
        # through a function pointer
        dbg.command(f"b :{line_of('g = f(2)')}")
        dbg.command("c")
        dbg.command("s")
        self.assertAtStart(dbg, "static int square")
        dbg.command("fin")
        self.assertEqual(dbg.line(), line_of("g = f(2)"))

    @every_level
    def test_recursion(self, dbg):
        line = line_of("return n * fact")
        dbg.command("b fact")
        dbg.command("c")
        dbg.command("del all")
        for _ in range(4):
            dbg.command("n")
            if dbg.line() == line:
                break
        self.assertEqual(dbg.line(), line)
        dbg.command("s")            # fact(3)
        self.assertAtStart(dbg, "int fact")
        dbg.command("fin")
        self.assertEqual(dbg.line(), line)
        dbg.command("fin")
        self.assertEqual(dbg.line(), line_of("g += fact(4)"))

    @every_level
    def test_header_file_and_breakpoint_list(self, dbg):
        screen = dbg.command("b twice.h:3")
        self.assertRegex(screen, r"set at \d+.* in twice at twice.h:3")
        dbg.command("c")
        self.assertEqual(dbg.line(), 3)
        self.assertIn("twice.h  twice", dbg.screen.text())
        self.assertRegex(dbg.screen.text(), r"\*>3:         return x \+ x;")
        self.assertRegex(dbg.command("b"),
                         r"breakpoint at \d+.* in twice at twice.h:3")
        self.assertIn("deleted", dbg.command("del twice.h:3"))
        self.assertIn("no breakpoints", dbg.command("b"))

    @every_level
    def test_static_function_by_name(self, dbg):
        self.assertIn("(square", dbg.command("b square"))
        dbg.command("c")
        self.assertAtStart(dbg, "static int square")

    def test_bad_locations(self):
        dbg = self.debug(self.roms["-O1"])
        self.assertIn("using line", dbg.command("b :3"))
        self.assertIn("no code at or after line 999", dbg.command("b :999"))
        self.assertIn("no code at or after line 1 of 'x.c'",
                      dbg.command("b x.c:1"))
        self.assertIn("cannot resolve 'nowhere'", dbg.command("b nowhere"))

    @every_level
    def test_endless_function_can_be_interrupted(self, dbg):
        dbg.command(f"b :{line_of(chr(9) + 'spin();')}")
        dbg.command("c")
        dbg.send("n\n")
        dbg.wait(lambda: "running..." in
                 dbg.screen.text().rsplit("stopped", 1)[-1], settle=False)
        dbg.send("\x03")
        dbg.wait(lambda: "interrupted" in dbg.screen.text())
        self.assertIn(" in spin at my prog.c", dbg.screen.text())

    def test_narrow_terminal(self):
        dbg = self.debug(self.roms["-O1"], rows=24, cols=100)
        dbg.command("s")
        self.assertEqual(dbg.line(), line_of("int main") + 1)
        dbg.command("src")
        self.assertIsNone(dbg.line())
        self.assertRegex(dbg.command("n"), r"(?m)^ \d+\s+(int|double|g) ")

    def test_print(self):
        for level, dbg in self.variables("\ttotal = sum(v, 3)"):
            for expression, value in (
                    ("v[2]", "4"), ("v", "{1, 2, 4}"), ("d", "1.5"),
                    ("p.next->name[1]", "111 'o'"), ("*p.name", "98 'b'"),
                    ("p.hi", "9"), ("(*p.next).lo", "5"), ("calls", "1"),
                    ("k", "4")):
                with self.subTest(level=level, expression=expression):
                    self.assertIn(f"\n {expression} = {value}\n",
                                  dbg.command(f"p {expression}") + "\n")
            with self.subTest(level=level):
                self.assertRegex(dbg.command("p/x v[2]"), r"v\[2\] = 0x0*4")
                self.assertRegex(dbg.command("p p"), r'\{v = 3, name = @\d+ '
                                 r'"bob", next = @\d+.*, lo = 5, hi = 9\}')
                self.assertRegex(dbg.command("p nothing"), "nothing")

    def test_backtrace_and_frames(self):
        for level, dbg in self.variables("b sum"):
            with self.subTest(level=level):
                call = line_of("total = sum(v, 3)", VARIABLES)
                screen = dbg.command("bt")
                self.assertRegex(screen, r"=> #0 sum at vars.c:\d+ ")
                self.assertRegex(screen, rf"   #1 main at vars.c:{call} ")
                self.assertRegex(dbg.command("p n"), r" n = 3\b")
                self.assertRegex(dbg.command("up"),
                                 rf"#1 main at vars.c:{call} ")
                self.assertEqual(dbg.line(), call)
                self.assertRegex(dbg.command("p k"), r" k = 4\b")
                self.assertIn("v = {1, 2, 4}", dbg.command("locals"))
                self.assertIn("no frame 2", dbg.command("up"))
                dbg.command("down")
                self.assertRegex(dbg.command("p *a"), r" \*a = 1\b")
                self.assertIn("innermost", dbg.command("down"))
                dbg.command("up")
                dbg.command("s")    # running selects frame 0 again
                self.assertIn("vars.c  sum", dbg.screen.text())

    def test_locals_pane(self):
        for level, dbg in self.variables("\ttotal = sum(v, 3)"):
            with self.subTest(level=level):
                self.assertRegex(dbg.screen.text(), r"d = 1\.5")
                self.assertIn("  Locals", dbg.screen.text())
                self.assertNotIn("  Locals", dbg.command("locals off"))
                self.assertIn("  Locals", dbg.command("locals on"))

    def test_set_and_watch_variables(self):
        for level, dbg in self.variables("\ttotal = sum(v, 3)"):
            with self.subTest(level=level):
                self.assertIn("v[1] = 40", dbg.command("set v[1]=40"))
                self.assertRegex(dbg.command("watch total"), "total")
                line = line_of("total = s;", VARIABLES)
                self.assertRegex(dbg.command("c"),
                                 rf"hit: .*vars.c:({line}|{line + 1}|{line + 2}),")
                self.assertRegex(dbg.command("p total"), r" total = 45\b")

    def test_unknown_variables_are_marked(self):
        dbg = next(d for level, d in self.variables("b main")
                   if level == "-O0")
        self.assertIn("not set yet", dbg.command("p k") + dbg.command("n") +
                      dbg.command("p big"))

    def test_assembly_program_steps_by_instruction(self):
        work = Path(self.scratch.name)
        rom = work / "sum.hack"
        (work / "sum.asm").write_text(
            "// sum\n@2\nD=A\n\n(LOOP)\n@3\nD=D+A\n@LOOP\n0;JMP\n")
        subprocess.run([str(HACKASM), "asm", str(work / "sum.asm"), "-o",
                        str(rom), "-g"], check=True)
        dbg = self.debug(rom)
        lines = [dbg.line()]
        for command in ("s", "n", "si", "s", "s", "s"):
            dbg.command(command)
            lines.append(dbg.line())
        self.assertEqual(lines, [2, 3, 6, 7, 8, 9, 6])


if __name__ == "__main__":
    unittest.main()
