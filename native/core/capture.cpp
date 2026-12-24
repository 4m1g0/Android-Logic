// Port of weblogic/capture.py. The pyramid keeps the AND and the OR of every 64, 64^2 and 64^3 samples: a channel whose AND and OR differ
// inside a column changed there, so no pulse is ever lost, however narrow. Everything works on 64-bit words (samples are little endian).
#include "capture.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace la {
namespace {

constexpr int LEVELS = 3;
constexpr int64_t PIECE = 1 << 15;                                  // elements added to a level at once, so that update() can be interleaved

template <class T> constexpr int BITS = 8 * sizeof(T);
template <class T> constexpr int PER_WORD = 8 / sizeof(T);
template <class T> constexpr uint64_t ONES = sizeof(T) == 1 ? 0x0101010101010101ull : sizeof(T) == 2 ? 0x0001000100010001ull : 0x0000000100000001ull;

inline uint64_t word(const void* p) { uint64_t v; std::memcpy(&v, p, 8); return v; }

/** Accumulates the AND of x[0, n) into a and the OR of y[0, n) into o. */
template <class T> void andOr(const T* x, const T* y, int64_t n, uint32_t& a, uint32_t& o) {
    uint64_t wa = ~0ull, wo = 0;
    int64_t i = 0;
    for (; i + PER_WORD<T> <= n; i += PER_WORD<T>) { wa &= word(x + i); wo |= word(y + i); }
    for (int w = 32; w >= BITS<T>; w /= 2) { wa &= wa >> w; wo |= wo >> w; }
    T ra = static_cast<T>(wa), ro = static_cast<T>(wo);
    for (; i < n; ++i) { ra &= x[i]; ro |= y[i]; }
    a &= ra;
    o |= ro;
}

/** First (or last, if back) index of [lo, hi) where bit ch of p is v; -1 = none. */
template <class T> int64_t findBit(const T* p, int64_t lo, int64_t hi, int ch, int v, bool back) {
    const uint64_t mask = ONES<T> * static_cast<T>(1u << ch), flip = v ? 0 : ~0ull;
    constexpr int per = PER_WORD<T>;
    if (!back) {
        for (; lo + per <= hi; lo += per)
            if (const uint64_t h = (word(p + lo) ^ flip) & mask) return lo + __builtin_ctzll(h) / BITS<T>;
        for (; lo < hi; ++lo)
            if (static_cast<int>(p[lo] >> ch & 1) == v) return lo;
    } else {
        for (; hi - per >= lo; hi -= per)
            if (const uint64_t h = (word(p + hi - per) ^ flip) & mask) return hi - per + (63 - __builtin_clzll(h)) / BITS<T>;
        for (; hi > lo; --hi)
            if (static_cast<int>(p[hi - 1] >> ch & 1) == v) return hi - 1;
    }
    return -1;
}

template <class T> Json statsOf(const T* s, int64_t a, int64_t b, int channels, int64_t rate) {
    struct Channel { int64_t rise = 0, fall = 0, high = 0, first = -1, last = -1; } ch[32];
    const int n = std::max(0, std::min(channels, BITS<T>));
    if (a < b) {
        uint32_t prev = s[a];                                       // the first sample is never an edge
        int64_t i = a, run = 0;                                     // run: samples equal to prev, not yet counted
        const auto flush = [&] { for (int c = 0; c < n; ++c) if (prev >> c & 1) ch[c].high += run; run = 0; };
        for (; i + PER_WORD<T> <= b; i += PER_WORD<T>) {
            const uint64_t w = word(s + i);
            if (w == ONES<T> * prev) { run += PER_WORD<T>; continue; }
            flush();
            const uint64_t before = w << BITS<T> | prev, r = w & ~before, f = before & ~w;
            for (int c = 0; c < n; ++c) {
                const uint64_t m = ONES<T> << c, rc = r & m;
                ch[c].high += __builtin_popcountll(w & m);
                ch[c].fall += __builtin_popcountll(f & m);
                if (!rc) continue;
                ch[c].rise += __builtin_popcountll(rc);
                if (ch[c].first < 0) ch[c].first = i + __builtin_ctzll(rc) / BITS<T>;
                ch[c].last = i + (63 - __builtin_clzll(rc)) / BITS<T>;
            }
            prev = static_cast<T>(w >> (64 - BITS<T>));
        }
        flush();
        for (; i < b; ++i) {
            const uint32_t x = s[i];
            for (int c = 0; c < n; ++c) {
                const int now = x >> c & 1, was = prev >> c & 1;
                ch[c].high += now;
                ch[c].fall += was & !now;
                if (!now || was) continue;
                ++ch[c].rise;
                if (ch[c].first < 0) ch[c].first = i;
                ch[c].last = i;
            }
            prev = x;
        }
    }
    Json out = Json::array();
    for (int c = 0; c < channels && c < 32; ++c) {
        const Channel& k = ch[c];
        Json j = Json::object();
        j.set("rising", k.rise).set("falling", k.fall);
        j.set("freq", k.rise > 1 && rate ? Json(static_cast<double>(k.rise - 1) * static_cast<double>(rate) / static_cast<double>(k.last - k.first)) : Json());
        j.set("duty", b > a ? Json(static_cast<double>(k.high) / static_cast<double>(b - a)) : Json());
        out.push(std::move(j));
    }
    return out;
}

bool makeSize(int fd, int64_t bytes) { return ftruncate64(fd, bytes) == 0; }

const uint8_t* mapFile(int fd, int64_t bytes) {
    void* m = mmap(nullptr, static_cast<size_t>(bytes), PROT_READ, MAP_SHARED, fd, 0);
    return m == MAP_FAILED ? nullptr : static_cast<const uint8_t*>(m);
}

}  // namespace

