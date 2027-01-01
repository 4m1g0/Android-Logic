#!/usr/bin/env python3
"""The triggers and the recorder in C++ against weblogic's, over synthetic signals.  Run with web-logic's interpreter (numpy).
usage: compare_trigger.py [trigger_cli]   (without it, it is built in build/host/trigger)"""
import json
import random
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True                                          # web-logic is only read
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT.parent / "Lizard-Logic"))

import numpy as np                                                      # noqa: E402

from weblogic import demo, triggers                                     # noqa: E402
from weblogic.capture import STATE_NAMES, Capture                       # noqa: E402
from weblogic.trigger import Recorder, Trigger                          # noqa: E402

RATE = 4_000_000
NAMES = ["TX", "SCL", "SDA"]
failures, checks = [], 0


def build() -> Path:
    out = ROOT / "build/host/trigger"
    out.mkdir(parents=True, exist_ok=True)
    core = ROOT / "native/core"
    subprocess.run(["g++", "-std=c++17", "-O2", f"-I{core}", f"-I{ROOT / 'native/third_party/miniz'}", str(ROOT / "native/tests/trigger_cli.cpp"),
                    str(core / "trigger.cpp"), str(core / "triggers.cpp"), str(core / "capture.cpp"), "-pthread", "-o", str(out / "trigger_cli")], check=True)
    return out / "trigger_cli"


