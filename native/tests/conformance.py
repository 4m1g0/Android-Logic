"""web-logic/tests/conformance.py over native/python/srd.py and the native wait(): every decoder against the expected results of sigrok-test.

    git clone --depth 1 https://github.com/sigrokproject/sigrok-test   (and sigrok-dumps, next to it)
    python native/tests/conformance.py /path/to/folder [decoder ...]

It builds _srd.abi3.so in build/host first; no numpy, any CPython >= 3.13.
"""
import configparser
import io
import multiprocessing as mp
import re
import subprocess
import sys
import sysconfig
import time
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CORE, PYTHON, OUT = ROOT / "native/core", ROOT / "native/python", ROOT / "build/host/engine"


def build_module() -> None:
    """The extension that Android has built in, for this interpreter; only when the sources are newer."""
    so, sources = OUT / "_srd.abi3.so", [CORE / "srd_module.cpp", CORE / "engine.cpp"]
    if so.exists() and so.stat().st_mtime >= max(p.stat().st_mtime for p in [*sources, *CORE.glob("*.h")]):
        return
    include = Path(sysconfig.get_path("include"))
    if not (include / "Python.h").exists():                      # without the headers of this Python: the ones for Android do, both are LP64
        include = PYTHON / "dist/aarch64/prefix/include/python3.15"
    OUT.mkdir(parents=True, exist_ok=True)
    subprocess.check_call(["g++", "-std=c++17", "-Wall", "-Wextra", "-O2", "-fPIC", "-shared", f"-I{CORE}", "-isystem", str(include),
                           *map(str, sources), "-o", str(so)])


build_module()
sys.dont_write_bytecode = True
sys.path[:0] = [str(OUT), str(PYTHON)]
import srd                                                   # noqa: E402


def parse_rate(s) -> int:
    m = re.fullmatch(r"\s*([\d.]+)\s*([kKmMG]?)\s*(Hz)?\s*", str(s))
    if not m:
        raise ValueError(f"not a sample rate: {s!r}")
    return round(float(m[1]) * {"": 1, "k": 1e3, "K": 1e3, "M": 1e6, "m": 1e6, "G": 1e9}[m[2]])


