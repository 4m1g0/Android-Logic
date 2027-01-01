"""DecodeStore and compare of the native core against weblogic/decode.py, server.py and compare.py, with the same random input.
Run with the Python of web-logic:  ../Lizard-Logic/.venv/bin/python native/tests/compare_store.py"""
import asyncio
import json
import random
import subprocess
import sys
import tempfile
import threading
from array import array
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
WEB = ROOT.parent / "Lizard-Logic"
sys.dont_write_bytecode = True
sys.path[:0] = [str(WEB), str(WEB / "tests")]

from weblogic import compare, decode, demo, server  # noqa: E402
from test_core import make  # noqa: E402

OUT = ROOT / "build" / "host" / "store"
CLI = OUT / "store_cli"
WORDS = ["Start", "Stop", "ACK", "NACK", "Address write: 48", "Data read: 0F", "=SUM(A1)", "-12.5", "+3e-4", "-x", 'say "hi", ok', "é µs " * 20, "A" * 61, "b" * 60]
INFO = [{"name": f"Dec{d}, x", "rows": [{"name": f"row {r}"} for r in range(3)], "annotations": [{"name": f"@kind{c}"} for c in range(6)]} for d in range(2)]


def build() -> None:
    OUT.mkdir(parents=True, exist_ok=True)
    core = ROOT / "native" / "core"
    src = [ROOT / "native" / "tests" / "store_cli.cpp", core / "decode_store.cpp", core / "compare.cpp", core / "capture.cpp"]
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-O2", f"-I{core}", f"-I{ROOT / 'native' / 'third_party' / 'miniz'}",
                    *map(str, src), "-o", str(CLI), "-pthread"], check=True)


def cli(commands: list[dict]) -> list:
    text = "".join(json.dumps(c, ensure_ascii=False) + "\n" for c in commands)
    r = subprocess.run([str(CLI)], input=text.encode(), capture_output=True, check=True, timeout=600)
    return [json.loads(x) for x in r.stdout.decode().splitlines()]


def plain(x):
    return json.loads(json.dumps(x, default=lambda v: v.tolist()))


def same(name, got, want) -> None:
    want = plain(want)
    if got != want:
        raise AssertionError(f"{name}\n native {str(got)[:1500]}\n python {str(want)[:1500]}")


def python_store():
    d = decode.Decode.__new__(decode.Decode)
    d.rows, d.texts, d.bins, d.metas = {}, [], {}, {}
    d.pos, d.done, d.error, d.version, d.lock, d._sorted = 0, False, "", 0, threading.Lock(), (None, None)
    return d


def annotations(rnd, n: int, disorder: float) -> list[tuple]:
    """(row key, start, end, class, texts): mostly in order, with stretches of thin ones, wide ones, gaps and late arrivals."""
    keys = [(0, 0), (0, 1), (1, 0), (1, 2)]
    pos = dict.fromkeys(keys, 0)
    out, mode = [], 0
    for i in range(n):
        if i % 700 == 0:
            mode = rnd.randrange(3)
        k = rnd.choice(keys[:2] if mode == 0 else keys)
        pos[k] += rnd.choice([0, 1, 3, 10] if mode != 2 else [5, 20, 2000])
        width = rnd.choice([1, 2, 8] if mode != 1 else [1, 40, 900])
        if rnd.random() < 0.002:
            width = 20000
        ss = pos[k]
        if rnd.random() < disorder:
            ss = max(0, ss - rnd.choice([1, 30, 400, 100_000]))
        first = rnd.randrange(len(WORDS))
        texts = [WORDS[first], WORDS[first][:2]][:rnd.randint(1, 2)]
        out.append((k, ss, ss + width, rnd.randrange(6), texts))
    return out


def feed(d, batch: list[tuple], known: dict) -> None:
    rows: dict = {}
    for k, ss, es, cls, texts in batch:
        i = known.get(tuple(texts))
        if i is None:
            i = known[tuple(texts)] = len(d.texts)
            d.texts.append(texts)
        r = rows.setdefault(k, ([], [], [], []))
        for col, v in zip(r, (ss, es, cls, i)):
            col.append(v)
    for k, cols in rows.items():
        d.rows.setdefault(k, decode.Row()).add(tuple(np.array(c, t) for c, t in zip(cols, decode.Row.TYPES)))
    d.version += 1


