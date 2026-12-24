// What is different between two captures: in the signals, pulse by pulse, and in what was decoded. From weblogic/compare.py.
#include "analysis.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace la {
namespace {

constexpr size_t EDGES = 1000000;                                   // of each channel
constexpr size_t ITEMS = 20000;                                     // of what was decoded, after the part that is equal at the beginning
constexpr int STEPS = 250;
constexpr int64_t MAX_SAMPLES = 400000000, BLOCK = 1 << 21;

/** The edges of a channel, the level before the first one, and the sample until which they are known. As detect.Line. */
struct Line {
    int ch = 0, first = 0;
    int64_t start = 0, end = 0;
    std::vector<int64_t> e;
};

/** detect.lines() */
std::vector<Line> lines(const Capture& cap, const std::vector<int>& chans, int64_t a, int64_t b) {
    b = std::min({b, cap.count(), a + MAX_SAMPLES});
    std::vector<Line> out;
    if (b <= a) return out;
    const uint32_t start = cap.at(a);
    uint32_t live = 0;
    for (int c : chans) {
        out.push_back({c, static_cast<int>(start >> c & 1), a, b, {}});
        live |= 1u << c;
    }
    withSamples(cap, [&](auto* p) {
        for (int64_t i = a; i < b && live; i += BLOCK) {
            const int64_t stop = std::min(b, i + BLOCK);
            for (int64_t k = std::max(i, a + 1); k < stop; ++k) {
                const uint32_t d = static_cast<uint32_t>(p[k] ^ p[k - 1]) & live;
                if (!d) continue;
                for (Line& x : out)
                    if (d >> x.ch & 1) x.e.push_back(k);
            }
            for (Line& x : out)
                if (live >> x.ch & 1 && x.e.size() >= EDGES) {
                    live &= ~(1u << x.ch);
                    x.end = stop;
                }
        }
    });
    for (Line& x : out)
        if (x.e.size() > EDGES) {
            x.end = x.e[EDGES];
            x.e.resize(EDGES);
        }
    return out;
}

Json freq(const Line& x, double rate) {
    const size_t first = x.first == 1 ? 1 : 0;                      // of the rising ones
    if (x.e.size() < first + 3) return Json();
    const size_t n = (x.e.size() - first + 1) / 2;
    return Json(static_cast<double>(n - 1) * rate / static_cast<double>(x.e[first + 2 * (n - 1)] - x.e[first]));
}

double duty(const Line& x) {
    int64_t high = 0;
    for (size_t i = x.first ? 0 : 1; i <= x.e.size(); i += 2)
        high += (i < x.e.size() ? x.e[i] : x.end) - (i ? x.e[i - 1] : x.start);
    return static_cast<double>(high) / static_cast<double>(std::max<int64_t>(1, x.end - x.start));
}

// ---- alignment
using Pairs = std::vector<std::pair<size_t, size_t>>;

/** Appends to got the equal pairs from (x0, y0), and moves them to where it got. */
void myers(const std::vector<int>& a, const std::vector<int>& b, int& x0, int& y0, Pairs& got, size_t head) {
    const int n = static_cast<int>(a.size()) - x0, m = static_cast<int>(b.size()) - y0;
    constexpr int O = STEPS + 1;                                    // index of diagonal 0; -1 = not there
    std::vector<int> v(2 * O + 1, -1);
    std::vector<std::vector<int>> trace;
    v[O + 1] = 0;
    int d = 0, k = 0;
    bool end = false;
    for (int q = 0; q <= STEPS && !end; ++q) {
        trace.push_back(v);
        d = q;
        for (int c = -q; c <= q; c += 2) {
            int x = c == -q || (c != q && v[O + c - 1] < v[O + c + 1]) ? v[O + c + 1] : v[O + c - 1] + 1;
            int y = x - c;
            while (x < n && y < m && a[x0 + x] == b[y0 + y]) ++x, ++y;
            v[O + c] = x;
            if (x >= n && y >= m) {
                k = c;
                end = true;
                break;
            }
        }
    }
    if (!end) {                                                     // too different: as far as it got
        int best = 0;
        bool any = false;
        for (int r = 0; r <= d; ++r)                                // in the order the original meets them: that decides the ties
            for (int c : {-r, r}) {
                const int x = v[O + c];
                if ((c + d) % 2 != 0 || x < 0 || x > n || x - c < 0 || x - c > m) continue;
                if (!any || 2 * x - c > best) best = 2 * x - c, k = c, any = true;
            }
    }
    int x = v[O + k], y = x - k;
    const int stopX = x0 + x, stopY = y0 + y;
    const size_t mark = got.size();
    for (int q = d; q >= 0; --q) {
        const std::vector<int>& w = trace[q];
        const int c = x - y;
        const int p = c == -q || (c != q && w[O + c - 1] < w[O + c + 1]) ? c + 1 : c - 1;
        const int px = q ? w[O + p] : 0, py = q ? px - p : 0;
        while (x > std::max(px, 0) && y > std::max(py, 0) && a[x0 + x - 1] == b[y0 + y - 1]) {
            --x, --y;
            got.emplace_back(x0 + x + head, y0 + y + head);
        }
        x = px;
        y = py;
    }
    std::reverse(got.begin() + static_cast<ptrdiff_t>(mark), got.end());
    x0 = stopX;
    y0 = stopY;
}

/** Pairs of equal elements, with the fewest differences (Myers); na, nb: how much of each was looked at. */
Pairs align(const std::vector<int>& A, const std::vector<int>& B, size_t& na, size_t& nb) {
    const size_t n = std::min(A.size(), B.size());
    size_t head = 0, tail = 0;
    while (head < n && A[head] == B[head]) ++head;
    while (tail < n - head && A[A.size() - 1 - tail] == B[B.size() - 1 - tail]) ++tail;
    Pairs pairs;
    for (size_t i = 0; i < head; ++i) pairs.emplace_back(i, i);
    std::vector<int> a(A.begin() + static_cast<ptrdiff_t>(head), A.end() - static_cast<ptrdiff_t>(tail));
    std::vector<int> b(B.begin() + static_cast<ptrdiff_t>(head), B.end() - static_cast<ptrdiff_t>(tail));
    const bool whole = a.size() <= ITEMS && b.size() <= ITEMS;
    if (!whole) {
        a.resize(std::min(a.size(), ITEMS));
        b.resize(std::min(b.size(), ITEMS));
    }
    int x = 0, y = 0;
    while (x < static_cast<int>(a.size()) && y < static_cast<int>(b.size())) myers(a, b, x, y, pairs, head);
    if (whole) {
        for (size_t i = 0; i < tail; ++i) pairs.emplace_back(A.size() - tail + i, B.size() - tail + i);
        na = A.size();
        nb = B.size();
    } else {
        na = head + a.size();
        nb = head + b.size();
    }
    return pairs;
}

}  // namespace