/** Level l (1..3) has an element for every 64^l samples; level 0 are the samples themselves. */
struct Capture::Pyramid {
    std::mutex building;                                            // one update() at a time; lock_ is only taken to append
    std::vector<uint8_t> ands[LEVELS], ors[LEVELS];
    int unit = 1;

    int64_t size(int level) const { return static_cast<int64_t>(ands[level - 1].size()) / unit; }
    template <class T> const T* andAt(int level) const { return reinterpret_cast<const T*>(ands[level - 1].data()); }
    template <class T> const T* orAt(int level) const { return reinterpret_cast<const T*>(ors[level - 1].data()); }

    template <class T> void build(const T* s, int64_t n, std::mutex& lock) {
        std::vector<T> x, y;
        for (bool more = true; more;) {
            more = false;
            for (int l = 1; l <= LEVELS; ++l) {
                const int64_t have = size(l), there = (l == 1 ? n : size(l - 1)) / 64, m = std::min(there - have, PIECE);
                if (m <= 0) continue;
                more |= there - have > m;
                const T* from = l == 1 ? s : andAt<T>(l - 1);
                const T* fromOr = l == 1 ? s : orAt<T>(l - 1);
                x.resize(m);
                y.resize(m);
                for (int64_t i = 0; i < m; ++i) {
                    uint32_t a = ~0u, o = 0;
                    andOr(from + (have + i) * 64, fromOr + (have + i) * 64, 64, a, o);
                    x[i] = static_cast<T>(a);
                    y[i] = static_cast<T>(o);
                }
                const std::lock_guard<std::mutex> g(lock);
                const auto* px = reinterpret_cast<const uint8_t*>(x.data());
                const auto* py = reinterpret_cast<const uint8_t*>(y.data());
                ands[l - 1].insert(ands[l - 1].end(), px, px + m * unit);
                ors[l - 1].insert(ors[l - 1].end(), py, py + m * unit);
            }
        }
    }

    /** AND and OR of [a, b), a being the start of a column: coarse levels first, then finer ones, then the samples. */
    template <class T> void range(const T* s, int64_t a, int64_t b, uint32_t& x, uint32_t& y) const {
        x = ~0u;
        y = 0;
        while (a < b) {
            int l = LEVELS;
            for (; l > 0; --l) {
                const int shift = 6 * l;
                const int64_t i = a >> shift, e = std::min(b >> shift, size(l));
                if (!(a & ((int64_t{1} << shift) - 1)) && e > i) {
                    andOr(andAt<T>(l) + i, orAt<T>(l) + i, e - i, x, y);
                    a = e << shift;
                    break;
                }
            }
            if (l) continue;
            const int64_t e = a >> 6 < size(1) ? std::min(b, ((a >> 6) + 1) << 6) : b;
            andOr(s + a, s + a, e - a, x, y);
            a = e;
        }
    }

