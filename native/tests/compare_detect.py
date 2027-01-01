#!/usr/bin/env python3
"""native/core/detect*.cpp against weblogic/detect.py.  Run with the Python of web-logic:  compare_detect.py [folder with sigrok-dumps]"""
import json
import subprocess
import sys
import os
import shutil
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True                                  # the original is read only
ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT.parent / "Lizard-Logic"), str(ROOT.parent / "Lizard-Logic/tests")]

import numpy as np  # noqa: E402

from weblogic import demo, files  # noqa: E402
from weblogic.capture import Capture  # noqa: E402
from weblogic.detect import detect  # noqa: E402
from test_core import make, sparse  # noqa: E402
from test_triggers import wave  # noqa: E402

NAMES = [f"D{i}" for i in range(32)]
cases = 0
failed = []


def build():
    out = ROOT / "build/host/detect"
    out.mkdir(parents=True, exist_ok=True)
    core = ROOT / "native/core"
    exe = out / "detect_cli"
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-O2", f"-I{core}", str(ROOT / "native/tests/detect_cli.cpp"),
                    *[str(core / f) for f in ("detect.cpp", "detect_serial.cpp", "capture.cpp")], "-lpthread", "-o", f"{exe}.{os.getpid()}"], check=True)
    return Path(f"{exe}.{os.getpid()}").replace(exe)                  # several parts may build it at once


def differences(want, got, at="$"):
    if type(want) is not type(got):
        return [f"{at}: {want!r} != {got!r}"]
    if isinstance(want, dict):
        if list(want) != list(got):
            return [f"{at}: keys {list(want)} != {list(got)}"]
        return [d for k in want for d in differences(want[k], got[k], f"{at}.{k}")]
    if isinstance(want, list):
        if len(want) != len(got):
            return [f"{at}: {want!r} != {got!r}"]
        return [d for i, (x, y) in enumerate(zip(want, got)) for d in differences(x, y, f"{at}[{i}]")]
    same = abs(want - got) <= 1e-6 if isinstance(want, float) else want == got
    return [] if same else [f"{at}: {want!r} != {got!r}"]


def compare(label, c, a, names=NAMES, chans=None, lo=0, hi=None):
    """c: the Python capture of the samples a."""
    global cases
    cases += 1
    chans = list(range(8 * a.dtype.itemsize)) if chans is None else chans
    names = list(names)[:32] + NAMES[len(names):]
    want = json.loads(json.dumps(detect(c, names, chans, lo, hi), default=lambda o: o.item()))
    raw = TMP / "samples.bin"
    a.tofile(raw)
    spec = {"names": names, "chans": chans, "a": lo, "b": -1 if hi is None else hi}
    p = subprocess.run([str(EXE), str(raw), str(a.dtype.itemsize), str(c.rate), str(TMP / f"native{cases}"), json.dumps(spec)], capture_output=True, timeout=600)
    d = [f"crash {p.returncode}: {p.stderr.decode(errors='replace')[-2000:]}"] if p.returncode else differences(want, json.loads(p.stdout))
    if d:
        failed.append(label)
        print(f"FAIL {label}\n  " + "\n  ".join(d[:8]))


def case(label, a, rate, **kw):
    compare(label, make(TMP, a, rate, f"py{cases}"), a, **kw)


# ---------------------------------------------------------------- signals
def spi_mode(mode):
    """As in test_detect.py."""
    cs, clk, mosi, miso = demo._Line(1), demo._Line(0), demo._Line(0), demo._Line(0)
    t = 0.001
    for i in range(5):
        t = demo._spi(cs, clk, mosi, miso, t, bytes([3, i, 0xa5, 0x5a]), b"\0\0\x12\x34", 500_000)
    a = wave([(cs, 1), (clk, 0), (mosi, 0), (miso, 0)], t + 0.001)
    if mode in (1, 3):
        k = a >> 1 & 1
        half = round(4_000_000 / 500_000 / 2)
        a = a & ~np.uint8(2) | np.roll(k, half) << 1 & 2
    if mode in (2, 3):
        a ^= 2
    return a


def bits(seq, t, bit, start=1.0, level=0):
    """A line that shows the bits of seq, each during `bit` seconds."""
    line = demo._Line(level)
    for v in seq:
        line.to(start * 1e-3 + t, v)
        t += bit
    return line, t + start * 1e-3


