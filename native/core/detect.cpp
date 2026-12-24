// Guesses which protocols there are in a capture, with their settings. From weblogic/detect.py.
//
// It works on the edges, not on the samples. Each protocol has something that is hard to find by chance: in I²C there are 9 clocks between a start
// and a stop, in CAN the checksum is right, in SPI there are whole bytes while chip select is active... What explains several channels is looked for
// first, and the channels that it explains are not looked at again.
#include <numeric>
#include <set>

#include "detect.h"

namespace la {
namespace det {
namespace {

constexpr size_t QUOTA = 60000;                                 // edges of each channel that are enough
constexpr int64_t MAX_SAMPLES = 400000000;

std::vector<Line> readLines(const Capture& cap, const std::vector<std::string>& names, const std::vector<int>& chans, int64_t a, int64_t b) {
    const int64_t total = cap.count();
    a = std::max<int64_t>(a, 0);
    b = std::min({b < 0 ? total : b, total, a + MAX_SAMPLES});
    if (b <= a) return {};
    std::vector<Samples> parts(chans.size());
    std::vector<int64_t> end(chans.size(), b);
    std::vector<size_t> live(chans.size());
    std::iota(live.begin(), live.end(), 0);
    uint32_t initial = 0;
    withSamples(cap, [&](const auto* s) {
        initial = s[a];
        constexpr int64_t CHUNK = 1 << 21;
        for (int64_t i = a; i < b; i += CHUNK) {
            const int64_t stop = std::min(b, i + CHUNK);
            uint32_t mask = 0;
            for (size_t k : live) mask |= 1u << chans[k];
            for (int64_t t = std::max(i, a + 1); t < stop; ++t) {
                const uint32_t d = static_cast<uint32_t>(s[t] ^ s[t - 1]);
                if (!(d & mask)) continue;
                for (size_t k : live) if (d >> chans[k] & 1) parts[k].push_back(t);
            }
            for (size_t j = 0; j < live.size();) {
                if (parts[live[j]].size() >= QUOTA) { end[live[j]] = stop; live.erase(live.begin() + j); }
                else ++j;
            }
            if (live.empty()) break;
        }
    });
    std::vector<Line> out;
    for (size_t k = 0; k < chans.size(); ++k) {
        const int c = chans[k];
        if (parts[k].size() > QUOTA) { end[k] = parts[k][QUOTA]; parts[k].resize(QUOTA); }
        Line l;
        l.ch = c;
        l.name = c >= 0 && static_cast<size_t>(c) < names.size() ? names[c] : fmt("D%d", c);
        l.n = parts[k].size();
        l.store = std::make_shared<const Samples>(std::move(parts[k]));
        l.first = initial >> c & 1;
        l.start = a;
        l.end = end[k];
        out.push_back(std::move(l));
    }
    return out;
}

// ---------------------------------------------------------------- two lines and more
Json i2c(const Line& c0, const Line& d0, int64_t rate) {
    const int64_t end = std::min(c0.end, d0.end);
    const Line c = c0.until(end), d = d0.until(end);
    const Samples up = c.rise();
    if (up.size() < 10 || d.size() < 3) return {};
    Samples starts, stops;
    for (size_t j = 0; j < d.size(); ++j) {
        const int64_t t = d.e(j);
        if (c.at(t) == 1 && c.at(t - 1) == 1) (d.at(t) == 0 ? starts : stops).push_back(t);
    }
    if (starts.empty() || (stops.size() < 1 && starts.size() < 2)) return {};
    Samples marks = starts;
    marks.insert(marks.end(), stops.begin(), stops.end());
    marks.push_back(end);
    std::sort(marks.begin(), marks.end());
    struct Transfer { size_t i; int64_t n; bool good; };
    std::vector<Transfer> seen;
    bool any = false;
    for (int64_t s : starts) {
        const size_t k = lower(marks, s);
        if (k + 1 >= marks.size()) continue;
        any = true;
        const int64_t e = marks[k + 1];
        const size_t i = lower(up, s);
        const int64_t n = static_cast<int64_t>(lower(up, e)) - static_cast<int64_t>(i);
        const bool good = (n % 9 == 1 && n > 9) || (e == end && n > 90);      // a very long one may not have ended yet
        if (e < end || good) seen.push_back({i, n, good});
    }
    if (!any || seen.empty()) return {};
    const size_t good = count(seen, [](const Transfer& t) { return t.good; });
    if (static_cast<double>(good) / seen.size() < 0.85) return {};
    std::vector<double> all;                                    // the steps of the first 9 clocks of every good transfer
    std::vector<uint8_t> regular;
    int64_t clocks = 0, longest = 0;
    for (const auto& t : seen) {
        longest = std::max(longest, t.n);
        if (!t.good) continue;
        clocks += t.n;
        const std::vector<double> step = diff(up.data() + t.i, 9);
        all.insert(all.end(), step.begin(), step.end());
        regular.push_back(*std::max_element(step.begin(), step.end()) < 5 * median(step));
    }
    if (clocks < 0.5 * up.size() || share(regular, [](uint8_t x) { return x != 0; }) < 0.5) return {};      // the clock is only for this, and it is regular
    bool anyAck = false;
    std::set<int> who, lost;
    for (const auto& t : seen) {
        if (!t.good) continue;
        int head = 0;
        for (int k = 0; k < 8; ++k) head += d.at(up[t.i + k]) << (7 - k);
        const bool ack = d.at(up[t.i + 8]) == 0;
        anyAck |= ack;
        (ack ? who : lost).insert(head >> 1);
    }
    if (good < 3 && (!anyAck || longest < 19)) return {};
    for (int x : who) lost.erase(x);
    const double f = rate / median(all);
    std::string text = "nobody answers";
    if (!who.empty()) {
        std::vector<std::string> names;
        for (int x : who) if (names.size() < 12) names.push_back(fmt("0x%02X", x));
        text = "devices " + join(names, ", ");
    }
    if (lost.size() > 4) text += fmt("; no answer from %zu addresses", lost.size());
    else if (!lost.empty()) {
        std::vector<std::string> names;
        for (int x : lost) names.push_back(fmt("0x%02X", x));
        text += "; no answer from " + join(names, ", ");
    }
    const double conf = static_cast<double>(good) / seen.size() * (1 - std::pow(0.25, static_cast<double>(good))) * (anyAck ? 1 : 0.7);
    const Roles ch = {{"scl", c.ch}, {"sda", d.ch}};
    return result("I²C", conf, ch, Json::array({layer("i2c", ch)}), fmt("9 clocks per byte in %zu of %zu transfers, at %s", good, seen.size(), hz(f).c_str()), text);
}

struct Phase { bool some; double after; size_t uses; };

/** Of the changes of a data line inside the transfers [s, e], the part that comes after a rising edge of the clock; !some if it changes at any moment. */
Phase phase(const Line& c, const Line& d, const Samples& s, const Samples& e, double half) {
    if (!d.size() || s.empty()) return {false, 0, 0};
    const Samples clock(c.begin(), c.stop());
    size_t inside = 0, uses = 0, high = 0;
    for (size_t j = 0; j < d.size(); ++j) {
        const int64_t t = d.e(j);
        const double q = t + 2 * half;
        const int64_t k = static_cast<int64_t>(std::upper_bound(s.begin(), s.end(), q, [](double x, int64_t v) { return x < v; }) - s.begin()) - 1;
        const size_t m = static_cast<size_t>(std::max<int64_t>(k, 0));
        const bool in = k >= 0 && t <= e[m] + 2 * half;
        inside += in;
        const int64_t i = static_cast<int64_t>(upper(clock, t + 1)) - 1;
        if (in && i >= 0 && i >= static_cast<int64_t>(lower(clock, s[m]))) { ++uses; high += c.at(clock[i]); }
    }
    if (static_cast<double>(inside) / d.size() < (spiRole(d.name) ? 0.4 : 0.9)) return {false, 0, 0};          // MISO often floats when its device is not selected
    if (!uses) return {true, 0.5, 0};
    return {true, static_cast<double>(high) / uses, uses};
}

/** s: where the transfers begin, with n clock edges each; ss, se: the whole spans, also those that the capture cuts. */
Json spi(const Line& c, const std::vector<Line>& others, const Samples& s, const Samples& ss, const Samples& se, const Line* cs, bool high,
         int64_t rate, double conf, const Samples& n) {
    const double half = median(diff(c));
    std::vector<double> idle;
    for (int64_t t : s) idle.push_back(c.at(t));
    const int cpol = static_cast<int>(std::nearbyint(median(idle)));
    struct Data { const Line* d; Phase p; };
    std::vector<Data> data;
    size_t uses = 0;
    double weighted = 0;
    for (const Line& d : others) {
        const Phase p = phase(c, d, ss, se, half);
        if (!p.some || !(p.uses == 0 || p.after < 0.2 || p.after > 0.8)) continue;
        data.push_back({&d, p});
        uses += p.uses;
        weighted += p.after * p.uses;
    }
    if (uses < 3) return {};
    const double after_rise = weighted / uses;
    data.erase(std::remove_if(data.begin(), data.end(), [&](const Data& x) { return !(x.p.uses < 3 || (x.p.after > 0.5) == (after_rise > 0.5)); }), data.end());
    const bool rising = after_rise < 0.5;                       // it changes after the falling edge: it is read at the rising one
    const int cpha = rising == (cpol != 0);
    const Samples clocks = rising ? c.rise() : c.fall();
    std::vector<size_t> i;
    Samples word;
    for (int64_t t : s) i.push_back(lower(clocks, t));
    int64_t g = 0;
    for (int64_t x : n) { word.push_back(x / 2); g = std::gcd(g, x / 2); }
    const int64_t size = g % 8 == 0 ? 8 : g;
    if (size < 4) return {};
    std::vector<size_t> rows;                                   // where in clocks each transfer that has a whole word begins
    for (size_t x : i) if (x + size <= clocks.size()) rows.push_back(x);
    if (rows.empty()) return {};
    auto busy = [&](const Line& d) {
        return share(rows, [&](size_t r) {
            const int v = d.at(clocks[r]);
            for (int64_t k = 1; k < size; ++k) if (d.at(clocks[r + k]) != v) return true;
            return false;
        });
    };
    std::vector<std::pair<std::string, const Line*>> out;
    auto find = [&](const std::string& role) -> const Line* { for (auto& o : out) if (o.first == role) return o.second; return nullptr; };
    bool sure = true;
    for (const auto& x : data) {
        const char* role = spiRole(x.d->name);
        if (role && !find(role)) out.emplace_back(role, x.d);
    }
    struct Rest { double busy; const Line* d; };
    std::vector<Rest> left;
    for (const auto& x : data) if (std::none_of(out.begin(), out.end(), [&](const auto& o) { return o.second == x.d; })) left.push_back({busy(*x.d), x.d});
    std::stable_sort(left.begin(), left.end(), [](const Rest& x, const Rest& y) { return x.busy != y.busy ? x.busy > y.busy : x.d->size() > y.d->size(); });
    size_t next = 0;
    for (const char* role : {"mosi", "miso"}) {
        if (!find(role) && next < left.size()) { out.emplace_back(role, left[next++].d); sure = false; }
    }
    Roles chans = {{"clk", c.ch}};
    if (cs) chans.emplace_back("cs", cs->ch);
    for (const auto& o : out) chans.emplace_back(o.first, o.second->ch);
    Json opts = Json::object();
    if (cpol != 0) opts.set("cpol", cpol);
    if (cpha != 0) opts.set("cpha", cpha);
    if (size != 8) opts.set("wordsize", size);
    if (high) opts.set("cs_polarity", "active-high");
    std::vector<std::string> said;
    for (const std::string role : {"mosi", "miso"}) {
        const Line* d = find(role);
        if (!d || size != 8) continue;
        const size_t j = i[0];
        const int64_t m = std::min<int64_t>(word[0] / 8, 12);
        if (j + 8 * m > clocks.size() || !m) continue;
        std::vector<uint8_t> bytes(m, 0);
        for (int64_t k = 0; k < 8 * m; ++k) bytes[k / 8] |= d->at(clocks[j + k]) << (7 - k % 8);
        said.push_back((role == "mosi" ? "MOSI " : "MISO ") + show(bytes));
    }
    const char* note = sure || out.size() < 2 ? "" : "MOSI and MISO may be the other way round";
    const double f = rate / (2 * median(diff(c)));
    Json step = layer("spi", chans).set("options", std::move(opts));
    const std::string words = size == 8 ? "bytes" : fmt("words of %d bits", static_cast<int>(size));
    return result("SPI", conf * (size == 8 ? 1 : 0.8), chans, Json::array({std::move(step)}),
                  fmt("mode %d, %s, whole %s in %zu transfers", 2 * cpol + cpha, hz(f).c_str(), words.c_str(), s.size()) + (cs ? "" : ", without chip select"),
                  join(said, " · ")).set("note", note);
}

std::vector<Json> spiCs(const std::vector<Line>& ls, int64_t rate) {
    std::vector<Json> out;
    for (size_t x = 0; x < ls.size(); ++x) for (size_t y = 0; y < ls.size(); ++y) {
        if (x == y) continue;
        const int64_t end = std::min(ls[x].end, ls[y].end);
        const Line c = ls[x].until(end), s = ls[y].until(end);
        if (c.size() < 16 || s.size() < 1 || s.size() > c.size() / 7.0) continue;
        const Samples ce(c.begin(), c.stop());
        std::vector<uint8_t> lv;
        for (int64_t t : ce) lv.push_back(s.at(t));
        for (int active = 0; active < 2; ++active) {
            const double part = share(lv, [&](uint8_t v) { return v == active; });
            if (part < 0.1) continue;
            Samples a, w, b;
            s.pulses(active, a, w);
            for (size_t k = 0; k < a.size(); ++k) b.push_back(a[k] + w[k]);
            const bool head = s.first == active && s.size(), tail = s.size() && s.at(end) == active;
            Samples ss, se;                                     // the spans
            if (head) { ss.push_back(s.start); se.push_back(s.e(0)); }
            ss.insert(ss.end(), a.begin(), a.end());
            se.insert(se.end(), b.begin(), b.end());
            if (tail) { ss.push_back(s.e(s.size() - 1)); se.push_back(end); }
            std::vector<std::pair<int64_t, int64_t>> all;
            for (size_t k = 0; k < a.size(); ++k) all.emplace_back(a[k], b[k]);
            auto cut = [&](int64_t from, int64_t to) {          // the transfers that the capture cuts are good if they are whole anyway
                const int64_t k = static_cast<int64_t>(lower(ce, to)) - static_cast<int64_t>(lower(ce, from));
                if (k && k % 16 == 0) all.emplace_back(from, to);
            };
            if (head) cut(s.start, s.e(0));
            if (tail) cut(s.e(s.size() - 1), end);
            std::sort(all.begin(), all.end());
            Samples ta, n;
            size_t whole = 0;
            for (const auto& t : all) {
                int64_t m = static_cast<int64_t>(lower(ce, t.second)) - static_cast<int64_t>(lower(ce, t.first));
                if (m % 16 == 15 && upper(ce, t.second) > lower(ce, t.second)) ++m;      // the last clock and chip select in the same sample
                if (m > 0) { ta.push_back(t.first); n.push_back(m); ++whole; }
            }
            if (!whole) continue;
            const bool even = std::all_of(n.begin(), n.end(), [](int64_t v) { return v % 2 == 0 && v >= 8; });
            const double good = share(n, [](int64_t v) { return v % 16 == 0; });
            if (good < 0.9 && !(even && std::set<int64_t>(n.begin(), n.end()).size() == 1)) continue;
            if (part < 0.95 && (ta.size() < 3 || good < 0.97)) continue;                  // the clock may be shared with other devices
            if (part < 0.95 && periodic(c)) continue;
            const std::vector<double> step = diff(c.rise());
            const double usual = median(step);
            if (share(step, [&](double v) { return v < 0.4 * usual; }) > 0.05) continue;  // a clock is regular
            const double total = static_cast<double>(std::accumulate(n.begin(), n.end(), int64_t{0}));
            const double conf = 0.97 * std::max(good, 0.8) * (active == 0 ? 1 : 0.85) * (part > 0.95 ? 1 : 0.8) * (1 - std::pow(0.5, ta.size() + total / 16))
                                * (0.75 + 0.25 * (static_cast<double>(whole) / all.size()));
            std::vector<Line> others;
            for (size_t k = 0; k < ls.size(); ++k) if (k != x && k != y) others.push_back(ls[k].until(end));
            Json r = spi(c, others, ta, ss, se, &s, active == 1, rate, conf, n);
            if (!r.null()) out.push_back(std::move(r));
        }
    }
    return out;
}

std::vector<Json> spiBare(const std::vector<Line>& ls, int64_t rate) {
    std::vector<Json> out;
    for (size_t x = 0; x < ls.size(); ++x) {
        const Line& c = ls[x];
        if (c.size() < 64) continue;
        const std::vector<double> step = diff(c);
        const double m = median(step);
        std::vector<size_t> cut;
        for (size_t k = 0; k < step.size(); ++k) if (step[k] > 6 * m) cut.push_back(k);
        const std::vector<double> up = diff(c.rise());
        const double usual = median(up);
        if (cut.size() < 3 || share(up, [&](double v) { return v < 0.4 * usual; }) > 0.05) continue;
        Samples s, n;
        for (size_t k = 1; k < cut.size(); ++k) {                // the first and the last may be cut
            const size_t lo = cut[k - 1] + 1, hi = cut[k];
            s.push_back(c.e(lo) - 1);
            n.push_back(static_cast<int64_t>(hi - lo + 1));
        }
        if (n.size() < 2 || share(n, [](int64_t v) { return v % 16 == 0; }) < 0.95) continue;
        std::vector<Line> others;
        for (size_t k = 0; k < ls.size(); ++k) if (k != x) others.push_back(ls[k].until(c.end));
        Json r = spi(c, others, s, {c.e(0) - 1}, {c.e(c.size() - 1)}, nullptr, false, rate, 0.75, n);
        if (!r.null()) out.push_back(std::move(r));
    }
    return out;
}

std::vector<Json> i2s(const std::vector<Line>& ls, int64_t rate) {
    std::vector<Json> out;
    for (size_t x = 0; x < ls.size(); ++x) for (size_t y = 0; y < ls.size(); ++y) {
        if (x == y) continue;
        const int64_t end = std::min(ls[x].end, ls[y].end);
        const Line c = ls[x].until(end), w = ls[y].until(end);
        if (c.size() < 200 || w.size() < 6 || w.size() * 10 > c.size()) continue;
        std::vector<double> n;
        size_t prev = 0;
        for (size_t k = 0; k < w.size(); ++k) {
            const size_t at = upper(c, w.e(k) + 1);
            if (k) n.push_back(static_cast<double>(at - prev));
            prev = at;
        }
        const std::vector<double> step = diff(c);
        const int m = static_cast<int>(median(n));
        const double usual = median(step);
        if (m % 2 || m < 16 || m > 128 || share(n, [&](double v) { return std::abs(v - m) <= 1; }) < 0.95
            || share(step, [&](double v) { return v > 4 * usual; }) > 0.01) continue;
        for (size_t z = 0; z < ls.size(); ++z) {
            const Line& d = ls[z];
            if (z == x || z == y || d.size() < 8) continue;
            const Phase p = phase(c, d.until(end), {c.e(0)}, {c.e(c.size() - 1)}, 0);
            if (!p.some || p.after >= 0.1) continue;
            const double f = static_cast<double>(rate * static_cast<int64_t>(w.size() - 1)) / 2 / (w.e(w.size() - 1) - w.e(0));
            const Roles ch = {{"sck", c.ch}, {"ws", w.ch}, {"sd", d.ch}};
            out.push_back(result("I²S", 0.9, ch, Json::array({layer("i2s", ch)}), fmt("%d clocks per channel, %s sample rate", m / 2, hz(f).c_str())));
        }
    }
    return out;
}

Json swd(const Line& c0, const Line& d0, int64_t rate) {
    const int64_t end = std::min(c0.end, d0.end);
    const Line c = c0.until(end), d = d0.until(end);
    Samples up = c.rise();
    if (up.size() > 20000) up.resize(20000);
    if (up.size() < 60 || periodic(d)) return {};
    const std::vector<double> step = diff(up);
    const double usual = median(step);
    if (share(step, [&](double v) { return v < 0.4 * usual; }) > 0.05) return {};
    std::vector<uint8_t> b;
    for (int64_t t : up) b.push_back(d.at(t - 1));              // the device changes its bits at the rising edge itself
    size_t i = 0, n = 0, bad = 0;
    std::vector<uint32_t> ids;
    while (i + 46 < b.size()) {
        if (!b[i]) { ++i; continue; }
        if (std::all_of(b.begin() + i, b.begin() + i + 40, [](uint8_t v) { return v == 1; })) {      // line reset
            while (i < b.size() && b[i]) ++i;
            continue;
        }
        const int ap = b[i + 1], rw = b[i + 2], a2 = b[i + 3], a3 = b[i + 4], par = b[i + 5], stop = b[i + 6], park = b[i + 7];
        const int ack = b[i + 9] << 2 | b[i + 10] << 1 | b[i + 11];
        if ((ap ^ rw ^ a2 ^ a3) == par && !stop && park && (ack == 4 || ack == 2)) {
            ++n;
            if (rw && !(ap | a2 | a3) && b[i + 9]) {
                uint32_t id = 0;
                for (int k = 0; k < 32; ++k) id |= static_cast<uint32_t>(b[i + 12 + k]) << k;
                ids.push_back(id);
            }
            i += b[i + 9] ? 45 : 13;
        } else {
            ++bad;
            ++i;
        }
    }
    if (n < 4 || n < 4 * bad / 3.0 || 45 * n < 0.3 * up.size()) return {};
    const Roles ch = {{"swclk", c.ch}, {"swdio", d.ch}};
    return result("SWD", 0.95 * n / (n + bad / 4.0), ch, Json::array({layer("swd", ch)}),
                  fmt("%zu requests with the right parity and acknowledge, at %s", n, hz(rate / usual).c_str()), ids.empty() ? "" : fmt("IDCODE 0x%08X", ids[0]));
}

}  // namespace

std::string show(const std::vector<uint8_t>& b) {
    size_t text = 0;
    for (uint8_t x : b) text += (x >= 32 && x < 127) || x == '\r' || x == '\n' || x == '\t';
    if (!b.empty() && text >= 0.9 * b.size()) {
        std::string s = "\"";
        for (uint8_t x : b) {
            if (x == '\r') s += "\\r";
            else if (x == '\n') s += "\\n";
            else if (x == '\t') s += "\\t";
            else if (x < 0x80) s += static_cast<char>(x);
            else { s += static_cast<char>(0xc0 | x >> 6); s += static_cast<char>(0x80 | (x & 63)); }     // latin1 → UTF-8
        }
        return s + "\"";
    }
    std::string s;
    for (size_t i = 0; i < b.size(); ++i) s += fmt(i ? " %02X" : "%02X", b[i]);
    return s;
}

}  // namespace det

Json detect(const Capture& cap, const std::vector<std::string>& names, const std::vector<int>& chans, int64_t a, int64_t b) {
    using namespace det;
    const int64_t rate = cap.rate();
    Json found = Json::array(), unknown = Json::array(), quiet = Json::array(), notes = Json::array();
    auto answer = [&] { return Json::object().set("found", found).set("unknown", unknown).set("quiet", quiet).set("notes", notes); };
    if (!rate) {
        notes.push("The sample rate of this capture is not known.");
        return answer();
    }
    const std::vector<Line> all = readLines(cap, names, chans, a, b);
    std::vector<Line> left;
    for (const Line& x : all) if (x.size() >= 2) left.push_back(x);
    std::vector<Json> taken;

    auto take = [&](std::vector<Json> results, double least = 0.5) {
        results.erase(std::remove_if(results.begin(), results.end(), [](const Json& r) { return r.null(); }), results.end());
        std::stable_sort(results.begin(), results.end(), [](const Json& x, const Json& y) {
            const double cx = x["conf"].real(), cy = y["conf"].real();
            return cx != cy ? cx > cy : x["channels"].size() > y["channels"].size();
        });
        for (const Json& r : results) {
            std::set<int64_t> used;
            for (const auto& m : r["channels"].members()) used.insert(m.second.integer());
            const bool free = std::all_of(used.begin(), used.end(), [&](int64_t c) {
                return std::any_of(left.begin(), left.end(), [&](const Line& x) { return x.ch == c; });
            });
            if (r["conf"].real() < least || !free) continue;
            taken.push_back(r);
            left.erase(std::remove_if(left.begin(), left.end(), [&](const Line& x) { return used.count(x.ch) != 0; }), left.end());
        }
    };
    auto pairs = [&](Json (*f)(const Line&, const Line&, int64_t)) {
        std::vector<Json> r;
        for (size_t i = 0; i < left.size(); ++i) for (size_t j = 0; j < left.size(); ++j) if (i != j) r.push_back(f(left[i], left[j], rate));
        return r;
    };
    auto each = [&](auto f) {
        std::vector<Json> r;
        for (const Line& x : left) r.push_back(f(x));
        return r;
    };
    take(pairs(i2c));
    take(spiCs(left, rate));
    take(i2s(left, rate));
    take(pairs(swd));
    for (auto f : {can, onewire, nec, ws281x}) take(each([&](const Line& x) { return f(x, rate); }), 0.7);
    take(spiBare(left, rate));
    take(each([&](const Line& x) { return uart(x, rate, all); }));
    take(each([&](const Line& x) { return follows(x, all) ? Json() : can(x, rate); }));      // CAN FD, whose checksum is not verified, only if it is nothing else
    take(each([&](const Line& x) { return pwm(x, rate); }));

    for (const Line& x : left) {
        const std::vector<double> w = diff(x);
        unknown.push(Json::object().set("ch", x.ch).set("edges", x.size()).set("more", x.end < all[0].end)
                         .set("shortest", w.empty() ? Json() : Json(static_cast<int64_t>(*std::min_element(w.begin(), w.end())))));
    }
    std::vector<std::string> fast;
    for (const Line& x : all) if (x.size() > 8 && percentile(diff(x), 5) < 3) fast.push_back(x.name);
    if (!fast.empty()) notes.push(join(fast, ", ") + ": the pulses have fewer than 3 samples. A higher sample rate would give surer results.");
    auto lowest = [](const Json& r) {
        int64_t m = INT64_MAX;
        for (const auto& c : r["channels"].members()) m = std::min(m, c.second.integer());
        return m;
    };
    std::stable_sort(taken.begin(), taken.end(), [&](const Json& x, const Json& y) { return lowest(x) < lowest(y); });
    for (Json& r : taken) found.push(std::move(r));
    for (const Line& x : all) if (x.size() < 2) quiet.push(x.ch);
    return answer();
}

}  // namespace la
