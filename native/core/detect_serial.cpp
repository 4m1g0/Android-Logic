// The protocols of one line, from weblogic/detect.py.
#include <set>

#include "detect.h"

namespace la {
namespace det {
namespace {

const int BAUDS[] = {300, 600, 1200, 2400, 4800, 9600, 14400, 19200, 28800, 31250, 38400, 57600, 76800, 115200, 230400, 250000, 256000, 460800, 500000, 921600,
                     1000000, 1500000, 2000000, 3000000};
const int CAN_RATES[] = {10000, 20000, 33333, 50000, 83333, 100000, 125000, 250000, 500000, 800000, 1000000};

bool search(const std::string& text, const std::regex& re) { return std::regex_search(text, re); }

/** 0: not a frame; 1: CAN FD; 2: a CAN frame with the right checksum, and its identifier in name. */
int canFrame(const std::vector<uint8_t>& raw, std::string& name) {
    std::vector<uint8_t> bits;
    int run = 0, last = -1;
    bool skip = false;
    for (int b : raw) {
        if (skip) {                                             // a stuffed bit
            skip = false;
            if (b == last) break;
            run = 1;
            last = b;
            continue;
        }
        run = b == last ? run + 1 : 1;
        last = b;
        bits.push_back(b);
        skip = run == 5;
    }
    auto num = [&](size_t a, size_t n) { uint32_t v = 0; for (size_t k = a; k < a + n; ++k) v = v << 1 | bits[k]; return v; };
    if (bits.size() < 34 || bits[0]) return 0;
    bool rtr, fd;
    size_t p;
    if (!bits[13]) {
        name = fmt("%03X", num(1, 11));
        rtr = bits[12]; fd = bits[14]; p = 15;
    } else {
        if (bits.size() < 54) return 0;
        name = fmt("%08X", num(1, 11) << 18 | num(14, 18));
        rtr = bits[32]; fd = bits[33]; p = 35;
    }
    if (fd) return 1;
    const size_t n = p + 4 + (rtr ? 0 : 8 * std::min<uint32_t>(num(p, 4), 8));
    if (bits.size() < n + 15) return 0;
    uint32_t crc = 0;
    for (size_t k = 0; k < n; ++k) {
        const uint32_t top = bits[k] ^ (crc >> 14 & 1);
        crc = crc << 1 & 0x7fff;
        if (top) crc ^= 0x4599;
    }
    return crc == num(n, 15) ? 2 : 0;
}

/** Bits of each frame: start, data, stop. */
struct Frames {
    size_t cols = 0;
    std::vector<uint8_t> bits;
    size_t rows() const { return cols ? bits.size() / cols : 0; }
    const uint8_t* row(size_t i) const { return bits.data() + i * cols; }
    double stops() const { double s = 0; for (size_t i = 0; i < rows(); ++i) s += row(i)[cols - 1]; return s / rows(); }
};

/** Breaks are left out. */
Frames uartFrames(const Line& x, double t, int nbits, int inv, size_t limit = 600) {
    Frames best;
    best.cols = nbits + 2;
    std::vector<double> off;
    for (int k = 0; k < nbits + 2; ++k) off.push_back((k + 0.5) * t);
    const Samples fl = x.edges(inv != 0);
    if (fl.empty()) return best;
    Samples e = {x.start};
    e.insert(e.end(), x.begin(), x.stop());
    std::vector<size_t> ways;
    for (size_t i = 0; i + 1 < e.size(); ++i) {                  // after a pause it is sure where a byte begins
        if (static_cast<double>(e[i + 1] - e[i]) >= (nbits + 1) * t && static_cast<int>(i & 1) == (x.first ^ (1 - inv))) {
            if (i < 0.7 * e.size()) ways.push_back(lower(fl, e[i + 1]));
            break;
        }
    }
    if (ways.empty()) for (size_t w = 0; w < std::min<size_t>(10, fl.size()); ++w) ways.push_back(w);
    for (size_t w : ways) {
        Samples out;
        double seen = -1.0;
        const double end = x.end - off.back();
        for (size_t k = w; k < std::min(fl.size(), w + limit * 6); ++k) {
            const int64_t f = fl[k];
            if (f < seen || f > end) continue;
            out.push_back(f);
            seen = f + off.back();
            if (out.size() >= limit) break;
        }
        if (out.empty()) continue;
        Frames m;
        m.cols = best.cols;
        for (int64_t f : out) {
            const size_t at = m.bits.size();
            bool any = false;
            for (double o : off) {
                const uint8_t v = x.at(static_cast<int64_t>(std::floor(f + o))) ^ inv;
                any |= v != 0;
                m.bits.push_back(v);
            }
            if (!any) m.bits.resize(at);
        }
        if (!best.rows() || (m.rows() && m.stops() > best.stops())) best = std::move(m);
    }
    return best;
}

struct Uart {
    bool some = false;
    double score = 0, share = 0;
    int64_t f = 0;
    int bits = 0, inv = 0;
    std::string par;
    std::vector<uint8_t> v;
    size_t n = 0;
};

Uart uartAs(const Line& x, int64_t rate, int inv) {
    static const std::regex serial("^[rt]xd?|uart|serial");
    const std::vector<double> w = diff(x);
    const bool named = search(known(x.name), serial);
    Uart best;
    const size_t nb = std::size(BAUDS);
    for (size_t b = 0; b <= nb; ++b) {
        const int f = b < nb ? BAUDS[b] : 0;                    // 0: an odd rate, the shortest pulse is a bit
        double t;
        if (!f) {
            if ((best.some && best.score > 0.6) || w.size() < 60) continue;
            t = percentile(w, 3);
        } else {
            t = static_cast<double>(rate) / f;
        }
        if (t < 2.4) continue;
        std::vector<double> near, k;
        for (double v : w) if (v < 10.6 * t) { near.push_back(v); k.push_back(std::max(1.0, std::nearbyint(v / t))); }
        const double slack = (f ? 0.22 : 0.12) + 1.1 / t;      // optocouplers and slow edges make some pulses longer
        const double ones = share(k, [](double v) { return v == 1; });
        if (near.size() < 3 || share(near, [&](double v) { return v < (1 - slack - 0.05) * t; }) > 0.02 || ones < 0.04 || (near.size() > 30 && ones > 0.85)) continue;
        std::vector<double> nk, kk;
        for (size_t i = 0; i < near.size(); ++i) { nk.push_back(near[i] * k[i]); kk.push_back(k[i] * k[i]); }
        const double real = sum(nk.data(), nk.size()) / sum(kk.data(), kk.size());
        if (f && std::abs(real / t - 1) > 0.025 + 0.4 / t) continue;
        size_t fits = 0;
        for (size_t i = 0; i < near.size(); ++i) fits += std::abs(near[i] / real - k[i]) < slack + 0.02 * k[i];
        if (static_cast<double>(fits) / near.size() < (f ? 0.8 : 0.95)) continue;
        const std::pair<int, const char*> formats[] = {{8, "none"}, {8, "even"}, {8, "odd"}, {7, "none"}};
        for (const auto& [bits, parName] : formats) {
            const std::string par = parName;
            const bool parity = par != "none";
            const Frames m = uartFrames(x, f ? t : real, bits + parity, inv);
            const size_t n = m.rows();
            if (n < (!f ? 30u : named ? 1u : 3u)) continue;
            size_t okCount = 0;
            std::vector<uint8_t> v;
            for (size_t i = 0; i < n; ++i) {
                const uint8_t* r = m.row(i);
                bool ok = r[m.cols - 1] == 1;
                if (parity) {
                    int s = 0;
                    for (size_t c = 1; c + 1 < m.cols; ++c) s += r[c];
                    ok = ok && (s & 1) == (par == "odd");
                }
                okCount += ok;
                int byte = 0;
                for (int c = 0; c < bits; ++c) byte |= r[1 + c] << c;
                v.push_back(byte);
            }
            const double good = static_cast<double>(okCount) / n;
            if ((inv && n < 10 && !named) || (!f && (inv || good < 0.995 || n < 60))) continue;
            const size_t values = std::set<uint8_t>(v.begin(), v.end()).size();
            if ((good < 0.93 && !(n > 4 && n < 15 && n - okCount <= 1)) || (n > 2 && values < (f ? 2u : 6u))) continue;
            int real_bits = bits;
            std::string real_par = par;
            if (bits == 8 && !parity && values >= 6 && v.size() >= 12) {         // 7 bits and parity look like 8 bits
                auto odd = [](uint8_t q) { int c = 0; for (; q; q >>= 1) c += q & 1; return c & 1; };
                const int first = odd(v[0]);
                if (std::all_of(v.begin(), v.end(), [&](uint8_t q) { return odd(q) == first && (q & 127) >= 9; })) {
                    real_bits = 7;
                    real_par = first ? "odd" : "even";
                    for (auto& q : v) q &= 127;
                }
            }
            double fit = 0.1;
            if (f) {
                std::vector<double> d;
                for (size_t i = 0; i < near.size(); ++i) d.push_back(std::abs(near[i] / t - k[i]));
                fit = mean(d);
            }
            const double chance = std::pow(0.6, static_cast<double>(n));
            const double score = good * (1 - chance) * (1 - std::min(0.3, fit)) * (parity ? 0.95 : 1) * (bits == 7 ? 0.85 : 1) * (f ? 1 : 0.7);
            if (!best.some || score > best.score + 0.01)
                best = {true, score, good, f ? f : static_cast<int64_t>(std::nearbyint(rate / real)), real_bits, 0, real_par, std::move(v), n};
        }
    }
    return best;
}

}  // namespace

const char* spiRole(const std::string& name) {
    static const std::regex miso("miso|^do$|cipo"), mosi("mosi|sdo$|^di$|^sdi$|copi");
    const std::string k = known(name);
    return search(k, miso) ? "miso" : search(k, mosi) ? "mosi" : nullptr;
}

bool otherJob(const std::string& name) {                        // the name says that this line is not an asynchronous one
    static const std::regex other("clk|sck|scl|sda|^n?cs$|^n?ss$|rts|cts");
    return spiRole(name) || search(known(name), other);
}

double periodic(const Line& x) {
    const Samples up = x.rise();
    if (up.size() < 6) return 0;
    const std::vector<double> p = diff(up);
    const double m = median(p);
    const bool regular = share(p, [&](double v) { return std::abs(v - m) <= std::max(1.01, 0.02 * m); }) > 0.97;
    return regular && up.back() - up.front() < 1.2 * m * p.size() ? m : 0;      // without pauses
}

bool follows(const Line& x, const std::vector<Line>& others) {
    // The changes come always at the same distance from those of another line that changes more: it is data with a clock.
    for (const Line& y : others) {
        if (y.ch == x.ch || y.size() < 1.5 * x.size() || x.size() < 8) continue;
        std::vector<double> d;
        for (size_t k = 0; k < x.size(); ++k) {
            const size_t at = upper(y, x.e(k) + 1);
            if (at) d.push_back(static_cast<double>(x.e(k) - y.e(at - 1)));
        }
        if (d.size() < 8) continue;
        const double half = median(diff(y)), mid = median(d);
        const double near = share(d, [&](double v) { return std::abs(v - mid) <= 1; });
        if ((near > 0.85 && half >= 4) || (near > 0.97 && half >= 2 && mid <= 1 && d.size() > 50)) return true;
    }
    return false;
}

Json can(const Line& x, int64_t rate) {
    if (x.size() < 20 || x.idle() != 1) return {};
    const std::vector<double> w = diff(x);
    Json best;
    for (int f : CAN_RATES) {
        const double t = static_cast<double>(rate) / f;
        std::vector<double> r;
        for (double v : w) if (v < 6.6 * t) r.push_back(v / t);
        if (t < 1.9 || r.size() < 15 || (t > 3 && share(r, [](double v) { return std::abs(v - std::nearbyint(v)) < 0.3; }) < 0.9)
            || share(r, [](double v) { return v < 0.45; }) > 0.03) continue;
        int good = 0, bad = 0, fd = 0;
        std::set<std::string> ids;
        size_t i = x.first ? 0 : 1;
        while (i + 10 < x.size() && good + bad + fd < 60) {
            size_t j = i;
            std::vector<uint8_t> bits;
            uint8_t lvl = 0;
            while (j < w.size()) {
                const double k = std::nearbyint(w[j] / t);
                bits.insert(bits.end(), static_cast<size_t>(std::min(k, 12.0)), lvl);
                lvl ^= 1;
                ++j;
                if (k > 6) break;
            }
            i = (j - i) % 2 == 0 ? j : j + 1;
            std::string name;
            const int v = canFrame(bits, name);
            if (!v) ++bad;
            else if (v == 1) ++fd;
            else { ++good; ids.insert(name); }
        }
        if (!((good && good >= bad) || (fd > 2 * bad && fd > 1 && t > 3))) continue;
        const double conf = good ? 0.98 * (good + 1) / (good + 1 + bad / 2.0) : 0.6;
        if (!best.null() && !(conf > best["conf"].real())) continue;
        std::vector<std::string> some;
        for (const auto& s : ids) if (some.size() < 10) some.push_back(s);
        const Roles ch = {{"can_rx", x.ch}};
        Json step = layer("can", ch).set("options", Json::object().set("nominal_bitrate", f));
        best = result(good ? "CAN" : "CAN FD", conf, ch, Json::array({std::move(step)}),
                      fmt("%g kbit/s, ", f / 1000.0) + (good ? fmt("%d frames with the right checksum", good) : fmt("%d frames", fd)),
                      ids.empty() ? "" : "identifiers " + join(some, ", "));
    }
    return best;
}

Json onewire(const Line& x, int64_t rate) {
    Samples s, w;
    x.pulses(0, s, w);
    if (rate < 100000 || s.size() < 9 || x.idle() != 1) return {};
    std::vector<double> us;
    for (int64_t v : w) us.push_back(v * 1e6 / rate);
    std::vector<size_t> r;
    for (size_t i = 0; i + 1 < s.size(); ++i) if (us[i] > 400 && us[i] < 1100) r.push_back(i);
    if (r.empty()) return {};
    std::vector<uint8_t> seen, gone(s.size(), 0);
    int answered = 0;
    for (size_t k : r) {
        const double gap = (s[k + 1] - s[k] - w[k]) * 1e6 / rate;
        const bool yes = gap < 80 && us[k + 1] > 50 && us[k + 1] < 320;
        seen.push_back(yes);
        answered += yes;
        gone[k] = 1;
        if (yes) gone[k + 1] = 1;
    }
    std::vector<double> rest;
    for (size_t i = 0; i < us.size(); ++i) if (!gone[i]) rest.push_back(us[i]);
    const double part = static_cast<double>(answered) / r.size();
    if (part < 0.3 || rest.size() < 8 || share(rest, [](double v) { return v < 125; }) < 0.97) return {};
    std::vector<int64_t> n;
    for (size_t i = 0; i < r.size(); ++i) {
        const int64_t v = static_cast<int64_t>(i + 1 < r.size() ? r[i + 1] : s.size()) - static_cast<int64_t>(r[i]) - 1 - seen[i];
        if (v > 0) n.push_back(v);
    }
    if (n.size() > 1) {
        const std::vector<int64_t> head(n.begin(), n.end() - 1);
        if (share(head, [](int64_t v) { return v % 8 == 0; }) < 0.4 && share(head, [](int64_t v) { return v % 8 < 3; }) < 0.5) return {};
    }
    std::vector<double> resets;
    for (size_t k : r) resets.push_back(us[k]);
    const Roles ch = {{"owr", x.ch}};
    return result("1-Wire", 0.95 * (0.7 + 0.3 * part), ch, Json::array({layer("onewire_link", ch), Json::object().set("id", "onewire_network")}),
                  fmt("%zu resets of about %.0f µs, %d answered", r.size(), median(resets), answered));
}

Json ws281x(const Line& x, int64_t rate) {
    Samples s, w;
    x.pulses(1, s, w);
    if (rate < 4000000 || s.size() < 24) return {};
    std::vector<double> ns, near;
    for (int64_t v : w) ns.push_back(v * 1e9 / rate);
    std::vector<size_t> cuts = {0};
    size_t i = 0;
    bool shortGap = false;
    for (double p : diff(s)) {
        p = p * 1e9 / rate;
        if (p < 3000) near.push_back(p);
        else { cuts.push_back(i + 1); shortGap |= p < 9000; }
        ++i;
    }
    cuts.push_back(s.size());
    if (share(ns, [](double v) { return v > 100 && v < 1100; }) < 0.99 || near.size() < 20 || share(near, [](double v) { return v > 900 && v < 1900; }) < 0.97 || shortGap)
        return {};
    std::vector<size_t> n;
    for (size_t k = 1; k < cuts.size(); ++k) n.push_back(cuts[k] - cuts[k - 1]);
    if (n.size() > 2) n = std::vector<size_t>(n.begin() + 1, n.end() - 1);
    if (share(n, [](size_t v) { return v % 24 == 0; }) < 0.9 && share(n, [](size_t v) { return v % 32 == 0; }) < 0.9) return {};
    const Roles ch = {{"din", x.ch}};
    return result("WS281x LEDs", 0.92, ch, Json::array({layer("rgb_led_ws281x", ch)}), fmt("bits of %.2f µs, whole colours", median(near) / 1000));
}

Json nec(const Line& x, int64_t rate) {
    for (int mark = 0; mark < 2; ++mark) {
        Samples s, w;
        x.pulses(mark, s, w);
        std::vector<double> ms;
        for (int64_t v : w) ms.push_back(v * 1e3 / rate);
        int good = 0;
        for (size_t k = 0; k + 1 < s.size(); ++k) {
            if (!(ms[k] > 7.5 && ms[k] < 10.5)) continue;
            const double space = (s[k + 1] - s[k] - w[k]) * 1e3 / rate;
            if (space > 3.8 && space < 5 && k + 34 <= ms.size()
                && std::all_of(ms.begin() + k + 1, ms.begin() + k + 34, [](double v) { return std::abs(v - 0.56) < 0.2; })) ++good;
        }
        if (good) {
            const Roles ch = {{"ir", x.ch}};
            Json opts = Json::object();
            if (mark) opts.set("polarity", "active-high");
            return result("Infrared, NEC", 0.95, ch, Json::array({layer("ir_nec", ch).set("options", std::move(opts))}), fmt("%d commands of 32 bits after 9 + 4.5 ms", good));
        }
    }
    return {};
}

Json uart(const Line& x, int64_t rate, const std::vector<Line>& others) {
    if (x.size() < 4 || periodic(x) || otherJob(x.name) || follows(x, others)) return {};
    Uart best;
    const int idle = x.idle();
    for (int inv = 0; inv < 2; ++inv) {
        Uart r = uartAs(x, rate, inv);
        if (!r.some) continue;
        if (inv != 1 - idle) r.score *= 0.9;                    // the longest silence has the other level
        if (!best.some || r.score > best.score + 0.03) { r.inv = inv; best = std::move(r); }
    }
    if (!best.some || best.score < 0.4) return {};
    double score = best.score;
    const bool text = share(best.v, [](uint8_t q) { return (q >= 32 && q < 127) || q == 9 || q == 10 || q == 13; }) > 0.9;
    if (best.inv && !text) score *= 0.75;                       // other signals look like this
    Json o = Json::object();
    if (best.f != 115200) o.set("baudrate", best.f);
    if (best.bits != 8) o.set("data_bits", best.bits);
    if (best.par != "none") o.set("parity", best.par);
    if (text) o.set("format", "ascii");
    if (best.inv) o.set("invert_rx", "yes");
    Samples low, w;
    x.pulses(best.inv, low, w);
    const double t = static_cast<double>(rate) / best.f;       // LIN: a long low pulse and then 0x55
    int lin = 0;
    for (size_t k = 0; k < low.size(); ++k) {
        if (!(w[k] > 11 * t && w[k] < 30 * t)) continue;
        const size_t i = lower(x, low[k] + w[k]);
        if (i + 11 > x.size()) continue;
        bool all = true;
        for (size_t j = i + 1; j < i + 10; ++j) all = all && std::abs((x.e(j + 1) - x.e(j)) / t - 1) < 0.3;
        lin += all;
    }
    const Roles ch = {{"rx", x.ch}};
    Json stack = Json::array({layer("uart", ch).set("options", std::move(o))});
    if (lin) stack.push(Json::object().set("id", "lin"));
    const std::string why = fmt("%lld baud, %d%c1", static_cast<long long>(best.f), best.bits, static_cast<char>(best.par[0] - 32))
                            + (best.inv ? ", inverted" : "")
                            + fmt(": %lld of %zu bytes well formed", static_cast<long long>(std::nearbyint(best.share * best.n)), best.n)
                            + (lin ? fmt(", %d frames that begin with break and 0x55", lin) : "");
    if (best.v.size() > 40) best.v.resize(40);
    return result(lin ? "LIN" : "UART", score, ch, std::move(stack), why, show(best.v));
}

Json pwm(const Line& x, int64_t rate) {
    const double m = periodic(x);
    if (!m) return {};
    Samples s, w;
    x.pulses(1, s, w);
    std::vector<double> d;
    for (int64_t v : w) d.push_back(v / m);
    const double lo = percentile(d, 2), hi = percentile(d, 98), avg = mean(d);
    const bool fixed = hi - lo <= 0.02 + 2 / m;
    const Roles ch = {{"data", x.ch}};
    return result(fixed && std::abs(avg - 0.5) < 0.03 + 1 / m ? "Clock" : "PWM", 0.9, ch, Json::array({layer("pwm", ch)}),
                  hz(rate / m) + (fixed ? fmt(", duty cycle %.1f %%", 100 * avg) : fmt(", duty cycle from %.0f to %.0f %%", 100 * lo, 100 * hi)));
}

}  // namespace det
}  // namespace la
