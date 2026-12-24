// Small JSON value: parse, build and write. Objects keep the order of insertion.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace la {

class Json {
public:
    enum Type { Null, Bool, Int, Real, Text, Array, Object };

    Json() = default;
    Json(std::nullptr_t) {}
    Json(bool v) : type_(Bool), i_(v) {}
    template <class I, class = std::enable_if_t<std::is_integral_v<I> && !std::is_same_v<I, bool>>>
    Json(I v) : type_(Int), i_(static_cast<int64_t>(v)) {}
    Json(double v) : type_(Real), d_(v) {}
    Json(const char* v) : type_(Text), s_(v) {}
    Json(std::string v) : type_(Text), s_(std::move(v)) {}
    static Json array() { Json j; j.type_ = Array; return j; }
    static Json array(std::initializer_list<Json> v) { Json j = array(); j.a_ = v; return j; }
    static Json object() { Json j; j.type_ = Object; return j; }

    /** Throws std::runtime_error if the text is not JSON. */
    static Json parse(const std::string& text) {
        Parser p{text.data(), text.data() + text.size()};
        Json j = p.value(0);
        p.space();
        if (p.at != p.end) p.fail();
        return j;
    }

    Type type() const { return type_; }
    bool null() const { return type_ == Null; }
    bool isText() const { return type_ == Text; }
    bool isNumber() const { return type_ == Int || type_ == Real; }
    bool isArray() const { return type_ == Array; }
    bool isObject() const { return type_ == Object; }

    // These never fail: they give the default when the value is of another type.
    bool boolean(bool def = false) const { return type_ == Bool || type_ == Int ? i_ != 0 : def; }
    int64_t integer(int64_t def = 0) const { return type_ == Int || type_ == Bool ? i_ : type_ == Real ? static_cast<int64_t>(d_) : def; }
    double real(double def = 0) const { return type_ == Real ? d_ : type_ == Int ? static_cast<double>(i_) : def; }
    const std::string& text() const { return s_; }
    std::string text(const std::string& def) const { return type_ == Text ? s_ : def; }

    size_t size() const { return type_ == Object ? o_.size() : a_.size(); }
    const std::vector<Json>& items() const { return a_; }
    const std::vector<std::pair<std::string, Json>>& members() const { return o_; }
    Json& push(Json v) { type_ = Array; a_.push_back(std::move(v)); return *this; }
    bool has(const std::string& k) const { return find(k) != nullptr; }
    /** Null if it is not there. */
    const Json& operator[](const std::string& k) const { static const Json none; const Json* p = find(k); return p ? *p : none; }
    const Json& operator[](const char* k) const { return (*this)[std::string(k)]; }
    const Json& operator[](size_t i) const { static const Json none; return i < a_.size() ? a_[i] : none; }
    Json& set(const std::string& k, Json v) {
        type_ = Object;
        for (auto& m : o_) if (m.first == k) { m.second = std::move(v); return *this; }
        o_.emplace_back(k, std::move(v));
        return *this;
    }

    std::string str() const { std::string o; write(o); return o; }
    static void quote(std::string& o, const std::string& s) {          // s is UTF-8
        o += '"';
        for (unsigned char c : s) {
            if (c == '"' || c == '\\') { o += '\\'; o += static_cast<char>(c); }
            else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
            else o += static_cast<char>(c);
        }
        o += '"';
    }

private:
    const Json* find(const std::string& k) const { for (auto& m : o_) if (m.first == k) return &m.second; return nullptr; }
    void write(std::string& o) const {
        switch (type_) {
            case Null: o += "null"; break;
            case Bool: o += i_ ? "true" : "false"; break;
            case Int: o += std::to_string(i_); break;
            case Real: {
                if (!std::isfinite(d_)) { o += "null"; break; }
                char b[40];
                std::snprintf(b, sizeof b, "%.17g", d_);
                for (char* c = b; *c; ++c) if (*c == ',') *c = '.';           // whatever the locale
                o += b;
                if (o.find_first_of(".en", o.size() - std::char_traits<char>::length(b)) == std::string::npos) o += ".0";
                break;
            }
            case Text: quote(o, s_); break;
            case Array: { o += '['; bool c = false; for (auto& x : a_) { if (c) o += ','; c = true; x.write(o); } o += ']'; break; }
            case Object: { o += '{'; bool c = false; for (auto& m : o_) { if (c) o += ','; c = true; quote(o, m.first); o += ':'; m.second.write(o); } o += '}'; break; }
        }
    }

