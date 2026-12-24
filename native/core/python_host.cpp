// The embedded CPython. PyConfig is not in the limited API, so this file uses the full one.
#include <Python.h>

#include <chrono>
#include <mutex>

#include "python_host.h"
#include "srd_module.h"

namespace la {
namespace {

std::atomic<bool> ready{false};
PyObject* cancelled = nullptr;                                      // raised in a decoder that has to end; `except Exception` lets it through

/** The pending error as text; clears it. */
std::string takeError() {
    PyObject* e = PyErr_GetRaisedException();
    if (!e) return "unknown Python error";
    std::string out = Py_TYPE(e)->tp_name;
    PyObject* s = PyObject_Str(e);
    const char* text = s ? PyUnicode_AsUTF8(s) : nullptr;
    if (text) out += std::string(": ") + text;
    Py_XDECREF(s);
    Py_DECREF(e);
    PyErr_Clear();
    return out;
}

std::string initialize(const std::string& home, const std::string& code, const std::string& decoders) {
    if (PyImport_AppendInittab("_srd", PyInit__srd) < 0) return "cannot add the _srd module";
    PyConfig config;
    PyConfig_InitIsolatedConfig(&config);
    config.write_bytecode = 0;
    config.site_import = 0;
    config.module_search_paths_set = 1;
    PyStatus status = PyConfig_SetBytesString(&config, &config.home, home.c_str());  // also preinitializes: Py_DecodeLocale may be used
    const std::string lib = home + "/lib/python3.15";
    for (const std::string& path : {lib, lib + "/lib-dynload", code}) {
        if (PyStatus_Exception(status)) break;
        wchar_t* w = Py_DecodeLocale(path.c_str(), nullptr);
        status = w ? PyWideStringList_Append(&config.module_search_paths, w) : PyStatus_NoMemory();
        PyMem_RawFree(w);
    }
    if (!PyStatus_Exception(status)) status = Py_InitializeFromConfig(&config);
    PyConfig_Clear(&config);
    if (PyStatus_Exception(status)) return status.err_msg ? status.err_msg : "Python cannot start";

    std::string error;
    cancelled = PyErr_NewException("_srd.Cancelled", PyExc_BaseException, nullptr);
    PyObject* srd = cancelled ? PyImport_ImportModule("srd") : nullptr;
    PyObject* paths = srd ? PyList_New(0) : nullptr;
    for (size_t a = 0; paths && a <= decoders.size();) {
        size_t b = decoders.find(':', a);
        if (b == std::string::npos) b = decoders.size();
        if (b > a) {
            PyObject* p = PyUnicode_DecodeFSDefaultAndSize(decoders.data() + a, b - a);
            if (!p || PyList_Append(paths, p) < 0) Py_CLEAR(paths);
            Py_XDECREF(p);
        }
        a = b + 1;
    }
    PyObject* r = paths ? PyObject_CallMethod(srd, "install", "O", paths) : nullptr;
    if (!r) error = takeError();
    Py_XDECREF(r);
    Py_XDECREF(paths);
    Py_XDECREF(srd);
    PyEval_SaveThread();                                            // from now on PyGILState_Ensure, from any thread
    return error;
}

/** Puts what srd.decode() finds in the store. */
class StoreSink : public SrdSink {
public:
    StoreSink(DecodeStore& store, const Capture& cap) : store_(store), cap_(cap) {}
    bool finished() const { return finished_; }
    void annotation(int level, int row, int64_t ss, int64_t es, int cls, const std::vector<std::string>& texts) override {
        store_.annotation({level, row}, ss, es, cls, texts);
        count(ss);
    }
    void binary(int level, int cls, int64_t ss, const void* data, size_t n) override {
        store_.binary(level, cls, ss, data, n);
        count(ss);
    }
    void meta(int level, const std::string& name, Json value) override {
        store_.meta(level, name, std::move(value));
        count(0);
    }
    void progress(int64_t pos) override { store_.progress(pos); }
    void finish(const std::string& error) override {
        if (finished_) return;
        finished_ = true;
        if (error.empty()) store_.progress(cap_.count());
        store_.finish(error);
    }

private:
    void count(int64_t pos) { if (++n_ % 4000 == 0) store_.progress(pos); }  // as _Out: the position also advances between blocks
    DecodeStore& store_;
    const Capture& cap_;
    int64_t n_ = 0;
    bool finished_ = false;
};

/** With the GIL held. */
void decode(const std::string& stack, const Capture& cap, CaptureSource& source, StoreSink& sink) {
    PyObject* srd = PyImport_ImportModule("srd");
    PyObject* capsule = srd ? srdCapsule(source) : nullptr;
    PyObject* live = capsule ? PyObject_CallMethod(srd, "LiveSource", "OL", capsule, static_cast<long long>(cap.rate())) : nullptr;
    PyObject* out = live ? srdSink(sink) : nullptr;
    PyObject* r = out ? PyObject_CallMethod(srd, "decode", "sOO", stack.c_str(), live, out) : nullptr;
    if (!r) {
        const bool stopped = source.cancelled() || PyErr_ExceptionMatches(cancelled);
        PyErr_Clear();                                              // SystemExit and the like must not reach PyErr_Print: it ends the process
        sink.finish(stopped ? "" : "The decoder process ended unexpectedly.");
    }
    Py_XDECREF(r);
    Py_XDECREF(out);
    Py_XDECREF(live);
    Py_XDECREF(capsule);
    Py_XDECREF(srd);
}

}  // namespace

std::string pythonStart(const std::string& home, const std::string& code, const std::string& decoders) {
    static std::once_flag once;
    static std::string error;
    std::call_once(once, [&] {
        error = initialize(home, code, decoders);
        ready = error.empty();
    });
    return error;
}

std::string pythonCatalogue() {
    std::string out, error = "Python is not running";
    if (ready) {
        const PyGILState_STATE gil = PyGILState_Ensure();
        PyObject* srd = PyImport_ImportModule("srd");
        PyObject* r = srd ? PyObject_CallMethod(srd, "catalogue_json", nullptr) : nullptr;
        const char* text = r ? PyUnicode_AsUTF8(r) : nullptr;
        if (text) out = text;
        else error = takeError();
        Py_XDECREF(r);
        Py_XDECREF(srd);
        PyGILState_Release(gil);
    }
    if (!out.empty()) return out;
    Json broken = Json::object();
    broken.set("", error);
    return Json::object().set("decoders", Json::array()).set("broken", std::move(broken)).str();
}

DecodeRun::DecodeRun(std::shared_ptr<Capture> cap, std::string stack) : cap_(std::move(cap)), source_(cap_) {
    thread_ = std::thread([this, stack = std::move(stack)] {
        while (cap_->state() < State::Running && !source_.cancelled()) std::this_thread::sleep_for(std::chrono::milliseconds(50));  // nothing recorded yet
        StoreSink sink(store, *cap_);
        if (source_.cancelled()) {
            sink.finish("");
        } else if (!ready) {
            sink.finish("The decoders are not available.");
        } else {
            const PyGILState_STATE gil = PyGILState_Ensure();
            ident_ = PyThread_get_thread_ident();
            decode(stack, *cap_, source_, sink);
            ident_ = 0;                                             // under the GIL: the destructor cannot hit a thread state that is gone
            PyGILState_Release(gil);
        }
        done_ = true;
    });
}

DecodeRun::~DecodeRun() {
    source_.cancel();                                               // ends the ones that are in wait()
    // the others are busy in Python: raise in them, again if they swallowed it
    for (int i = 0; !done_; ++i) {
        if (ready && i % 10 == 1) {
            const PyGILState_STATE gil = PyGILState_Ensure();
            if (ident_) PyThreadState_SetAsyncExc(ident_, cancelled);
            PyGILState_Release(gil);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    thread_.join();
}

}  // namespace la
