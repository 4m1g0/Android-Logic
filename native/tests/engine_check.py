"""WaitEngine against srd.Engine of web-logic, step by step, with random signals and conditions and odd block sizes.

    ../Lizard-Logic/.venv/bin/python native/tests/engine_check.py [cases [first seed]]
"""
import random
import sys
from pathlib import Path

import conformance                                           # builds _srd and puts it in the path
import _srd
import numpy as np

sys.path.append(str(conformance.ROOT.parent / "Lizard-Logic"))
from weblogic import srd as original                         # noqa: E402

BLOCKS = (1, 2, 3, 5, 7, 8, 9, 15, 17, 31, 64, 65, 127, 1001, 4099, 1 << 20)


class Dec:
    """What the engines need of a decoder; counts the flushes."""
    samplenum, matched, flushes = 0, None, 0

    def flush(self):
        self.flushes += 1

    def _before(self, pos):
        self.flush()


def signal(rng, unit):
    """Runs of equal samples, from single ones to long ones, where few or many bits change."""
    n = rng.choice((0, 1, 2, 9, 50, 300, 3000))
    long = rng.choice((1, 3, 12, 80))
    out, v = [], rng.getrandbits(8 * unit)
    while len(out) < n:
        out += [v] * rng.randint(1, rng.choice((1, long)))
        for _ in range(rng.choice((1, 1, 2, 4))):
            v ^= 1 << rng.randrange(8 * unit)
    return np.array(out[:n], dtype=np.dtype(f"<u{unit}"))


def condition(rng, nch):
    c = {}
    for _ in range(rng.choice((0, 1, 1, 1, 2, 2, 3))):
        ch = rng.randrange(nch) if rng.random() < 0.97 else rng.choice((-1, nch))
        c[ch] = rng.choice("hlrfen") if rng.random() < 0.98 else "x"
    if rng.random() < 0.2:
        c["skip"] = rng.choice((0, 1, 2, rng.randrange(20), rng.randrange(500), -1, 100000))
    return c


def conditions(rng, nch):
    r = rng.random()
    if r < 0.08:
        return rng.choice((None, {}, []))
    if r < 0.5:
        return condition(rng, nch)
    return [condition(rng, nch) for _ in range(rng.randint(1, 4))]


def step(wait, dec, conds):
    try:
        pins = wait(conds)
    except EOFError:
        return "end", dec.samplenum, dec.flushes
    return tuple(pins), dec.samplenum, tuple(dec.matched), dec.flushes


def case(seed) -> bool:
    rng = random.Random(seed)
    unit, nch, block = rng.choice((1, 1, 2, 4)), rng.randint(1, 6), rng.choice(BLOCKS)
    a = signal(rng, unit)
    low = rng.choice((8 * unit, 3))                              # few bits: channels that share one
    chmap = [None if rng.random() < 0.15 else rng.randrange(low) for _ in range(nch)]
    initial = {i: rng.choice((0, 1)) for i in range(nch) if rng.random() < 0.3}

    one, two = Dec(), Dec()
    source = original.ArraySource(a, block)
    source.flush = [one]
    ref = original.Engine(one, source, chmap, initial)
    new = _srd.Engine((a.tobytes(), unit), chmap, [initial.get(i, -1) for i in range(nch)], block)

    ends, history = 0, []
    for _ in range(2000):
        conds = conditions(rng, nch)
        history.append(conds)
        want = step(ref.wait, one, conds)
        got = step(lambda c: new.wait(c, two), two, conds)
        if want != got:
            print(f"seed {seed}: unit {unit}, block {block}, chmap {chmap}, initial {initial}, {len(a)} samples, step {len(history)}")
            print(f"  conditions {history[-3:]}\n  want {want}\n  got  {got}")
            return False
        ends += want[0] == "end"
        if ends == 2:
            break
    return True


if __name__ == "__main__":
    count = int(sys.argv[1]) if len(sys.argv) > 1 else 20000
    first = int(sys.argv[2]) if len(sys.argv) > 2 else 0
    for seed in range(first, first + count):
        if not case(seed):
            sys.exit(1)
    print(f"{count} cases equal")
