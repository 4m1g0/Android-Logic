// Python side of engine.h. Only the limited API, so that the same file is also an importable extension on the PC (without libpython).
#define Py_LIMITED_API 0x030d0000
#include "srd_module.h"

#include <algorithm>
#include <memory>
#include <new>
#include <unordered_map>

namespace la {
namespace {

constexpr const char* CAPSULE = "la.CaptureSource";
PyTypeObject* engineType = nullptr;
PyTypeObject* sinkType = nullptr;
PyObject* sSamplenum = nullptr;
PyObject* sMatched = nullptr;
PyObject* sBefore = nullptr;

struct Raised {};                                                   // a Python error is set: leave WaitEngine::wait

/** The samples of a bytes object. */
struct BytesSource : SampleSource {
    const uint8_t* base = nullptr;
    int width = 1;
    int64_t count = 0;
    int64_t block(int64_t i, int64_t most, const uint8_t*& data, int& unit) override {
        if (i >= count) return 0;
        data = base + i * width;
        unit = width;
        return std::min(most, count - i);
    }
};

/** Waits for the samples without the GIL; also lets the others run between blocks. */
struct Unlocked : SampleSource {
    SampleSource* real = nullptr;
    int64_t next = 0;                                               // the first sample of the block to come
    int64_t block(int64_t i, int64_t most, const uint8_t*& data, int& unit) override {
        PyThreadState* state = PyEval_SaveThread();
        const int64_t n = real->block(i, most, data, unit);
        PyEval_RestoreThread(state);
        next = i + n;
        return n;
    }
};

struct Engine {
    PyObject* keep = nullptr;                                       // the bytes or the capsule
    PyObject* decoder = nullptr;                                    // borrowed, only during wait()
    PyObject* matched = nullptr;                                    // the last one
    BytesSource bytes;
    Unlocked source;
    std::unique_ptr<WaitEngine> wait;
    std::vector<std::vector<Condition>> pool;                       // by number of conditions, so that nothing is allocated at each wait()
    std::unordered_map<std::string, PyObject*> pins;
    std::unordered_map<uint32_t, PyObject*> matches;
    std::string key;

