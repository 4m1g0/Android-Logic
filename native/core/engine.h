// wait() of the sigrok decoders: jumps between the points where the signals change. From srd.Engine; knows nothing about Python.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "capture.h"

namespace la {

/** Where the engine takes its samples. */
class SampleSource {
public:
    virtual ~SampleSource() = default;
    /** Blocks until there is something from sample i. Returns how many (at most `most`) and where; 0 = the end, or cancelled. */
    virtual int64_t block(int64_t i, int64_t most, const uint8_t*& data, int& unit) = 0;
};

/** Follows a capture that may still be growing. */
class CaptureSource : public SampleSource {
public:
    explicit CaptureSource(std::shared_ptr<Capture> c, int64_t end = -1) : cap_(std::move(c)), end_(end) {}
    int64_t block(int64_t i, int64_t most, const uint8_t*& data, int& unit) override;
    void cancel() { cancelled_ = true; }
    bool cancelled() const { return cancelled_; }

private:
    std::shared_ptr<Capture> cap_;
    int64_t end_;
    std::atomic<bool> cancelled_{false};
};

/** One term of a condition: channel (index in the decoder) and 'h' 'l' 'r' 'f' 'e' 'n' as in sigrok. */
struct Term { int channel; char kind; };
/** All the terms at once, and/or `skip` samples from the current one. */
struct Condition { std::vector<Term> terms; bool hasSkip = false; int64_t skip = 0; };

class WaitEngine {
public:
    /** channels: bit of each channel of the decoder, -1 = not connected. initial: 0, 1 or -1 (what the first sample has). block: samples at a time. */
    WaitEngine(SampleSource& source, std::vector<int> channels, std::vector<int> initial, int64_t block = 1 << 20);
    ~WaitEngine();
    /** Moves to the next sample that meets one of the conditions (none: the next sample). False at the end. */
    bool wait(const std::vector<Condition>& conditions);
    /** Called before each new block is awaited, as srd._more() does with flush(). */
    std::function<void()> beforeBlock;

    int64_t samplenum() const;
    /** Which conditions were met by the last wait(). */
    const std::vector<bool>& matched() const;
    /** Value of each channel, 0xff if not connected. */
    const std::vector<uint8_t>& pins() const;

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace la
