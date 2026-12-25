"""check.py BIN OUTPUT: try the programs of a package, in the directory BIN. What they
write to OUTPUT must be the same on every system. On Windows this needs pywinpty."""
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

BIN, OUT = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
ROOT = Path(__file__).resolve().parents[1]
WINDOWS = os.name == "nt"


def program(name):
    return str(BIN / (name + ".exe" if WINDOWS else name))


def run(name, *args, codes=(0,)):
    result = subprocess.run([program(name), *map(str, args)], capture_output=True, timeout=60)
    if result.returncode not in codes:
        sys.exit(f"{name} {args}: exit {result.returncode}\n{result.stderr.decode(errors='replace')}")
    return result.stdout


def terminal(args):
    """Start args in a terminal of 160x50: (read, write), read() gives what is there."""
    if WINDOWS:
        import threading
        from winpty import PtyProcess
        process = PtyProcess.spawn(args, dimensions=(50, 160))
        seen = []

        def reader():
            try:
                while True:
                    seen.append(process.read(4096))
            except EOFError:
                pass
        threading.Thread(target=reader, daemon=True).start()

        def read():
            time.sleep(.1)
            text = "".join(seen)
            seen.clear()
            return text
        return read, process.write
    import fcntl
    import pty
    import select
    import struct
    import termios
    pid, fd = pty.fork()
    if pid == 0:
        os.environ["TERM"] = "xterm"
        fcntl.ioctl(0, termios.TIOCSWINSZ, struct.pack("HHHH", 50, 160, 0, 0))
        os.execv(args[0], args)

    def read():
        try:
            return os.read(fd, 65536).decode(errors="replace") if select.select([fd], [], [], .1)[0] else ""
        except OSError:
            return ""
    return read, lambda text: os.write(fd, text.encode())


def debug(hack):
    """A breakpoint in C, a variable and the source, in hackdbg"""
    read, write = terminal([program("hackdbg"), str(hack)])

    def expect(what):
        text, end = "", time.time() + 20
        while time.time() < end:
            text += read()
            if re.search(what, re.sub(r"\x1b(\[[0-9;?]*[ -/]*[@-~]|[()].|[=>])", "", text)):
                return
        sys.exit(f"hackdbg: no {what!r} in {text!r}")
    expect("type 'h' for help")
    write("break square\r")
    expect("breakpoint|Breakpoint")
    write("continue\r")
    expect(r"return x \* x")            # prog.c, found through the map
    write("print x\r")
    expect(r"x = 1\b")
    # long is 32 bits wide on Windows
    for name, value in ("big", "4000000000"), ("wide", "-5000000000"):
        write(f"print {name}\r")
        expect(f"{name} = {value}")
    write("set big = 4000000001\r")
    write("print big\r")
    expect("big = 4000000001")
    write("quit\r")


OUT.mkdir(parents=True, exist_ok=True)
work = OUT / "a b"                      # a space in the path, as users have
shutil.copytree(ROOT / "packaging" / "check", work)
tests = ROOT / "emulator" / "tests"
prog = work / "prog.hack"
for name in ("hackemu", "hackdbg", "hackgui"):
    text = run(name, "--version").decode().strip()
    print(text)
    # hackgui has no console on Windows, but a pipe is one
    assert text.startswith(f"{name} {(ROOT / 'VERSION').read_text().strip()} ("), text

(OUT / "prog.txt").write_bytes(run("hackemu", "-d", "R13", "-d", "total", "-m", f"{prog}.map", prog))
assert b"= " + b"    55" in (OUT / "prog.txt").read_bytes()
trace = run("hackemu", "-t", prog)
(OUT / "trace.txt").write_bytes(trace)
(OUT / "mult.txt").write_bytes(run("hackemu", "-t", "-r", "0=123", "-r", "1=45", "-d", "0:3", tests / "Mult.bin"))
run("hackemu", "-n", 300000, "-k", 65, "-p", OUT / "fill.pbm", tests / "Fill.bin", codes=(2,))
run("hackgui", "--shot", work / "s.ppm", "--cycles", 1000000, "--key", 65, ROOT / "gui" / "tests" / "Fill.hack")
picture = (work / "s.ppm").read_bytes()
assert picture.startswith(b"P6 1280 800 255\n") and len(picture) == 16 + 1280 * 800 * 3
debug(prog)

# The window itself, with SDL's driver for no display: it must still be there after a while
window = subprocess.Popen([program("hackgui"), str(prog)], env={**os.environ, "SDL_VIDEODRIVER": "dummy"})
time.sleep(3)
assert window.poll() is None, f"hackgui ended: {window.returncode}"
window.kill()
window.wait()
time.sleep(.5)
shutil.rmtree(work)
print("ok:", ", ".join(sorted(p.name for p in OUT.iterdir())))
