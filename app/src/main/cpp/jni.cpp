// The native side of Native.kt. Strings and JSON cross as UTF-8 bytes or are converted from and to UTF-16, never as "modified UTF-8".
// The handles are numbers of a table: a call keeps its own reference while it lasts, and one that was freed gives an empty result.
#include <jni.h>

#include <algorithm>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "analysis.h"
#include "device.h"
#include "files.h"
#include "python_host.h"
#include "trigger.h"

using la::Json;

namespace {

struct Cap {
    std::shared_ptr<la::Capture> c;
    std::mutex updating;                                            // of the calls to status()
};

template <class T> class Table {
public:
    jlong add(std::shared_ptr<T> v) {
        std::lock_guard<std::mutex> l(lock_);
        map_.emplace(++last_, std::move(v));
        return last_;
    }
    std::shared_ptr<T> get(jlong h) {
        std::lock_guard<std::mutex> l(lock_);
        const auto i = map_.find(h);
        return i == map_.end() ? nullptr : i->second;
    }
    // The caller destroys it outside the lock: a decoder waits for its thread.
    std::shared_ptr<T> take(jlong h) {
        std::lock_guard<std::mutex> l(lock_);
        const auto i = map_.find(h);
        if (i == map_.end()) return nullptr;
        std::shared_ptr<T> v = std::move(i->second);
        map_.erase(i);
        return v;
    }

private:
    std::mutex lock_;
    std::unordered_map<jlong, std::shared_ptr<T>> map_;
    jlong last_ = 0;
};

// Never destroyed: threads may still run when the process ends.
Table<Cap>& caps() { static auto& t = *new Table<Cap>; return t; }
Table<la::DecodeRun>& runs() { static auto& t = *new Table<la::DecodeRun>; return t; }
std::shared_ptr<la::Capture> capture(jlong h) { const auto k = caps().get(h); return k ? k->c : nullptr; }

const char* const GONE = "The capture is no longer there.";
const char* const NO_TABLE = "{\"total\":0,\"offset\":0,\"items\":[],\"at\":null}";

// No C++ exception may reach Java.
template <class T, class F> T guard(T fail, F f) {
    try { return f(); } catch (...) { return fail; }
}

std::string utf8(JNIEnv* env, jstring s) {
    if (!s) return {};
    const jsize n = env->GetStringLength(s);
    std::vector<jchar> u(static_cast<size_t>(n));
    env->GetStringRegion(s, 0, n, u.data());
    std::string o;
    o.reserve(u.size());
    for (size_t i = 0; i < u.size(); ++i) {
        unsigned c = u[i];
        if (c >= 0xd800 && c < 0xdc00 && i + 1 < u.size() && u[i + 1] >= 0xdc00 && u[i + 1] < 0xe000) c = 0x10000 + ((c - 0xd800) << 10) + (u[++i] - 0xdc00);
        else if (c >= 0xd800 && c < 0xe000) c = 0xfffd;
        if (c < 0x80) o += static_cast<char>(c);
        else if (c < 0x800) { o += static_cast<char>(0xc0 | c >> 6); o += static_cast<char>(0x80 | (c & 63)); }
        else if (c < 0x10000) { o += static_cast<char>(0xe0 | c >> 12); o += static_cast<char>(0x80 | (c >> 6 & 63)); o += static_cast<char>(0x80 | (c & 63)); }
        else { o += static_cast<char>(0xf0 | c >> 18); o += static_cast<char>(0x80 | (c >> 12 & 63)); o += static_cast<char>(0x80 | (c >> 6 & 63)); o += static_cast<char>(0x80 | (c & 63)); }
    }
    return o;
}

jstring string(JNIEnv* env, const std::string& s) {
    std::vector<jchar> o;
    o.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const unsigned char b = static_cast<unsigned char>(s[i++]);
        const int more = b < 0x80 ? 0 : (b & 0xe0) == 0xc0 ? 1 : (b & 0xf0) == 0xe0 ? 2 : (b & 0xf8) == 0xf0 ? 3 : -1;
        unsigned c = more < 0 ? 0xfffd : more == 0 ? b : b & (0x3f >> more);
        for (int k = 0; k < more; ++k) {
            if (i >= s.size() || (s[i] & 0xc0) != 0x80) { c = 0xfffd; break; }
            c = c << 6 | (s[i++] & 0x3f);
        }
        if (c >= 0x10000) { o.push_back(static_cast<jchar>(0xd800 + ((c - 0x10000) >> 10))); o.push_back(static_cast<jchar>(0xdc00 + ((c - 0x10000) & 0x3ff))); }
        else o.push_back(static_cast<jchar>(c));
    }
    return env->NewString(o.data(), static_cast<jsize>(o.size()));
}