    /**
     * First (or last, if back) sample of [a, b) where the channel is v. Goes from where it starts at the finest level and takes
     * coarser ones as soon as it is aligned to them; an element of the OR has a 1 if the bit is set, one of the AND a 0 if it is not.
     */
    template <class T> int64_t find(const T* s, int ch, int v, int64_t a, int64_t b, bool back) const {
        const auto level = [&](int l) { return l == 0 ? s : v ? orAt<T>(l) : andAt<T>(l); };
        for (int64_t pos = back ? b : a; back ? pos > a : pos < b;) {
            int l = LEVELS;
            for (; l > 0; --l) {
                const int64_t f = int64_t{1} << 6 * l;
                if (pos % f == 0 && (back ? pos - f >= a && pos / f <= size(l) : pos + f <= b && pos / f < size(l))) break;
            }
            const int shift = 6 * l;
            const int64_t f = int64_t{1} << shift, up = f << 6, covered = size(1) << 6;
            int64_t lo, hi;                                         // samples
            if (!back) {
                lo = pos;
                hi = l == LEVELS || (l == 0 && pos >= covered) ? b : std::min(b, (pos / up + 1) * up);
                if (l) hi = std::min(hi >> shift, size(l)) << shift;
                pos = hi;
            } else {
                hi = pos;
                lo = l == LEVELS ? a : l == 0 && pos > covered ? std::max(a, covered) : std::max(a, (pos - 1) / up * up);
                lo = (lo + f - 1) >> shift << shift;
                pos = lo;
            }
            int64_t j = findBit(level(l), lo >> shift, hi >> shift, ch, v, back);
            if (j < 0) continue;
            while (l > 0) {
                --l;
                j = findBit(level(l), j * 64, j * 64 + 64, ch, v, back);
            }
            return j;
        }
        return -1;
    }
};