    ~Engine() {
        for (auto& p : pins) Py_DECREF(p.second);
        for (auto& m : matches) Py_DECREF(m.second);
        Py_XDECREF(matched);
        Py_XDECREF(keep);
    }
};

struct EngineObject { PyObject_HEAD Engine* e; };
struct SinkObject { PyObject_HEAD SrdSink* sink; std::vector<std::string>* texts; };

void freeObject(PyObject* self) {
    PyTypeObject* type = Py_TYPE(self);
    reinterpret_cast<freefunc>(PyType_GetSlot(type, Py_tp_free))(self);
    Py_DECREF(type);
}

// ---------------------------------------------------------------- the engine
/** An int that may be too big for what it is used for. False = not an int (the error is set). */
bool toInt(PyObject* o, int64_t& out) {
    int overflow = 0;
    const long long v = PyLong_AsLongLongAndOverflow(o, &overflow);
    if (v == -1 && !overflow && PyErr_Occurred()) return false;
    out = overflow > 0 ? INT64_MAX : overflow < 0 ? INT64_MIN : v;
    return true;
}

bool parseCondition(PyObject* dict, Condition& c) {
    c.terms.clear();
    c.hasSkip = false;
    c.skip = 0;
    if (!PyDict_Check(dict)) {
        PyErr_SetString(PyExc_TypeError, "a condition must be a dict");
        return false;
    }
    Py_ssize_t at = 0;
    PyObject *k, *v;
    while (PyDict_Next(dict, &at, &k, &v)) {
        if (PyUnicode_Check(k)) {                                   // 'skip'
            if (v == Py_None) continue;
            if (!toInt(v, c.skip)) return false;
            c.hasSkip = true;
            continue;
        }
        int64_t ch = 0;
        if (!toInt(k, ch)) return false;
        const Py_ssize_t n = PyUnicode_GetLength(v);
        if (n < 0) return false;
        const Py_UCS4 kind = n ? PyUnicode_ReadChar(v, 0) : '?';
        c.terms.push_back({ch < 0 || ch > 0xffff ? -1 : static_cast<int>(ch), kind < 128 ? static_cast<char>(kind) : '?'});
    }
    return true;
}

/** conds: None, a dict or a list of dicts. nullptr = error. */
const std::vector<Condition>* parse(Engine& e, PyObject* conds) {
    Py_ssize_t n = 0;
    bool one = false;
    const int truth = conds == Py_None ? 0 : PyObject_IsTrue(conds);
    if (truth < 0) return nullptr;
    if (truth) {
        one = PyDict_Check(conds);
        n = one ? 1 : PySequence_Size(conds);
        if (n < 0) return nullptr;
    }
    if (e.pool.size() <= static_cast<size_t>(n)) e.pool.resize(n + 1);
    std::vector<Condition>& out = e.pool[n];
    out.resize(n);
    for (Py_ssize_t i = 0; i < n; ++i) {
        PyObject* item = one ? Py_NewRef(conds) : PySequence_GetItem(conds, i);
        if (!item) return nullptr;
        const bool ok = parseCondition(item, out[i]);
        Py_DECREF(item);
        if (!ok) return nullptr;
    }
    return &out;
}

/** New reference. */
PyObject* pinTuple(Engine& e) {
    const std::vector<uint8_t>& p = e.wait->pins();
    e.key.assign(p.begin(), p.end());
    auto found = e.pins.find(e.key);
    if (found != e.pins.end()) return Py_NewRef(found->second);
    PyObject* t = PyTuple_New(p.size());
    if (!t) return nullptr;
    for (size_t i = 0; i < p.size(); ++i) PyTuple_SetItem(t, i, PyLong_FromLong(p[i]));
    if (e.pins.size() < 65536) e.pins.emplace(e.key, Py_NewRef(t));  // a parallel bus of noise could fill the memory
    return t;
}

/** New reference. */
PyObject* matchedTuple(Engine& e) {
    const std::vector<bool>& m = e.wait->matched();
    const bool small = m.size() <= 12;
    uint32_t key = 1;
    if (small) {
        for (bool b : m) key = key << 1 | b;
        auto found = e.matches.find(key);
        if (found != e.matches.end()) return Py_NewRef(found->second);
    }
    PyObject* t = PyTuple_New(m.size());
    if (!t) return nullptr;
    for (size_t i = 0; i < m.size(); ++i) PyTuple_SetItem(t, i, PyBool_FromLong(m[i]));
    if (small) e.matches.emplace(key, Py_NewRef(t));
    return t;
}

PyObject* engineNew(PyTypeObject* type, PyObject* args, PyObject* kw) {
    static const char* names[] = {"source", "chmap", "initial", "block", nullptr};
    PyObject *source, *chmap, *initial = Py_None;
    long long block = 1 << 20;
    if (!PyArg_ParseTupleAndKeywords(args, kw, "OO|OL", const_cast<char**>(names), &source, &chmap, &initial, &block)) return nullptr;
    try {
        auto e = std::make_unique<Engine>();
        if (PyCapsule_CheckExact(source)) {
            e->source.real = static_cast<CaptureSource*>(PyCapsule_GetPointer(source, CAPSULE));
            if (!e->source.real) return nullptr;
        } else {                                                    // (bytes, unit)
            PyObject* data;
            int unit;
            char* p;
            Py_ssize_t n;
            if (!PyArg_ParseTuple(source, "Oi", &data, &unit) || PyBytes_AsStringAndSize(data, &p, &n) < 0) return nullptr;
            if (unit != 1 && unit != 2 && unit != 4) {
                PyErr_SetString(PyExc_ValueError, "unit must be 1, 2 or 4");
                return nullptr;
            }
            e->bytes.base = reinterpret_cast<const uint8_t*>(p);
            e->bytes.width = unit;
            e->bytes.count = n / unit;
            e->source.real = &e->bytes;
        }
        e->keep = Py_NewRef(source);
        std::vector<int> channels, pins;
        for (int list = 0; list < 2; ++list) {
            PyObject* from = list ? initial : chmap;
            if (from == Py_None) continue;
            const Py_ssize_t n = PySequence_Size(from);
            if (n < 0) return nullptr;
            for (Py_ssize_t i = 0; i < n; ++i) {
                PyObject* item = PySequence_GetItem(from, i);
                if (!item) return nullptr;
                int64_t v = -1;
                const bool ok = item == Py_None || toInt(item, v);
                Py_DECREF(item);
                if (!ok) return nullptr;
                (list ? pins : channels).push_back(v < 0 || v > 31 ? -1 : static_cast<int>(v));
            }
        }
        e->wait = std::make_unique<WaitEngine>(e->source, std::move(channels), std::move(pins), block);
        Engine* raw = e.get();
        raw->wait->beforeBlock = [raw] {                            // srd.Decoder._before: flush()
            if (!raw->decoder) return;
            PyObject* pos = PyLong_FromLongLong(raw->source.next);
            PyObject* r = pos ? PyObject_CallMethodObjArgs(raw->decoder, sBefore, pos, nullptr) : nullptr;
            Py_XDECREF(pos);
            if (!r) throw Raised();
            Py_DECREF(r);
        };
        PyObject* self = PyType_GenericAlloc(type, 0);
        if (self) reinterpret_cast<EngineObject*>(self)->e = e.release();
        return self;
    } catch (const std::bad_alloc&) {
        return PyErr_NoMemory();
    }
}

void engineDealloc(PyObject* self) {
    delete reinterpret_cast<EngineObject*>(self)->e;
    freeObject(self);
}

/** wait(conds=None, decoder=None): with a decoder, its samplenum and matched are set here, which is cheaper than doing it in Python. */
PyObject* engineWait(PyObject* self, PyObject* const* args, Py_ssize_t n) {
    Engine& e = *reinterpret_cast<EngineObject*>(self)->e;
    PyObject* decoder = n > 1 && args[1] != Py_None ? args[1] : nullptr;
    bool more = false;
    try {
        const std::vector<Condition>* conds = parse(e, n > 0 ? args[0] : Py_None);
        if (!conds) return nullptr;
        e.decoder = decoder;
        more = e.wait->wait(*conds);
        e.decoder = nullptr;
    } catch (const Raised&) {
        e.decoder = nullptr;
        return nullptr;
    } catch (const std::bad_alloc&) {
        e.decoder = nullptr;
        return PyErr_NoMemory();
    }
    PyObject* at = PyLong_FromLongLong(e.wait->samplenum());
    if (!at) return nullptr;
    const int bad = decoder ? PyObject_SetAttr(decoder, sSamplenum, at) : 0;
    Py_DECREF(at);
    if (bad < 0) return nullptr;
    if (!more) {
        PyErr_SetString(PyExc_EOFError, "samples exhausted");
        return nullptr;
    }
    PyObject* matched = matchedTuple(e);
    if (!matched) return nullptr;
    Py_XDECREF(e.matched);
    e.matched = matched;
    if (decoder && PyObject_SetAttr(decoder, sMatched, matched) < 0) return nullptr;
    return pinTuple(e);
}

PyObject* engineSamplenum(PyObject* self, void*) { return PyLong_FromLongLong(reinterpret_cast<EngineObject*>(self)->e->wait->samplenum()); }
PyObject* engineMatched(PyObject* self, void*) {
    PyObject* m = reinterpret_cast<EngineObject*>(self)->e->matched;
    return Py_NewRef(m ? m : Py_None);
}

PyMethodDef engineMethods[] = {{"wait", reinterpret_cast<PyCFunction>(reinterpret_cast<void (*)()>(engineWait)), METH_FASTCALL, nullptr}, {nullptr, nullptr, 0, nullptr}};
PyGetSetDef engineAttributes[] = {{"samplenum", engineSamplenum, nullptr, nullptr, nullptr}, {"matched", engineMatched, nullptr, nullptr, nullptr},
                                  {nullptr, nullptr, nullptr, nullptr, nullptr}};
PyType_Slot engineSlots[] = {{Py_tp_new, reinterpret_cast<void*>(engineNew)}, {Py_tp_dealloc, reinterpret_cast<void*>(engineDealloc)},
                             {Py_tp_methods, engineMethods}, {Py_tp_getset, engineAttributes}, {0, nullptr}};
PyType_Spec engineSpec = {"_srd.Engine", sizeof(EngineObject), 0, Py_TPFLAGS_DEFAULT, engineSlots};

// ---------------------------------------------------------------- the sink
bool toText(PyObject* o, std::string& out) {
    PyObject* s = PyObject_Str(o);
    if (!s) return false;
    Py_ssize_t n = 0;
    const char* p = PyUnicode_AsUTF8AndSize(s, &n);
    PyObject* replaced = nullptr;
    if (!p) {                                                       // lone surrogates
        PyErr_Clear();
        char* q = nullptr;
        replaced = PyUnicode_AsEncodedString(s, "utf-8", "replace");
        if (replaced && PyBytes_AsStringAndSize(replaced, &q, &n) == 0) p = q;
    }
    if (p) out.assign(p, n);
    Py_XDECREF(replaced);
    Py_DECREF(s);
    return p != nullptr;
}

SinkObject& sinkOf(PyObject* self) { return *reinterpret_cast<SinkObject*>(self); }

/** C++ exceptions of the store must not cross Python. */
template <class F> PyObject* guarded(F f) {
    try {
        f();
    } catch (const std::bad_alloc&) {
        return PyErr_NoMemory();
    } catch (const std::exception& e) {
        PyErr_SetString(PyExc_RuntimeError, e.what());
        return nullptr;
    }
    return Py_NewRef(Py_None);
}

PyObject* sinkAnnotation(PyObject* self, PyObject* args) {
    int level, row, cls;
    long long ss, es;
    PyObject* texts;
    if (!PyArg_ParseTuple(args, "iiLLiO", &level, &row, &ss, &es, &cls, &texts)) return nullptr;
    SinkObject& s = sinkOf(self);
    const Py_ssize_t n = PySequence_Size(texts);
    if (n < 0) return nullptr;
    s.texts->resize(n);
    for (Py_ssize_t i = 0; i < n; ++i) {
        PyObject* item = PySequence_GetItem(texts, i);
        const bool ok = item && toText(item, (*s.texts)[i]);
        Py_XDECREF(item);
        if (!ok) return nullptr;
    }
    return guarded([&] { s.sink->annotation(level, row, ss, es, cls, *s.texts); });
}

PyObject* sinkBinary(PyObject* self, PyObject* args) {
    int level, cls;
    long long ss;
    PyObject* data;
    char* p;
    Py_ssize_t n;
    if (!PyArg_ParseTuple(args, "iiLO", &level, &cls, &ss, &data) || PyBytes_AsStringAndSize(data, &p, &n) < 0) return nullptr;
    return guarded([&] { sinkOf(self).sink->binary(level, cls, ss, p, n); });
}

PyObject* sinkMeta(PyObject* self, PyObject* args) {
    int level;
    PyObject *name, *value;
    std::string key, text;
    if (!PyArg_ParseTuple(args, "iOO", &level, &name, &value) || !toText(name, key)) return nullptr;
    Json v;
    if (PyBool_Check(value)) {
        v = Json(value == Py_True);
    } else if (PyLong_Check(value)) {
        int64_t i = 0;
        if (!toInt(value, i)) return nullptr;
        v = Json(i);
    } else if (PyFloat_Check(value)) {
        v = Json(PyFloat_AsDouble(value));
    } else if (value != Py_None) {
        if (!toText(value, text)) return nullptr;
        v = Json(text);
    }
    return guarded([&] { sinkOf(self).sink->meta(level, key, std::move(v)); });
}

PyObject* sinkProgress(PyObject* self, PyObject* args) {
    long long pos;
    if (!PyArg_ParseTuple(args, "L", &pos)) return nullptr;
    return guarded([&] { sinkOf(self).sink->progress(pos); });
}

PyObject* sinkFinish(PyObject* self, PyObject* args) {
    PyObject* error;
    std::string text;
    if (!PyArg_ParseTuple(args, "O", &error) || !toText(error, text)) return nullptr;
    return guarded([&] { sinkOf(self).sink->finish(text); });
}

void sinkDealloc(PyObject* self) {
    delete sinkOf(self).texts;
    freeObject(self);
}

PyMethodDef sinkMethods[] = {{"annotation", sinkAnnotation, METH_VARARGS, nullptr}, {"binary", sinkBinary, METH_VARARGS, nullptr}, {"meta", sinkMeta, METH_VARARGS, nullptr},
                             {"progress", sinkProgress, METH_VARARGS, nullptr}, {"finish", sinkFinish, METH_VARARGS, nullptr}, {nullptr, nullptr, 0, nullptr}};
PyType_Slot sinkSlots[] = {{Py_tp_dealloc, reinterpret_cast<void*>(sinkDealloc)}, {Py_tp_methods, sinkMethods}, {0, nullptr}};
PyType_Spec sinkSpec = {"_srd.Sink", sizeof(SinkObject), 0, Py_TPFLAGS_DEFAULT | Py_TPFLAGS_DISALLOW_INSTANTIATION, sinkSlots};

PyModuleDef moduleDef = {PyModuleDef_HEAD_INIT, "_srd", nullptr, -1, nullptr, nullptr, nullptr, nullptr, nullptr};

}  // namespace

PyObject* srdSink(SrdSink& sink) {
    PyObject* self = PyType_GenericAlloc(sinkType, 0);
    if (!self) return nullptr;
    sinkOf(self).sink = &sink;
    sinkOf(self).texts = new std::vector<std::string>();
    return self;
}

PyObject* srdCapsule(CaptureSource& source) { return PyCapsule_New(&source, CAPSULE, nullptr); }

}  // namespace la

PyMODINIT_FUNC PyInit__srd(void) {
    using namespace la;
    PyObject* m = PyModule_Create(&moduleDef);
    if (!m) return nullptr;
    sSamplenum = PyUnicode_InternFromString("samplenum");
    sMatched = PyUnicode_InternFromString("matched");
    sBefore = PyUnicode_InternFromString("_before");
    engineType = reinterpret_cast<PyTypeObject*>(PyType_FromSpec(&engineSpec));
    sinkType = reinterpret_cast<PyTypeObject*>(PyType_FromSpec(&sinkSpec));
    if (!engineType || !sinkType || PyModule_AddType(m, engineType) < 0) {
        Py_DECREF(m);
        return nullptr;
    }
    return m;
}
