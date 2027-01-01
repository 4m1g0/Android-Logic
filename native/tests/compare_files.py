#!/usr/bin/env python3
"""native/core/files.cpp against weblogic/files.py.  Run with the Python of web-logic.  Builds files_cli if no path is given."""
import json
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

sys.dont_write_bytecode = True                                  # the original is read only
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT.parent / "Lizard-Logic"))

import numpy as np  # noqa: E402

from weblogic import files  # noqa: E402
from weblogic.capture import DTYPES, Capture, Writer  # noqa: E402

FMTS = ["sr", "bin", "vcd", "csv"]
SETUP = {"channels": [{"name": "SCL", "color": "#ff0000", "on": True}], "decoders": [{"id": "uart", "options": {"baudrate": 115200, "x": 0.1}}],
         "ui": {"text": "año \u65e5\u672c \U0001F600 \"q\" \\ \n", "zoom": 1.5e-7, "none": None}}
checks = 0


def check(ok, what):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(what)


def build():
    out = ROOT / "build/host/files"
    out.mkdir(parents=True, exist_ok=True)
    miniz = ROOT / "native/third_party/miniz"
    subprocess.run(["gcc", "-O2", "-w", "-c", str(miniz / "miniz.c"), "-o", str(out / "miniz.o")], check=True)
    exe = out / "files_cli"
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-O2", f"-I{ROOT / 'native/core'}", f"-I{miniz}", str(ROOT / "native/tests/files_cli.cpp"),
                    str(ROOT / "native/core/files.cpp"), str(ROOT / "native/core/capture.cpp"), str(out / "miniz.o"), "-lpthread", "-o", str(exe)], check=True)
    return exe


def cli(src, name, folder, opts=None, out=None, spec=None, locale="C.UTF-8"):
    args = [str(EXE), str(src), name, str(folder), json.dumps(opts or {})]
    if out:
        args += [str(out), json.dumps(spec)]
    p = subprocess.run(args, capture_output=True, timeout=120, env={**os.environ, "LC_ALL": locale})
    check(p.returncode in (0, 1), f"crash {p.returncode} {name}: {p.stderr.decode(errors='replace')[-2000:]}")
    return json.loads(p.stdout)


def samples(folder, unit, count):
    return np.fromfile(Path(folder) / "data.bin", DTYPES[unit], count)


def make(tmp, a, rate, name):
    c = Capture.create(tmp / name)
    w = Writer(c.folder, a.dtype.itemsize, rate, max(1, len(a)))
    w.write(a)
    w.close()
    return c


def py_load(tmp, path, name, opts=None):
    c = Capture.create(tmp / "pyback")
    r = files.load(path, name, c.folder, opts or {})
    return r, c.unitsize, c.rate, np.array(c.reader.samples[:c.count])


def sparse(n, unit, seed=1):
    r = np.random.default_rng(seed)
    t = DTYPES[unit]
    flips = (r.random(n) < 0.02) * r.integers(0, np.iinfo(t).max, n, dtype=t, endpoint=True)
    a = np.bitwise_xor.accumulate(flips.astype(t))
    if n > 1:
        a[-1] = a[-2] ^ 1                                       # a change in the last sample
    return a


def same_load(tmp, path, name, opts=None):
    """Both read the same file: the same result and the same samples."""
    r, unit, rate, a = py_load(tmp, path, name, opts)
    got = cli(path, name, tmp / "cback", opts)
    check("error" not in got, f"{name}: {got}")
    check((got["unit"], got["rate"], got["count"]) == (unit, rate, len(a)), f"{name}: {got} != {(unit, rate, len(a))}")
    check(got["result"] == json.loads(json.dumps(r)), f"{name}: {got['result']} != {r}")
    check(np.array_equal(samples(tmp / "cback", unit, len(a)), a), f"{name}: the samples differ")