def can_frame(ident, data, extended=False):
    num = lambda v, n: [v >> i & 1 for i in range(n - 1, -1, -1)]
    if extended:
        b = [0, *num(ident >> 18, 11), 1, 1, *num(ident, 18), 0, 0, 0]
    else:
        b = [0, *num(ident, 11), 0, 0, 0]
    b += num(len(data), 4) + [x for d in data for x in num(d, 8)]
    crc = 0
    for x in b:
        top = x ^ crc >> 14 & 1
        crc = crc << 1 & 0x7fff
        if top:
            crc ^= 0x4599
    out, run, last = [], 0, None
    for x in b + num(crc, 15):
        run = run + 1 if x == last else 1
        last = x
        out.append(x)
        if run == 5:
            last, run = 1 - x, 1
            out.append(last)
    return out + [1, 0, 1] + [1] * 10


def others():
    """One of each protocol that the signals above do not have: (label, rate, lines with their first level)."""
    rng = np.random.default_rng(7)
    for extended in (False, True):
        seq = [1] * 20 + [x for i in range(12) for x in can_frame(0x123 + i % 3, bytes([i, 0, 255, 7]), extended)]
        yield f"can {extended}", 4_000_000, [(bits(seq, 0, 1 / 250_000, level=1)[0], 1)], 0.001 + len(seq) / 250_000

    line, t = demo._Line(1), 0.001                              # 1-Wire: reset, presence, bytes
    for i in range(6):
        line.to(t, 0); line.to(t + 480e-6, 1); line.to(t + 510e-6, 0); line.to(t + 630e-6, 1)
        t += 1000e-6
        for b in (0xcc, 0x44, i):
            for k in range(8):
                low = 6e-6 if b >> k & 1 else 60e-6
                line.to(t, 0); line.to(t + low, 1)
                t += 75e-6
    yield "onewire", 1_000_000, [(line, 1)], t + 0.001

    line, t = demo._Line(0), 0.001                              # WS281x
    for _ in range(4):
        for x in rng.integers(0, 2, 96).tolist():
            line.to(t, 1); line.to(t + (0.8e-6 if x else 0.4e-6), 0)
            t += 1.25e-6
        t += 60e-6
    yield "ws281x", 24_000_000, [(line, 0)], t + 0.001

    for idle in (0, 1):                                         # NEC
        line, t = demo._Line(idle), 0.001
        for _ in range(3):
            line.to(t, 1 - idle); line.to(t + 9e-3, idle)
            t += 13.5e-3
            for x in rng.integers(0, 2, 32).tolist() + [0]:
                line.to(t, 1 - idle); line.to(t + 0.56e-3, idle)
                t += 2.25e-3 if x else 1.12e-3
            t += 40e-3
        yield f"nec {idle}", 200_000, [(line, idle)], t + 0.001

    ws, sck, sd, t = demo._Line(0), demo._Line(0), demo._Line(0), 0.001                # I²S
    for n in range(100):
        for k, x in enumerate(rng.integers(0, 2, 16).tolist()):
            sck.to(t, 0); sd.to(t, x); ws.to(t, n & 1 if k < 15 else 1 - (n & 1)); sck.to(t + 0.5e-6, 1)
            t += 1e-6
    yield "i2s", 12_000_000, [(sck, 0), (ws, 0), (sd, 0)], t + 0.001

    clk, dio, t = demo._Line(0), demo._Line(0), 0.001            # SWD
    seq = [1] * 52 + [0] * 4
    for i in range(12):
        ap, rw, a2, a3 = (0, 1, 0, 0) if i % 3 == 0 else (i & 1, 1, i >> 1 & 1, 1)
        data = [0x2ba01477 >> k & 1 for k in range(32)]
        seq += [1, ap, rw, a2, a3, ap ^ rw ^ a2 ^ a3, 0, 1, 0, 1, 0, 0, *data, sum(data) & 1, 0, 0, 0]
    for x in seq:
        dio.to(t, x); clk.to(t + 0.5e-6, 1); clk.to(t + 1e-6, 0)
        t += 1e-6
    yield "swd", 8_000_000, [(clk, 0), (dio, 0)], t + 0.001

    line, t = demo._Line(1), 0.001                               # LIN
    for i in range(5):
        line.to(t, 0); line.to(t + 14 / 19200, 1)
        t = demo._uart(line, t + 16 / 19200, bytes([0x55, 0x10 + i, 1, 2, 3]), 19200) + 0.003
    yield "lin", 1_000_000, [(line, 1)], t + 0.001

    for baud, data in ((10_400, bytes(range(32, 127)) * 2), (115_200, bytes(rng.integers(0, 256, 200, dtype=np.uint8))), (38_400, b"AB")):
        line, t = demo._Line(1), 0.001
        t = demo._uart(line, t, data, baud)
        yield f"uart {baud} {len(data)}", 2_000_000, [(line, 1)], t + 0.001


