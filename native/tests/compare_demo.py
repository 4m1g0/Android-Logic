"""The demo signals of the application against the ones of web-logic, sample by sample. Run with web-logic/.venv/bin/python."""
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import numpy as np

sys.dont_write_bytecode = True                                     # web-logic is read only
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT.parent / "Lizard-Logic"))
from weblogic import demo  # noqa: E402

out = ROOT / "build" / "host"
out.mkdir(parents=True, exist_ok=True)
cli = out / "demo_cli"
sources = [ROOT / "native" / "tests" / "demo_cli.cpp", *[ROOT / "native" / "core" / f"{n}.cpp" for n in ("demo", "capture", "trigger", "triggers")]]
subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-O2", f"-I{ROOT / 'native' / 'core'}", *map(str, sources), "-o", str(cli), "-pthread"], check=True)


def samples(*args):
    return np.frombuffer(subprocess.run([str(cli), *map(str, args)], check=True, capture_output=True).stdout, np.uint8)


failures = 0
for rate in demo.RATES:
    want, got = demo.pattern(rate), samples(rate)
    ok = np.array_equal(want, got)
    detail = "" if ok else f" (sizes {len(got)}/{len(want)}" + (f", first difference {int(np.argmax(got != want))})" if len(got) == len(want) else ")")
    print(("ok  " if ok else "FAIL"), "pattern at", rate, detail)
    failures += not ok

# runDemo: more than a period, at the pace of the real time
rate, n = 100_000, 25_000
with tempfile.TemporaryDirectory() as d:
    t = time.monotonic()
    got = samples(rate, n, Path(d) / "c")
    t = time.monotonic() - t
ok = np.array_equal(got, np.resize(demo.pattern(rate), n)) and 0.2 < t < 1
print(("ok  " if ok else "FAIL"), f"runDemo: {len(got)} samples in {t:.2f} s")
failures += not ok

print("DEMO: FAILURES" if failures else "DEMO: ALL OK")
sys.exit(failures != 0)