def round_trips(tmp):
    for unit, chans, rate in [(1, [(0, "SCL"), (1, "SDA line"), (3, "  ")], 2_000_000), (2, [(0, "A,b"), (9, "\u65e5\u3000本"), (15, "z")], 25_000_000),
                              (4, [(c, f"D{c}") for c in range(32)], 1_000_000), (4, [(17, "x"), (31, "y")], 8_000_000), (1, [(0, "a")], 7),
                              (1, [(2, "a")], 1_500_000_000)]:
        for n, a0, b0 in [(1, 0, None), (30_000, 0, None), (30_000, 1234, 20_001), (4_300_000 if unit == 1 and rate == 2_000_000 else 100, 0, None)]:
            a = sparse(n, unit, n + unit)
            b = n if b0 is None else min(b0, n)
            a0 = min(a0, b - 1)
            src = make(tmp, a, rate, "src")
            raw = tmp / "in.bin"
            a.tofile(raw)
            opts = {"rate": str(rate), "channels": str(8 * unit)}
            for fmt in FMTS:
                for every in ([False, True] if fmt == "csv" and n < 100_000 else [False]):
                    what = f"{fmt} unit {unit} rate {rate} n {n} [{a0}, {b}) every {every}"
                    py, c = tmp / f"py.{fmt}", tmp / f"c.{fmt}"
                    files.save(src, py, fmt, chans, a0, b, SETUP, every)
                    spec = {"format": "raw" if fmt == "bin" else fmt, "channels": chans, "a": a0, "b": b, "setup": SETUP, "every": every}
                    got = cli(raw, "in.bin", tmp / "csrc", opts, c, spec, locale="es_ES.UTF-8")
                    check("error" not in got, f"{what}: {got}")
                    if fmt == "sr":
                        with zipfile.ZipFile(py) as x, zipfile.ZipFile(c) as y:
                            check(y.testzip() is None and x.namelist() == y.namelist(), f"{what}: members {y.namelist()}")
                            for m in x.namelist():
                                if m == "web-logic.json":
                                    check(json.loads(y.read(m)) == SETUP, f"{what}: setup")
                                else:
                                    check(x.read(m) == y.read(m), f"{what}: {m} differs")
                    else:
                        check(py.read_bytes() == c.read_bytes(), f"{what}: the files differ")
                    # each one reads what the other wrote
                    o = {"rate": str(rate), "channels": str(8 * unit)} if fmt == "bin" else {"rate": str(rate)} if fmt == "csv" else {}
                    if fmt == "csv" and b - a0 == 1:
                        o = {"rate": str(rate)}
                    for f in (py, c):
                        try:
                            same_load(tmp, f, f"x.{fmt}", o)
                        except files.FileError as e:
                            got = cli(f, f"x.{fmt}", tmp / "cback", o)
                            check(got.get("error") == str(e), f"{what}: {got} != {e}")


def odd_files(tmp):
    """Unusual but good files, read by both."""
    p = tmp / "odd"
    for name, text, opts in [
        ("a.csv", "1,0,1\n0,1,1\n", {"rate": "1k"}), ("a.csv", "; c\r\n# d\r\nA;B\r\n1;0 # x\r\n\r\n1;1\r\n", {"rate": "2.5 MHz"}),
        ("a.csv", "\"Time [s]\"\t\"x\"\r0\t1\r0.001\t0\r0.0035\t1\r", {}), ("a.csv", "0,1\n2.5e-7,0\n1e-6,1\n", {}), ("a.csv", "a,b\n", {"rate": "5"}),
        ("a.csv", "t,a\n0,1\n", {"rate": "5"}), ("a.csv", "0,1\n10,0\n30,1\n", {"rate": "10"}),
        ("a.vcd", "$timescale 10 us $end $scope module m $end $var wire 1 ! a $end $var reg 4 \" bus [3:0] $end $var real 64 # r $end "
                  "$upscope $end $enddefinitions $end $dumpvars x! b1 \" r1.5 # $end #100 1! #130 b1010 \" #160 0! Z\" #190", {}),
        ("a.vcd", "$var wire 1 ! a $end\n$enddefinitions $end\n1!\n", {}),
        ("a.vcd", "$comment x $end\n$timescale\n  1ps\n$end\n$var wire 12 ab w $end\n$enddefinitions\n$end\n#0 b111111111111111 ab\n#3000 bx1 ab\n#9000\n", {}),
        ("a.raw", "abcdefg", {"rate": "1G", "channels": 12}),
    ]:
        p.write_bytes(text.encode())
        same_load(tmp, p, name, opts)
    for unit, total in [(3, 20), (2, 16), (1, 8), (5, 32)]:
        with zipfile.ZipFile(p, "w", zipfile.ZIP_DEFLATED) as z:
            z.writestr("version", "2")
            z.writestr("metadata", f"[global]\n[device 1]\n  capturefile = logic-1\n UNITSIZE: {unit}\ntotal probes={total}\nprobe{total}=X\nsamplerate=1 MHz\n")
            data = bytes(random.Random(unit).randrange(256) for _ in range(unit * 1000 + 1))
            for i, x in enumerate([data[:7], data[7:100], data[100:]]):
                z.writestr(f"logic-1-{i + 9}", x)                       # parts 9, 10 and 11: by number and not by name
        same_load(tmp, p, "x.sr")


def zipped(tmp, meta="[device 1]\ncapturefile=logic-1\nunitsize=1\ntotal probes=8\nsamplerate=1 MHz\n", members=(("logic-1-1", b"abc" * 1000),), method=8):
    p = tmp / "bad.sr"
    with zipfile.ZipFile(p, "w", method) as z:
        if meta is not None:
            z.writestr("metadata", meta)
        for n, d in members:
            z.writestr(n, d)
    return p.read_bytes()


