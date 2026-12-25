#!/usr/bin/env python3
"""Tests of hackgui, without a display.  The diagrams' wires must have the values
that Icarus Verilog computes for the wires of rtl/."""
import os
import random
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
GUI = ROOT / "gui"
HACK_CC = Path(os.environ.get("HACKCC") or ROOT.parent / "hackcc") / "scripts" / "hack-cc"
RTL = Path(os.environ.get("HACK_RTL") or ROOT.parent / "rtl")          # nand2tetris_verilog's
FILL = GUI / "tests" / "Fill.hack"

SOURCE = """\
int table[8];
long product = 1;
int main(void)
{
\tint i;
\tfor (i = 0; i < 8; i++) table[i] = i * 3 - 7;
\tfor (i = 1; i < 6; i++) product *= table[i] + 1000;
\t*(int *)16500 = table[3];
\ttable[0] = *(int *)16500 ^ *(int *)24576;
\treturn table[0];
}
"""


def run(*args, **kwargs):
    result = subprocess.run([str(a) for a in args], capture_output=True, text=True, **kwargs)
    if result.returncode:
        raise AssertionError(f"{args}: {result.returncode} {result.stdout[-2000:]} {result.stderr[-2000:]}")
    return result.stdout


def random_program(seed):
    """Every kind of instruction; A always holds a RAM, screen or keyboard address
    when M is used."""
    rng = random.Random(seed)
    comps = [0x2A, 0x3F, 0x3A, 0x0C, 0x30, 0x0D, 0x31, 0x0F, 0x33, 0x1F, 0x37, 0x0E, 0x32,
             0x02, 0x13, 0x07, 0x00, 0x15]
    words = []
    while len(words) < 1500:
        words.append(rng.choice([rng.randrange(32), rng.randrange(16384), rng.randrange(16384, 24577)]))
        for _ in range(rng.randrange(1, 4)):
            comp = rng.choice(comps) if rng.random() < .7 else rng.randrange(64)
            words.append(0xE000 | rng.randrange(2) << 12 | comp << 6 | rng.randrange(4) << 3)
        if rng.random() < .3:           # a jump a little ahead
            words += [min(len(words) + rng.randrange(2, 9), 1499),
                      0xE000 | rng.choice(comps) << 6 | rng.randrange(8)]
    return "".join(f"{w:016b}\n" for w in words)


class GuiTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        run("make", "-s", "-C", GUI)
        scratch = tempfile.TemporaryDirectory()
        cls.addClassCleanup(scratch.cleanup)
        cls.work = Path(scratch.name)
        (cls.work / "p.c").write_text(SOURCE)
        run(HACK_CC, "-O1", cls.work / "p.c", "-o", cls.work / "p.hack")

    def test_wires_match_the_verilog(self):
        if not shutil.which("iverilog") or not RTL.is_dir():
            self.skipTest("needs iverilog, and the Verilog sources in HACK_RTL")
        flags = ["-std=c11", "-O1", "-I", GUI, "-I", ROOT / "emulator"]
        run("gcc", *flags, GUI / "tests" / "wires.c", GUI / "chips.c",
            ROOT / "emulator" / "hack.c", "-o", self.work / "wires")
        (self.work / "wires.v").write_text(run(self.work / "wires"))
        libraries = [x for n in (1, 2, 3, 5) for x in ("-y", RTL / f"chapter_{n}")]
        run("iverilog", "-g2012", *libraries, "-s", "wires", "-o", self.work / "sim", self.work / "wires.v")
        for seed in range(6):
            (self.work / f"r{seed}.hack").write_text(random_program(seed))
        programs = [(self.work / "p.hack", 6000)] + [(self.work / f"r{s}.hack", 1000) for s in range(6)]
        for program, cycles in programs:
            with self.subTest(program=program.name):
                ours = run(self.work / "wires", program, cycles).splitlines()
                sim = run("vvp", self.work / "sim", f"+program={program}", f"+cycles={cycles}")
                theirs = [line for line in sim.splitlines() if "WARNING" not in line and "$finish" not in line]
                self.assertEqual(len(ours), cycles)
                for i, (a, b) in enumerate(zip(ours, theirs, strict=True)):
                    self.assertEqual(a.split(), b.split(), f"cycle {i}")

    def test_window(self):
        objects = [GUI / f"{n}.o" for n in ("diagrams", "chips", "gfx", "pad", "hack", "hackmap", "hackelf", "hackvar")]
        flags = run("make", "-s", "-C", GUI, "flags").split()
        run("gcc", "-std=c11", "-O2", "-w", "-D_POSIX_C_SOURCE=200809L", "-I", GUI, "-I", ROOT / "emulator",
            GUI / "tests" / "window.c", *objects, *flags, "-lm", "-o", self.work / "window", cwd=GUI)
        env = dict(os.environ, SDL_VIDEODRIVER="dummy")
        print(run(self.work / "window", self.work / "p.hack", self.work / "pads.txt",
                  FILL, env=env, timeout=60).strip())

    def test_picture_shows_the_screen(self):
        shot = self.work / "s.ppm"
        run(GUI / "hackgui", "--shot", shot, "--cycles", 1000000, "--key", 65,
            FILL)
        data = shot.read_bytes()
        self.assertTrue(data.startswith(b"P6 1280 800 255\n"))
        pixel = lambda x, y: data[-1280 * 800 * 3:][(y * 1280 + x) * 3:][:3]
        self.assertEqual({pixel(x, y) for x in (751, 1000, 1262) for y in (50, 200, 305)}, {bytes((0x17, 0x18, 0x1A))})


if __name__ == "__main__":
    unittest.main()
