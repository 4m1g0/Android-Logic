// Shared by detect.cpp (the protocols of several lines, and detect()) and detect_serial.cpp (those of one line).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <regex>
#include <string>
#include <utility>
#include <vector>

#include "analysis.h"

// The numbers have to be those of numpy: no fused multiply-add on ARM.
#ifdef __clang__
#pragma clang fp contract(off)
#endif

namespace la {
namespace det {

using Samples = std::vector<int64_t>;
using Roles = std::vector<std::pair<std::string, int>>;          // role → channel, in the order of the original

/** The edges of a channel: positions, level before the first one, and the sample until which they are known. */
struct Line {
    int ch = 0;                                                 // also what tells two lines apart
    std::string name;
    std::shared_ptr<const Samples> store;                       // shared by the shortened copies
    size_t n = 0;
    int first = 0;
    int64_t start = 0, end = 0;

    size_t size() const { return n; }
    const int64_t* begin() const { return store->data(); }
    const int64_t* stop() const { return store->data() + n; }
    int64_t e(size_t i) const { return (*store)[i]; }
    int at(int64_t t) const { return first ^ static_cast<int>((std::upper_bound(begin(), stop(), t) - begin()) & 1); }
    Samples edges(bool rising) const {
        Samples r;
        for (size_t i = first == static_cast<int>(rising) ? 1 : 0; i < n; i += 2) r.push_back(e(i));
        return r;
    }
    Samples rise() const { return edges(true); }
    Samples fall() const { return edges(false); }
    Line until(int64_t to) const {
        Line l = *this;
        if (to < end) { l.n = std::lower_bound(begin(), stop(), to) - begin(); l.end = to; }
        return l;
    }
    /** Start and width of the whole pulses with that level. */
    void pulses(int level, Samples& s, Samples& w) const {
        s.clear(); w.clear();
        for (size_t i = first != level ? 0 : 1; i + 1 < n; i += 2) { s.push_back(e(i)); w.push_back(e(i + 1) - e(i)); }
    }
    int idle() const {
        int64_t prev = start, most = -1;
        size_t at = 0;
        for (size_t i = 0; i <= n; ++i) {
            const int64_t x = i < n ? e(i) : end;
            if (x - prev > most) { most = x - prev; at = i; }
            prev = x;
        }
        return first ^ static_cast<int>(at & 1);
    }
};

// ---- what the original takes from numpy
inline size_t lower(const Samples& v, int64_t x) { return std::lower_bound(v.begin(), v.end(), x) - v.begin(); }
inline size_t upper(const Samples& v, int64_t x) { return std::upper_bound(v.begin(), v.end(), x) - v.begin(); }
inline size_t lower(const Line& l, int64_t x) { return std::lower_bound(l.begin(), l.stop(), x) - l.begin(); }
inline size_t upper(const Line& l, int64_t x) { return std::upper_bound(l.begin(), l.stop(), x) - l.begin(); }
inline std::vector<double> diff(const int64_t* p, size_t n) {
    std::vector<double> d;
    for (size_t i = 1; i < n; ++i) d.push_back(static_cast<double>(p[i] - p[i - 1]));
    return d;
}
inline std::vector<double> diff(const Samples& v) { return diff(v.data(), v.size()); }
inline std::vector<double> diff(const Line& l) { return diff(l.begin(), l.size()); }
inline double sum(const double* a, size_t n) {                  // pairwise, to give the same last digit as numpy
    if (n < 8) { double r = 0; for (size_t i = 0; i < n; ++i) r += a[i]; return r; }
    if (n <= 128) {
        double r[8];
        std::copy(a, a + 8, r);
        size_t i = 8;
        for (; i < n - n % 8; i += 8) for (int j = 0; j < 8; ++j) r[j] += a[i + j];
        double res = ((r[0] + r[1]) + (r[2] + r[3])) + ((r[4] + r[5]) + (r[6] + r[7]));
        for (; i < n; ++i) res += a[i];
        return res;
    }
    size_t half = n / 2;
    half -= half % 8;
    return sum(a, half) + sum(a + half, n - half);
}
inline double mean(const std::vector<double>& v) { return sum(v.data(), v.size()) / v.size(); }
/** Fraction of the elements that satisfy p; NaN (every comparison false) for none, as np.mean. */
template <class V, class P> double share(const V& v, P p) {
    size_t c = 0;
    for (const auto& x : v) c += p(x) ? 1 : 0;
    return static_cast<double>(c) / v.size();
}
template <class V, class P> size_t count(const V& v, P p) { return std::count_if(v.begin(), v.end(), p); }
inline double median(std::vector<double> v) {
    if (v.empty()) return std::nan("");
    std::sort(v.begin(), v.end());
    const size_t h = v.size() / 2;
    return v.size() % 2 ? v[h] : (v[h - 1] + v[h]) / 2;
}
inline double percentile(std::vector<double> v, double q) {    // linear interpolation
    std::sort(v.begin(), v.end());
    const double pos = (v.size() - 1) * (q / 100.0);
    const size_t i = static_cast<size_t>(std::floor(pos));
    const double t = pos - i, a = v[i], b = v[std::min(i + 1, v.size() - 1)], d = b - a;
    return t >= 0.5 ? b - d * (1 - t) : a + d * t;
}

// ---- texts
template <class... A> std::string fmt(const char* f, A... a) {
    const int n = std::snprintf(nullptr, 0, f, a...);
    std::string s(n + 1, '\0');
    std::snprintf(&s[0], s.size(), f, a...);
    s.resize(n);
    return s;
}
inline std::string join(const std::vector<std::string>& v, const char* by) {
    std::string s;
    for (size_t i = 0; i < v.size(); ++i) s += (i ? by : "") + v[i];
    return s;
}
inline std::string known(const std::string& name) {
    std::string r;
    for (char c : name) {
        const char l = c >= 'A' && c <= 'Z' ? c + 32 : c;
        if (l >= 'a' && l <= 'z') r += l;
    }
    return r;
}
inline std::string hz(double f) { return f >= 1e6 ? fmt("%.4g MHz", f / 1e6) : f >= 1e3 ? fmt("%.4g kHz", f / 1e3) : fmt("%.4g Hz", f); }
std::string show(const std::vector<uint8_t>& b);

// ---- results
inline Json channelsJson(const Roles& chans) {
    Json j = Json::object();
    for (const auto& c : chans) j.set(c.first, c.second);
    return j;
}
inline Json layer(const char* id, const Roles& chans) { return Json::object().set("id", id).set("channels", channelsJson(chans)); }
inline Json result(const std::string& name, double conf, const Roles& chans, Json stack, const std::string& why, const std::string& preview = "") {
    return Json::object().set("name", name).set("conf", std::strtod(fmt("%.2f", std::min(conf, 0.99)).c_str(), nullptr))
        .set("channels", channelsJson(chans)).set("stack", std::move(stack)).set("why", why).set("preview", preview);
}

// ---- detect_serial.cpp: each gives a result or null
double periodic(const Line& x);                                 // the period, 0 if it is not regular
bool otherJob(const std::string& name);
const char* spiRole(const std::string& name);                   // "miso", "mosi" or nullptr
bool follows(const Line& x, const std::vector<Line>& others);
Json can(const Line& x, int64_t rate);
Json onewire(const Line& x, int64_t rate);
Json ws281x(const Line& x, int64_t rate);
Json nec(const Line& x, int64_t rate);
Json uart(const Line& x, int64_t rate, const std::vector<Line>& others);
Json pwm(const Line& x, int64_t rate);

}  // namespace det
}  // namespace la