jbyteArray bytes(JNIEnv* env, const void* data, size_t n) {
    jbyteArray a = env->NewByteArray(static_cast<jsize>(n));
    if (a && n) env->SetByteArrayRegion(a, 0, static_cast<jsize>(n), static_cast<const jbyte*>(data));
    return a;
}
jbyteArray bytes(JNIEnv* env, const std::string& s) { return bytes(env, s.data(), s.size()); }

// The JSON that f gives, or {"error"} with what it threw.
template <class F> jbyteArray reply(JNIEnv* env, F f) {
    std::string out;
    try { out = f(); }
    catch (const std::exception& e) { out = guard(std::string(), [&] { return Json::object().set("error", e.what()).str(); }); }
    catch (...) { out = "{\"error\":\"Unexpected error.\"}"; }
    return bytes(env, out);
}
std::string gone() { return Json::object().set("error", GONE).str(); }

std::vector<std::string> stringList(const Json& j) {
    std::vector<std::string> o;
    for (const Json& x : j.items()) o.push_back(x.text());
    return o;
}

void putLongs(JNIEnv* env, jlongArray out, std::initializer_list<jlong> v) {
    env->SetLongArrayRegion(out, 0, std::min<jsize>(env->GetArrayLength(out), static_cast<jsize>(v.size())), v.begin());
}

la::DecodeStore::Query query(const Json& j) {
    la::DecodeStore::Query q;
    if (j["rows"].isArray()) {
        q.all = false;
        for (const Json& r : j["rows"].items()) {
            const std::string& t = r.text();
            const size_t dot = t.find('.');
            if (dot != std::string::npos) q.rows.insert({std::stoi(t.substr(0, dot)), std::stoi(t.substr(dot + 1))});
        }
    }
    q.text = j["text"].text("");
    q.from = j["from"].integer(0);
    q.to = j["to"].integer(-1);
    for (const Json& s : j["skip"].items()) q.skip.insert({static_cast<int>(s[size_t{0}].integer()), static_cast<int>(s[size_t{1}].integer())});
    return q;
}

// Records into the capture what `acquire` feeds; the errors are left in the capture.
template <class F> void record(const std::shared_ptr<la::Capture>& c, const std::string& text, F acquire) {
    try {
        const Json spec = Json::parse(text);
        const int64_t rate = spec["rate"].integer();
        la::Recorder rec(c, rate, spec["limit"].integer(), la::makeTrigger(spec["trigger"], rate), spec["pre"].real());
        std::string error;
        try { error = acquire(rate, rec); }
        catch (const std::exception& e) { error = e.what(); }
        rec.close(error);
    } catch (const std::exception& e) {
        guard(false, [&] { c->finish(e.what()); return true; });
    } catch (...) {
        guard(false, [&] { c->finish("The capture ended unexpectedly."); return true; });
    }
}

jlong addCapture(std::shared_ptr<la::Capture> c) {
    if (!c) return 0;
    auto k = std::make_shared<Cap>();
    k->c = std::move(c);
    return caps().add(std::move(k));
}

}  // namespace

#define JNI(ret, name) extern "C" JNIEXPORT ret JNICALL Java_org_androidlogic_app_Native_##name

// ---- captures
JNI(jlong, captureCreate)(JNIEnv* env, jobject, jstring folder) {
    return guard<jlong>(0, [&] { return addCapture(la::Capture::create(utf8(env, folder))); });
}
JNI(jlong, captureOpen)(JNIEnv* env, jobject, jstring folder) {
    return guard<jlong>(0, [&] { return addCapture(la::Capture::open(utf8(env, folder))); });
}
JNI(void, captureFree)(JNIEnv*, jobject, jlong h) {
    guard(false, [&] { caps().take(h); return true; });
}