int64_t compareZero(Capture& cap, const std::string& align, const std::vector<int>& chans) {
    if (align == "activity") {
        int64_t first = -1;
        for (int c : chans) {
            const int64_t e = cap.nextEdge(c, 0);
            if (e >= 0 && (first < 0 || e < first)) first = e;
        }
        return std::max<int64_t>(0, first);
    }
    return std::max<int64_t>(0, cap.trigger());
}

Json compareSignals(Capture& a, Capture& b, const std::vector<int>& chans, const std::vector<std::string>& names, int64_t za, int64_t zb) {
    (void)names;                                                    // the result only has the numbers of the channels
    constexpr double tolerance = 0.02;                              // two pulses are equal if their widths differ in less than this or two samples
    const double ra = a.rate() ? static_cast<double>(a.rate()) : 1, rb = b.rate() ? static_cast<double>(b.rate()) : 1;
    const double dza = static_cast<double>(za), dzb = static_cast<double>(zb);
    const double before = std::min(dza / ra, dzb / rb);
    const double after = std::min(static_cast<double>(a.count() - za) / ra, static_cast<double>(b.count() - zb) / rb);
    const auto at = [](double x) { return static_cast<int64_t>(std::nearbyint(x)); };
    const auto A = lines(a, chans, at(dza - before * ra), at(dza + after * ra));
    const auto B = lines(b, chans, at(dzb - before * rb), at(dzb + after * rb));
    const double slack = 1.6 / ra + 1.6 / rb;
    Json out = Json::array();
    for (size_t c = 0; c < A.size() && c < B.size(); ++c) {
        const Line &x = A[c], &y = B[c];
        const auto ta = [&](size_t i) { return static_cast<double>(x.e[i] - za) / ra; };
        const auto tb = [&](size_t i) { return static_cast<double>(y.e[i] - zb) / rb; };
        const size_t la = x.e.size(), lb = y.e.size(), n = std::min(la, lb);
        Json diff;
        if (x.first != y.first) {
            diff = Json::object();
            diff.set("t", -before).set("what", std::string("it begins ") + (x.first ? "high" : "low") + " here and " + (y.first ? "high" : "low") + " in the other");
        } else if (n && std::fabs(ta(0) - tb(0)) > std::max(slack, tolerance * (std::fabs(ta(0)) + before))) {
            diff = Json::object();
            diff.set("t", ta(0)).set("a", ta(0)).set("b", tb(0)).set("what", "first change");
        } else {
            size_t i = 0;
            double wa = 0, wb = 0;
            bool bad = false;
            for (; i + 1 < n && !bad; ++i) {
                wa = ta(i + 1) - ta(i);
                wb = tb(i + 1) - tb(i);
                bad = std::fabs(wa - wb) > std::max(slack, tolerance * std::max(wa, wb));
            }
            if (bad) {
                --i;
                diff = Json::object();
                diff.set("t", ta(i)).set("a", wa).set("b", wb).set("what", x.first ^ static_cast<int>((i + 1) & 1) ? "high" : "low");
            } else if (la != lb) {
                const double more = la > lb ? ta(n) : tb(n);
                const double end = static_cast<double>(std::min(x.end, a.count())) / ra - dza / ra;
                if (end - more > slack + tolerance * (end + before)) {      // and not one that fell just outside
                    diff = Json::object();
                    diff.set("t", more).set("what", std::to_string(la > lb ? la - lb : lb - la) + " more changes " + (la > lb ? "only here" : "only in the other"));
                }
            }
        }
        Json ch = Json::object();
        ch.set("ch", x.ch).set("edges", Json::array({la, lb})).set("freq", Json::array({freq(x, ra), freq(y, rb)}))
          .set("duty", Json::array({duty(x), duty(y)})).set("diff", std::move(diff));
        out.push(std::move(ch));
    }
    Json result = Json::object();
    result.set("channels", std::move(out)).set("from", -before).set("to", after);
    return result;
}

