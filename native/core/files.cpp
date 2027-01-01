// Reading and writing captures: sigrok sessions (.sr), VCD, CSV and raw samples. From weblogic/files.py.
// The files are untrusted and may be bigger than the memory: everything is streamed and every number from them is checked.
#include "files.h"

#include <locale.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#include <algorithm>
#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <new>
#include <numeric>
#include <stdexcept>
#include <unordered_map>

#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "miniz.h"

namespace la {
namespace {

constexpr int64_t STEP = 1 << 22;                  // samples per member of a .sr
constexpr int64_t MOST = int64_t(1) << 36;         // bytes of samples
constexpr size_t CHUNK = 1 << 18;                  // samples per write when loading
constexpr size_t LINE = 1 << 20;                   // longest line or token of a text file
const char* const SETUP = "web-logic.json";        // extra member of our .sr files: names, colours, decoders... Other programs ignore it

[[noreturn]] void fail(const std::string& text) { throw std::runtime_error(text); }

/** Numbers are read and written with a point, whatever the language of the device. */
struct CLocale {
    locale_t old;
    CLocale() {
        static const locale_t c = newlocale(LC_ALL_MASK, "C", static_cast<locale_t>(0));
        old = uselocale(c);
    }
    ~CLocale() { uselocale(old); }
};

struct File {
    FILE* f;
    File(const std::string& path, const char* mode) : f(std::fopen(path.c_str(), mode)) {
        if (!f) fail(std::string(*mode == 'r' ? "cannot read the file: " : "cannot write the file: ") + std::strerror(errno));
    }
    ~File() { if (f) std::fclose(f); }
    File(const File&) = delete;
    void write(const void* p, size_t n) { if (n && std::fwrite(p, 1, n, f) != n) fail("cannot write the file: disk full?"); }
    void print(const std::string& s) { write(s.data(), s.size()); }
    void done() {
        bool bad = std::ferror(f);
        bad |= std::fclose(f) != 0;
        f = nullptr;
        if (bad) fail("cannot write the file: disk full?");
    }
    void check() const { if (std::ferror(f)) fail("cannot read the file"); }
};

// ---------------------------------------------------------------- text
bool asciiSpace(int c) { return c == ' ' || (c >= 9 && c <= 13) || (c >= 28 && c <= 31); }

/** Bytes of the UTF-8 character at s[i], or 0 if it is not a valid one. */
int utf8Length(const std::string& s, size_t i, uint32_t& code) {
    const unsigned char c = s[i];
    const int n = c < 0x80 ? 1 : c >= 0xc2 && c < 0xe0 ? 2 : c >= 0xe0 && c < 0xf0 ? 3 : c >= 0xf0 && c < 0xf5 ? 4 : 0;
    if (!n || i + n > s.size()) return 0;
    code = n == 1 ? c : c & (0x7f >> n);
    for (int k = 1; k < n; ++k) {
        const unsigned char x = s[i + k];
        if ((x & 0xc0) != 0x80) return 0;
        code = code << 6 | (x & 0x3f);
    }
    if ((n == 3 && (code < 0x800 || (code >= 0xd800 && code < 0xe000))) || (n == 4 && (code < 0x10000 || code > 0x10ffff))) return 0;
    return n;
}

/** What str.isspace() of Python says. */
bool space(uint32_t c) {
    return (c < 128 && asciiSpace(static_cast<int>(c))) || c == 0x85 || c == 0xa0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 ||
           c == 0x202f || c == 0x205f || c == 0x3000;
}

std::string strip(const std::string& s) {
    size_t first = std::string::npos, end = 0;
    for (size_t i = 0; i < s.size();) {
        uint32_t c = 0xfffd;
        const int n = std::max(1, utf8Length(s, i, c));
        if (!space(c)) {
            if (first == std::string::npos) first = i;
            end = i + n;
        }
        i += n;
    }
    return first == std::string::npos ? std::string() : s.substr(first, end - first);
}

/** Bytes that are not UTF-8 become U+FFFD; ok says if there were none. */
std::string utf8(const std::string& s, bool* ok = nullptr) {
    std::string o;
    for (size_t i = 0; i < s.size();) {
        uint32_t c;
        const int n = utf8Length(s, i, c);
        if (n) o.append(s, i, n);
        else { o += "\xef\xbf\xbd"; if (ok) *ok = false; }
        i += std::max(1, n);
    }
    return o;
}

std::vector<std::string> words(const std::string& s) {
    std::vector<std::string> out;
    for (size_t i = 0; i < s.size();) {
        while (i < s.size() && asciiSpace(static_cast<unsigned char>(s[i]))) ++i;
        const size_t a = i;
        while (i < s.size() && !asciiSpace(static_cast<unsigned char>(s[i]))) ++i;
        if (i > a) out.push_back(s.substr(a, i - a));
    }
    return out;
}

bool digit(char c) { return c >= '0' && c <= '9'; }

/** The whole text as an integer, with an optional sign. */
bool integer(const std::string& s, int64_t& v) {
    size_t i = !s.empty() && (s[0] == '-' || s[0] == '+');
    if (i >= s.size()) return false;
    for (v = 0; i < s.size(); ++i) {
        if (!digit(s[i]) || v > (INT64_MAX - 9) / 10) return false;
        v = v * 10 + (s[i] - '0');
    }
    if (s[0] == '-') v = -v;
    return true;
}

/** The whole text as a number, as float() of Python (no hexadecimal). */
bool number(const std::string& field, double& v) {
    const std::string s = strip(field);
    if (s.empty() || s.find_first_of("xX(") != std::string::npos) return false;
    char* end = nullptr;
    v = std::strtod(s.c_str(), &end);
    return end == s.c_str() + s.size();
}

/** A line with any of the three ends of line. False at the end of the file. */
bool readLine(File& in, std::string& line) {
    line.clear();
    int c = getc_unlocked(in.f);
    if (c == EOF) { in.check(); return false; }
    for (; c != EOF && c != '\n'; c = getc_unlocked(in.f)) {
        if (c == '\r') {
            const int d = getc_unlocked(in.f);
            if (d != '\n' && d != EOF) std::ungetc(d, in.f);
            break;
        }
        if (line.size() >= LINE) fail("a line of the file is too long");
        line += static_cast<char>(c);
    }
    return true;
}

// ---------------------------------------------------------------- reading
int64_t parseRate(const std::string& s) {
    const auto bad = [&] { fail("not a sample rate: '" + utf8(s.substr(0, 100)) + "'"); };
    size_t i = 0;
    const auto skip = [&] { while (i < s.size() && asciiSpace(static_cast<unsigned char>(s[i]))) ++i; };
    skip();
    const size_t a = i;
    while (i < s.size() && (digit(s[i]) || s[i] == '.')) ++i;
    double v = 0;
    if (i == a || !number(s.substr(a, i - a), v)) bad();
    skip();
    if (i < s.size() && s[i] && std::strchr("kKmMG", s[i])) {
        v *= (s[i] | 32) == 'k' ? 1e3 : (s[i] | 32) == 'm' ? 1e6 : 1e9;
        ++i;
    }
    skip();
    if (s.compare(i, 2, "Hz") == 0) i += 2;
    skip();
    if (i != s.size() || !(v < 9e18)) bad();
    return static_cast<int64_t>(std::nearbyint(v));
}

/** The rate of the options; 0 = none was said. */
int64_t optionRate(const Json& v) {
    if (v.isText()) return v.text().empty() ? 0 : parseRate(v.text());
    const double r = v.real();
    if (!(r >= 0 && r < 9e18)) fail("not a sample rate");
    return static_cast<int64_t>(std::nearbyint(r));
}

int unitOf(int64_t channels) {
    if (channels > 32) fail(std::to_string(channels) + " channels: the most that can be shown is 32");
    return channels <= 8 ? 1 : channels <= 16 ? 2 : 4;
}

/** Room for `total` samples, checked before anything is written: a small file can ask for an enormous capture. */
void begin(Capture& cap, int unit, int64_t rate, int64_t total, const char* tooLong = "the file has too many samples") {
    total = std::max<int64_t>(1, total);
    if (total > MOST / unit) fail(tooLong);
    struct statvfs v;
    if (statvfs(cap.folder().c_str(), &v) == 0 && static_cast<uint64_t>(total) * unit / v.f_frsize > v.f_bavail)
        fail("not enough free space: the capture needs " + std::to_string((total * unit >> 20) + 1) + " MB");
    if (!cap.begin(unit, rate, total)) fail("cannot write the capture");
}

void put(Capture& cap, const void* samples, int64_t n) {
    cap.write(samples, n);                                          // false also when the capture is complete
    if (cap.writeError()) fail("cannot write the capture: disk full?");
}

/** Writes a signal given as (time, value) changes. */
class Runs {
public:
    Runs(Capture& cap, int64_t total) : cap_(cap), unit_(cap.unit()), total_(total), buf_(CHUNK * unit_) {}
    uint32_t v = 0;
    void until(int64_t t) {
        t = std::min(t, total_);                                    // nothing fits after the end
        while (t > t_) {
            const size_t k = static_cast<size_t>(std::min<int64_t>(t - t_, CHUNK - used_));
            uint8_t* p = buf_.data() + used_ * unit_;
            if (unit_ == 1) std::memset(p, static_cast<int>(v), k);
            else for (size_t i = 0; i < k; ++i) std::memcpy(p + i * unit_, &v, unit_);      // little endian
            used_ += k;
            t_ += k;
            if (used_ == CHUNK) flush();
        }
    }
    void flush() { if (used_) put(cap_, buf_.data(), used_); used_ = 0; }

private:
    Capture& cap_;
    const int unit_;
    const int64_t total_;
    std::vector<uint8_t> buf_;
    size_t used_ = 0;
    int64_t t_ = 0;
};

Json result(const std::vector<std::string>& names, Json setup = Json()) {
    Json n = Json::array();
    for (const auto& x : names) n.push(x);
    Json r = Json::object();
    r.set("names", std::move(n));
    r.set("setup", std::move(setup));
    return r;
}

std::vector<std::string> numbered(int n) {
    std::vector<std::string> names;
    for (int i = 0; i < n; ++i) names.push_back("D" + std::to_string(i));
    return names;
}

struct ZipIn {
    mz_zip_archive z{};
    bool open = false;
    ~ZipIn() { if (open) mz_zip_reader_end(&z); }
};

[[noreturn]] void notSession(const std::string& why) { fail("not a sigrok session file (" + why + ")"); }

/** Extracts a member by pieces of at most buf.size() bytes, and checks its size and CRC. */
template <class F> void extract(ZipIn& zip, mz_uint index, uint64_t size, std::vector<uint8_t>& buf, F f) {
    std::unique_ptr<mz_zip_reader_extract_iter_state, decltype(&mz_zip_reader_extract_iter_free)> it(mz_zip_reader_extract_iter_new(&zip.z, index, 0),
                                                                                                    &mz_zip_reader_extract_iter_free);
    if (!it) notSession(mz_zip_get_error_string(mz_zip_get_last_error(&zip.z)));
    uint64_t got = 0;
    while (const size_t n = mz_zip_reader_extract_iter_read(it.get(), buf.data(), buf.size())) {
        got += n;
        if (got > size) notSession("a member is longer than it says");
        f(buf.data(), n);
    }
    if (!mz_zip_reader_extract_iter_free(it.release()) || got != size) notSession("a member is damaged or cut short");
}

std::string member(ZipIn& zip, const std::pair<mz_uint, uint64_t>& m, size_t most) {
    if (m.second > most) notSession("a member is too big");
    std::string s;
    std::vector<uint8_t> buf(1 << 16);
    extract(zip, m.first, m.second, buf, [&](const uint8_t* p, size_t n) { s.append(reinterpret_cast<const char*>(p), n); });
    return s;
}

/** The keys of the first section whose name starts with "device", read as configparser does. */
std::map<std::string, std::string> deviceSection(const std::string& text) {
    std::vector<std::pair<std::string, std::map<std::string, std::string>>> sections;
    int current = -2;                                               // -2 = before any section, -1 = [DEFAULT]
    for (size_t a = 0; a < text.size();) {
        const size_t e = std::min(text.find_first_of("\r\n", a), text.size());
        const std::string line = strip(text.substr(a, e - a));      // old files indent some of the keys
        a = e + 1;
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        const size_t close = line.rfind(']');
        if (line[0] == '[' && close != std::string::npos && close > 1) {
            const std::string name = line.substr(1, close - 1);
            current = -1;
            if (name != "DEFAULT") {
                for (current = 0; current < static_cast<int>(sections.size()) && sections[current].first != name; ++current) {}
                if (current == static_cast<int>(sections.size())) {
                    if (current >= 100) notSession("too many sections");
                    sections.push_back({name, {}});
                }
            }
            continue;
        }
        const size_t eq = line.find_first_of("=:");
        if (current == -2 || eq == std::string::npos || eq == 0) notSession("the metadata cannot be understood");
        if (current < 0) continue;
        std::string key = strip(line.substr(0, eq));
        for (char& c : key) if (c >= 'A' && c <= 'Z') c += 32;
        sections[current].second[key] = strip(line.substr(eq + 1));
    }
    for (auto& s : sections) if (s.first.compare(0, 6, "device") == 0) return std::move(s.second);
    notSession("no device section");
}

Json loadSr(const std::string& path, Capture& cap) {
    ZipIn zip;
    if (!mz_zip_reader_init_file(&zip.z, path.c_str(), 0)) notSession(mz_zip_get_error_string(mz_zip_get_last_error(&zip.z)));
    zip.open = true;
    std::map<std::string, std::pair<mz_uint, uint64_t>> members;    // name -> index, size; the last one of a name wins
    for (mz_uint i = 0, n = mz_zip_reader_get_num_files(&zip.z); i < n; ++i) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&zip.z, i, &st)) notSession("damaged directory");
        members[st.m_filename] = {i, st.m_uncomp_size};
    }
    const auto meta = members.find("metadata");
    if (meta == members.end()) notSession("there is no metadata");
    bool ok = true;
    std::string text = member(zip, meta->second, 1 << 20);
    utf8(text, &ok);
    if (!ok || text.find('\0') != std::string::npos) notSession("the metadata is not text");
    auto dev = deviceSection(text);

    const std::string base = dev["capturefile"];
    if (base.empty()) fail("this session has no logic channels (analog data is not supported)");
    const auto value = [&](const char* key, int64_t def) {
        const auto k = dev.find(key);
        int64_t v = def;
        if (k != dev.end() && !integer(k->second, v)) notSession(std::string("bad ") + key);
        return v;
    };
    const int64_t unit = value("unitsize", 1);
    if (unit < 1 || unit > 64) notSession("bad unitsize");
    std::map<int64_t, std::string> probes;
    for (const auto& kv : dev) {
        const std::string& k = kv.first;
        if (k.size() <= 5 || k.compare(0, 5, "probe") != 0 || !std::all_of(k.begin() + 5, k.end(), digit)) continue;
        int64_t i;
        if (!integer(k.substr(5), i)) notSession("bad probe number");
        probes[i] = kv.second;
    }
    int64_t n = value("total probes", 0);
    if (!n) n = 1;
    if (!probes.empty()) n = std::max(n, probes.rbegin()->first);
    const int keep = unitOf(n);

    // The samples are in `base`, or in `base-1`, `base-2`...
    std::vector<std::pair<std::string, std::pair<mz_uint, uint64_t>>> parts;     // number without leading zeros
    uint64_t bytes = 0;
    for (const auto& m : members) {
        const std::string& name = m.first;
        if (name.compare(0, base.size(), base) != 0) continue;
        std::string num = name.substr(base.size());
        if (!num.empty()) {
            if (num.size() < 2 || num[0] != '-' || !std::all_of(num.begin() + 1, num.end(), digit)) continue;
            num.erase(0, std::min(num.find_first_not_of('0', 1), num.size()));
        }
        if (m.second.second > static_cast<uint64_t>(MOST) * 2) fail("the file has too many samples");
        bytes += m.second.second;
        if (bytes > static_cast<uint64_t>(MOST) * 64) fail("the file has too many samples");
        parts.push_back({num, m.second});
    }
    std::stable_sort(parts.begin(), parts.end(), [](const auto& a, const auto& b) {
        return a.first.size() != b.first.size() ? a.first.size() < b.first.size() : a.first < b.first;
    });
    const int64_t total = static_cast<int64_t>(bytes / unit);
    const auto rate = dev.find("samplerate");
    begin(cap, keep, parseRate(rate == dev.end() ? "0" : rate->second), total);

    std::vector<uint8_t> buf(CHUNK * unit), converted(CHUNK * keep);
    size_t rest = 0;                                                // bytes of a sample cut between two pieces
    std::vector<uint8_t> joined(CHUNK * unit + unit);
    for (const auto& p : parts) {
        extract(zip, p.second.first, p.second.second, buf, [&](const uint8_t* data, size_t len) {
            std::memcpy(joined.data() + rest, data, len);
            const size_t have = rest + len, count = have / unit;
            const uint8_t* samples = joined.data();
            if (unit != keep) {
                std::fill(converted.begin(), converted.end(), 0);
                for (size_t i = 0; i < count; ++i) std::memcpy(&converted[i * keep], samples + i * unit, std::min<int64_t>(unit, keep));
                samples = converted.data();
            }
            put(cap, samples, count);
            rest = have - count * unit;
            std::memmove(joined.data(), joined.data() + count * unit, rest);
        });
    }

    Json setup;
    const auto s = members.find(SETUP);
    if (s != members.end()) {
        const std::string t = member(zip, s->second, 1 << 20);
        try { setup = Json::parse(t); } catch (const std::runtime_error&) { notSession("the settings in it are damaged"); }
    }
    std::vector<std::string> names = numbered(static_cast<int>(n));
    Json used = Json::array();
    for (int i = 0; i < n; ++i) {
        const auto k = probes.find(i + 1);
        if (k == probes.end()) continue;
        names[i] = k->second;
        used.push(i);
    }
    Json r = result(names, std::move(setup));
    r.set("used", std::move(used));
    return r;
}