JNI(void, status)(JNIEnv* env, jobject, jlong h, jlongArray out) {
    guard(false, [&] {
        const auto k = caps().get(h);
        if (!k) {
            putLongs(env, out, {0, static_cast<jlong>(la::State::Failed), -1, 1, 0, 0});
            return false;
        }
        const auto& c = k->c;
        // Whoever finds another one extending the pyramid (a long capture that was just opened) does not wait for it.
        if (std::unique_lock<std::mutex> l{k->updating, std::try_to_lock}; l) c->update();
        const auto state = c->state();                              // before the count: once over, the count is the last one
        putLongs(env, out, {c->count(), static_cast<jlong>(state), c->trigger(), c->unit(), c->rate(), c->seen()});
        return true;
    });
}

JNI(jbyteArray, message)(JNIEnv* env, jobject, jlong h) {
    return guard<jbyteArray>(nullptr, [&] { const auto c = capture(h); return bytes(env, c ? c->message() : std::string()); });
}
JNI(void, captureStop)(JNIEnv*, jobject, jlong h) {
    guard(false, [&] { if (const auto c = capture(h)) c->requestStop(); return true; });
}

JNI(jint, columns)(JNIEnv* env, jobject, jlong h, jint k, jlong first, jint n, jintArray andOut, jintArray orOut) {
    return guard<jint>(0, [&]() -> jint {
        const auto c = capture(h);
        n = std::min({n, env->GetArrayLength(andOut), env->GetArrayLength(orOut)});
        if (!c || n <= 0 || k < 0 || k > 40 || first < 0) return 0;
        std::vector<uint32_t> a(static_cast<size_t>(n)), o(static_cast<size_t>(n));
        const int got = c->columns(k, first, n, a.data(), o.data());
        env->SetIntArrayRegion(andOut, 0, got, reinterpret_cast<const jint*>(a.data()));
        env->SetIntArrayRegion(orOut, 0, got, reinterpret_cast<const jint*>(o.data()));
        return got;
    });
}

JNI(jint, edges)(JNIEnv* env, jobject, jlong h, jint channel, jlong sample, jlongArray out) {
    return guard<jint>(-1, [&]() -> jint {
        const auto c = capture(h);
        const int64_t count = c ? c->count() : 0;
        if (count <= 0 || channel < 0 || channel >= c->unit() * 8) {
            putLongs(env, out, {-1, -1, -1, -1});
            return -1;
        }
        const int64_t i = std::clamp<int64_t>(sample, 0, count - 1);
        const int64_t p = c->prevEdge(channel, i), n = c->nextEdge(channel, i);
        putLongs(env, out, {p > 0 ? c->prevEdge(channel, p - 1) : -1, p, n, n >= 0 ? c->nextEdge(channel, n) : -1});
        return i == sample ? c->level(channel, i) : -1;
    });
}

JNI(jbyteArray, stats)(JNIEnv* env, jobject, jlong h, jlong a, jlong b, jint channels) {
    std::string out = "[]";
    guard(false, [&] { if (const auto c = capture(h)) out = c->stats(a, b, channels).str(); return true; });
    return bytes(env, out);
}

// ---- devices
JNI(void, runDemo)(JNIEnv* env, jobject, jlong h, jstring spec) {
    guard(false, [&] {
        if (const auto c = capture(h)) {
            record(c, utf8(env, spec), [](int64_t rate, la::Recorder& rec) {
                la::runDemo(rate, rec);
                return std::string();
            });
        }
        return true;
    });
}

JNI(jint, fx2Ready)(JNIEnv*, jobject, jint fd) {
    return guard<jint>(-1, [&]() -> jint {
        la::Fx2 a;
        if (!a.open(fd).empty()) return -1;
        return a.ready() ? 1 : 0;
    });
}

JNI(jstring, fx2Load)(JNIEnv* env, jobject, jint fd, jbyteArray firmware) {
    try {
        std::vector<uint8_t> data(static_cast<size_t>(env->GetArrayLength(firmware)));
        env->GetByteArrayRegion(firmware, 0, static_cast<jsize>(data.size()), reinterpret_cast<jbyte*>(data.data()));
        la::Fx2 a;
        std::string error = a.open(fd);
        if (error.empty()) error = a.load(data);
        return string(env, error);
    } catch (const std::exception& e) {
        return string(env, e.what());
    } catch (...) {
        return string(env, "Unexpected error.");
    }
}