def read_sr(path):
    z = zipfile.ZipFile(path)
    c = configparser.ConfigParser(strict=False)
    c.read_string(z.read("metadata").decode())
    d = c["device 1"]
    unit = int(d["unitsize"])
    base = d["capturefile"]
    names = [n for n in z.namelist() if re.fullmatch(re.escape(base) + r"(-\d+)?", n)]
    names.sort(key=lambda n: int(n[len(base) + 1:] or 0))
    raw = b"".join(z.read(n) for n in names)
    if unit not in (1, 2, 4):                                    # 3 -> 4; the engine reads at most 32 channels
        n, keep = len(raw) // unit, min(unit, 4)
        wide = bytearray(n * 4)
        for i in range(keep):
            wide[i::4] = raw[i:n * unit:unit]
        raw, unit = bytes(wide), 4
    return raw[:len(raw) // unit * unit], unit, parse_rate(d["samplerate"]) if "samplerate" in d else None


def parse(path):
    tests = []
    for line in path.read_text().split("\n"):
        f = line.split()
        if not f or f[0].startswith("#"):
            continue
        k = f.pop(0)
        if k == "test":
            tests.append({"name": f[0], "stack": [], "out": []})
        elif k == "protocol-decoder":
            s = {"id": f.pop(0), "channels": {}, "options": {}, "initial": {}}
            for a, b in zip(f[::2], f[1::2]):
                o, v = b.split("=")
                {"channel": lambda: s["channels"].__setitem__(o, int(v)), "option": lambda: s["options"].__setitem__(o, v),
                 "initial_pin": lambda: s["initial"].__setitem__(o, int(v))}[a]()
            tests[-1]["stack"].append(s)
        elif k == "input":
            tests[-1]["input"] = f
        elif k == "output":
            tests[-1]["out"].append({"pd": f[0], "type": f[1], **dict(zip(f[2::2], f[3::2]))})
    return tests


def one(job):
    root, pd, t, block = job
    srd.install([PYTHON / "decoders"])
    lines, res, err, took, n = {}, [], None, 0.0, 0
    try:
        data, unit, rate = read_sr(root / "sigrok-dumps" / t["input"][0])
        n = len(data) // unit

        def sink(dec, kind, ss, es, data, out):
            dec = type(dec)                                  # flexray uses self.id for something else
            if kind == srd.OUTPUT_ANN:
                name = dec.annotations[data[0]][0]
                x = f"{ss}-{es} {dec.id}: {name}:" + "".join(f' "{s.split(chr(0))[0]}"' for s in data[1]) + "\n"
                for key in ((dec.id, "annotation", None), (dec.id, "annotation", name)):
                    lines.setdefault(key, []).append(x)
            elif kind == srd.OUTPUT_PYTHON:
                lines.setdefault((dec.id, "python", None), []).append(f"{ss}-{es} {dec.id}: {data!r}\n")
            elif kind == srd.OUTPUT_BINARY:
                x = f"{ss}-{es} {dec.id}:" + "".join(f" {b:02x}" for b in data[1]) + "\n"
                for key in ((dec.id, "binary", None), (dec.id, "binary", dec.binary[data[0]][0])):
                    lines.setdefault(key, []).append(x)
        t0 = time.perf_counter()
        srd.run(srd.build(t["stack"], srd.ArraySource(data, unit, block), rate, sink, strict=False))
        took = time.perf_counter() - t0
    except Exception as e:
        err = f"{type(e).__name__}: {e}"
        if not any(o["type"] == "exception" for o in t["out"]):
            import traceback
            err += " | " + traceback.format_exc(limit=-3).replace("\n", " ")
    for o in t["out"]:
        name = f"{pd}/{t['name']}/{o['type']}/{o.get('class', '')}"
        if o["type"] == "exception":
            res.append((name, None if err and err.startswith(o["match"]) else f"expected {o['match']}, got {err}"))
        elif err:
            res.append((name, err))
        else:
            want = io.open(root / "sigrok-test/decoder/test" / o["pd"] / o["match"], newline="").readlines()
            got = lines.get((o["pd"], o["type"], o.get("class")), [])
            # what the reference tool does when it writes: texts end at a NUL, and a text with several lines takes several lines
            got = "".join(got).splitlines(True)
            want = "".join(want).splitlines(True)
            if want == got:
                res.append((name, None))
            else:
                i = next((i for i, (x, y) in enumerate(zip(want, got)) if x != y), min(len(want), len(got)))
                res.append((name, f"line {i + 1} of {len(want)}/{len(got)}: want {want[i:i + 1]} got {got[i:i + 1]}"))
    return res, took, n, f"{pd}/{t['name']}"


def size(root, t):
    p = root / "sigrok-dumps" / t["input"][0]
    return p.stat().st_size if p.exists() else 0


def unpacked(root, t):
    """MB of samples: what a process needs in memory, twice."""
    p = root / "sigrok-dumps" / t["input"][0]
    return sum(i.file_size for i in zipfile.ZipFile(p).infolist()) >> 20 if p.exists() else 0


if __name__ == "__main__":
    # --mb=0-150 --jobs=5: only the captures of that size, so many at once
    opts = dict(x[2:].split("=") for x in sys.argv[1:] if x.startswith("--"))
    args = [x for x in sys.argv[1:] if not x.startswith("--")]
    root, only = Path(args[0]).resolve(), args[1:]
    low, high = map(int, opts.get("mb", "0-1000000").split("-"))
    jobs = [(root, c.parent.name, t, b) for c in sorted((root / "sigrok-test/decoder/test").glob("*/test.conf")) if not only or c.parent.name in only
            for t in parse(c) for b in (srd.BLOCK, 4099)
            if b == srd.BLOCK or size(root, t) < 200_000]       # an odd small block checks the joints between blocks; short captures only
    jobs = [j for j in jobs if low <= unpacked(root, j[2]) < high]
    jobs.sort(key=lambda j: -size(root, j[2]))                   # the long ones first, so that no process is left alone with one at the end
    good = bad = 0
    slow = []
    with mp.get_context("spawn").Pool(int(opts.get("jobs", 0)) or None, maxtasksperchild=20) as pool:
        for res, took, n, name in pool.imap_unordered(one, jobs, 1):
            slow.append((took, n, name))
            for r, why in res:
                good, bad = good + (why is None), bad + (why is not None)
                if why:
                    print("FAIL", r, "·", why[:600])
    print(f"{good} equal, {bad} different, {len({j[1] for j in jobs})} decoders")
    for took, n, name in sorted(slow, reverse=True)[:6]:
        print(f"  {took:.2f} s  {n:>11} samples  {name}")
    sys.exit(bool(bad))
