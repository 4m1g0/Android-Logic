// The things that produce samples: the FX2 analyzers and the demo signals. From weblogic/fx2.py and demo.py.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "trigger.h"

namespace la {

/** One period (0.2 s) of the demo signals. */
std::vector<uint8_t> demoPattern(int64_t rate);
/** Blocks, at the pace of the real time, until the recorder has enough. Does not close the recorder. */
void runDemo(int64_t rate, Recorder& rec);

/**
 * An FX2 analyzer opened by Android, which gives a file descriptor (it stays owned by the caller: it must be closed after this object).
 * Without its firmware (`ready()` false) it has to be loaded; then the device disconnects and comes back as another one, which the
 * caller has to open again with a new permission. All the errors are texts for the user, "" = good.
 */
class Fx2 {
public:
    Fx2() = default;
    ~Fx2();
    Fx2(const Fx2&) = delete;
    Fx2& operator=(const Fx2&) = delete;
    std::string open(int fd);
    /** It says that it is "sigrok" "fx2lafw". */
    bool ready();
    std::string load(const std::vector<uint8_t>& firmware);
    /** Checks the version, claims the interface and samples until the recorder has enough. Blocks. Does not close the recorder. */
    std::string run(int64_t rate, Recorder& rec);

private:
    struct Impl;
    Impl* p_ = nullptr;
};

/** Flags and divider of CMD_START; empty if the rate is not possible. */
std::vector<uint8_t> fx2StartCommand(int64_t rate);

}  // namespace la
