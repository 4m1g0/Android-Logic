"""Runs the protocol decoders of libsigrokdecode without libsigrokdecode.  From weblogic/srd.py and the process side of weblogic/decode.py.

The decoders are unmodified Python classes that call `self.wait(conditions)` to move to the next sample that meets some conditions and
`self.put(...)` to publish results.  wait() is native (`_srd`, see engine.h); the rest is here.
"""
import importlib
import json
import os
import sys
import types

import _srd

OUTPUT_ANN, OUTPUT_PYTHON, OUTPUT_BINARY, OUTPUT_LOGIC, OUTPUT_META = range(5)
SRD_CONF_SAMPLERATE = 10000
BLOCK = 1 << 20
_paths: list = []


class Decoder:
    """Base class of the decoders (`sigrokdecode.Decoder`)."""
    _chmap: list = []
    _outputs: list
    _above: tuple = ()
    _sink = None
    _eng = None
    _source = None
    samplenum = 0
    matched = None

    def register(self, output_type, proto_id=None, meta=None):
        key = (output_type, proto_id or self.id, meta)
        outs = self.__dict__.setdefault("_outputs", [])
        if key not in outs:
            outs.append(key)
        return outs.index(key)

    def put(self, ss, es, out, data):
        kind = self._outputs[out][0]
        if kind == OUTPUT_PYTHON:
            for d in self._above:
                d.decode(ss, es, data)
        if self._sink is not None:
            self._sink(self, kind, int(ss), int(es), data, self._outputs[out])

    def has_channel(self, i):
        if not 0 <= i < len(self._chmap):
            raise IndexError("invalid channel index")
        return self._chmap[i] is not None

    def wait(self, conds=None):
        return self._eng.wait(conds, self)                # sets samplenum and matched

    def _before(self, pos):
        """Called by the engine before it waits for the block that starts at pos."""
        flush(self._source)
        if self._source.progress:
            self._source.progress(pos)


def install(paths) -> None:
    """Make `import sigrokdecode` and the decoder packages importable.  The first folders win."""
    m = types.ModuleType("sigrokdecode")
    m.Decoder, m.SRD_CONF_SAMPLERATE = Decoder, SRD_CONF_SAMPLERATE
    m.OUTPUT_ANN, m.OUTPUT_PYTHON, m.OUTPUT_BINARY, m.OUTPUT_LOGIC, m.OUTPUT_META = range(5)
    sys.modules["sigrokdecode"] = m
    _paths[:] = [str(p) for p in paths]
    for p in reversed(_paths):
        if p not in sys.path:
            sys.path.insert(0, p)


def load(name: str) -> type:
    return importlib.import_module(name).Decoder


class ArraySource:
    """All the samples are already there: bytes, `unit` of them for each sample."""
    progress = None

    def __init__(self, data: bytes, unit: int = 1, block: int = BLOCK, rate: int | None = None) -> None:
        self.raw, self.n, self.rate, self.flush = (data, unit), block, rate, []


class LiveSource:
    """Follows a capture that may still be growing (the capsule of a CaptureSource)."""
    progress = None
    n = BLOCK

    def __init__(self, capsule, rate: int = 0) -> None:
        self.raw, self.rate, self.flush = capsule, rate, []


def flush(source) -> None:
    """Some decoders publish what they were holding; the C library ignores their errors (some fail before the first transfer)."""
    for d in source.flush:
        try:
            d.flush()
        except Exception:
            pass


# ---------------------------------------------------------------- stacks
def _option(spec: dict, v):
    """Give a value that comes from JSON or a command line the type of the option."""
    d = spec["default"]
    if isinstance(d, bool) or isinstance(d, str):
        return str(v) if isinstance(d, str) else bool(v)
    if isinstance(d, int):
        return int(v)
    return float(v) if isinstance(d, float) else v


def channels_of(cls) -> list:
    return [*getattr(cls, "channels", ()), *getattr(cls, "optional_channels", ())]