def damaged(tmp):
    good = zipped(tmp)
    stored = zipped(tmp, method=0)
    central = good.index(b"PK\x01\x02", good.index(b"PK\x01\x02") + 4)        # entry of the samples

    def patched(data, at, value):
        return data[:at] + value + data[at + len(value):]

    cases = [("a.sr", d, {}) for d in [
        b"", b"PK", b"PK nothing", good[:len(good) // 2], good[:-3], patched(good, central + 24, struct.pack("<I", 0xfffffff0)),
        patched(good, central + 24, struct.pack("<I", 10)), patched(good, central + 20, struct.pack("<I", 0x7fffffff)),
        patched(good, central + 42, struct.pack("<I", 0x7fffffff)), patched(good, central + 16, b"\0\0\0\0"), patched(stored, stored.index(b"abcabc"), b"X"),
        zipped(tmp, meta=None), zipped(tmp, meta="garbage"), zipped(tmp, meta="[device 1]\n"), zipped(tmp, meta=b"\xff\xfe".decode("latin1")),
        zipped(tmp, meta="[device 1]\ncapturefile=logic-1\nunitsize=0\n"), zipped(tmp, meta="[device 1]\ncapturefile=logic-1\nunitsize=999999999999999999999\n"),
        zipped(tmp, meta="[device 1]\ncapturefile=logic-1\ntotal probes=33\n"), zipped(tmp, meta="[device 1]\ncapturefile=logic-1\nprobe99999999999999999999=a\n"),
        zipped(tmp, meta="[device 1]\ncapturefile=logic-1\nsamplerate=1.2.3\n"), zipped(tmp, meta="[device 1]\ncapturefile=logic-1\nsamplerate=1e99\n"),
        zipped(tmp, meta="x" * 3_000_000), zipped(tmp, members=[("logic-1-1", b"a"), ("web-logic.json", b"{[")]),
        zipped(tmp, members=[("logic-1-1", b"a"), ("web-logic.json", b"[" * 500_000)]),
    ]]
    cases += [("a.vcd", d.encode(), {}) for d in [
        "hello", "$enddefinitions $end", "$var wire 33 ! a $end $enddefinitions $end", "$var wire 999999999999999999999 ! a $end $enddefinitions $end",
        "$var wire x ! a $end $enddefinitions $end", "$timescale 0 ns $end $var wire 1 ! a $end $enddefinitions $end",
        "$timescale 1 parsec $end $var wire 1 ! a $end $enddefinitions $end", "$var wire 1 ! a $end $enddefinitions $end #0 #1 #9000000000000000000",
        "$var wire 1 ! a $end $enddefinitions $end #0 #99999999999999999999999", "$var wire 1 ! a $end $enddefinitions $end #100 1! #0",
        "$var wire 1 ! a $end $enddefinitions $end #0 #abc", "$" * 100_000, "$enddefinitions $end " + "x" * 2_000_000,
    ]]
    cases += [("a.csv", d, {}) for d in [b"", b"# only\n", b"a,b\n1,x\n", b"1,0\n1\n", b"1,,0\n", b"0,1\n1,0\n", b"0.5,1\n0.5,0\n", b"0,1\nnan,0\n",
                                         b"0,1\n1e-9,0\n1e30,1\n", b"," * 100, b"1" * 2_000_000, b"0x10,1\n2,1\n"]]
    cases += [("a.csv", b"1,0\n", {"rate": "fast"}), ("a.bin", b"123", {}), ("a.bin", b"123", {"rate": "0"}), ("a.bin", b"123", {"rate": "1M", "channels": "33"}),
              ("a.bin", b"123", {"rate": "1M", "channels": "many"})]
    p = tmp / "bad"
    for i, (name, data, opts) in enumerate(cases):
        p.write_bytes(data)
        shutil.rmtree(tmp / "bad.cap", ignore_errors=True)
        got = cli(p, name, tmp / "bad.cap", opts)
        check(got.get("error"), f"damaged {i} {name} {data[:80]!r}: {got}")
        check(not (tmp / "bad.cap/head.json").exists(), f"damaged {i}: the capture was finished")
    r = random.Random(7)                                                # any answer, but no crash
    bases = [good, b"$timescale 1 ns $end $var wire 4 ! a $end $enddefinitions $end #0 b1 ! #5 b0 ! #9", b"t,a\n0,1\n1,0\n2,1\n"]
    for i in range(600):
        d = bytearray(bases[i % 3])
        for _ in range(r.randrange(1, 5)):
            at = r.randrange(len(d))
            d[at] = r.randrange(256)
        p.write_bytes(d[:r.randrange(len(d) + 1)] if i % 5 == 0 else d)
        cli(p, ["a.sr", "a.vcd", "a.csv"][i % 3], tmp / "bad.cap", {})


if __name__ == "__main__":
    EXE = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else build()
    for test in (round_trips, odd_files, damaged):
        with tempfile.TemporaryDirectory() as d:
            test(Path(d))
        print(test.__name__, "ok")
    print(f"{checks} checks passed")
