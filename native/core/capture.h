// Samples of one capture, in a file that is mapped in memory, with the pyramid that makes drawing fast. From weblogic/capture.py.
#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "json.h"

namespace la {

enum class State { Starting, Waiting, Running, Done, Failed };

/**
 * One thread writes (begin, write, finish); any number of others read at the same time what `count()` says that is there.
 * Folder: `data.bin` (samples, little endian) and, once finished, `head.json` {unit, rate, count, trigger, state, message}.
 */
class Capture {
public:
    /** New and empty; makes the folder. nullptr if it cannot. */
    static std::shared_ptr<Capture> create(const std::string& folder);
    /** One that finished earlier; nullptr if there is none or it is not complete. */
    static std::shared_ptr<Capture> open(const std::string& folder);
    ~Capture();
    Capture(const Capture&) = delete;
    Capture& operator=(const Capture&) = delete;

    // ---- the writer
    /** Bytes per sample (1, 2 or 4), samples per second (0 = unknown), most samples. State becomes Running. The file is sparse. */
    bool begin(int unit, int64_t rate, int64_t limit);
    /** Appends n samples of unit() bytes. False when the capture is complete or the disk fails (then writeError() is true). */
    bool write(const void* samples, int64_t n);
    /** Shortens the file, writes head.json, updates the pyramid and sets the state: Failed if there is an error, but what was captured stays. */
    void finish(const std::string& error = "");
    bool writeError() const { return writeError_; }
    void setWaiting() { state_ = State::Waiting; }
    void setTrigger(int64_t sample) { trigger_ = sample; }
    void setSeen(int64_t n) { seen_ = n; }

    // ---- everybody
    const std::string& folder() const { return folder_; }
    int64_t count() const { return count_.load(std::memory_order_acquire); }
    State state() const { return state_; }
    bool over() const { return state() >= State::Done; }
    int unit() const { return unit_ ? unit_.load() : 1; }
    int64_t rate() const { return rate_; }
    int64_t trigger() const { return trigger_; }                    // -1 = none
    int64_t seen() const { return seen_; }                          // samples examined while waiting for the trigger
    std::string message() const;
    void requestStop() { stop_ = true; }
    bool stopRequested() const { return stop_; }
    /** Mapped samples; nullptr before begin(). Valid up to count() and as long as the capture lives. */
    const uint8_t* data() const { return map_.load(std::memory_order_acquire); }
    uint32_t at(int64_t i) const { const uint8_t* p = data(); const int u = unit(); return u == 1 ? p[i] : u == 2 ? reinterpret_cast<const uint16_t*>(p)[i] : reinterpret_cast<const uint32_t*>(p)[i]; }
    int level(int ch, int64_t i) const { return at(i) >> ch & 1; }

    /** Extends the pyramid with what has arrived. Called often by whoever draws. */
    void update();
    /** AND and OR of columns of 2^k samples from column `first`; returns how many there are (<= n). The last one may be incomplete. */
    int columns(int k, int64_t first, int n, uint32_t* andOut, uint32_t* orOut);
    /** First sample after i whose level differs from the one before it; -1 = none. */
    int64_t nextEdge(int ch, int64_t i);
    /** Sample where the level that i has began; -1 = it already had it at the start. */
    int64_t prevEdge(int ch, int64_t i);
    /** Of each channel in [a, b): [{rising, falling, freq|null, duty|null}...] */
    Json stats(int64_t a, int64_t b, int channels) const;

private:
    Capture() = default;
    struct Pyramid;
    std::string folder_, message_;
    std::atomic<int64_t> count_{0}, rate_{0}, trigger_{-1}, seen_{0};
    std::atomic<int> unit_{0};
    std::atomic<State> state_{State::Starting};
    std::atomic<bool> stop_{false};
    std::atomic<const uint8_t*> map_{nullptr};
    bool writeError_ = false;
    int64_t limit_ = 0, mapped_ = 0;                                // samples; bytes
    int fd_ = -1;
    mutable std::mutex text_;                                       // message_
    std::mutex lock_;                                               // the pyramid
    std::unique_ptr<Pyramid> pyramid_;
};

/** Calls f with the samples as uint8_t, uint16_t or uint32_t pointer. */
template <class F> auto withSamples(const Capture& c, F f) {
    const uint8_t* p = c.data();
    switch (c.unit()) {
        case 2: return f(reinterpret_cast<const uint16_t*>(p));
        case 4: return f(reinterpret_cast<const uint32_t*>(p));
        default: return f(p);
    }
}

}  // namespace la
