// Triggers found by software, and the recorder where a device leaves its samples. From weblogic/trigger.py and triggers.py.
#pragma once
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "capture.h"
#include "json.h"

namespace la {

/** Looks for a condition in a stream of 8-bit samples that arrives in blocks of any size. */
class Trigger {
public:
    virtual ~Trigger() = default;
    /** Where in this block it is met, or -1. The state between blocks is kept. */
    virtual int64_t find(const uint8_t* a, int64_t n) = 0;
};

/**
 * spec: {"0": "r", "3": "1"} levels and edges ("0", "1", "r", "f", "e") of channels, all at the same sample; or the ones of
 * triggers.py: {"type": "pulse"|"uart"|"i2c"|"spi", ...} already cleaned. nullptr if the spec is null or empty.
 */
std::unique_ptr<Trigger> makeTrigger(const Json& spec, int64_t rate);                 // trigger.cpp (levels, edges), calls the next one
std::unique_ptr<Trigger> makeProtocolTrigger(const Json& spec, int64_t rate);         // triggers.cpp

/** triggers.clean(): the spec with only what is valid. Throws std::invalid_argument with a text for the user. */
Json cleanTrigger(const Json& spec, int channels);
/** triggers.check_rate(): "" or why it cannot work at that rate. */
std::string checkTriggerRate(const Json& spec, int64_t rate);
/** triggers.describe(): what it waits for, in English. */
std::string describeTrigger(const Json& spec, const std::vector<std::string>& names);

/** Where a device leaves its samples: before the trigger it keeps only what `pre` asks for. trigger.Recorder. */
class Recorder {
public:
    /** limit: samples, 0 = until stopped (or 80 % of the free space). pre: part of the limit that goes before the trigger, 0..1. */
    Recorder(std::shared_ptr<Capture> cap, int64_t rate, int64_t limit, std::unique_ptr<Trigger> trigger, double pre);
    /** False when no more samples are wanted. */
    bool feed(const uint8_t* a, int64_t n);
    bool stopped() const { return cap_->stopRequested(); }
    /** Always called at the end. */
    void close(const std::string& error = "");

private:
    std::shared_ptr<Capture> cap_;
    std::unique_ptr<Trigger> trig_;
    int64_t rate_, limit_, pre_, held_ = 0, seen_ = 0;
    bool cut_, out_ = false;
    std::deque<std::vector<uint8_t>> before_;
};

}  // namespace la
