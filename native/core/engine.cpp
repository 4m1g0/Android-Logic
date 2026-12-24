// wait() of the sigrok decoders, from srd.Engine of weblogic/srd.py. A "run" is a stretch of samples whose used channels do not change: conditions
// can only begin to be true where one starts (or, with 'n' terms, one sample later), so those are the only places that are looked at.
#include "engine.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <thread>

namespace la {

int64_t CaptureSource::block(int64_t i, int64_t most, const uint8_t*& data, int& unit) {
    while (!cancelled_) {
        const bool over = cap_->over();                             // before the count: afterwards it cannot grow
        int64_t n = cap_->count();
        if (end_ >= 0) {
            if (i >= end_) return 0;
            n = std::min(n, end_);
        }
        if (n > i) {
            unit = cap_->unit();
            data = cap_->data() + i * unit;
            return std::min(n - i, most);
        }
        if (over) return 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    return 0;
}

namespace {

/** A condition as masks over the sample. q: the first sample from which it may match, -1 = never. */
struct Compiled {
    uint32_t mask, val, rise, fall, both, still;                    // levels; the edges; 'n'
    int64_t q;
    bool skipOnly;

    bool level() const { return !(rise | fall | both); }            // can be true at the sample where the decoder already is
    bool levelAt(uint32_t v) const { return (v & mask) == val; }
    bool trueAt(uint32_t v, uint32_t pv) const {
        return levelAt(v) && (v & ~pv & rise) == rise && (~v & pv & fall) == fall && ((v ^ pv) & both) == both && !((v ^ pv) & still);
    }
    /** At the start of a run: does it begin to be true here? Levels alone only count if they were not met before. */
    bool startsAt(uint32_t v, uint32_t pv) const { return trueAt(v, pv) && !(level() && !still && (pv & mask) == val); }
    /** Levels and 'n' only, and the 'n' channel changes at the start of the run: true from its second sample. */
    bool lateAfter(uint32_t v, uint32_t pv) const { return level() && still && levelAt(v) && ((v ^ pv) & still); }
};

}  // namespace

struct WaitEngine::Impl {
    SampleSource& source;
    std::vector<int> bit, initial;
    int64_t size;                                                   // samples of a block
    uint32_t mask = 0;                                              // the channels that are used
    const uint8_t* data = nullptr;                                  // sample b0
    int unit = 1;
    int64_t b0 = 0, b1 = 0, cur = 0, samplenum = 0;
    int64_t origin = 0;                                             // where this wait() began; cur moves on with the blocks
    uint32_t prev = 0, last = 0;                                    // the value before b0; the one of b1 - 1
    bool started = false, eof = false;
    std::vector<Compiled> conds;
    std::vector<bool> matched;
    std::vector<uint8_t> pins;

    Impl(SampleSource& s, std::vector<int> channels, std::vector<int> ini, int64_t block)
        : source(s), bit(std::move(channels)), initial(std::move(ini)), size(std::max<int64_t>(block, 1)), pins(bit.size(), 0xff) {
        for (int b : bit) if (b >= 0 && b < 32) mask |= 1u << b;
    }

    uint32_t at(int64_t i) const {
        const uint8_t* p = data + (i - b0) * unit;
        if (unit == 1) return *p & mask;
        if (unit == 2) { uint16_t v; std::memcpy(&v, p, 2); return v & mask; }
        uint32_t v;
        std::memcpy(&v, p, 4);
        return v & mask;
    }
    uint32_t before(int64_t i) const { return i > b0 ? at(i - 1) : prev; }

    bool load() {
        const uint8_t* d = nullptr;
        int u = 1;
        const int64_t n = source.block(b1, size, d, u);
        if (n <= 0) return false;
        const bool first = b1 == 0;
        data = d;
        unit = u;
        b0 = b1;
        b1 += n;
        prev = last;
        if (first) {
            prev = at(0);
            for (size_t c = 0; c < initial.size() && c < bit.size(); ++c) {
                if (bit[c] < 0 || bit[c] >= 32 || (initial[c] != 0 && initial[c] != 1)) continue;
                prev = initial[c] ? prev | 1u << bit[c] : prev & ~(1u << bit[c]);
            }
        }
        last = at(b1 - 1);
        return true;
    }

    /** The first i' >= i (i > b0) where a bit of m differs from the sample before, or end. 8 bytes at a time. */
    int64_t nextChange(int64_t i, int64_t end, uint32_t m) const {
        const uint64_t each = unit == 1 ? 0x0101010101010101ull : unit == 2 ? 0x0001000100010001ull : 0x0000000100000001ull;
        const uint64_t rep = each * (unit == 1 ? m & 0xff : unit == 2 ? m & 0xffff : m);
        const int step = 8 / unit;
        for (const uint8_t* p = data + (i - b0) * unit; i + step <= end; i += step, p += 8) {
            uint64_t now, then;
            std::memcpy(&now, p, 8);
            std::memcpy(&then, p - unit, 8);
            const uint64_t x = (now ^ then) & rep;
            if (x) return i + __builtin_ctzll(x) / (8 * unit);      // little endian
        }
        for (; i < end; ++i) if ((at(i) ^ at(i - 1)) & m) return i;
        return end;
    }

    void compile(Compiled& out, const Condition& c) const {
        out = {0, 0, 0, 0, 0, 0, -1, c.hasSkip && c.terms.empty()};
        bool never = false;
        for (const Term& t : c.terms) {
            const char k = t.kind;
            if (t.channel < 0 || t.channel >= static_cast<int>(bit.size()) || !k || !std::strchr("hlrfen", k)) {
                never = true;
            } else if (bit[t.channel] < 0 || bit[t.channel] >= 32) {  // an unconnected channel reads as a constant 0
                never |= k != 'l' && k != 'n';
            } else {
                const uint32_t b = 1u << bit[t.channel];
                if (k == 'h' || k == 'l') {
                    if ((out.mask & b) && ((out.val & b) != 0) != (k == 'h')) never = true;
                    out.mask |= b;
                    if (k == 'h') out.val |= b;
                } else {
                    (k == 'r' ? out.rise : k == 'f' ? out.fall : k == 'e' ? out.both : out.still) |= b;
                }
            }
        }
        if (!never) out.q = !c.hasSkip ? cur : c.skip >= 0 ? cur + std::min<int64_t>(c.skip, int64_t(1) << 61) : -1;
    }

    /** The first sample in [lo, b1) that meets a condition, or b1. */
    int64_t search(int64_t lo) const {
        int64_t limit = b1, from = b1;
        uint32_t scan = 0;
        bool still = false, active = false;
        for (const Compiled& c : conds) {
            if (c.q < 0) continue;
            if (c.skipOnly) { limit = std::min(limit, c.q); continue; }
            const int64_t x = std::max(c.q, lo);
            if (x >= b1) continue;
            active = true;
            from = std::min(from, x);
            scan |= c.mask | c.rise | c.fall | c.both;
            still |= c.still != 0;
            if (x == c.q && c.q > origin && c.q < limit && c.trueAt(at(c.q), before(c.q))) limit = c.q;
        }
        if (!active) return limit;
        if (still) scan = mask;                                     // 'n' counts the runs of all the channels; otherwise only theirs matter
        int64_t s = std::max(b0, from - 1);
        if (s > b0) s = nextChange(s, limit, scan);
        while (s < limit) {
            const uint32_t v = at(s), pv = before(s);
            bool late = false;
            for (const Compiled& c : conds) {
                if (c.q < 0 || c.skipOnly) continue;
                const int64_t x = std::max(c.q, lo);
                if (s >= x && c.startsAt(v, pv)) return s;
                late |= s + 1 >= x && c.lateAfter(v, pv);
            }
            if (late && s + 1 < limit && !((at(s + 1) ^ v) & scan)) return s + 1;
            s = nextChange(s + 1, limit, scan);
        }
        return limit;
    }

    bool met(const Compiled& c, int64_t i, int64_t lo) const {
        if (c.q < 0) return false;
        if (c.skipOnly) return c.q == i;
        if (i < std::max(c.q, lo)) return false;
        if (i == c.q && c.q > origin && c.trueAt(at(i), before(i))) return true;
        const bool start = i == b0 || at(i) != at(i - 1);
        if (start) return c.startsAt(at(i), before(i));
        return i - 1 >= b0 && (i - 1 == b0 || at(i - 1) != at(i - 2)) && c.lateAfter(at(i - 1), before(i - 1));
    }

    void found(int64_t i) {
        cur = samplenum = i;
        const uint32_t v = at(i);
        for (size_t c = 0; c < bit.size(); ++c) pins[c] = bit[c] < 0 ? 0xff : bit[c] < 32 ? v >> bit[c] & 1 : 0;
    }
};

WaitEngine::WaitEngine(SampleSource& source, std::vector<int> channels, std::vector<int> initial, int64_t block)
    : p_(std::make_unique<Impl>(source, std::move(channels), std::move(initial), block)) {}
WaitEngine::~WaitEngine() = default;

int64_t WaitEngine::samplenum() const { return p_->samplenum; }
const std::vector<bool>& WaitEngine::matched() const { return p_->matched; }
const std::vector<uint8_t>& WaitEngine::pins() const { return p_->pins; }

bool WaitEngine::wait(const std::vector<Condition>& conditions) {
    Impl& e = *p_;
    auto more = [&] {
        if (!e.eof) {
            if (beforeBlock) beforeBlock();
            e.eof = !e.load();
        }
        return !e.eof;
    };
    auto end = [&] { e.samplenum = e.b1; return false; };
    if (e.cur >= e.b1 && !more()) return end();

    e.origin = e.cur;
    const bool fresh = !e.started;                                  // sample 0 has not been looked at: edges from the initial pins count
    e.started = true;
    e.conds.resize(std::max<size_t>(conditions.size(), 1));
    if (conditions.empty()) e.conds[0] = {0, 0, 0, 0, 0, 0, e.cur + (fresh ? 0 : 1), true};
    else for (size_t i = 0; i < conditions.size(); ++i) e.compile(e.conds[i], conditions[i]);

    // at the current sample there are no edges any more: only levels can match
    auto here = [&](const Compiled& c) {
        return c.q == e.cur && (c.skipOnly || (fresh ? c.trueAt(e.at(e.cur), e.before(e.cur)) : c.level() && c.levelAt(e.at(e.cur))));
    };
    if (std::any_of(e.conds.begin(), e.conds.end(), here)) {
        e.matched.resize(e.conds.size());
        for (size_t i = 0; i < e.conds.size(); ++i) e.matched[i] = here(e.conds[i]);
        e.found(e.cur);
        return true;
    }
    for (int64_t lo = e.cur + 1;; lo = e.b0) {
        const int64_t best = e.search(lo);
        if (best < e.b1) {
            e.matched.resize(e.conds.size());
            for (size_t i = 0; i < e.conds.size(); ++i) e.matched[i] = e.met(e.conds[i], best, lo);
            e.found(best);
            return true;
        }
        e.cur = e.b1;
        if (!more()) return end();
    }
}

}  // namespace la