    struct Parser {
        const char *at, *end;
        [[noreturn]] void fail() const { throw std::runtime_error("not valid JSON"); }
        void space() { while (at < end && (*at == ' ' || *at == '\n' || *at == '\r' || *at == '\t')) ++at; }
        bool word(const char* w) { const size_t n = std::char_traits<char>::length(w); if (static_cast<size_t>(end - at) < n || std::string(at, n) != w) return false; at += n; return true; }
        unsigned hex4() { if (end - at < 4) fail(); unsigned v = 0; for (int i = 0; i < 4; ++i) { const char c = *at++; v = v * 16 + (c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : (fail(), 0)); } return v; }
        static void utf8(std::string& o, unsigned c) {
            if (c < 0x80) o += static_cast<char>(c);
            else if (c < 0x800) { o += static_cast<char>(0xc0 | c >> 6); o += static_cast<char>(0x80 | (c & 63)); }
            else if (c < 0x10000) { o += static_cast<char>(0xe0 | c >> 12); o += static_cast<char>(0x80 | (c >> 6 & 63)); o += static_cast<char>(0x80 | (c & 63)); }
            else { o += static_cast<char>(0xf0 | c >> 18); o += static_cast<char>(0x80 | (c >> 12 & 63)); o += static_cast<char>(0x80 | (c >> 6 & 63)); o += static_cast<char>(0x80 | (c & 63)); }
        }
        static double decimal(const std::string& n) {                 // strtod() depends on the locale
            std::istringstream s(n);
            s.imbue(std::locale::classic());
            double v = 0;
            s >> v;
            return v;
        }
        std::string string() {
            std::string o;
            for (++at; at < end && *at != '"';) {
                if (*at != '\\') { o += *at++; continue; }
                if (++at >= end) fail();
                const char c = *at++;
                switch (c) {
                    case 'n': o += '\n'; break; case 't': o += '\t'; break; case 'r': o += '\r'; break; case 'b': o += '\b'; break; case 'f': o += '\f'; break;
                    case 'u': { unsigned u = hex4(); if (u >= 0xd800 && u < 0xdc00 && end - at >= 6 && at[0] == '\\' && at[1] == 'u') { at += 2; u = 0x10000 + ((u - 0xd800) << 10) + (hex4() - 0xdc00); } utf8(o, u); break; }
                    default: o += c;
                }
            }
            if (at >= end) fail();
            ++at;
            return o;
        }
        Json value(int depth) {
            space();
            if (at >= end || depth > 60) fail();
            if (*at == '"') return Json(string());
            if (*at == '[') {
                Json j = array();
                ++at; space();
                if (at < end && *at == ']') { ++at; return j; }
                for (;;) { j.a_.push_back(value(depth + 1)); space(); if (at >= end) fail(); if (*at == ',') { ++at; continue; } if (*at == ']') { ++at; return j; } fail(); }
            }
            if (*at == '{') {
                Json j = object();
                ++at; space();
                if (at < end && *at == '}') { ++at; return j; }
                for (;;) {
                    space(); if (at >= end || *at != '"') fail();
                    std::string k = string();
                    space(); if (at >= end || *at++ != ':') fail();
                    j.set(k, value(depth + 1));
                    space(); if (at >= end) fail(); if (*at == ',') { ++at; continue; } if (*at == '}') { ++at; return j; } fail();
                }
            }
            if (word("true")) return Json(true);
            if (word("false")) return Json(false);
            if (word("null")) return Json();
            const char* s = at;
            bool real = false;
            while (at < end && ((*at >= '0' && *at <= '9') || *at == '-' || *at == '+' || *at == '.' || (*at | 32) == 'e')) { real |= *at == '.' || (*at | 32) == 'e'; ++at; }
            if (s == at) fail();
            const std::string n(s, at);
            return real ? Json(decimal(n)) : Json(static_cast<int64_t>(std::strtoll(n.c_str(), nullptr, 10)));
        }
    };

    Type type_ = Null;
    int64_t i_ = 0;
    double d_ = 0;
    std::string s_;
    std::vector<Json> a_;
    std::vector<std::pair<std::string, Json>> o_;
};

}  // namespace la
