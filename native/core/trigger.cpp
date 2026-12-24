// Levels and edges, and the recorder. From weblogic/trigger.py.
#include "trigger.h"

#include <sys/statvfs.h>

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace la {
namespace {

/** All the conditions at the same sample. */
class Levels : public Trigger {
public:
    explicit Levels(const Json& spec) {
        for (const auto& [name, kind] : spec.members()) {
            char* end = nullptr;
            const long ch = std::strtol(name.c_str(), &end, 10);
            if (name.empty() || *end || ch < 0 || ch > 7) throw std::invalid_argument("There is no channel " + name + ".");
            const uint8_t bit = static_cast<uint8_t>(1 << ch);
            const std::string& k = kind.text();
            if (k == "0" || k == "1") { mask_ |= bit; if (k == "1") val_ |= bit; }
            else if (k == "r") rise_ |= bit;
            else if (k == "f") fall_ |= bit;
            else any_ |= bit;
        }
    }

    int64_t find(const uint8_t* a, int64_t n) override {
        if (n <= 0) return -1;
        uint8_t prev = have_ ? last_ : a[0];
        last_ = a[n - 1];
        have_ = true;
        const bool edges = rise_ | fall_ | any_;
        const uint64_t watched = 0x0101010101010101ull * static_cast<uint8_t>(mask_ | rise_ | fall_ | any_);
        for (int64_t i = 0; i < n;) {
            const int64_t end = std::min(i + 8, n);
            if (end - i == 8) {                                     // 8 samples at once while the watched lines are quiet
                uint64_t x;
                std::memcpy(&x, a + i, 8);                          // little endian, as every Android and PC
                if (!((x ^ (x << 8 | prev)) & watched)) {
                    if (!edges && (a[i] & mask_) == val_) return i;
                    prev = a[end - 1];
                    i = end;
                    continue;
                }
            }
            for (; i < end; ++i) {
                const uint8_t v = a[i];
                if ((v & mask_) == val_ && (v & ~prev & rise_) == rise_ && (prev & ~v & fall_) == fall_ && ((v ^ prev) & any_) == any_) return i;
                prev = v;
            }
        }
        return -1;
    }

private:
    uint8_t mask_ = 0, val_ = 0, rise_ = 0, fall_ = 0, any_ = 0, last_ = 0;
    bool have_ = false;
};

const char* const kWriteError = "The capture file cannot be written (is the storage full?).";

}  // namespace

std::unique_ptr<Trigger> makeTrigger(const Json& spec, int64_t rate) {
    if (!spec.isObject() || !spec.size()) return nullptr;
    if (spec.has("type")) return makeProtocolTrigger(spec, rate);
    return std::make_unique<Levels>(spec);
}

Recorder::Recorder(std::shared_ptr<Capture> cap, int64_t rate, int64_t limit, std::unique_ptr<Trigger> trigger, double pre)
    : cap_(std::move(cap)), trig_(std::move(trigger)), rate_(rate) {
    struct statvfs fs {};
    const int64_t free = statvfs(cap_->folder().c_str(), &fs) == 0 ? static_cast<int64_t>(fs.f_bavail) * static_cast<int64_t>(fs.f_frsize) : 0;
    const int64_t room = std::max<int64_t>(1 << 20, static_cast<int64_t>(static_cast<double>(free) * 0.8));   // one byte per sample
    limit_ = std::min(limit ? limit : room, room);
    cut_ = !limit || limit > room;
    pre_ = limit ? static_cast<int64_t>(static_cast<double>(limit_) * std::min(std::max(pre, 0.0), 1.0))
                 : static_cast<int64_t>(static_cast<double>(rate) * 0.1);                                      // without a length: 100 ms before
    if (trig_) {
        cap_->setWaiting();
    } else {
        cap_->begin(1, rate_, limit_);
        out_ = true;
    }
}

bool Recorder::feed(const uint8_t* a, int64_t n) {
    if (out_) return cap_->write(a, n) && !stopped();
    if (n <= 0) return !stopped();
    const int64_t i = trig_->find(a, n);
    seen_ += n;
    cap_->setSeen(seen_);
    if (i < 0) {
        if (pre_) {
            before_.emplace_back(a, a + n);
            held_ += n;
            while (!before_.empty() && held_ - static_cast<int64_t>(before_.front().size()) >= pre_) {
                held_ -= static_cast<int64_t>(before_.front().size());
                before_.pop_front();
            }
        }
        return !stopped();
    }
    const int64_t kept = std::min(held_ + i, pre_);
    int64_t skip = held_ + i - kept;                                // oldest samples that are too many
    cap_->setTrigger(kept);
    out_ = true;
    bool more = cap_->begin(1, rate_, limit_);
    const auto put = [&](const uint8_t* p, int64_t len) {
        const int64_t s = std::min(skip, len);
        skip -= s;
        if (more && len > s) more = cap_->write(p + s, len - s);
    };
    for (const auto& block : before_) put(block.data(), static_cast<int64_t>(block.size()));
    put(a, i);
    if (more) more = cap_->write(a + i, n - i);
    before_.clear();
    held_ = 0;
    return more;
}

void Recorder::close(const std::string& error) {
    if (!out_) {                                                    // stopped before the trigger: an empty capture
        cap_->begin(1, rate_, 0);
        out_ = true;
    }
    std::string why = error;
    if (why.empty() && (cap_->writeError() || !cap_->data())) why = kWriteError;
    if (why.empty() && cut_ && cap_->count() >= limit_) why = "The disk is nearly full: the capture ended here.";
    cap_->finish(why);
}

}  // namespace la