Json loadRaw(const std::string& path, Capture& cap, const Json& opts) {
    const Json& c = opts["channels"];
    int64_t n = c.integer();
    if (c.isText() && !c.text().empty() && !integer(strip(c.text()), n)) fail("not a number of channels");
    else if (c.null() || (c.isText() && c.text().empty()) || (c.isNumber() && n == 0)) n = 8;
    if (n < 0) fail("not a number of channels");
    const int unit = unitOf(n);
    const int64_t rate = optionRate(opts["rate"]);
    if (!rate) fail("say the sample rate of the file");
    File in(path, "rb");
    struct stat st;
    if (fstat(fileno(in.f), &st) != 0 || !S_ISREG(st.st_mode)) fail("cannot read the file");
    const int64_t total = st.st_size / unit;
    begin(cap, unit, rate, total);
    std::vector<uint8_t> buf(CHUNK * unit);
    for (int64_t done = 0; done < total;) {
        const size_t k = std::fread(buf.data(), unit, std::min<int64_t>(CHUNK, total - done), in.f);
        if (!k) break;
        put(cap, buf.data(), k);
        done += k;
    }
    in.check();
    return result(numbered(static_cast<int>(n)));
}

/** The next word; false at the end. */
bool token(File& in, std::string& t) {
    t.clear();
    int c = getc_unlocked(in.f);
    while (c != EOF && asciiSpace(c)) c = getc_unlocked(in.f);
    for (; c != EOF && !asciiSpace(c); c = getc_unlocked(in.f)) {
        if (t.size() >= LINE) fail("a word of the VCD file is too long");
        t += static_cast<char>(c);
    }
    if (t.empty()) in.check();
    return !t.empty();
}

