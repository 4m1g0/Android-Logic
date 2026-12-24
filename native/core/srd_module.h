// The built-in Python module `_srd`: the wait() of the decoders (engine.h) and where their results go.
#pragma once
#include <Python.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "engine.h"
#include "json.h"

namespace la {

/** What srd.decode() writes to. Virtual, so that the module does not depend on the store: on the PC it is built alone. */
struct SrdSink {
    virtual ~SrdSink() = default;
    virtual void annotation(int level, int row, int64_t ss, int64_t es, int cls, const std::vector<std::string>& texts) = 0;
    virtual void binary(int level, int cls, int64_t ss, const void* data, size_t n) = 0;
    virtual void meta(int level, const std::string& name, Json value) = 0;
    virtual void progress(int64_t pos) = 0;
    virtual void finish(const std::string& error) = 0;
};

/** New references, with the GIL held and `_srd` imported. What they point to has to outlive their use. */
PyObject* srdSink(SrdSink& sink);
PyObject* srdCapsule(CaptureSource& source);

}  // namespace la

PyMODINIT_FUNC PyInit__srd(void);