Json compareDecoded(const std::vector<Message>& a, const std::vector<Message>& b, double ra, double rb, int64_t za, int64_t zb, bool more) {
    constexpr size_t MOST = 400;                                    // blocks that are sent
    std::map<std::tuple<int, int, std::string>, int> ids;
    const auto number = [&](const std::vector<Message>& v) {
        std::vector<int> out;
        out.reserve(v.size());
        for (const Message& m : v) out.push_back(ids.emplace(std::make_tuple(m.decoder, m.row, m.text), static_cast<int>(ids.size())).first->second);
        return out;
    };
    const auto A = number(a);
    const auto B = number(b);
    size_t na = 0, nb = 0;
    const Pairs pairs = align(A, B, na, nb);

    const auto time = [](int64_t s, double rate, int64_t z) { return static_cast<double>(s - z) / rate; };
    const auto items = [&](const std::vector<Message>& v, size_t from, size_t to, double rate, int64_t z) {
        Json out = Json::array();
        for (size_t q = from; q < to && q < from + 50; ++q)
            out.push(Json::array({time(v[q].start, rate, z), time(v[q].end, rate, z), std::to_string(v[q].decoder) + "." + std::to_string(v[q].row), v[q].text}));
        return out;
    };
    // only where the sequence of equal ones is interrupted
    Json hunks = Json::array();
    size_t blocks = 0, onlyA = 0, onlyB = 0, i = 0, j = 0;
    for (size_t k = 0; k <= pairs.size(); ++k) {
        const size_t x = k < pairs.size() ? pairs[k].first : na, y = k < pairs.size() ? pairs[k].second : nb;
        if (x != i || y != j) {
            ++blocks;
            onlyA += x - i;
            onlyB += y - j;
            if (hunks.size() < MOST) {
                Json h = Json::object();
                h.set("equal", hunks.size() ? Json() : Json(i)).set("ai", i).set("bi", j).set("a", items(a, i, x, ra, za)).set("b", items(b, j, y, rb, zb))
                 .set("na", x - i).set("nb", y - j).set("t", i < a.size() ? Json(time(a[i].start, ra, za)) : j < b.size() ? Json(time(b[j].start, rb, zb)) : Json(0));
                hunks.push(std::move(h));
            }
        }
        i = x + 1;
        j = y + 1;
    }
    Json out = Json::object();
    out.set("equal", pairs.size()).set("only_a", onlyA).set("only_b", onlyB).set("hunks", std::move(hunks)).set("blocks", blocks)
       .set("partial", more || na < a.size() || nb < b.size());
    if (!pairs.empty()) {
        std::vector<double> d;
        d.reserve(pairs.size());
        for (const auto& p : pairs) d.push_back(time(b[p.second].start, rb, zb) - time(a[p.first].start, ra, za));
        std::vector<double> sorted = d;
        std::sort(sorted.begin(), sorted.end());
        const double median = (sorted[(sorted.size() - 1) / 2] + sorted[sorted.size() / 2]) / 2;
        size_t w = 0;
        for (size_t k = 1; k < d.size(); ++k)
            if (std::fabs(d[k] - median) > std::fabs(d[w] - median)) w = k;
        Json shift = Json::object();
        shift.set("median", median).set("worst", d[w] - median).set("at", time(a[pairs[w].first].start, ra, za))
             .set("first", Json::array({a[pairs[0].first].start, b[pairs[0].second].start}));
        out.set("shift", std::move(shift));
    }
    return out;
}

}  // namespace la