cli = subprocess.Popen([str(sys.argv[1] if len(sys.argv) > 1 else build())], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
tmp = tempfile.TemporaryDirectory()
files = 0


def ask(**q) -> dict:
    cli.stdin.write(json.dumps(q) + "\n")
    cli.stdin.flush()
    return json.loads(cli.stdout.readline())


def check(what, got, want) -> None:
    global checks
    checks += 1
    if got != want:
        failures.append(f"{what}: C++ {got!r} != Python {want!r}")


def save(a: np.ndarray) -> str:
    global files
    files += 1
    p = Path(tmp.name) / f"{files}.bin"
    a.astype(np.uint8).tofile(p)
    return str(p)


def make(spec: dict, rate: int):
    if "type" in spec:
        return triggers.make(spec, rate)
    return Trigger({int(k): v for k, v in spec.items()})


def py_find(spec, a, rate, cuts=()):
    t, i = make(spec, rate), 0
    for part in np.split(a, list(cuts)):
        if len(part):
            r = t.find(part)
            if r is not None:
                return i + r
            i += len(part)
    return None


def find(spec, a, rate=RATE, sizes=(0, 1000, 240, 7, 1), label=""):
    """The position, with the samples divided in several ways."""
    if "type" in spec:
        spec = triggers.clean(spec, 8)
    path = save(a)
    for size in sizes:
        if size and len(a) / size > 80_000:
            continue
        want = py_find(spec, a, rate, range(size, len(a), size) if size else ())
        r = ask(cmd="find", spec=spec, rate=rate, file=path, block=size)
        check(f"find {label} {spec} blocks of {size}", r.get("found", r.get("error")), want)
    rnd = random.Random(len(a))
    cuts = sorted(rnd.sample(range(1, len(a)), min(40, len(a) - 1)))
    r = ask(cmd="find", spec=spec, rate=rate, file=path, cuts=cuts)
    check(f"find {label} {spec} cuts {cuts[:8]}", r.get("found", r.get("error")), py_find(spec, a, rate, cuts))


def wave(lines, seconds, rate=RATE):
    n = round(seconds * rate)
    a = np.zeros(n, np.uint8)
    for ch, (line, start) in enumerate(lines):
        at = np.minimum(np.ceil(np.array(line.edges) * rate - 1e-6).astype(np.int64), n - 1)
        flips = np.bincount(at, minlength=n) & 1
        a |= ((np.cumsum(flips) + start & 1) << ch).astype(np.uint8)
    return a


def levels() -> None:
    rnd = random.Random(2)
    for i in range(300):
        v, a = rnd.randrange(256), []
        for _ in range(rnd.randint(1, 60)):
            a += [v] * rnd.choice((1, 1, 2, 3, 9, 30))
            v ^= 1 << rnd.randrange(8) if rnd.random() < 0.8 else rnd.randrange(256)
        a = np.array(a, np.uint8)
        spec = {str(c): rnd.choice("01rfe") for c in rnd.sample(range(8), rnd.choice((1, 1, 2, 3)))}
        if len(a) > 1:
            find(spec, a, sizes=(0, 1, 13), label=f"levels {i}")


def pulses() -> None:
    rnd = random.Random(1)
    for i in range(400):
        a, v = [], rnd.randint(0, 1)
        for _ in range(rnd.randint(2, 25)):
            a += [v] * rnd.randint(1, 12)
            v ^= 1
        a = np.array(a, np.uint8) << 2
        lo, hi = sorted((rnd.randint(1, 10), rnd.randint(1, 12)))
        spec = {"type": "pulse", "ch": 2, "level": rnd.choice("01e"), "op": rnd.choice(list(triggers.OPS)), "min": lo * 1e-6, "max": hi * 1e-6}
        find(spec, a, 1_000_000, sizes=(0, 1, 5), label=f"pulse {i}")


def uart() -> None:
    line = demo._Line(1)
    t = demo._uart(line, 0.001, b"hello\r\nworld", 115200)
    a = wave([(line, 1)], t + 0.001)
    bit = RATE / 115200
    end = lambda i: 0.001 * RATE + (10 * i + 9.5) * bit
    b = a.copy()
    b[int(end(3) - 0.5 * bit):int(end(3) + 0.45 * bit)] = 0
    u = {"type": "uart", "ch": 0, "baud": 115200}
    for extra, x in [({"match": "any"}, a), ({"data": '"world"'}, a), ({"data": "0D 0A ?? 6f"}, a), ({"data": "0D 0B"}, a), ({"match": "error"}, a),
                     ({"match": "error", "parity": "even"}, a), ({"match": "error", "parity": "odd"}, a), ({"data": '"wor"', "invert": True}, a ^ 1),
                     ({"match": "error"}, b), ({"data": '"o"', "bits": 7}, a), ({"match": "any", "bits": 5, "baud": 57600}, a)]:
        find({**u, **extra}, x)
    rnd = random.Random(7)
    for i in range(150):                                                # noise: glitches, broken frames, back to back
        x, v = [], 1
        for _ in range(rnd.randint(2, 200)):
            x += [v << 3] * rnd.choice((1, 2, 5, 10, 10, 10, 20, 21, 30, 90))
            v ^= 1
        x = np.array(x, np.uint8)
        spec = {"type": "uart", "ch": 3, "baud": 100_000, "bits": rnd.choice((5, 6, 7, 8)), "parity": rnd.choice(("none", "even", "odd")),
                "invert": rnd.random() < 0.3, "match": rnd.choice(("any", "error", "data", "data")), "data": rnd.choice(("??", "?? 00", "1F", "?? ?? 01"))}
        find(spec, x, rnd.choice((1_000_000, 1_050_000, 400_000)), sizes=(0, 1, 11), label=f"uart noise {i}")


def i2c() -> None:
    scl, sda = demo._Line(1), demo._Line(1)
    demo._i2c(scl, sda, 0.001, [(0x48, False, b"\x01\x02\x03"), (0x48, True, b"\xaa\xbb")])
    a = wave([(scl, 1), (sda, 1)], 0.005)
    q = RATE / 400_000
    bit = lambda n: 0.001 * RATE + q * (4 + 4 * n + 1)
    b = a.copy()
    b[int(bit(17) - 2):int(bit(17) + 2 * q + 2)] |= 2
    s = {"type": "i2c", "scl": 0, "sda": 1}
    for extra in [{"match": "start"}, {"match": "stop"}, {"match": "address", "addr": "48", "rw": "w"}, {"match": "address", "addr": 0x48, "rw": "r"},
                  {"match": "address"}, {"match": "data", "data": "01 02"}, {"match": "data", "data": "02 03"}, {"match": "data", "data": "02 03", "where": "any"},
                  {"match": "data", "data": "aa ??", "addr": 0x48, "rw": "r"}, {"match": "nack"}, {"match": "nack", "addr": 0x20}]:
        find({**s, **extra}, a)
        find({**s, **extra}, b)
    rnd = random.Random(9)
    for i in range(150):
        v, x = 3, []
        for _ in range(rnd.randint(5, 600)):
            x += [v] * rnd.randint(1, 3)
            v ^= rnd.choice((1, 1, 1, 2))
        spec = {**s, "match": rnd.choice(("nack", "address", "data", "start", "stop")), "addr": rnd.choice((None, None, 0, 0x55)),
                "rw": rnd.choice(("any", "r", "w")), "where": rnd.choice(("start", "any")), "data": rnd.choice(("??", "00", "?? ??", "55 ??"))}
        find(spec, np.array(x, np.uint8), sizes=(0, 1, 17), label=f"i2c noise {i}")


def spi() -> None:
    cs, clk, mosi, miso = demo._Line(1), demo._Line(0), demo._Line(0), demo._Line(0)
    t = demo._spi(cs, clk, mosi, miso, 0.001, b"\x01\x9f\x02", b"\0\0\0", 500_000)
    t2 = demo._spi(cs, clk, mosi, miso, t, b"\x9f\x11\x22", b"\0\x55\x66", 500_000)
    a = wave([(cs, 1), (clk, 0), (mosi, 0), (miso, 0)], t2 + 0.0005)
    s = {"type": "spi", "clk": 1, "data_ch": 2, "cs": 0}
    for mode in range(4):
        x = a ^ 2 if mode in (1, 2) else a
        for extra in [{"data": "9f"}, {"data": "9f", "where": "any"}, {"data": "9f ?? 22"}, {"data": "f9 88", "lsb": True}, {"data": "55 66", "data_ch": 3, "where": "any"},
                      {"data": "9f 11 22", "cs": None}, {"data": "77 77"}, {"data": "9f", "cs_high": True}]:
            find({**s, "mode": mode, **extra}, x)
    rnd = random.Random(11)
    for i in range(200):
        v, x = rnd.randrange(8), []
        for _ in range(rnd.randint(5, 1500)):
            x += [v] * rnd.randint(1, 2)
            v ^= rnd.choice((2, 2, 2, 2, 4, 4, 1) if i % 2 else (2,) * 30 + (4,) * 8 + (1,))
        spec = {**s, "mode": rnd.randrange(4), "cs": rnd.choice((0, 0, None)), "cs_high": rnd.random() < 0.5, "lsb": rnd.random() < 0.3,
                "where": rnd.choice(("start", "any")), "data": rnd.choice(("?? ??", "00", "ff", "a5", "0f ??", "?? " * 9 + "00", "55 " + "?? " * 20))}
        find(spec, np.array(x, np.uint8), sizes=(0, 1, 19), label=f"spi noise {i}")


def settings() -> None:
    specs = [{}, {"type": "x"}, {"type": "pulse"}, {"type": "pulse", "ch": 1}, {"type": "pulse", "ch": 9, "max": 1}, {"type": "pulse", "ch": "9.0", "max": 1},
             {"type": "pulse", "ch": 9.0, "max": 1}, {"type": "pulse", "ch": -1}, {"type": "pulse", "ch": "", "max": 1}, {"type": "pulse", "ch": "2", "max": "1e-3"},
             {"type": "pulse", "ch": 1, "max": "abc"}, {"type": "pulse", "ch": 1, "level": "2"}, {"type": "pulse", "ch": 1, "op": "no"},
             {"type": "pulse", "ch": 1, "max": 1e6}, {"type": "pulse", "ch": 1, "max": -1}, {"type": "pulse", "ch": 1, "op": "longer", "max": 1},
             {"type": "pulse", "ch": 1, "op": "between", "min": 2, "max": 1}, {"type": "pulse", "ch": 1, "op": "outside", "min": 5e-7, "max": 2e-3},
             {"type": "pulse", "ch": 1, "level": "0", "op": "longer", "min": 1}, {"type": "pulse", "ch": 1, "level": "e", "max": 2.5e-8},
             {"type": "uart", "ch": 1, "data": "9"}, {"type": "uart", "ch": 1, "data": "9F ?? 0x20,aB"}, {"type": "uart", "ch": 1, "data": ' "OK\\r\\n\\x00\\q" '},
             {"type": "uart", "ch": 1, "data": '"abc'}, {"type": "uart", "ch": 1, "data": '""'}, {"type": "uart", "ch": 1, "data": "0x??"},
             {"type": "uart", "ch": 1, "data": "xx\u3000Xx"}, {"type": "uart", "ch": 1, "data": "x?"}, {"type": "uart", "ch": 1}, {"type": "uart", "ch": 1, "data": 12},
             {"type": "uart", "ch": 1, "data": "00" * 65}, {"type": "uart", "ch": 1, "baud": 5, "match": "any"}, {"type": "uart", "ch": 1, "baud": "9600", "match": "any"},
             {"type": "uart", "ch": 1, "baud": "fast"}, {"type": "uart", "ch": 1, "bits": 9}, {"type": "uart", "ch": 1, "bits": "8"}, {"type": "uart", "ch": 1, "parity": "mark"},
             {"type": "uart", "ch": 1, "match": "error", "invert": 1, "parity": "odd", "baud": 1_500_000}, {"type": "uart", "ch": 1, "match": "no"},
             {"type": "i2c"}, {"type": "i2c", "scl": 1}, {"type": "i2c", "scl": 1, "sda": 1}, {"type": "i2c", "scl": 1, "sda": 2, "addr": 200},
             {"type": "i2c", "scl": 1, "sda": 2, "addr": "zz"}, {"type": "i2c", "scl": 1, "sda": 2, "addr": " 0x48 "}, {"type": "i2c", "scl": 1, "sda": 2, "addr": " "},
             {"type": "i2c", "scl": 1, "sda": 2, "match": "address"}, {"type": "i2c", "scl": 1, "sda": 2, "match": "address", "rw": "r"},
             {"type": "i2c", "scl": 1, "sda": 2, "match": "data", "data": "01 02", "addr": 5, "rw": "w"}, {"type": "i2c", "scl": 1, "sda": 2, "match": "data", "data": "01"},
             {"type": "i2c", "scl": 1, "sda": 2, "match": "nack", "addr": "7f"}, {"type": "i2c", "scl": 1, "sda": 2, "match": "stop"},
             {"type": "i2c", "scl": 1, "sda": 2, "match": "start"}, {"type": "i2c", "scl": 1, "sda": 2, "where": "end"},
             {"type": "spi"}, {"type": "spi", "clk": 1, "data": "00"}, {"type": "spi", "clk": 1, "data_ch": 1, "data": "00"}, {"type": "spi", "clk": 1, "data_ch": 2},
             {"type": "spi", "clk": 1, "data_ch": 5, "cs": "", "data": "00 ??"}, {"type": "spi", "clk": 1, "data_ch": 5, "cs": 3, "data": "9f", "mode": 4},
             {"type": "spi", "clk": 1, "data_ch": 5, "cs": 3, "data": "9f", "mode": 3, "where": "any", "lsb": True}, {"type": "spi", "clk": 1, "data_ch": 2, "cs": 0, "data": "9f"}]
    for s in specs:
        try:
            want = {"ok": triggers.clean(s, 8)}
        except ValueError as e:
            want = {"error": str(e)}
        check(f"clean {s}", ask(cmd="clean", spec=s, channels=8), want)
        if "ok" in want:
            o = want["ok"]
            for rate in (100_000, 4_000_000, 24_000_000):
                check(f"rate {rate} {o}", ask(cmd="rate", spec=o, rate=rate), {"text": triggers.check_rate(o, rate)})
            check(f"describe {o}", ask(cmd="describe", spec=o, names=NAMES), {"text": triggers.describe(o, NAMES)})


def recorder() -> None:
    a = demo.pattern(RATE)[:200_000]
    path = save(a)
    spi_spec = triggers.clean({"type": "spi", "clk": 4, "data_ch": 5, "cs": 3, "data": "03 00 00"}, 8)
    cases = [(spi_spec, 20_000, 0.5, 40_000), (spi_spec, 20_000, 0.0, 999), (spi_spec, 20_000, 1.0, 4096), (spi_spec, 500_000, 0.9, 1000), (spi_spec, 0, 0.1, 4096),
             ({"0": "f"}, 5000, 0.5, 100), ({"0": "f"}, 100_000, 0.1, 30_000), ({}, 30_000, 0.5, 7000), ({"7": "1", "6": "r"}, 1000, 0.5, 512),
             ({"type": "uart", "ch": 0, "baud": 115200, "bits": 8, "parity": "none", "invert": False, "match": "data", "data": '"zzz"'}, 1000, 0.5, 5000)]
    for k, (spec, limit, pre, size) in enumerate(cases):
        c = Capture.create(Path(tmp.name) / f"py{k}")
        rec = Recorder(c.folder, 1, RATE, limit, make(spec, RATE) if spec else None, pre)
        for i in range(0, len(a), size):
            if not rec.feed(a[i:i + size]):
                break
        rec.close()
        folder = Path(tmp.name) / f"cpp{k}"
        r = ask(cmd="record", spec=spec or None, rate=RATE, limit=limit, pre=pre, file=path, block=size, folder=str(folder))
        label = f"record {k} {spec} limit {limit} pre {pre} blocks of {size}"
        if "error" in r:
            check(label, r, None)
            continue
        check(label + " count, trigger, state, message", (r["count"], r["trigger"], r["state"], r["message"]),
              (c.count, c.head.trigger, STATE_NAMES[c.head.state], c.head.message))
        data = np.fromfile(folder / "data.bin", np.uint8)[:r["count"]].tobytes() if r["count"] else b""
        check(label + " samples", data == c.reader.samples[:c.count].tobytes() if c.count else data == b"", True)


def speed() -> None:
    """At 24 MS/s, with lines as busy as they can be for each protocol: the part of real time used."""
    rate, n = 24_000_000, 4_800_000
    t = np.arange(n)
    a = (t // 24 & 1).astype(np.uint8) | ((t // 12 & 1) << 1 | (t // 24 // 3 & 1) << 2 | (t % 5000 > 4900) * 8 | (t // 2 & 1) << 4 | (t // 40 & 1) << 5 | (t // 100 & 1) << 7).astype(np.uint8)
    path = save(a)
    for spec in [{"type": "pulse", "ch": 7, "op": "longer", "min": 1}, {"type": "uart", "ch": 0, "baud": 1_000_000, "data": '"zzz"'},
                 {"type": "i2c", "scl": 1, "sda": 2, "match": "nack"}, {"type": "spi", "clk": 4, "cs": 3, "data_ch": 5, "data": "ff ff ff", "where": "any"},
                 {"type": "spi", "clk": 4, "data_ch": 5, "data": "ff ff ff"}, {"6": "1"}, {"0": "r", "6": "1"}]:
        s = triggers.clean(spec, 8) if "type" in spec else spec
        r = ask(cmd="find", spec=s, rate=rate, file=path, block=240_000)
        check(f"speed {spec} finds nothing", r.get("found", r.get("error")), None)
        used = r.get("seconds", 1e9) / (n / rate)
        print(f"speed {spec.get('type', spec)}: {used:.3f} of real time")
        check(f"speed {spec} under 0.3 of real time", used < 0.3, True)


for test in (levels, pulses, uart, i2c, spi, settings, recorder, speed):
    test()
for f in failures[:30]:
    print("FAIL", f[:600])
print(f"{checks} checks, {len(failures)} failed")
sys.exit(1 if failures else 0)