def queries(rnd, d, end: int, commands: list, expected: list) -> None:
    for spp in (0.01, 1, 3, 12, 80, 1000, end / 800):
        for _ in range(3):
            span = spp * 800
            a = rnd.uniform(-span / 2, end) if spp < end / 800 else 0.0
            commands.append({"op": "view", "a": a, "b": a + span, "spp": spp})
            expected.append((f"view spp={spp} a={a}", d.view(a, a + span, spp)))
    for n in range(14):
        rows = rnd.choice([None, [(0, 0)], [(1, 2), (0, 1)], [], [(5, 5)]])
        text = rnd.choice(["", "", "ack", "ADDRESS", "a", "nothing", "st"])
        span = rnd.choice([None, (0, end // 3), (end // 2, end // 2 + 500)])
        skip = rnd.choice([[], [(0, 1), (1, 3)], [(1, 0), (1, 1), (1, 2)]])
        offset, limit, at = rnd.choice([0, 7, 400, 10 ** 7]), rnd.choice([1, 50, 200]), rnd.choice([None, None, 0.0, end / 2, float(end * 2)])
        q = {"rows": rows, "text": text, "skip": skip, **({"from": span[0], "to": span[1]} if span else {})}
        commands.append({"op": "table", **q, "offset": offset, "limit": limit, **({"at": at} if at is not None else {})})
        keys = None if rows is None else [tuple(r) for r in rows]
        expected.append((f"table {n} {q} {offset} {limit} {at}", d.table(keys, text, offset, limit, at, span, frozenset(skip))))
        most = rnd.choice([5, 100, 10 ** 6])
        commands.append({"op": "seq", "rows": rows, "skip": skip, "limit": most})
        got, more = d.sequence(keys, most, frozenset(skip))
        expected.append((f"sequence {n}", [[[a, b, k[0], k[1], t] for a, b, k, t in got], more]))


def csv_of(d, q: dict, rate: int) -> bytes:
    """server.h_table_csv() itself, with the answer collected instead of sent."""
    parts = []

    class Response:
        def __init__(self, **kw): pass
        async def prepare(self, req): pass
        async def write(self, b): parts.append(b)
        async def write_eof(self): pass

    class App:
        catalogue = {0: INFO[0], 1: INFO[1]}
        _table_args = staticmethod(server.App._table_args)

        def _run(self, req):
            tab = type("S", (), {"name": "tab"})
            cap = type("C", (), {"rate": rate})
            d.stack = [{"id": 0}, {"id": 1}]
            return tab, cap, d

    old = server.web.StreamResponse
    server.web.StreamResponse = Response
    try:
        asyncio.run(server.App.h_table_csv(App(), type("R", (), {"query": q})()))
    finally:
        server.web.StreamResponse = old
    return b"".join(parts)


def store(seed: int, n: int, disorder: float, tmp: Path) -> None:
    rnd = random.Random(seed)
    d, known = python_store(), {}
    anns = annotations(rnd, n, disorder)
    end = max(a[2] for a in anns)
    commands, expected, i = [], [], 0
    stops = sorted({rnd.randrange(1, n) for _ in range(2)} | {n})
    for stop in stops:
        while i < stop:
            batch = anns[i:min(stop, i + rnd.choice([1, 3, 100, 4000]))]
            feed(d, batch, known)
            commands += [{"op": "ann", "d": k[0], "r": k[1], "ss": ss, "es": es, "cls": c, "texts": t} for k, ss, es, c, t in batch]
            i += len(batch)
        queries(rnd, d, end, commands, expected)
    at, data = 0, d.bins.setdefault((1, 0), (bytearray(), array("q"), array("q")))
    for k in range(50):
        chunk = "".join(rnd.choice("abcdef") for _ in range(rnd.randint(1, 5)))
        data[1].append(at); data[2].append(k * 10); data[0].extend(chunk.encode())
        commands.append({"op": "bin", "d": 1, "c": 0, "ss": k * 10, "data": chunk})
        at += len(chunk)
    for offset in (0, 1, 17, at - 1, at + 5):
        commands.append({"op": "bytes", "d": 1, "c": 0, "offset": offset, "limit": 40})
        expected.append((f"bytes {offset}", [bytes(data[0][offset:offset + 40]).decode(), at, d.position_of_byte((1, 0), offset) or 0]))
    commands.append({"op": "status"})
    status = plain(d.status())
    commands.append({"op": "csv", "path": str(tmp / "t.csv"), "info": INFO, "rate": 24_000_000, "rows": [(0, 0), (1, 2)], "text": "a"})
    got = cli(commands)
    for (name, want), x in zip(expected, got):
        same(f"seed {seed}: {name}", x, want)
    assert len(got) == len(expected) + 2
    for key in ("pos", "done", "error", "counts", "binary", "meta"):
        same(f"status {key}", got[-2][key], status[key])
    assert got[-1] is True
    same("csv", (tmp / "t.csv").read_bytes().decode(), csv_of(d, {"rows": "0.0,1.2", "q": "a"}, 24_000_000).decode())


def decoded(name, a: list, b: list, ra=1000, rb=1000, za=0, zb=0, more=False) -> None:
    flat = lambda v: [[s, e, row[0], row[1], t] for s, e, row, t in v]
    got = cli([{"op": "decoded", "a": flat(a), "b": flat(b), "ra": ra, "rb": rb, "za": za, "zb": zb, "more": more}])[0]
    same(name, got, compare.decoded(a, b, ra, rb, za, zb, more))


def decoded_cases() -> None:
    seq = lambda texts, step=100: [(i * step, i * step + 50, (0, 1), t) for i, t in enumerate(texts)]
    a = seq("Start 48 A 01 02 03 Stop Start 49 Stop".split())
    b = seq("Start 48 A 01 FF 03 Stop Start 49 A Stop".split())
    for name, x, y in (("decoded", a, b), ("equal", a, a), ("empty a", [], b), ("empty b", a, []), ("both empty", [], [])):
        decoded(name, x, y)
    rnd = random.Random(2)
    for n in range(300):
        x, y = ([str(rnd.randrange(4)) for _ in range(rnd.randint(0, 14))] for _ in range(2))
        decoded(f"short {n}", seq(x), seq(y, 101), 1000, 2000, 7, 30, n % 7 == 0)
    for n, (size, kinds) in enumerate(((3000, 5), (3000, 200), (30_000, 200), (25_000, 3000))):
        x = [str(rnd.randrange(kinds)) for _ in range(size)]
        y = list(x)
        for _ in range(size // 100):
            y.insert(rnd.randrange(len(y)), "new")
            del y[rnd.randrange(len(y))]
        decoded(f"long {n}", seq(x), seq(y, 103))
        decoded(f"unrelated {n}", seq(x), seq([str(rnd.randrange(kinds)) for _ in range(size - 2)]))


def signal_cases(tmp: Path) -> None:
    p = demo.pattern(4_000_000)
    x = p.copy()
    x[300_000:300_020] ^= 1 << 2                                          # a pulse that was not there
    later = np.concatenate([np.full(7777, p[0], np.uint8), p])
    short = p[:1_500_000].copy()
    inverted = p ^ 8
    others = [("same at another rate", demo.pattern(8_000_000), 8_000_000, None), ("extra pulse", x, 4_000_000, None),
              ("later", later, 4_000_000, None), ("shorter", short, 4_000_000, None), ("inverted", inverted, 4_000_000, None),
              ("triggered", p, 4_000_000, 12_345)]
    chans = list(range(8))
    a = make(tmp, p, 4_000_000, "a")
    p.tofile(tmp / "a.bin")
    for i, (name, q, rate, trigger) in enumerate(others):
        b = make(tmp, q, rate, f"b{i}")
        if trigger is not None:
            b.head.trigger = trigger
        q.tofile(tmp / f"b{i}.bin")
        for align in ("trigger", "activity"):
            za, zb = compare.zero(a, align, chans), compare.zero(b, align, chans)
            got = cli([{"op": "signals", "align": align, "chans": chans,
                        "a": {"folder": str(tmp / f"na{i}{align}"), "data": str(tmp / "a.bin"), "rate": 4_000_000},
                        "b": {"folder": str(tmp / f"nb{i}{align}"), "data": str(tmp / f"b{i}.bin"), "rate": rate, "trigger": trigger}}])[0]
            same(f"signals {name} {align}", got, [za, zb, compare.signals(a, b, chans, demo.NAMES, za, zb)])


def main() -> None:
    build()
    with tempfile.TemporaryDirectory(dir=OUT) as t:
        tmp = Path(t)
        for seed, (n, disorder) in enumerate(((3, 0.5), (400, 0), (400, 0.3), (6000, 0), (20_000, 0.01), (40_000, 0))):
            store(seed, n, disorder, tmp)
        decoded_cases()
        signal_cases(tmp)
    print("store and compare: the same as the original")


if __name__ == "__main__":
    main()
