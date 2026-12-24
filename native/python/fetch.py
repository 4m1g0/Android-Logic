#!/usr/bin/env python3
"""Gets CPython for Android and prepares what the APK needs of it: libpython in jniLibs, and python.zip + version.txt in the assets."""
import hashlib
import shutil
import tarfile
import tempfile
import urllib.request
import zipfile
from pathlib import Path

VERSION = "3.15"
URL = "https://www.python.org/ftp/python/3.15.3/python-3.15.3-aarch64-linux-android.tar.gz"
SHA256 = "d15c5fd798d5e159754a75ac7a20af3915a6204f2afa49fbc82b49eb367dbdeb"
HERE = Path(__file__).resolve().parent
MAIN = HERE.parent.parent / "app/src/main"
DIST = HERE / "dist/aarch64"
LIB = DIST / "prefix/lib"

# What no decoder uses: parts of the standard library, and extension modules (their names, and the beginning of some)
SKIP_DIRS = {"test", "idlelib", "tkinter", "turtledemo", "ensurepip", "lib2to3", "pydoc_data", "__pycache__", "sqlite3", "site-packages"}
SKIP_MODULES = {"_sqlite3", "_ssl", "_hashlib", "_ctypes_test", "_xxtestfuzz", "_remote_debugging", "_lsprof", "_socket", "_lzma", "_bz2", "_zstd",
                "_multibytecodec", "syslog", "termios", "resource", "_uuid"}
SKIP_PREFIXES = ("_test", "xx", "_codecs_", "_interp")


def download() -> None:
    if (LIB / f"libpython{VERSION}.so").exists():
        return
    with tempfile.TemporaryDirectory() as tmp:
        archive = Path(tmp) / "python.tar.gz"
        urllib.request.urlretrieve(URL, archive)
        with archive.open("rb") as f:
            got = hashlib.file_digest(f, "sha256").hexdigest()
        if got != SHA256:
            raise SystemExit(f"wrong sha256 of {URL}: {got}")
        DIST.mkdir(parents=True, exist_ok=True)
        with tarfile.open(archive) as t:
            t.extractall(DIST, filter="data")              # refuses paths and links that leave the folder


def wanted(p: Path, root: Path) -> bool:
    parts = p.relative_to(root).parts
    if any(x in SKIP_DIRS or x.startswith("config-") for x in parts[:-1]) or p.suffix == ".pyc":
        return False
    if parts[0] != "lib-dynload":
        return True
    name = p.name.split(".")[0]
    return name not in SKIP_MODULES and not name.startswith(SKIP_PREFIXES)


def files():
    """(name in the zip, file), always in the same order."""
    for root, prefix, keep in ((LIB / f"python{VERSION}", f"lib/python{VERSION}", wanted), (HERE / "decoders", "decoders", None)):
        for p in sorted(root.rglob("*")):
            if p.is_file() and "__pycache__" not in p.parts and (keep is None or keep(p, root)):
                yield f"{prefix}/{p.relative_to(root).as_posix()}", p
    yield "code/srd.py", HERE / "srd.py"


def main() -> None:
    download()
    jni, assets = MAIN / "jniLibs/arm64-v8a", MAIN / "assets/python"
    jni.mkdir(parents=True, exist_ok=True)
    assets.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(LIB / f"libpython{VERSION}.so", jni / f"libpython{VERSION}.so")  # needs only libraries of Android
    target = assets / "python.zip"
    with zipfile.ZipFile(target, "w", zipfile.ZIP_STORED) as z:    # the APK compresses it
        for name, path in files():
            z.writestr(zipfile.ZipInfo(name), path.read_bytes())   # a fixed date: the same files give the same hash
    (assets / "version.txt").write_text(hashlib.sha256(target.read_bytes()).hexdigest() + "\n")
    print(f"{target}: {target.stat().st_size / 1e6:.1f} MB")


if __name__ == "__main__":
    main()
