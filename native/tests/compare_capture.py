"""native/core/capture.cpp against weblogic/capture.py: the same samples and operations, the same columns, edges and statistics.

Run with the interpreter of web-logic (numpy): ../Lizard-Logic/.venv/bin/python native/tests/compare_capture.py [seed]
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
sys.dont_write_bytecode = True                                  # web-logic is read only
sys.path.insert(0, str(ROOT.parent / "Lizard-Logic"))
from weblogic.capture import DONE, Capture, Writer              # noqa: E402

BUILD = ROOT / "build/host/capture"
CLI = BUILD / "capture_cli"
DTYPES = {1: np.uint8, 2: np.uint16, 4: np.uint32}
RATE = 24_000_000


def build():
    BUILD.mkdir(parents=True, exist_ok=True)
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-O2", "-I" + str(ROOT / "native/core"), str(ROOT / "native/core/capture.cpp"),
                    str(ROOT / "native/tests/capture_cli.cpp"), "-o", str(CLI), "-lpthread"], check=True)


def signal(rng, kind, n, unit):
    bits, t = 8 * unit, DTYPES[unit]
    top = 1 << bits
    if kind == "random":
        return rng.integers(0, top, n, dtype=np.uint64).astype(t)
    if kind == "constant":
        return np.full(n, int(rng.integers(0, top)), t)
    if kind == "runs":                                          # every channel with its own period; the last ones never change
        x = np.zeros(n, t)
        for ch in range(bits - 2):
            mean = 1 << int(rng.integers(0, 20))
            lengths = rng.integers(1, 2 * mean + 1, n // mean + 16)
            v = np.repeat(np.arange(len(lengths)) & 1, lengths)[:n]
            x[:len(v)] |= (v << ch).astype(t)
        return x | t(1 << (bits - 1))
    # one-sample pulses, up and down, at the boundaries of the pyramid and anywhere
    idle = int(rng.integers(0, top))
    x = np.full(n, idle, t)
    where = [0, n - 1, 63, 64, 65, 4095, 4096, 4097, 262143, 262144, 262145, n // 2, *rng.integers(0, n, 12)]
    for i in where:
        if 0 <= i < n and rng.random() < 0.7:
            x[i] = idle ^ (1 << int(rng.integers(0, bits)))
    return x


def queries(rng, x, unit, count):
    """Columns at every zoom, edges near what changes and statistics, with `count` samples written."""
    bits = 8 * unit
    out = []
    for k in range(0, max(1, count).bit_length() + 2):
        last = max(0, (count - 1) >> k)
        for first in sorted({0, int(rng.integers(0, last + 1)), max(0, last - 5), last + 1}):
            out.append(f"cols {k} {first} {int(rng.choice([1, 7, 300, 1024]))}")
    changes = np.flatnonzero(np.diff(x[:count])) + 1
    spots = [-1, 0, 1, 63, 64, 65, 4095, 4096, 262143, 262144, count // 2, count - 2, count - 1, count]
    spots += [int(i) for i in rng.integers(0, max(1, count), 25)]
    if len(changes):
        spots += [int(c) + d for c in rng.choice(changes, min(25, len(changes))) for d in (-1, 0)]
    for i in spots:
        for ch in {0, int(rng.integers(0, bits)), bits - 1}:
            out += [f"next {ch} {i}", f"prev {ch} {i}"]
    out.append(f"stats 0 {count} {bits}")
    out.append(f"stats -5 {count + 100} 3")
    for _ in range(6):
        a, b = sorted(int(v) for v in rng.integers(0, count + 1, 2))
        out.append(f"stats {a} {b} {bits}")
    out.append(f"stats {count} 0 2")
    return out


def script(rng, x, unit, limit):
    """Written in pieces; some are not yet in the pyramid when asked."""
    n, at, out = len(x), 0, []
    cuts = sorted({int(v) for v in rng.integers(1, n + 1, 3)} | {n})
    for i, cut in enumerate(cuts):
        out.append(f"write {cut - at}")
        at = cut
        if i == 0 or rng.random() < 0.5:
            out += queries(rng, x, unit, min(at, limit))
        if rng.random() < 0.7:
            out.append("update")
        out += queries(rng, x, unit, min(at, limit))
    out += ["finish", "reopen"] + queries(rng, x, unit, min(n, limit))
    out += ["update"] + queries(rng, x, unit, min(n, limit))
    return out


def number(v):
    return -1 if v is None else v


def original(folder, x, unit, limit, ops):
    cap = Capture.create(folder)
    w = Writer(folder, unit, RATE, limit)
    at, out = 0, []
    for line in ops:
        op, *args = line.split()
        args = [int(v) for v in args]
        if op == "write":
            more = w.write(x[at:at + args[0]])
            at += args[0]
            out.append(f"{cap.count} {int(more)}")
        elif op == "update":
            cap.update()
        elif op == "cols":
            a, o = cap.columns(*args)
            out.append(" ".join([str(len(a))] + [f"{i},{j}" for i, j in zip(a.tolist(), o.tolist())]))
        elif op == "next":
            out.append(str(number(cap.next_edge(*args))))
        elif op == "prev":
            out.append(str(number(cap.prev_edge(*args))))
        elif op == "stats":
            out.append(json.dumps(cap.stats(*args)))
        elif op == "finish":
            w.close()
        elif op == "reopen":
            cap = Capture(folder)                               # no pyramid yet, as the restored one
            out.append(f"{cap.count} {cap.unitsize} {cap.rate} {DONE}")
    return out


def same(line, a, b):
    if line.startswith("stats"):
        return json.loads(a) == json.loads(b)
    return a == b


def case(rng, tmp, name, kind, n, unit, limit=None):
    x = signal(rng, kind, n, unit)
    limit = n if limit is None else limit
    ops = script(rng, x, unit, limit)
    folder = tmp / name
    folder.mkdir()
    (folder / "samples").write_bytes(x.tobytes())
    (folder / "script").write_text("\n".join(ops) + "\n")
    run = subprocess.run([str(CLI), str(folder / "cpp"), str(folder / "samples"), str(unit), str(RATE), str(limit), str(folder / "script")],
                         capture_output=True, text=True)
    if run.returncode:
        print(f"FAIL {name}: capture_cli exited with {run.returncode} {run.stderr}")
        return 1
    got = run.stdout.splitlines()
    want = original(folder / "py", x, unit, limit, ops)
    asked = [line for line in ops if line not in ("update", "finish")]
    if len(got) != len(want):
        print(f"FAIL {name}: {len(got)} results, expected {len(want)}")
        return 1
    bad = [(q, g, w) for q, g, w in zip(asked, got, want) if not same(q, g, w)]
    for q, g, w in bad[:5]:
        print(f"FAIL {name}: {q}\n  got      {g[:300]}\n  expected {w[:300]}")
    print(f"{'FAIL' if bad else 'ok  '} {name}: {len(asked)} results, {len(bad)} differ")
    return bool(bad)


def main():
    seed = int(sys.argv[1]) if len(sys.argv) > 1 else 1
    rng = np.random.default_rng(seed)
    build()
    failed = 0
    with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
        for unit in (1, 2, 4):
            for n in (1, 63, 64, 65, 4097, 70_001, 262_145, 1_100_003):
                for kind in ("random", "constant", "runs", "pulses"):
                    failed += case(rng, Path(tmp), f"{kind}-{n}-u{unit}", kind, n, unit)
            failed += case(rng, Path(tmp), f"limit-u{unit}", "runs", 100_000, unit, 65_537)
            failed += case(rng, Path(tmp), f"long-u{unit}", "runs", 5_000_011, unit, 8_000_000)
    print(f"{failed} cases differ")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