JNI(void, runFx2)(JNIEnv* env, jobject, jlong h, jint fd, jstring spec) {
    guard(false, [&] {
        if (const auto c = capture(h)) {
            record(c, utf8(env, spec), [fd](int64_t rate, la::Recorder& rec) {
                la::Fx2 a;
                const std::string error = a.open(fd);
                return error.empty() ? a.run(rate, rec) : error;
            });
        }
        return true;
    });
}

// With "rate" in the error, it is that the sample rate is too low for the trigger. Of levels and edges, the text is composed here.
JNI(jbyteArray, checkTrigger)(JNIEnv* env, jobject, jstring trigger, jstring names, jlong rate) {
    return reply(env, [&] {
        const Json spec = Json::parse(utf8(env, trigger));
        const auto n = stringList(Json::parse(utf8(env, names)));
        if (spec.has("type")) {
            const Json clean = la::cleanTrigger(spec, static_cast<int>(n.size()));
            const std::string why = la::checkTriggerRate(clean, rate);
            if (!why.empty()) return Json::object().set("error", why).set("rate", true).str();
            return Json::object().set("trigger", clean).set("text", la::describeTrigger(clean, n)).str();
        }
        Json valid = Json::object();
        std::string text;
        for (size_t ch = 0; ch < n.size(); ++ch) {                   // session.trigger_text()
            const std::string key = std::to_string(ch), k = spec[key].text("");
            const char* kind = k == "r" ? "rising edge" : k == "f" ? "falling edge" : k == "e" ? "any edge" : k == "1" ? "high" : k == "0" ? "low" : nullptr;
            if (!kind) continue;
            valid.set(key, k);
            text += (text.empty() ? "" : ", ") + n[ch] + ": " + kind;
        }
        return Json::object().set("trigger", valid).set("text", text).str();
    });
}

// ---- files
JNI(jbyteArray, loadFile)(JNIEnv* env, jobject, jlong h, jstring path, jstring name, jstring options) {
    return reply(env, [&] {
        const auto c = capture(h);
        return c ? la::loadFile(utf8(env, path), utf8(env, name), *c, Json::parse(utf8(env, options))).str() : gone();
    });
}

JNI(jstring, saveFile)(JNIEnv* env, jobject, jlong h, jstring path, jstring spec) {
    try {
        const auto c = capture(h);
        if (!c) return string(env, GONE);
        const Json s = Json::parse(utf8(env, spec));
        std::vector<la::SaveChannel> chans;
        for (const Json& x : s["channels"].items()) chans.push_back({static_cast<int>(x[size_t{0}].integer()), x[size_t{1}].text()});
        la::saveFile(*c, utf8(env, path), s["format"].text(), chans, s["a"].integer(), s["b"].integer(), s["setup"], s["every"].boolean());
        return string(env, "");
    } catch (const std::exception& e) {
        return string(env, e.what());
    } catch (...) {
        return string(env, "Unexpected error.");
    }
}

// ---- analysis
// A failure is a note of an empty result, which is what the screen shows.
JNI(jbyteArray, detect)(JNIEnv* env, jobject, jlong h, jstring names, jintArray channels, jlong a, jlong b) {
    const auto failed = [](const char* why) {
        return Json::object().set("found", Json::array()).set("unknown", Json::array()).set("quiet", Json::array()).set("notes", Json::array({why})).str();
    };
    std::string out;
    try {
        const auto c = capture(h);
        std::vector<jint> v(static_cast<size_t>(env->GetArrayLength(channels)));
        env->GetIntArrayRegion(channels, 0, static_cast<jsize>(v.size()), v.data());
        out = c ? la::detect(*c, stringList(Json::parse(utf8(env, names))), std::vector<int>(v.begin(), v.end()), a, b).str() : failed(GONE);
    } catch (const std::exception& e) {
        out = guard(std::string(), [&] { return failed(e.what()); });
    } catch (...) {
        out = guard(std::string(), [&] { return failed("Unexpected error."); });
    }
    return bytes(env, out);
}

