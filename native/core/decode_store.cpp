// What the decoders found: rows sorted by start, drawn, listed and written. From weblogic/decode.py and weblogic/server.py.
#include "decode.h"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <numeric>

namespace la {
namespace {

constexpr size_t MAX_WIDTH = 60;                                    // characters of a text that are worth sending to draw
constexpr size_t CHUNK = 256;
const std::string EMPTY;

const std::string& longest(const std::vector<std::string>& texts) { return texts.empty() ? EMPTY : texts[0]; }

std::string lower(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return s;
}

/** The text cut to MAX_WIDTH code points of UTF-8. */
std::string shorten(const std::string& t) {
    if (t.size() <= MAX_WIDTH) return t;
    size_t count = 0, cut = 0;
    for (size_t i = 0; i < t.size(); ++i) {
        if ((t[i] & 0xc0) == 0x80) continue;
        if (count == MAX_WIDTH - 1) cut = i;
        if (++count > MAX_WIDTH) return t.substr(0, cut) + "…";
    }
    return t;
}

template <class T> void permute(std::vector<T>& v, size_t from, const std::vector<size_t>& order) {
    std::vector<T> out;
    out.reserve(order.size());
    for (size_t i : order) out.push_back(v[i]);
    std::copy(out.begin(), out.end(), v.begin() + static_cast<ptrdiff_t>(from));
}

struct Item { int64_t ss; uint32_t owner, at; };                    // owner: index in the keys; at: in its row

/** The annotations of the rows that the query keeps, by start and then by row. */
template <class Rows> std::vector<Item> pick(const Rows& rows, const std::vector<RowKey>& keys, const std::set<std::pair<int, int>>& skip,
                                             const std::vector<char>* hit, int64_t from, int64_t to) {
    std::vector<Item> out;
    std::vector<char> unwanted(65536);
    for (size_t k = 0; k < keys.size(); ++k) {
        const auto& row = rows.at(keys[k]);
        std::fill(unwanted.begin(), unwanted.end(), 0);
        for (const auto& s : skip)
            if (s.first == keys[k].first && s.second >= 0 && s.second < 65536) unwanted[static_cast<size_t>(s.second)] = 1;
        const size_t mid = out.size();
        for (size_t i = 0; i < row.ss.size(); ++i) {
            if (unwanted[row.cls[i]] || (hit && !(*hit)[row.txt[i]]) || (to >= 0 && (row.es[i] < from || row.ss[i] >= to))) continue;
            out.push_back({row.ss[i], static_cast<uint32_t>(k), static_cast<uint32_t>(i)});
        }
        std::inplace_merge(out.begin(), out.begin() + static_cast<ptrdiff_t>(mid), out.end(), [](const Item& a, const Item& b) { return a.ss < b.ss; });
    }
    return out;
}

}  // namespace

struct DecodeStore::Sorted {
    std::vector<RowKey> keys;
    std::string text;
    uint64_t version;
    int64_t from, to;
    std::set<std::pair<int, int>> skip;
    std::vector<Item> items;
};

void DecodeStore::Row::fix() {
    const size_t n = ss.size();
    if (clean == n) return;
    size_t start = clean;
    bool ordered = true;
    for (size_t k = std::max<size_t>(clean, 1); k < n && ordered; ++k) ordered = ss[k] >= ss[k - 1];
    if (!ordered) {                                                 // some decoders publish out of order: put the affected end in order
        const int64_t low = *std::min_element(ss.begin() + static_cast<ptrdiff_t>(clean), ss.end());
        start = static_cast<size_t>(std::upper_bound(ss.begin(), ss.begin() + static_cast<ptrdiff_t>(clean), low) - ss.begin());
        std::vector<size_t> order(n - start);
        std::iota(order.begin(), order.end(), start);
        const auto before = [this](size_t a, size_t b) { return ss[a] < ss[b]; };
        const auto mid = order.begin() + static_cast<ptrdiff_t>(clean - start);
        std::stable_sort(mid, order.end(), before);
        std::inplace_merge(order.begin(), mid, order.end(), before);
        permute(ss, start, order);
        permute(es, start, order);
        permute(cls, start, order);
        permute(txt, start, order);
    }
    far.resize(n);
    int64_t run = start ? far[start - 1] : INT64_MIN;
    for (size_t k = start; k < n; ++k) far[k] = run = std::max(run, es[k]);
    const size_t first = std::min(start / CHUNK, chunks.size());
    chunks.resize(n / CHUNK);
    for (size_t c = first; c < chunks.size(); ++c) {
        const size_t k0 = c * CHUNK;
        Chunk x{es[k0] - ss[k0], INT64_MIN, es[k0]};
        for (size_t k = k0 + 1; k < k0 + CHUNK; ++k) {
            x.width = std::max(x.width, es[k] - ss[k]);
            x.gap = std::max(x.gap, ss[k] - x.end);
            x.end = std::max(x.end, es[k]);
        }
        chunks[c] = x;
    }
    clean = n;
}

void DecodeStore::annotation(RowKey key, int64_t ss, int64_t es, int cls, const std::vector<std::string>& texts) {
    size_t h = texts.size();
    for (const auto& t : texts) h = h * 1000003u ^ std::hash<std::string>{}(t);
    std::lock_guard<std::mutex> g(lock_);
    uint32_t index = 0;
    bool found = false;
    for (auto r = known_.equal_range(h); r.first != r.second && !found; ++r.first)
        if (texts_[r.first->second] == texts) { index = r.first->second; found = true; }
    if (!found) {
        index = static_cast<uint32_t>(texts_.size());
        texts_.push_back(texts);
        known_.emplace(h, index);
    }
    Row& row = rows_[key];
    row.ss.push_back(ss);
    row.es.push_back(es);
    row.cls.push_back(static_cast<uint16_t>(cls));
    row.txt.push_back(index);
    ++version_;
}

void DecodeStore::binary(int decoder, int cls, int64_t ss, const void* data, size_t n) {
    std::lock_guard<std::mutex> g(lock_);
    Bytes& b = bins_[{decoder, cls}];
    b.at.push_back(static_cast<int64_t>(b.data.size()));
    b.ss.push_back(ss);
    const auto* p = static_cast<const uint8_t*>(data);
    b.data.insert(b.data.end(), p, p + n);
    ++version_;
}

void DecodeStore::meta(int decoder, const std::string& name, Json value) {
    std::lock_guard<std::mutex> g(lock_);
    ++version_;
    for (auto& m : metas_)
        if (m.first.first == decoder && m.first.second == name) { m.second = std::move(value); return; }
    metas_.push_back({{decoder, name}, std::move(value)});
}

void DecodeStore::progress(int64_t pos) {
    std::lock_guard<std::mutex> g(lock_);
    pos_ = std::max(pos_, pos);
    ++version_;
}

void DecodeStore::finish(const std::string& error) {
    std::lock_guard<std::mutex> g(lock_);
    error_ = error;
    done_ = true;
    ++version_;
}

Json DecodeStore::status() const {
    std::lock_guard<std::mutex> g(lock_);
    Json counts = Json::object(), binary = Json::object(), meta = Json::array();
    for (const auto& r : rows_) counts.set(std::to_string(r.first.first) + "." + std::to_string(r.first.second), r.second.ss.size());
    for (const auto& b : bins_) binary.set(std::to_string(b.first.first) + "." + std::to_string(b.first.second), b.second.data.size());
    for (const auto& m : metas_) meta.push(Json::array({m.first.first, m.first.second, m.second}));
    Json out = Json::object();
    out.set("pos", pos_).set("done", done_).set("error", error_).set("version", version_).set("counts", counts).set("binary", binary).set("meta", meta);
    return out;
}

uint64_t DecodeStore::version() const {
    std::lock_guard<std::mutex> g(lock_);
    return version_;
}

bool DecodeStore::done() const {
    std::lock_guard<std::mutex> g(lock_);
    return done_;
}

Json DecodeStore::view(double a, double b, double spp) const {
    std::lock_guard<std::mutex> g(lock_);
    Json out = Json::object();
    for (auto& entry : rows_) {
        Row& row = entry.second;
        row.fix();
        const auto i = static_cast<size_t>(std::lower_bound(row.far.begin(), row.far.end(), a, [](int64_t x, double v) { return static_cast<double>(x) < v; })
                                           - row.far.begin());
        const auto j = static_cast<size_t>(std::upper_bound(row.ss.begin(), row.ss.end(), b, [](double v, int64_t x) { return v < static_cast<double>(x); })
                                           - row.ss.begin());
        Json anns = Json::array(), blocks = Json::array();
        const bool all = j <= i + 300;
        // the block of thin ones being built
        int64_t start = 0, end = INT64_MIN, count = 0;
        int cls = 0;
        const auto close = [&] {
            if (count) blocks.push(Json::array({start, end, count, cls}));
            count = 0;
        };
        const auto thin = [&](size_t k, int64_t far, int64_t n) {
            if (!count || static_cast<double>(row.ss[k] - end) > 1.5 * spp) {
                close();
                start = row.ss[k];
                cls = row.cls[k];
            }
            end = std::max(end, far);
            count += n;
        };
        for (size_t k = i; k < j;) {
            if (!all && k % CHUNK == 0 && k + CHUNK <= j) {
                const Chunk& c = row.chunks[k / CHUNK];
                if (static_cast<double>(c.width) < 3 * spp && static_cast<double>(c.gap) <= 1.5 * spp) {
                    thin(k, c.end, CHUNK);
                    k += CHUNK;
                    continue;
                }
            }
            if (all || static_cast<double>(row.es[k] - row.ss[k]) >= 3 * spp) {
                Json texts = Json::array();
                for (const auto& t : texts_[row.txt[k]]) texts.push(shorten(t));
                anns.push(Json::array({row.ss[k], row.es[k], static_cast<int>(row.cls[k]), std::move(texts)}));
            } else {
                thin(k, row.es[k], 1);
            }
            ++k;
        }
        close();
        Json v = Json::object();
        v.set("a", std::move(anns)).set("b", std::move(blocks));
        out.set(std::to_string(entry.first.first) + "." + std::to_string(entry.first.second), std::move(v));
    }
    return out;
}

Json DecodeStore::table(const Query& q, int64_t offset, int limit, double at) const {
    std::lock_guard<std::mutex> g(lock_);
    std::vector<RowKey> keys;
    for (auto& r : rows_)
        if (q.all || q.rows.count(r.first)) {
            r.second.fix();
            keys.push_back(r.first);
        }
    const int64_t from = q.to < 0 ? 0 : q.from, to = q.to < 0 ? -1 : q.to;
    const Sorted* s = sorted_.get();
    if (!s || s->version != version_ || s->keys != keys || s->text != q.text || s->from != from || s->to != to || s->skip != q.skip) {
        std::vector<char> hit;
        if (!q.text.empty()) {
            const std::string t = lower(q.text);
            hit.reserve(texts_.size());
            for (const auto& v : texts_) hit.push_back(!v.empty() && lower(v[0]).find(t) != std::string::npos);
        }
        auto items = pick(rows_, keys, q.skip, q.text.empty() ? nullptr : &hit, from, to);
        sorted_ = std::make_shared<Sorted>(Sorted{keys, q.text, version_, from, to, q.skip, std::move(items)});
        s = sorted_.get();
    }
    const auto total = static_cast<int64_t>(s->items.size());
    Json first;
    if (at >= 0) {
        const auto after = std::upper_bound(s->items.begin(), s->items.end(), at, [](double v, const Item& x) { return v < static_cast<double>(x.ss); });
        offset = std::max<int64_t>(0, after - s->items.begin() - 1);
        first = offset;
        offset -= limit / 2;
    }
    offset = std::max<int64_t>(0, offset);
    Json items = Json::array();
    for (int64_t i = offset; i < total && i < offset + limit; ++i) {
        const Item& x = s->items[static_cast<size_t>(i)];
        const RowKey k = s->keys[x.owner];
        const Row& row = rows_.at(k);
        items.push(Json::array({x.ss, row.es[x.at], k.first, k.second, static_cast<int>(row.cls[x.at]), longest(texts_[row.txt[x.at]])}));
    }
    Json out = Json::object();
    out.set("total", total).set("offset", offset).set("items", std::move(items)).set("at", std::move(first));
    return out;
}

std::vector<Message> DecodeStore::sequence(const Query& q, size_t limit, bool& more) const {
    std::lock_guard<std::mutex> g(lock_);
    std::vector<RowKey> keys;
    for (auto& r : rows_)
        if (q.all || q.rows.count(r.first)) {
            r.second.fix();
            keys.push_back(r.first);
        }
    const auto items = pick(rows_, keys, q.skip, nullptr, 0, -1);
    more = items.size() > limit;
    std::vector<Message> out;
    out.reserve(std::min(limit, items.size()));
    for (size_t i = 0; i < items.size() && i < limit; ++i) {
        const Item& x = items[i];
        const RowKey k = keys[x.owner];
        const Row& row = rows_.at(k);
        out.push_back({x.ss, row.es[x.at], k.first, k.second, longest(texts_[row.txt[x.at]])});
    }
    return out;
}

std::vector<uint8_t> DecodeStore::bytes(int decoder, int cls, int64_t offset, int64_t limit, int64_t& total, int64_t& sample) const {
    std::lock_guard<std::mutex> g(lock_);
    total = sample = 0;
    const auto found = bins_.find({decoder, cls});
    if (found == bins_.end()) return {};
    const Bytes& b = found->second;
    total = static_cast<int64_t>(b.data.size());
    const auto i = std::upper_bound(b.at.begin(), b.at.end(), offset) - b.at.begin();
    if (i > 0) sample = b.ss[static_cast<size_t>(i - 1)];
    const int64_t o = std::min(std::max<int64_t>(0, offset), total), n = std::min(std::max<int64_t>(0, limit), total - o);
    return std::vector<uint8_t>(b.data.begin() + o, b.data.begin() + o + n);
}

namespace {

/** A spreadsheet would run as a formula a text that begins like one, unless it is just a number. */
bool number(const std::string& t) {
    size_t i = 0;
    const auto digits = [&] {
        const size_t s = i;
        while (i < t.size() && ((t[i] >= '0' && t[i] <= '9') || t[i] == '.')) ++i;
        return i > s;
    };
    if (i < t.size() && (t[i] == '+' || t[i] == '-')) ++i;
    if (!digits()) return false;
    if (i < t.size() && t[i] == 'e') {
        ++i;
        if (i < t.size() && (t[i] == '+' || t[i] == '-')) ++i;
        const size_t s = i;
        while (i < t.size() && t[i] >= '0' && t[i] <= '9') ++i;
        if (i == s) return false;
    }
    return i == t.size();
}

std::string cell(std::string t) {
    if (!t.empty() && std::string("=+-@\t\r").find(t[0]) != std::string::npos && !number(t)) t.insert(0, "'");
    if (t.find_first_of(",\"\r\n") == std::string::npos) return t;
    std::string out = "\"";
    for (char c : t) {
        if (c == '"') out += '"';
        out += c;
    }
    return out + '"';
}

}  // namespace

bool DecodeStore::saveCsv(const std::string& path, const Query& q, const Json& info, double rate) const {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    if (rate <= 0) rate = 1;
    bool ok = std::fputs("start_s,end_s,start_sample,end_sample,decoder,row,class,text\r\n", f) >= 0;
    for (int64_t i = 0; ok;) {
        const Json t = table(q, i, 20000);
        const auto& items = t["items"].items();
        if (items.empty()) break;
        std::string out;
        for (const Json& x : items) {
            const int64_t a = x[size_t(0)].integer(), b = x[1].integer();
            const Json& d = info[static_cast<size_t>(x[2].integer())];
            char times[128];
            std::snprintf(times, sizeof times, "%.9f,%.9f,%lld,%lld,", static_cast<double>(a) / rate, static_cast<double>(b) / rate,
                          static_cast<long long>(a), static_cast<long long>(b));
            out += times;
            out += cell(d["name"].text()) + ',' + cell(d["rows"][static_cast<size_t>(x[3].integer())]["name"].text()) + ',';
            out += cell(d["annotations"][static_cast<size_t>(x[4].integer())]["name"].text()) + ',' + cell(x[5].text()) + "\r\n";
        }
        ok = std::fwrite(out.data(), 1, out.size(), f) == out.size();
        i += static_cast<int64_t>(items.size());
    }
    return std::fclose(f) == 0 && ok;
}

}  // namespace la
