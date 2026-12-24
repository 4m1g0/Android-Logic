// Runs the decoders of libsigrokdecode in the embedded CPython. See native/python/README.md.
#pragma once
#include <atomic>
#include <memory>
#include <string>
#include <thread>

#include "decode.h"
#include "engine.h"

namespace la {

/** Once in the life of the process. home: folder with lib/python3.15; code: folder with srd.py; decoders: folders, the first ones win, separated by ':'. "" = good. */
std::string pythonStart(const std::string& home, const std::string& code, const std::string& decoders);
/** srd.catalogue(): {"decoders": [...], "broken": {id: why}} as JSON. */
std::string pythonCatalogue();

/** A stack of decoders that works on a capture in its own thread. */
class DecodeRun {
public:
    /** stack: [{"id", "options", "channels": {id: bit}, "initial": {id: 0|1}}...] */
    DecodeRun(std::shared_ptr<Capture> cap, std::string stack);
    /** Cancels and waits for the thread. */
    ~DecodeRun();
    DecodeStore store;

private:
    std::shared_ptr<Capture> cap_;
    CaptureSource source_;
    std::atomic<bool> done_{false};
    std::atomic<unsigned long> ident_{0};                          // the Python thread while it decodes
    std::thread thread_;
};

}  // namespace la