def build(stack: list, source, rate: int | None, sink, strict: bool = True) -> list:
    """stack: [{"id", "options", "channels": {id: bit}, "initial": {id: 0|1}}], the first one reads the samples."""
    decs: list = []
    for spec in stack:
        cls = load(spec["id"])
        d = cls()
        given = spec.get("options") or {}
        d.options = {o["id"]: _option(o, given[o["id"]]) if o["id"] in given else o["default"] for o in getattr(cls, "options", ())}
        chans = channels_of(cls)
        m = spec.get("channels") or {}
        d._chmap = [m.get(c["id"]) for c in chans]
        d._sink = sink
        if not decs:
            missing = [c["name"] for c in getattr(cls, "channels", ()) if m.get(c["id"]) is None]
            if missing and strict:
                raise ValueError(f"channel not assigned: {', '.join(missing)}")
            ini = spec.get("initial") or {}
            initial = [int(ini[c["id"]]) if ini.get(c["id"]) in (0, 1) else -1 for c in chans]
            d._source = source
            d._eng = _srd.Engine(source.raw, d._chmap, initial, source.n)
        decs.append(d)
    for a, b in zip(decs, decs[1:]):
        a._above = (b,)
    for d in decs:
        if hasattr(d, "metadata"):
            d.metadata(SRD_CONF_SAMPLERATE, rate or 0)
    for d in decs:
        d.start()
        d.samplenum, d.matched = 0, None
    source.flush = [d for d in decs if hasattr(d, "flush")]
    return decs


def run(decs: list) -> None:
    try:
        decs[0].decode()
    except EOFError:
        pass
    flush(decs[0]._source)


def explain(e: Exception) -> str:
    n = type(e).__name__
    if n == "SamplerateError":
        return "This decoder needs to know the sample rate."
    if n == "LibraryError":
        return f"This decoder needs a library that is not installed ({e})."
    return str(e) if isinstance(e, ValueError) else f"The decoder failed: {n}: {e}"


def decode(stack_json: str, source, sink) -> None:
    """A whole stack over a source; what it finds goes to the sink (`_srd.Sink`), and so does the end, with why it failed or ""."""
    try:
        stack = json.loads(stack_json)
        rowof = [{c: i for i, r in reversed(list(enumerate(describe(load(s["id"]))["rows"]))) for c in r["classes"]} for s in stack]
        level: dict = {}

        def put(dec, kind, ss, es, data, out):
            d = level.get(id(dec), 0)
            if kind == OUTPUT_ANN:
                cls = int(data[0])
                sink.annotation(d, rowof[d].get(cls, 0), ss, es, cls, data[1])
            elif kind == OUTPUT_BINARY:
                sink.binary(d, int(data[0]), ss, bytes(data[1]))
            elif kind == OUTPUT_META:
                sink.meta(d, out[2][1], data)

        source.progress = sink.progress
        decs = build(stack, source, source.rate or None, put)
        level.update({id(d): i for i, d in enumerate(decs)})
        run(decs)
        sink.finish("")
    except Exception as e:
        sink.finish(explain(e))


# ---------------------------------------------------------------- list of decoders
def describe(cls) -> dict:
    def pairs(x):
        return [{"id": a[0], "name": a[1]} for a in x]
    anns = pairs(getattr(cls, "annotations", ()))
    rows = [{"id": r[0], "name": r[1], "classes": list(r[2])} for r in getattr(cls, "annotation_rows", ())]
    if not rows and anns:
        rows = [{"id": "all", "name": cls.name, "classes": list(range(len(anns)))}]
    loose = [i for i in range(len(anns)) if not any(i in r["classes"] for r in rows)]
    if loose:
        rows.append({"id": "other", "name": "Other", "classes": loose})
    return {"id": cls.id, "name": cls.name, "longname": cls.longname, "desc": cls.desc, "tags": list(getattr(cls, "tags", ())),
            "inputs": list(cls.inputs), "outputs": list(cls.outputs),
            "channels": [{**{k: c[k] for k in ("id", "name", "desc")}, "required": True} for c in getattr(cls, "channels", ())]
            + [{**{k: c[k] for k in ("id", "name", "desc")}, "required": False} for c in getattr(cls, "optional_channels", ())],
            "options": [{"id": o["id"], "desc": o["desc"], "default": o["default"], "values": list(o.get("values", ()))} for o in getattr(cls, "options", ())],
            "annotations": anns, "rows": rows, "binary": pairs(getattr(cls, "binary", ()))}


def catalogue() -> tuple:
    """Every decoder that loads, and why the others do not."""
    out, bad = {}, {}
    for base in _paths:
        if not os.path.isdir(base):
            continue
        for name in sorted(os.listdir(base)):
            if name in out or name == "common" or not os.path.exists(os.path.join(base, name, "__init__.py")):
                continue
            try:
                out[name] = describe(load(name))
                bad.pop(name, None)
            except Exception as e:                                    # a broken decoder must not hide the rest
                bad[name] = f"{type(e).__name__}: {e}"
    return sorted(out.values(), key=lambda d: d["name"].lower()), bad


def catalogue_json() -> str:
    decoders, broken = catalogue()
    return json.dumps({"decoders": decoders, "broken": broken})
