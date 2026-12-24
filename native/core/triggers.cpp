// Triggers that understand what the lines say: the width of a pulse, or something in a UART, I2C or SPI transfer. From weblogic/triggers.py.
// The moment is always the one when it is known: the end of the pulse, the middle of the stop bit, the last clock of the byte.
#include "trigger.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <stdexcept>

namespace la {
namespace {

using Pattern = std::vector<int>;                                   // byte values; -1 where any byte is good

[[noreturn]] void bad(const std::string& why) { throw std::invalid_argument(why); }

// ---- text

/** Bytes of the white space character at p (the ones of Python's str), or 0. */
int spaceAt(const std::string& s, size_t p) {
    const auto c = [&](size_t i) { return i < s.size() ? static_cast<unsigned char>(s[i]) : 0u; };
    const unsigned a = c(p), b = c(p + 1), d = c(p + 2);
    if (a == ' ' || (a >= 9 && a <= 13) || (a >= 28 && a <= 31)) return 1;
    if (a == 0xc2 && (b == 0x85 || b == 0xa0)) return 2;
    if (a == 0xe1 && b == 0x9a && d == 0x80) return 3;
    if (a == 0xe2 && ((b == 0x80 && ((d >= 0x80 && d <= 0x8a) || d == 0xa8 || d == 0xa9 || d == 0xaf)) || (b == 0x81 && d == 0x9f))) return 3;
    if (a == 0xe3 && b == 0x80 && d == 0x80) return 3;
    return 0;
}

std::string strip(const std::string& s) {
    size_t from = std::string::npos, to = 0;
    for (size_t p = 0; p < s.size();) {
        if (const int n = spaceAt(s, p)) { p += n; continue; }
        if (from == std::string::npos) from = p;
        to = ++p;
    }
    return from == std::string::npos ? std::string() : s.substr(from, to - from);
}

int hexDigit(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

/** The byte of two hexadecimal digits at p, or -1. */
int hexByte(const std::string& s, size_t p) {
    if (p + 2 > s.size()) return -1;
    const int h = hexDigit(s[p]), l = hexDigit(s[p + 1]);
    return h < 0 || l < 0 ? -1 : h << 4 | l;
}

/** `9F ?? 20` or `"OK\r\n"`. */
Pattern parsePattern(const std::string& text) {
    std::string t = strip(text);
    Pattern out;
    if (!t.empty() && (t[0] == '"' || t[0] == '\'')) {
        if (t.size() < 3 || t.back() != t[0]) bad("Close the quotes: \"text\".");
        t = t.substr(1, t.size() - 2);
        for (size_t i = 0; i < t.size();) {
            if (t[i] == '\\' && i + 1 < t.size()) {
                const char c = t[i + 1];
                if (c == 'x' && hexByte(t, i + 2) >= 0) { out.push_back(hexByte(t, i + 2)); i += 4; continue; }
                const int e = c == 'r' ? 13 : c == 'n' ? 10 : c == 't' ? 9 : c == '0' ? 0 : c == '\\' ? 92 : c == '"' ? 34 : -1;
                if (e >= 0) { out.push_back(e); i += 2; continue; }
            }
            out.push_back(static_cast<unsigned char>(t[i++]));
        }
    } else {
        std::string u;
        for (size_t i = 0; i < t.size();) {
            if (t[i] == '0' && i + 1 < t.size() && (t[i + 1] == 'x' || t[i + 1] == 'X') && hexByte(t, i + 2) >= 0) i += 2;
            else if (const int n = spaceAt(t, i)) i += n;
            else if (t[i] == ',' || t[i] == ':') ++i;
            else u += t[i++];
        }
        bool good = !u.empty() && u.size() % 2 == 0;
        for (size_t i = 0; good && i < u.size(); i += 2) {
            const bool any = (u[i] == '?' && u[i + 1] == '?') || ((u[i] | 32) == 'x' && (u[i + 1] | 32) == 'x');
            const int v = any ? -1 : hexByte(u, i);
            good = any || v >= 0;
            out.push_back(v);
        }
        if (!good) bad("Write the bytes in hexadecimal (9F ?? 20, where ?? is any byte) or a text between quotes (\"OK\").");
    }
    if (out.size() > 64) bad("The pattern can have 64 bytes at most.");
    return out;
}

bool matches(const Pattern& pat, const std::vector<uint8_t>& v) {   // same length
    for (size_t i = pat.size(); i-- > 0;)
        if (pat[i] >= 0 && pat[i] != v[i]) return false;
    return true;
}

// ---- the samples

/** First index >= i where the masked lines differ from the sample before (prev before a[0]); n if none. Quiet stretches go 8 at a time. */
int64_t nextChange(const uint8_t* a, int64_t i, int64_t n, uint8_t prev, uint8_t mask) {
    uint8_t p = i ? a[i - 1] : prev;
    const uint64_t wide = 0x0101010101010101ull * mask;
    for (; i + 8 <= n; i += 8) {
        uint64_t x;
        std::memcpy(&x, a + i, 8);                                  // little endian, as every Android and PC
        const uint64_t d = (x ^ (x << 8 | p)) & wide;
        if (d) return i + __builtin_ctzll(d) / 8;
        p = a[i + 7];
    }
    for (; i < n; p = a[i++])
        if ((a[i] ^ p) & mask) return i;
    return n;
}

/** What all of them need: the sample before each block. */
class Lines : public Trigger {
public:
    int64_t find(const uint8_t* a, int64_t len) override {
        if (len <= 0) return -1;
        const int64_t r = look(a, len, have_ ? last_ : a[0]);
        last_ = a[len - 1];
        have_ = true;
        n_ += len;
        return r;
    }

protected:
    virtual int64_t look(const uint8_t* a, int64_t len, uint8_t prev) = 0;
    int64_t n_ = 0;                                                 // samples in the blocks before this one
    uint8_t last_ = 0;
    bool have_ = false;
};

class Pulse : public Lines {
public:
    Pulse(const Json& s, int64_t rate) : bit_(static_cast<uint8_t>(1 << s["ch"].integer())), level_(s["level"].text()), op_(s["op"].text()) {
        lo_ = s["min"].real() * static_cast<double>(rate);
        hi_ = s["max"].real() * static_cast<double>(rate);
        if (op_ == "outside") std::swap(lo_, hi_);                  // shorter than min or longer than max
        shorter_ = op_ == "shorter" || op_ == "outside";
        longer_ = op_ == "longer" || op_ == "outside";
        between_ = op_ == "between";
    }

protected:
    int64_t look(const uint8_t* a, int64_t len, uint8_t prev) override {
        uint8_t cur = prev;
        for (int64_t pos = 0;;) {
            const int64_t j = nextChange(a, pos, len, prev, bit_), end = n_ + j;
            const bool mine = level_ == "e" || ((cur & bit_) != 0) == (level_ == "1");
            if (mine && longer_) {                                  // no need to wait for the end, which perhaps never comes
                const int64_t at = start_ + static_cast<int64_t>(std::floor(lo_ + 1e-6));
                if (at < end && at >= n_) return at - n_;
            }
            if (j == len) return -1;
            if (mine && whole_) {
                const double width = static_cast<double>(end - start_);
                if (shorter_ && width < hi_) return j;
                if (between_ && width >= lo_ - 1e-6 && width <= hi_ + 1e-6) return j;
            }
            start_ = end;
            whole_ = true;
            cur = a[j];
            pos = j + 1;
        }
    }

private:
    uint8_t bit_;
    std::string level_, op_;
    double lo_, hi_;
    bool shorter_, longer_, between_;
    int64_t start_ = 0;                                             // where the present level began, and whether that was seen
    bool whole_ = false;
};

class Uart : public Lines {
public:
    Uart(const Json& s, int64_t rate)
        : ch_(static_cast<int>(s["ch"].integer())), bits_(static_cast<int>(s["bits"].integer(8))), inv_(s["invert"].boolean()),
          parity_(s["parity"].text()), match_(s["match"].text()) {
        const double w = static_cast<double>(rate) / static_cast<double>(s["baud"].integer());
        const int n = 1 + bits_ + (parity_ != "none") + 1;
        for (int k = 0; k < n; ++k) off_.push_back(static_cast<int64_t>(std::nearbyint((k + 0.5) * w - 0.5)));   // half to even, as numpy
        if (match_ == "data") pat_ = parsePattern(s["data"].text());
    }

protected:
    int64_t look(const uint8_t* a, int64_t len, uint8_t prev) override {
        const uint8_t bit = static_cast<uint8_t>(1 << ch_), flip = inv_ ? 1 : 0;
        if (x_.empty()) x_.push_back((a[0] >> ch_ & 1) ^ flip);     // the level before the first sample is not known: no start bit there
        else if (x_.size() == 1 && nextChange(a, 0, len, prev, bit) == len) return -1;     // idle line
        const int64_t old = static_cast<int64_t>(x_.size());
        x_.resize(old + len);
        for (int64_t i = 0; i < len; ++i) x_[old + i] = static_cast<uint8_t>((a[i] >> ch_ & 1) ^ flip);
        const int64_t size = old + len, half = off_.front(), last = off_.back();
        int64_t keep = size - 1;                                    // x_[0] is always the sample before the ones still to be looked at
        for (int64_t p = 1; p < size;) {
            const int64_t f = nextChange(x_.data(), p, size, x_[0], 1);
            if (f == size) break;
            p = f + 1;
            if (x_[f]) continue;                                    // a rise
            if (f + last >= size) { keep = f - 1; break; }          // it goes on in the next block
            if (x_[f + half]) continue;                             // a glitch
            p = std::max(f + last + 1, f + 1);
            if (frame(f)) return f + last - old;
        }
        x_.erase(x_.begin(), x_.begin() + keep);
        return -1;
    }

private:
    bool frame(int64_t f) {
        if (match_ == "any") return true;
        unsigned val = 0;
        for (int k = 0; k < bits_; ++k) val |= static_cast<unsigned>(x_[f + off_[1 + k]]) << k;
        if (match_ == "error") {
            if (!x_[f + off_.back()]) return true;
            if (parity_ == "none") return false;
            unsigned ones = 0;
            for (int k = 1; k <= bits_ + 1; ++k) ones += x_[f + off_[k]];
            return (ones & 1) != (parity_ == "odd" ? 1u : 0u);
        }
        vals_.push_back(static_cast<uint8_t>(val));
        if (vals_.size() > pat_.size()) vals_.erase(vals_.begin());
        return vals_.size() == pat_.size() && matches(pat_, vals_);
    }

    int ch_, bits_;
    bool inv_;
    std::string parity_, match_;
    std::vector<int64_t> off_;                                      // middle of each bit, from the start edge
    Pattern pat_;
    std::vector<uint8_t> x_, vals_;                                 // the line (0/1) of the frame not finished yet; last bytes
};

class I2c : public Lines {
public:
    explicit I2c(const Json& s)
        : scl_(static_cast<uint8_t>(1 << s["scl"].integer())), sda_(static_cast<uint8_t>(1 << s["sda"].integer())), match_(s["match"].text()),
          rw_(s["rw"].text()), anywhere_(s["where"].text() == "any"), hasAddr_(!s["addr"].null()), addr_(s["addr"].real()) {
        if (match_ == "data") pat_ = parsePattern(s["data"].text());
    }

protected:
    int64_t look(const uint8_t* a, int64_t len, uint8_t prev) override {
        const uint8_t both = scl_ | sda_;
        for (int64_t i = nextChange(a, 0, len, prev, both); i < len; i = nextChange(a, i + 1, len, prev, both)) {
            const uint8_t x = a[i], p = i ? a[i - 1] : prev;
            if (!(x & scl_)) continue;
            const bool up = x & sda_;
            // SDA moving while SCL stays high: start or stop. SCL rising: a bit.
            if (event(p & scl_ ? (up ? 3 : 2) : (up ? 1 : 0))) return i;
        }
        return -1;
    }

private:
    /** 0 and 1: a bit; 2 start; 3 stop. */
    bool event(int e) {
        if (e == 2) {
            on_ = true;
            nbit_ = val_ = 0;
            head_ = -1;
            data_.clear();
            ndata_ = 0;
            return match_ == "start";
        }
        if (e == 3) {
            const bool was = on_;
            on_ = false;
            return was && match_ == "stop";
        }
        if (!on_) return false;
        if (++nbit_ <= 8) {
            val_ = val_ << 1 | e;
            return false;
        }
        const int v = val_;
        const bool first = head_ < 0;
        nbit_ = val_ = 0;
        if (first) {
            head_ = v;
        } else {
            ++ndata_;
            data_.push_back(static_cast<uint8_t>(v));
            if (data_.size() > pat_.size()) data_.erase(data_.begin());
        }
        if ((hasAddr_ && (head_ >> 1) != addr_) || (rw_ != "any" && ((head_ & 1) != 0) != (rw_ == "r"))) return false;
        if (match_ == "address") return first;
        if (match_ == "nack") return e && (first || !(head_ & 1));  // the last byte of a read always ends in NACK: it is not a failure
        if (match_ != "data" || first || ndata_ < static_cast<int64_t>(pat_.size())) return false;
        if (!anywhere_ && ndata_ != static_cast<int64_t>(pat_.size())) return false;
        return matches(pat_, data_);
    }

    uint8_t scl_, sda_;
    std::string match_, rw_;
    bool anywhere_, hasAddr_;
    double addr_;
    Pattern pat_;
    bool on_ = false;
    int nbit_ = 0, val_ = 0, head_ = -1;                            // head_: address byte of this transfer
    std::vector<uint8_t> data_;                                     // the last bytes of it, as many as the pattern
    int64_t ndata_ = 0;
};

/** With chip select, the bytes are counted from its beginning. Without it nobody says where they begin: the pattern is good at any bit. */
class Spi : public Lines {
public:
    explicit Spi(const Json& s)
        : clk_(static_cast<uint8_t>(1 << s["clk"].integer())), cs_(s["cs"].null() ? 0 : static_cast<uint8_t>(1 << s["cs"].integer())),
          ch_(static_cast<int>(s["data_ch"].integer())), csHigh_(s["cs_high"].boolean()) {
        const int64_t mode = s["mode"].integer();
        rising_ = mode == 0 || mode == 3;
        Pattern pat = parsePattern(s["data"].text());
        const bool lsb = s["lsb"].boolean();
        len_ = 8 * static_cast<int>(pat.size());
        words_ = (len_ + 63) / 64;
        for (const int v : pat)
            for (int k = 0; k < 8; ++k) {
                shift(want_, v >= 0 && (v >> (lsb ? k : 7 - k) & 1));
                shift(care_, v >= 0);
            }
        anywhere_ = s["where"].text() == "any" || !cs_;
        on_ = !cs_;
    }

protected:
    int64_t look(const uint8_t* a, int64_t len, uint8_t prev) override {
        const uint8_t watched = clk_ | cs_;
        for (int64_t i = nextChange(a, 0, len, prev, watched); i < len; i = nextChange(a, i + 1, len, prev, watched)) {
            const uint8_t x = a[i], changed = x ^ (i ? a[i - 1] : prev);
            if (changed & cs_) {
                on_ = ((x & cs_) != 0) == csHigh_;
                count_ = 0;
                over_ = false;
            }
            if (on_ && !over_ && (changed & clk_) && ((x & clk_) != 0) == rising_ && bit(x >> ch_ & 1)) return i;
        }
        return -1;
    }

private:
    static constexpr int kWords = 8;                                // 64 bytes

    void shift(uint64_t* r, bool b) const {
        for (int w = words_ - 1; w > 0; --w) r[w] = r[w] << 1 | r[w - 1] >> 63;
        r[0] = r[0] << 1 | (b ? 1 : 0);
    }

    bool bit(bool b) {
        shift(got_, b);
        if (++count_ < len_) return false;
        if (!anywhere_) over_ = true;                               // only the first bytes of the transfer
        else if (cs_ && (count_ - len_) % 8) return false;
        for (int w = 0; w < words_; ++w)
            if ((got_[w] & care_[w]) != want_[w]) return false;
        return true;
    }

    uint8_t clk_, cs_;
    int ch_, len_ = 0, words_ = 0;
    bool csHigh_, rising_, anywhere_, on_, over_ = false;
    int64_t count_ = 0;                                             // bits of this transfer
    uint64_t got_[kWords] = {}, want_[kWords] = {}, care_[kWords] = {};   // newest bit in bit 0 of word 0
};

// ---- settings from outside, with Python's ideas about values

bool truthy(const Json& v) {
    switch (v.type()) {
        case Json::Null: return false;
        case Json::Bool:
        case Json::Int: return v.integer() != 0;
        case Json::Real: return v.real() != 0;
        case Json::Text: return !v.text().empty();
        default: return v.size() > 0;
    }
}

std::string pyStr(const Json& v) {
    if (v.isText()) return v.text();
    if (v.type() == Json::Bool) return v.boolean() ? "True" : "False";
    if (v.type() == Json::Real) {
        char b[40];
        for (int p = 1; p <= 17; ++p) {
            std::snprintf(b, sizeof b, "%.*g", p, v.real());
            if (std::strtod(b, nullptr) == v.real()) break;
        }
        std::string s = b;
        if (s.find_first_of(".en") == std::string::npos) s += ".0";
        return s;
    }
    return v.str();
}

std::string quoted(const std::string& s) {                          // Python's repr
    const char q = s.find('\'') != std::string::npos && s.find('"') == std::string::npos ? '"' : '\'';
    std::string o(1, q);
    for (const char c : s) {
        if (c == '\\' || c == q) o += '\\', o += c;
        else if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r";
        else if (c == '\t') o += "\\t";
        else o += c;
    }
    return o + q;
}

/** int() of a text. */
int64_t parseInt(const std::string& text, int base) {
    const std::string s = strip(text);
    size_t i = 0;
    const bool minus = i < s.size() && s[i] == '-';
    if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
    bool prefix = false;
    if (base == 16 && i + 1 < s.size() && s[i] == '0' && (s[i + 1] | 32) == 'x') i += 2, prefix = true;
    int64_t v = 0;
    bool digit = false, good = true;
    for (; i < s.size() && good; ++i) {
        if (s[i] == '_' && (digit || prefix) && i + 1 < s.size() && s[i + 1] != '_') continue;
        const int d = hexDigit(s[i]);
        good = d >= 0 && d < base;
        if (good) v = std::min<int64_t>(v * base + d, 1'000'000'000'000LL), digit = true;
    }
    if (!good || !digit) bad("invalid literal for int() with base " + std::to_string(base) + ": " + quoted(text));
    return minus ? -v : v;
}

int64_t toInt(const Json& v) {
    if (v.isText()) return parseInt(v.text(), 10);
    if (v.type() == Json::Real) return static_cast<int64_t>(std::max(-1e15, std::min(1e15, v.real())));
    if (v.type() != Json::Int && v.type() != Json::Bool) bad("That is not a number.");
    return v.integer();
}

double toFloat(const Json& v) {
    if (v.isText()) {
        const std::string s = strip(v.text());
        char* end = nullptr;
        const double d = std::strtod(s.c_str(), &end);
        if (s.empty() || *end || s.find_first_of("xX") != std::string::npos) bad("could not convert string to float: " + quoted(v.text()));
        return d;
    }
    if (v.type() != Json::Int && v.type() != Json::Bool && v.type() != Json::Real) bad("That is not a number.");
    return v.type() == Json::Bool ? static_cast<double>(v.integer()) : v.real();
}

struct Settings {
    const Json& s;
    int channels;

    /** Null if not needed and not given. */
    Json ch(const char* k, const char* what, bool need = true) const {
        const Json& v = s[k];
        if (v.null() || (v.isText() && v.text().empty())) {
            if (need) bad(std::string("Choose the channel for ") + what + ".");
            return Json();
        }
        const int64_t i = toInt(v);
        if (i < 0 || i >= channels) bad("There is no channel " + pyStr(v) + ".");
        return Json(i);
    }
    std::string one(const char* k, std::initializer_list<const char*> options, const char* def) const {
        const Json& v = s[k];
        if (v.null()) return def;
        std::string all;
        for (const char* o : options) {
            if (v.isText() && v.text() == o) return o;
            all += all.empty() ? "" : ", ";
            all += o;
        }
        bad(std::string(k) + " must be one of: " + all + ".");
    }
    int64_t oneNumber(const char* k, std::initializer_list<int> options, int def) const {
        const Json& v = s[k];
        if (v.null()) return def;
        std::string all;
        for (const int o : options) {
            if ((v.isNumber() && v.real() == o) || (v.type() == Json::Bool && v.integer() == o)) return o;
            all += all.empty() ? "" : ", ";
            all += std::to_string(o);
        }
        bad(std::string(k) + " must be one of: " + all + ".");
    }
    std::string data() const {
        const Json& v = s["data"];
        parsePattern(truthy(v) ? pyStr(v) : std::string());
        return strip(pyStr(v));
    }
};

void different(std::initializer_list<Json> lines) {
    std::vector<int64_t> used;
    for (const Json& l : lines) {
        if (l.null()) continue;
        if (std::find(used.begin(), used.end(), l.integer()) != used.end()) bad("Each line needs a different channel.");
        used.push_back(l.integer());
    }
}

std::string number(const char* format, double v) {
    char b[48];
    std::snprintf(b, sizeof b, format, v);
    return b;
}

std::string duration(double t) {
    static const struct { double u; const char* n; } units[] = {{1, "s"}, {1e-3, "ms"}, {1e-6, "µs"}, {1e-9, "ns"}};
    int i = 0;
    while (i < 3 && t < units[i].u * 0.9999999) ++i;
    return number("%.6g", t / units[i].u) + " " + units[i].n;
}

}  // namespace

std::unique_ptr<Trigger> makeProtocolTrigger(const Json& spec, int64_t rate) {
    const std::string type = spec["type"].text("");
    if (type == "pulse") return std::make_unique<Pulse>(spec, rate);
    if (type == "uart") return std::make_unique<Uart>(spec, rate);
    if (type == "i2c") return std::make_unique<I2c>(spec);
    if (type == "spi") return std::make_unique<Spi>(spec);
    bad("Unknown trigger.");
}

Json cleanTrigger(const Json& spec, int channels) {
    const Settings s{spec, channels};
    const std::string t = spec["type"].text("");
    Json o = Json::object();
    o.set("type", t);
    if (t == "pulse") {
        o.set("ch", s.ch("ch", "the pulse"));
        o.set("level", s.one("level", {"1", "0", "e"}, "1"));
        const std::string op = s.one("op", {"shorter", "longer", "between", "outside"}, "shorter");
        o.set("op", op);
        const double lo = truthy(spec["min"]) ? toFloat(spec["min"]) : 0, hi = truthy(spec["max"]) ? toFloat(spec["max"]) : 0;
        o.set("min", lo).set("max", hi);
        for (const double w : {lo, hi})
            if (!(w >= 0 && w < 1e5)) bad("That width is not valid.");
        if ((op != "shorter" && lo == 0) || (op != "longer" && hi == 0)) bad("Write the width of the pulse (500 ns, 20 us, 3 ms).");
        if ((op == "between" || op == "outside") && lo > hi) bad("The first width must be the shorter one.");
        return o;
    }
    if (t == "uart") {
        o.set("ch", s.ch("ch", "the UART line"));
        const int64_t baud = truthy(spec["baud"]) ? toInt(spec["baud"]) : 115200;
        o.set("baud", baud);
        o.set("bits", s.oneNumber("bits", {5, 6, 7, 8}, 8));
        o.set("parity", s.one("parity", {"none", "even", "odd"}, "none"));
        o.set("invert", truthy(spec["invert"]));
        const std::string match = s.one("match", {"data", "any", "error"}, "data");
        o.set("match", match).set("data", "");
        if (baud < 10 || baud > 12'000'000) bad("That baud rate is not valid.");
        if (match == "data") o.set("data", s.data());
        return o;
    }
    if (t == "i2c") {
        Json addr = spec["addr"];
        if (addr.isText()) addr = strip(addr.text()).empty() ? Json() : Json(parseInt(addr.text(), 16));
        const Json scl = s.ch("scl", "SCL"), sda = s.ch("sda", "SDA");
        o.set("scl", scl).set("sda", sda);
        const std::string match = s.one("match", {"nack", "address", "data", "start", "stop"}, "nack");
        o.set("match", match).set("addr", addr);
        o.set("rw", s.one("rw", {"any", "r", "w"}, "any"));
        o.set("where", s.one("where", {"start", "any"}, "start")).set("data", "");
        different({scl, sda});
        if (!addr.null()) {
            const double a = toFloat(addr);
            if (!(a >= 0 && a <= 127)) bad("The address has 7 bits: from 00 to 7F, without the read/write bit.");
        }
        if (match == "data") o.set("data", s.data());
        return o;
    }
    if (t == "spi") {
        const Json clk = s.ch("clk", "the clock"), data = s.ch("data_ch", "the data (MOSI or MISO)"), cs = s.ch("cs", "chip select", false);
        o.set("clk", clk).set("data_ch", data).set("cs", cs).set("cs_high", truthy(spec["cs_high"]));
        o.set("mode", s.oneNumber("mode", {0, 1, 2, 3}, 0));
        o.set("lsb", truthy(spec["lsb"]));
        o.set("where", s.one("where", {"start", "any"}, "start"));
        o.set("data", s.data());
        different({clk, data, cs});
        return o;
    }
    bad("Unknown trigger.");
}

std::string checkTriggerRate(const Json& spec, int64_t rate) {
    const std::string type = spec["type"].text("");
    if (type == "uart" && rate < 3 * spec["baud"].integer())
        return "To find " + std::to_string(spec["baud"].integer()) + " baud the sample rate must be at least " +
               number("%g", 3.0 * static_cast<double>(spec["baud"].integer()) / 1e6) + " MS/s.";
    if (type == "pulse") {
        const std::string op = spec["op"].text("");
        const double lo = op != "shorter" ? spec["min"].real() : 0, hi = op != "longer" ? spec["max"].real() : 0;
        const double w = lo && hi ? std::min(lo, hi) : lo ? lo : hi;
        if (w * static_cast<double>(rate) < 1) return "At this sample rate a sample is longer than that pulse. Choose a higher rate.";
    }
    return "";
}

std::string describeTrigger(const Json& s, const std::vector<std::string>& names) {
    const std::string type = s["type"].text(""), match = s["match"].text(""), data = s["data"].text("");
    const auto name = [&](const char* k) {
        const int64_t i = s[k].integer();
        return i >= 0 && i < static_cast<int64_t>(names.size()) ? names[i] : "D" + std::to_string(i);
    };
    if (type == "pulse") {
        const std::string op = s["op"].text(""), level = s["level"].text("");
        const std::string w = op == "shorter" ? duration(s["max"].real()) : op == "longer" ? duration(s["min"].real())
                              : duration(s["min"].real()) + " and " + duration(s["max"].real());
        const char* what = level == "1" ? "high pulse" : level == "0" ? "low pulse" : "pulse";
        const char* than = op == "shorter" ? "shorter than" : op == "longer" ? "longer than" : op.c_str();
        return name("ch") + ": " + what + " " + than + " " + w;
    }
    if (type == "uart")
        return "UART " + name("ch") + " at " + std::to_string(s["baud"].integer()) + ": " +
               (match == "any" ? "any byte" : match == "error" ? "framing or parity error" : data);
    if (type == "i2c") {
        std::string who;
        if (!s["addr"].null()) {
            char b[24];
            std::snprintf(b, sizeof b, " 0x%02X", static_cast<unsigned>(s["addr"].integer()));
            who = b;
        }
        const std::string rw = s["rw"].text("");
        who += rw == "r" ? " read" : rw == "w" ? " write" : "";
        std::string what = match;                                   // "start" and "stop" say themselves
        if (match == "nack") what = "NACK" + (who.empty() ? who : " from" + who);
        else if (match == "address") what = "address" + (who.empty() ? std::string(" (any)") : who);
        else if (match == "data") what = data + (who.empty() ? who : " in" + who);
        return "I²C: " + what;
    }
    if (type == "spi")
        return "SPI " + name("data_ch") + ": " + data + (!s["cs"].null() && s["where"].text("") == "start" ? " at the start of the transfer" : "");
    return "";
}

}  // namespace la