Json loadVcd(const std::string& path, Capture& cap) {
    File in(path, "rb");
    // the header: everything before $enddefinitions
    const std::string mark = "$enddefinitions";
    std::string head;
    size_t cut = std::string::npos;
    std::vector<char> chunk(1 << 16);
    const auto more = [&] {
        const size_t n = std::fread(chunk.data(), 1, chunk.size(), in.f);
        head.append(chunk.data(), n);
        return n > 0;
    };
    while (cut == std::string::npos) {
        const size_t from = head.size() > mark.size() ? head.size() - mark.size() : 0;
        if (head.size() > (16u << 20) || !more()) fail("not a VCD file");
        cut = head.find(mark, from);
    }
    size_t body = cut + mark.size();
    while (head.find("$end", body) == std::string::npos && head.size() - body < (1u << 16) && more()) {}
    in.check();
    const size_t end = head.find("$end", body);
    if (end != std::string::npos) body = end + 4;
    const std::string top = head.substr(0, cut);

    std::unordered_map<std::string, std::vector<int>> ids;
    std::vector<std::string> names;
    int64_t channels = 0;
    double scale = 1e-9;
    for (size_t i = top.find('$'); i != std::string::npos; i = top.find('$', i)) {
        size_t j = i + 1;
        const auto wordChar = [](unsigned char c) { return c >= 128 || c == '_' || (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z'); };
        while (j < top.size() && wordChar(top[j])) ++j;
        if (j == i + 1 || j >= top.size() || !asciiSpace(static_cast<unsigned char>(top[j]))) { ++i; continue; }
        const size_t e = top.find("$end", j + 1);
        if (e == std::string::npos) break;
        const std::string key = top.substr(i + 1, j - i - 1);
        const std::vector<std::string> v = words(top.substr(j, e - j));
        i = e + 4;
        if (key == "timescale") {
            std::string t;
            for (const auto& x : v) t += x;
            size_t d = 0;
            while (d < t.size() && digit(t[d])) ++d;
            size_t u = d;
            while (u < t.size() && asciiSpace(static_cast<unsigned char>(t[u]))) ++u;
            const std::string unit = t.substr(u);
            const double s = unit == "s" ? 1 : unit == "ms" ? 1e-3 : unit == "us" ? 1e-6 : unit == "ns" ? 1e-9 : unit == "ps" ? 1e-12 : unit == "fs" ? 1e-15 : 0;
            int64_t n = 0;
            if (!s || !integer(t.substr(0, d), n) || n <= 0) fail("unknown time scale");
            scale = n * s;
        } else if (key == "var" && v.size() >= 4) {
            int64_t width = 0;
            if (!integer(v[1], width) || width > (int64_t(1) << 32)) fail("the VCD file has a signal with a bad width");
            std::vector<int>& bits = ids[v[2]];
            if (v[0] == "real" || !bits.empty()) continue;
            for (int64_t b = 0; b < std::min<int64_t>(width, 33) && names.size() < 33; ++b) {      // more than 32 is refused below
                bits.push_back(static_cast<int>(names.size()));
                names.push_back(utf8(width == 1 ? v[3] : v[3] + "[" + std::to_string(width - 1 - b) + "]"));
            }
            channels = std::min<int64_t>(channels + std::max<int64_t>(0, width), int64_t(1) << 40);
        }
    }
    if (names.empty()) fail("the VCD file has no signals");
    const int unit = unitOf(channels);

    // first pass: the times, for the coarsest sampling that keeps every change exact
    const off_t offset = static_cast<off_t>(body);
    if (fseeko(in.f, offset, SEEK_SET) != 0) fail("cannot read the file");
    std::string t;
    int64_t base = 0, last = 0, step = 0;
    bool timed = false;
    while (token(in, t)) {
        if (t[0] != '#' || t.size() < 2 || !std::all_of(t.begin() + 1, t.end(), digit)) continue;
        int64_t v = 0;
        if (!integer(t.substr(1), v)) fail("the VCD file has a time that is too big");
        if (!timed) base = v;
        else step = std::gcd(step, v - last);
        last = v;
        timed = true;
    }
    step = std::max<int64_t>(1, step);
    const double rate = std::nearbyint(1 / (scale * step));
    if (last < base) fail("the times of the VCD file go backwards");
    const int64_t total = (last - base) / step + 1;
    const char* tooLong = "the VCD file covers too long a time at its resolution";
    if (total > MOST / unit || total <= 0) fail(tooLong);
    if (!(rate < 9e18)) fail("unknown time scale");
    begin(cap, unit, std::max<int64_t>(1, static_cast<int64_t>(rate)), total, tooLong);

    // second pass: the changes
    Runs r(cap, total);
    uint32_t v = 0;
    const auto set = [&](int bit, bool on) { v = on ? v | 1u << bit : v & ~(1u << bit); };
    if (fseeko(in.f, offset, SEEK_SET) != 0) fail("cannot read the file");
    std::string id;
    while (token(in, t)) {
        const char c = t[0];
        if (c == '#') {
            int64_t at = 0;
            if (!integer(t.substr(1), at)) fail("the VCD file has a time that is not a number");
            r.until(at < base ? 0 : (at - base) / step);
        } else if (std::strchr("01xXzZ", c) && c) {
            const auto k = ids.find(t.substr(1));
            if (k != ids.end()) for (int b : k->second) { set(b, c == '1'); r.v = v; }
        } else if (c == 'b' || c == 'B') {
            if (!token(in, id)) break;
            const auto k = ids.find(id);
            if (k != ids.end()) {
                const std::vector<int>& bits = k->second;
                const size_t len = t.size() - 1, pad = bits.size() > len ? bits.size() - len : 0;
                for (size_t n = 0; n < bits.size(); ++n) set(bits[n], n >= pad && t[1 + n - pad] == '1');
            }
            r.v = v;
        } else if (c == 'r' || c == 'R') {
            if (!token(in, id)) break;
        }
    }
    r.until(total);
    r.flush();
    return result(names);
}

/** Columns of 0 and 1. A first column with increasing times sets the rate; otherwise each line is a sample. */
Json loadCsv(const std::string& path, Capture& cap, const Json& opts) {
    File in(path, "rb");
    std::string raw, line;
    const auto next = [&](int64_t& at) {                            // the next line with something in it
        while (readLine(in, raw)) {
            ++at;
            line = strip(raw);
            if (!line.empty() && line[0] != ';' && line[0] != '#') return true;
        }
        return false;
    };
    const auto rewind = [&] { std::clearerr(in.f); if (fseeko(in.f, 0, SEEK_SET) != 0) fail("cannot read the file"); };

    // first pass: the separator is the one that the last line has more of
    std::string lastLine;
    int64_t at = 0;
    while (next(at)) lastLine = line;
    if (lastLine.empty()) fail("empty file");
    char sep = ',';
    for (const char c : {';', '\t'}) if (std::count(lastLine.begin(), lastLine.end(), c) > std::count(lastLine.begin(), lastLine.end(), sep)) sep = c;

    std::vector<std::string> fields;
    const auto split = [&](const std::string& s) {
        fields.clear();
        for (size_t a = 0;;) {
            const size_t e = s.find(sep, a);
            fields.push_back(s.substr(a, e == std::string::npos ? e : e - a));
            if (e == std::string::npos) return;
            if (fields.size() > 100) fail(std::to_string(1 + std::count(s.begin(), s.end(), sep)) + " channels: the most that can be shown is 32");
            a = e + 1;
        }
    };

    std::vector<std::string> names;
    bool header = false;
    std::vector<double> row;
    size_t cols = 0;
    // calls f with the numbers of each line after the header
    const auto rows = [&](auto f) {
        rewind();
        int64_t n = 0;
        bool first = true;
        while (next(n)) {
            if (first) {
                first = false;
                if (header) continue;
            }
            const size_t hash = line.find('#');                     // np.loadtxt takes the rest of the line as a comment
            if (hash != std::string::npos) line = strip(line.substr(0, hash));
            if (line.empty()) continue;
            split(line);
            const std::string where = " (line " + std::to_string(n) + ")";
            if (!cols) {
                cols = fields.size();
                if (cols > 33) unitOf(static_cast<int64_t>(cols));
            }
            if (fields.size() != cols) fail("the CSV file has something other than numbers (the number of columns changes" + where + ")");
            row.resize(cols);
            for (size_t i = 0; i < cols; ++i)
                if (!number(fields[i], row[i])) fail("the CSV file has something other than numbers" + where);
            f();
        }
    };

    rewind();
    at = 0;
    next(at);
    split(line);
    for (const auto& x : fields) {
        double d;
        if (!number(x, d)) header = true;
    }
    if (header)
        for (const auto& x : fields) {
            std::string s = strip(x);
            const size_t a = s.find_first_not_of('"'), e = s.find_last_not_of('"');
            names.push_back(a == std::string::npos ? "" : utf8(s.substr(a, e - a + 1)));
        }

    // second pass: what the columns are
    int64_t count = 0;
    bool logic = true, increasing = true, finite = true;
    double t0 = 0, last = 0, shortest = INFINITY;
    rows([&] {
        const double t = row[0];
        logic &= t == 0 || t == 1;
        finite &= std::isfinite(t);
        if (!count) t0 = t;
        else {
            if (t <= last) increasing = false;
            shortest = std::min(shortest, t - last);
        }
        last = t;
        ++count;
    });
    if (!cols) cols = 1;                                            // only a header
    std::string title = names.empty() ? "" : names[0];
    for (char& c : title) if (c >= 'A' && c <= 'Z') c += 32;
    const bool timed = cols > 1 && (!logic || title.find("time") != std::string::npos);
    if (timed && !names.empty()) names.erase(names.begin());
    const int n = static_cast<int>(cols) - timed;
    const int unit = unitOf(n);
    const auto value = [&] {
        uint32_t v = 0;
        for (int i = 0; i < n; ++i) v |= static_cast<uint32_t>(row[i + timed] != 0) << i;
        return v;
    };
    const Json& o = opts["rate"];
    int64_t rate = o.null() ? 0 : optionRate(o);

    // third pass: the samples
    if (timed && count > 1) {
        if (!increasing || !finite) fail("the times of the first column do not increase");
        if (!rate) rate = static_cast<int64_t>(std::nearbyint(std::min(1e9, 1 / shortest)));
        const double total = std::nearbyint((last - t0) * static_cast<double>(rate)) + 1;
        const char* tooLong = "the file covers too long a time at that rate";
        if (!(total * unit <= static_cast<double>(MOST))) fail(tooLong);
        begin(cap, unit, rate, static_cast<int64_t>(total), tooLong);
        Runs r(cap, static_cast<int64_t>(total));
        rows([&] {
            r.until(static_cast<int64_t>(std::nearbyint((row[0] - t0) * static_cast<double>(rate))));
            r.v = value();
        });
        r.until(static_cast<int64_t>(total));
        r.flush();
    } else {
        if (!rate) fail("the file has no times: say its sample rate");
        begin(cap, unit, rate, count);
        Runs r(cap, count);
        int64_t i = 0;
        rows([&] {
            r.v = value();
            r.until(++i);
        });
        r.flush();
    }
    if (names.size() > 32) names.resize(32);
    return result(names.empty() ? numbered(n) : names);
}

// ---------------------------------------------------------------- writing
/** Calls f(position, value) for the first sample of [a, b) and for every one where the masked value changes. */
template <class F> void changes(const Capture& cap, int64_t a, int64_t b, uint32_t mask, F f) {
    withSamples(cap, [&](const auto* s) {
        uint32_t prev = s[a] & mask;
        f(a, prev);
        for (int64_t i = a + 1; i < b; ++i) {
            const uint32_t x = s[i] & mask;
            if (x != prev) f(i, prev = x);
        }
    });
}

/** The samples of [a, b) masked, by blocks of at most `step`: f(bytes, length). */
template <class F> void blocks(const Capture& cap, int64_t a, int64_t b, uint32_t mask, int64_t step, F f) {
    const int unit = cap.unit();
    std::vector<uint8_t> buf(static_cast<size_t>(std::min(step, b - a)) * unit);
    uint8_t m[4];
    for (int k = 0; k < 4; ++k) m[k] = mask >> (8 * k);
    for (int64_t i = a; i < b; i += step) {
        const size_t len = static_cast<size_t>(std::min(step, b - i)) * unit;
        const uint8_t* p = cap.data() + i * unit;
        for (size_t j = 0; j < len; ++j) buf[j] = p[j] & m[j & (unit - 1)];
        f(buf.data(), len);
    }
}

std::string rateText(int64_t r) {
    for (const auto& u : {std::pair<const char*, int64_t>{"GHz", 1000000000}, {"MHz", 1000000}, {"kHz", 1000}})
        if (r >= u.second && r % u.second == 0) return std::to_string(r / u.second) + " " + u.first;
    return std::to_string(r) + " Hz";
}

struct ZipOut {
    mz_zip_archive z{};
    bool open = false;
    ~ZipOut() { if (open) mz_zip_writer_end(&z); }
    void add(const std::string& name, const void* data, size_t n) {
        if (!mz_zip_writer_add_mem(&z, name.c_str(), data, n, MZ_BEST_SPEED)) fail("cannot write the file: disk full?");
    }
    void add(const std::string& name, const std::string& s) { add(name, s.data(), s.size()); }
};

}  // namespace

Json loadFile(const std::string& path, const std::string& name, Capture& cap, const Json& opts) {
    const CLocale locale;
    try {
        std::string ext = name.substr(name.rfind('.') + 1);         // all of it if there is no point
        for (char& c : ext) if (c >= 'A' && c <= 'Z') c += 32;
        char magic[2] = {};
        {
            File in(path, "rb");
            struct stat st;
            if (fstat(fileno(in.f), &st) != 0 || !S_ISREG(st.st_mode)) fail("cannot read the file");
            if (std::fread(magic, 1, 2, in.f) != 2) magic[1] = 0;
        }
        Json r = (magic[0] == 'P' && magic[1] == 'K') || ext == "sr" ? loadSr(path, cap)
                 : ext == "vcd" ? loadVcd(path, cap) : ext == "csv" ? loadCsv(path, cap, opts) : loadRaw(path, cap, opts);
        cap.finish();
        if (cap.writeError()) fail("cannot write the capture: disk full?");
        return r;
    } catch (const std::bad_alloc&) {
        fail("not enough memory to read the file");
    }
}

void saveFile(const Capture& cap, const std::string& path, const std::string& fmt, const std::vector<SaveChannel>& chans, int64_t a, int64_t b,
              const Json& setup, bool every) {
    const CLocale locale;
    b = std::min(cap.count(), b);
    a = std::max<int64_t>(0, std::min(a, b));
    if (b <= a || chans.empty()) fail("there is nothing to save");
    const int unit = cap.unit();
    const int64_t rate = cap.rate();
    uint32_t mask = 0;
    int top = 0;
    std::vector<SaveChannel> clean;
    for (const auto& c : chans) {
        if (c.bit < 0 || c.bit >= 8 * unit) fail("there is no channel " + std::to_string(c.bit));
        mask |= 1u << c.bit;
        top = std::max(top, c.bit);
        const std::string s = strip(c.name);
        std::string o;
        bool gap = false;
        for (size_t i = 0; i < s.size();) {                         // runs of spaces become one "_"
            uint32_t code = 0xfffd;
            const int n = std::max(1, utf8Length(s, i, code));
            if (!space(code)) o.append(s, i, n), gap = false;
            else if (!gap) o += '_', gap = true;
            i += n;
        }
        clean.push_back({c.bit, o.empty() ? "D" + std::to_string(c.bit) : o});
    }
    if ((fmt == "vcd" || fmt == "csv") && rate <= 0) fail("the sample rate is unknown");

    if (fmt == "sr") {
        ZipOut zip;
        if (!mz_zip_writer_init_file(&zip.z, path.c_str(), 0)) fail("cannot write the file");
        zip.open = true;
        zip.add("version", "2");
        std::string meta = "[global]\nsigrok version=0.5.2\n\n[device 1]\ncapturefile=logic-1\ntotal probes=" + std::to_string(top + 1) +
                           "\nsamplerate=" + rateText(rate) + "\ntotal analog=0\n";
        for (const auto& c : clean) meta += "probe" + std::to_string(c.bit + 1) + "=" + c.name + "\n";
        zip.add("metadata", meta + "unitsize=" + std::to_string(unit) + "\n");
        int part = 0;
        blocks(cap, a, b, mask, STEP, [&](const uint8_t* p, size_t n) { zip.add("logic-1-" + std::to_string(++part), p, n); });
        if (!setup.null()) zip.add(SETUP, setup.str());
        if (!mz_zip_writer_finalize_archive(&zip.z)) fail("cannot write the file: disk full?");
        zip.open = false;
        if (!mz_zip_writer_end(&zip.z)) fail("cannot write the file: disk full?");
    } else if (fmt == "raw" || fmt == "bin") {
        File out(path, "wb");
        blocks(cap, a, b, mask, CHUNK, [&](const uint8_t* p, size_t n) { out.write(p, n); });
        out.done();
    } else if (fmt == "vcd") {
        const bool ns = 1000000000 % rate == 0;
        const int64_t tick = ns ? 1000000000 : 1000000000000;
        const auto time = [&](int64_t t) { return std::to_string(static_cast<int64_t>(static_cast<__int128>(t - a) * tick / rate)); };
        File out(path, "wb");
        out.print(std::string("$version Lizard Logic $end\n$timescale 1 ") + (ns ? "ns" : "ps") + " $end\n$scope module logic $end\n");
        for (size_t i = 0; i < clean.size(); ++i) out.print(std::string("$var wire 1 ") + static_cast<char>(33 + i) + " " + clean[i].name + " $end\n");
        out.print("$upscope $end\n$enddefinitions $end\n");
        bool first = true;
        uint32_t prev = 0;
        std::string line;
        changes(cap, a, b, mask, [&](int64_t t, uint32_t x) {
            const uint32_t d = first ? mask : x ^ prev;
            line = "#" + time(t) + " ";
            bool any = false;
            for (size_t i = 0; i < clean.size(); ++i) {
                if (!(d >> clean[i].bit & 1)) continue;
                if (any) line += ' ';
                any = true;
                line += x >> clean[i].bit & 1 ? '1' : '0';
                line += static_cast<char>(33 + i);
            }
            out.print(line += '\n');
            first = false;
            prev = x;
        });
        out.print("#" + time(b) + "\n");
        out.done();
    } else if (fmt == "csv") {
        File out(path, "wb");
        std::string head = "Time[s]";
        for (const auto& c : clean) {
            std::string n = c.name;
            std::replace(n.begin(), n.end(), ',', '_');
            head += "," + n;
        }
        out.print(head + "\n");
        const int digits = std::max<int>(6, static_cast<int>(std::to_string(rate).size()) + 2);
        std::unordered_map<uint32_t, std::string> rows;
        const auto row = [&](int64_t t, uint32_t x) {
            std::string& r = rows[x];
            if (r.empty()) {
                for (const auto& c : clean) r += x >> c.bit & 1 ? ",1" : ",0";
                r += '\n';
            }
            char time[64];
            out.write(time, std::snprintf(time, sizeof time, "%.*f", digits, static_cast<double>(t - a) / static_cast<double>(rate)));
            out.print(r);
            if (rows.size() > 65536) rows.clear();
        };
        if (every) {
            withSamples(cap, [&](const auto* s) { for (int64_t i = a; i < b; ++i) row(i, s[i] & mask); });
        } else {
            int64_t last = a;
            uint32_t x = 0;
            changes(cap, a, b, mask, [&](int64_t t, uint32_t v) { row(last = t, x = v); });
            if (last != b - 1) row(b - 1, x);
        }
        out.done();
    } else {
        fail("unknown format '" + fmt + "'");
    }
}

}  // namespace la