def run():
    for rate in (1_000_000, 2_000_000, 4_000_000, 8_000_000, 12_000_000, 16_000_000, 24_000_000):
        a = demo.pattern(rate)
        case(f"demo {rate}", a, rate)
        case(f"demo {rate} names", a, rate, names=demo.NAMES)
        case(f"demo {rate} range", a, rate, lo=len(a) // 7, hi=len(a) // 2)
        case(f"demo {rate} some", a, rate, chans=[0, 4, 5, 7])
    for rate in (100_000, 500_000):
        case(f"demo {rate}", demo.pattern(rate), rate)
    for mode in range(4):
        case(f"spi mode {mode}", spi_mode(mode), 4_000_000, names=["a", "b", "c", "d"] + ["-"] * 4)
        case(f"spi mode {mode} no cs", spi_mode(mode), 4_000_000, chans=[1, 2, 3])
    for baud, inv in ((9600, False), (921600, False), (57600, True)):
        line = demo._Line(1)
        t = demo._uart(line, 0.002, b"Hello, this is a text.\r\n" * 3, baud)
        case(f"uart {baud}", wave([(line, 1)], t + 0.002, 8_000_000) ^ np.uint8(inv), 8_000_000)
    for label, rate, lines, seconds in others():
        case(label, wave(lines, seconds, rate), rate)
    r = np.random.default_rng(3)
    case("noise", np.repeat(r.integers(0, 256, 40_000, dtype=np.uint8), r.integers(1, 40, 40_000)), 4_000_000)
    case("zeros", np.zeros(1000, np.uint8), 4_000_000)
    case("one sample", np.zeros(1, np.uint8), 4_000_000)
    case("empty range", demo.pattern(100_000), 100_000, lo=50, hi=50)
    case("no rate", demo.pattern(100_000), 0)
    case("empty", np.zeros(0, np.uint8), 4_000_000)
    compare("never begun", Capture.create(TMP / "empty"), np.zeros(0, np.uint8))
    for dtype in (np.uint8, np.uint16, np.uint32):
        for density in (0.2, 0.001):
            case(f"sparse {dtype.__name__} {density}", sparse(300_001, density, dtype), 1_000_000)
    case("tile", np.tile(np.array([1, 1, 1, 0], np.uint8), 5000), 4000)
    case("sparse masked", sparse(30_000, 0.01) & 0b1011, 2_000_000)


def dumps(root, part="0/1"):
    """part: "0/3" is the first of three processes that share the files."""
    k, n = map(int, part.split("/"))
    for i, path in enumerate(sorted(Path(root).rglob("*.sr"))[k::n]):
        c = Capture.create(TMP / f"sr{i}")
        try:
            r = files.load(path, path.name, c.folder, {})
        except files.FileError:
            continue
        a = c.reader.samples[:c.count]                            # not a copy: some have gigabytes
        chans = r.get("used") or list(range(len(r["names"])))
        compare(str(path), c, a, chans=chans)
        compare(f"{path} names", c, a, names=r["names"], chans=chans)
        for f in (c.folder, TMP / f"native{cases}", TMP / f"native{cases - 1}"):          # the long ones would fill the disk
            shutil.rmtree(f, ignore_errors=True)


if __name__ == "__main__":
    EXE = build()
    with tempfile.TemporaryDirectory() as folder:
        TMP = Path(folder)
        run()
        if len(sys.argv) > 1:
            dumps(*sys.argv[1:3])
    print(f"{cases} cases, {len(failed)} different")
    sys.exit(1 if failed else 0)