std::shared_ptr<Capture> Capture::create(const std::string& folder) {
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    if (error) return nullptr;
    std::remove((folder + "/head.json").c_str());
    const int fd = ::open((folder + "/data.bin").c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return nullptr;
    ::close(fd);
    std::shared_ptr<Capture> c(new Capture());
    c->folder_ = folder;
    c->pyramid_ = std::make_unique<Pyramid>();
    return c;
}

std::shared_ptr<Capture> Capture::open(const std::string& folder) {
    std::string text;
    if (FILE* f = std::fopen((folder + "/head.json").c_str(), "rb")) {
        char buf[4096];
        for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0 && text.size() < 1 << 16;) text.append(buf, n);
        std::fclose(f);
    }
    Json head;
    try { head = Json::parse(text); } catch (const std::exception&) { return nullptr; }
    const std::string state = head["state"].text("");
    const int64_t unit = head["unit"].integer(), count = head["count"].integer(-1);
    if ((state != "done" && state != "failed") || (unit != 1 && unit != 2 && unit != 4) || count < 0 || count > INT64_MAX / 4) return nullptr;
    const int fd = ::open((folder + "/data.bin").c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return nullptr;
    struct stat64 st {};
    const int64_t bytes = count * unit;
    std::shared_ptr<Capture> c;
    if (fstat64(fd, &st) == 0 && (st.st_size == bytes || (!count && st.st_size <= 1))) {
        const int64_t mapped = std::max<int64_t>(bytes, sysconf(_SC_PAGESIZE));
        if (const uint8_t* m = mapFile(fd, mapped)) {
            c.reset(new Capture());
            c->folder_ = folder;
            c->pyramid_ = std::make_unique<Pyramid>();
            c->pyramid_->unit = static_cast<int>(unit);
            c->mapped_ = mapped;
            c->map_ = m;
            c->unit_ = static_cast<int>(unit);
            c->rate_ = head["rate"].integer();
            c->trigger_ = head["trigger"].integer(-1);
            c->message_ = head["message"].text("");
            c->limit_ = count;
            c->count_ = count;
            c->state_ = state == "done" ? State::Done : State::Failed;
        }
    }
    ::close(fd);
    return c;
}

Capture::~Capture() {
    if (const uint8_t* m = data()) munmap(const_cast<uint8_t*>(m), static_cast<size_t>(mapped_));
    if (fd_ >= 0) ::close(fd_);
}

bool Capture::begin(int unit, int64_t rate, int64_t limit) {
    if ((unit != 1 && unit != 2 && unit != 4) || data() || over()) return false;
    limit = std::max<int64_t>(1, limit);
    if (limit > INT64_MAX / 8) return false;
    const int fd = ::open((folder_ + "/data.bin").c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) return false;
    const int64_t bytes = std::max<int64_t>(limit * unit, sysconf(_SC_PAGESIZE));       // sparse: takes no space until written
    const uint8_t* m = makeSize(fd, bytes) && static_cast<uint64_t>(bytes) <= SIZE_MAX ? mapFile(fd, bytes) : nullptr;
    if (!m) { ::close(fd); return false; }
    fd_ = fd;
    limit_ = limit;
    mapped_ = bytes;
    pyramid_->unit = unit;
    unit_ = unit;
    rate_ = rate;
    map_.store(m, std::memory_order_release);
    state_ = State::Running;
    return true;
}

bool Capture::write(const void* samples, int64_t n) {
    if (fd_ < 0 || over() || writeError_) return false;
    const int u = unit();
    const int64_t have = count_.load(std::memory_order_relaxed);
    const auto* p = static_cast<const uint8_t*>(samples);
    const int64_t bytes = std::max<int64_t>(0, std::min(n, limit_ - have)) * u;
    int64_t done = 0;
    while (done < bytes) {
        const ssize_t w = pwrite64(fd_, p + done, static_cast<size_t>(bytes - done), have * u + done);
        if (w > 0) done += w;
        else if (w == 0 || errno != EINTR) { writeError_ = true; break; }
    }
    const int64_t now = have + done / u;
    count_.store(now, std::memory_order_release);                   // after the data
    return !writeError_ && now < limit_;
}

void Capture::finish(const std::string& error) {
    if (over()) return;
    if (fd_ >= 0) {
        // The mapping stays: nobody reads beyond count()
        if (!makeSize(fd_, std::max<int64_t>(1, count() * unit()))) { /* it only takes more space; open() will not restore it */ }
        ::close(fd_);
        fd_ = -1;
    }
    size_t len = std::min<size_t>(error.size(), 1700);
    while (len < error.size() && len > 0 && (error[len] & 0xc0) == 0x80) --len;          // not in the middle of a character
    const std::string message = error.substr(0, len);
    { const std::lock_guard<std::mutex> g(text_); message_ = message; }
    const State end = error.empty() ? State::Done : State::Failed;
    Json head = Json::object();
    head.set("unit", unit()).set("rate", rate()).set("count", count()).set("trigger", trigger());
    head.set("state", end == State::Done ? "done" : "failed").set("message", message);
    const std::string text = head.str(), path = folder_ + "/head.json", part = path + ".part";
    if (FILE* f = std::fopen(part.c_str(), "wb")) {
        const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
        if (std::fclose(f) == 0 && ok) std::rename(part.c_str(), path.c_str());
        else std::remove(part.c_str());
    }
    update();
    state_ = end;
}

std::string Capture::message() const {
    const std::lock_guard<std::mutex> g(text_);
    return message_;
}

void Capture::update() {
    if (!data()) return;
    const std::lock_guard<std::mutex> g(pyramid_->building);
    const int64_t n = count();
    withSamples(*this, [&](const auto* s) { pyramid_->build(s, n, lock_); });
}

int Capture::columns(int k, int64_t first, int n, uint32_t* andOut, uint32_t* orOut) {
    const int64_t total = count();
    if (k < 0 || k > 62 || first < 0 || n <= 0 || total <= 0 || first > (total - 1) >> k) return 0;
    const int64_t step = int64_t{1} << k, start = first << k;
    const int cols = static_cast<int>(std::min<int64_t>(n, ((total - start - 1) >> k) + 1));
    const std::lock_guard<std::mutex> g(lock_);
    withSamples(*this, [&](const auto* s) {
        for (int c = 0; c < cols; ++c) {
            const int64_t a = start + c * step;
            pyramid_->range(s, a, a + std::min(step, total - a), andOut[c], orOut[c]);
        }
    });
    return cols;
}

int64_t Capture::nextEdge(int ch, int64_t i) {
    const int64_t n = count();
    if (ch < 0 || ch > 31 || i < 0 || i >= n) return -1;
    const std::lock_guard<std::mutex> g(lock_);
    const int v = 1 - level(ch, i);
    return withSamples(*this, [&](const auto* s) { return pyramid_->find(s, ch, v, i + 1, n, false); });
}

int64_t Capture::prevEdge(int ch, int64_t i) {
    if (ch < 0 || ch > 31 || i < 0 || i >= count()) return -1;
    const std::lock_guard<std::mutex> g(lock_);
    const int v = 1 - level(ch, i);
    const int64_t j = withSamples(*this, [&](const auto* s) { return pyramid_->find(s, ch, v, 0, i, true); });
    return j < 0 ? -1 : j + 1;
}

Json Capture::stats(int64_t a, int64_t b, int channels) const {
    a = std::max<int64_t>(0, a);
    b = std::min(b, count());
    return withSamples(*this, [&](const auto* s) { return statsOf(s, a, b, channels, rate()); });
}

}  // namespace la