JNI(jbyteArray, compare)(JNIEnv* env, jobject, jlong a, jlong b, jstring spec, jlong decodeA, jlong decodeB) {
    return reply(env, [&] {
        const auto x = capture(a), y = capture(b);
        if (!x || !y) return gone();
        const Json s = Json::parse(utf8(env, spec));
        std::vector<int> chans;
        for (const Json& v : s["channels"].items()) chans.push_back(static_cast<int>(v.integer()));
        const std::string align = s["align"].text("trigger");
        const int64_t za = la::compareZero(*x, align, chans), zb = la::compareZero(*y, align, chans);
        Json r = Json::object().set("zero", Json::array({za, zb}));
        const Json signals = la::compareSignals(*x, *y, chans, stringList(s["names"]), za, zb);
        for (const auto& m : signals.members()) r.set(m.first, m.second);
        Json decoded;
        const auto first = runs().get(decodeA), second = runs().get(decodeB);
        if (first && second) {
            const la::DecodeStore::Query q = query(s);
            bool more1 = false, more2 = false;
            const auto p = first->store.sequence(q, 200000, more1);
            const auto o = second->store.sequence(q, 200000, more2);
            const double ra = x->rate() ? static_cast<double>(x->rate()) : 1, rb = y->rate() ? static_cast<double>(y->rate()) : 1;
            decoded = la::compareDecoded(p, o, ra, rb, za, zb, more1 || more2);
        }
        return r.set("decoded", decoded).str();
    });
}

// ---- decoders
JNI(jstring, pythonStart)(JNIEnv* env, jobject, jstring home, jstring code, jstring decoders) {
    try {
        return string(env, la::pythonStart(utf8(env, home), utf8(env, code), utf8(env, decoders)));
    } catch (const std::exception& e) {
        return string(env, e.what());
    } catch (...) {
        return string(env, "Unexpected error.");
    }
}
JNI(jbyteArray, catalogue)(JNIEnv* env, jobject) {
    return reply(env, [] { return la::pythonCatalogue(); });
}
JNI(jlong, decodeStart)(JNIEnv* env, jobject, jlong h, jstring stack) {
    return guard<jlong>(0, [&]() -> jlong {
        const auto c = capture(h);
        return c ? runs().add(std::make_shared<la::DecodeRun>(c, utf8(env, stack))) : 0;
    });
}
JNI(void, decodeFree)(JNIEnv*, jobject, jlong h) {
    guard(false, [&] { runs().take(h); return true; });
}
JNI(jbyteArray, decodeStatus)(JNIEnv* env, jobject, jlong h) {
    std::string out = "{}";
    guard(false, [&] { if (const auto r = runs().get(h)) out = r->store.status().str(); return true; });
    return bytes(env, out);
}
JNI(jbyteArray, decodeView)(JNIEnv* env, jobject, jlong h, jdouble a, jdouble b, jdouble spp) {
    std::string out = "{}";
    guard(false, [&] { if (const auto r = runs().get(h)) out = r->store.view(a, b, spp).str(); return true; });
    return bytes(env, out);
}
JNI(jbyteArray, decodeTable)(JNIEnv* env, jobject, jlong h, jstring q, jlong offset, jint limit, jdouble at) {
    std::string out = NO_TABLE;
    guard(false, [&] { if (const auto r = runs().get(h)) out = r->store.table(query(Json::parse(utf8(env, q))), offset, limit, at).str(); return true; });
    return bytes(env, out);
}
JNI(jboolean, decodeCsv)(JNIEnv* env, jobject, jlong h, jstring path, jstring q, jstring info, jdouble rate) {
    return guard<jboolean>(JNI_FALSE, [&]() -> jboolean {
        const auto r = runs().get(h);
        return r && r->store.saveCsv(utf8(env, path), query(Json::parse(utf8(env, q))), Json::parse(utf8(env, info)), rate);
    });
}
JNI(jbyteArray, decodeBytes)(JNIEnv* env, jobject, jlong h, jint decoder, jint cls, jlong offset, jint limit, jlongArray out) {
    int64_t total = 0, sample = 0;
    std::vector<uint8_t> b;
    guard(false, [&] {
        if (const auto r = runs().get(h)) b = r->store.bytes(decoder, cls, offset, std::clamp<jint>(limit, 0, 65536), total, sample);
        return true;
    });
    putLongs(env, out, {total, sample});
    return bytes(env, b.data(), b.size());
}
