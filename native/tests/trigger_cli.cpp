// The triggers and the recorder for compare_trigger.py: one JSON request per line of stdin, one JSON answer per line.
#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>

#include "trigger.h"

using la::Json;

namespace {

std::vector<uint8_t> readFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot read " + path);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

/** Calls f(start, length) for each block: "cuts" or "block" samples (0 = all at once); stops when it says so. */
template <class F> void blocks(const Json& q, int64_t n, F f) {
    int64_t from = 0;
    if (q.has("cuts")) {
        for (const Json& c : q["cuts"].items()) {
            if (!f(from, c.integer() - from)) return;
            from = c.integer();
        }
        f(from, n - from);
        return;
    }
    const int64_t size = q["block"].integer() ? q["block"].integer() : n;
    for (; from < n; from += size)
        if (!f(from, std::min(size, n - from))) return;
}

Json answer(const Json& q) {
    const std::string cmd = q["cmd"].text("");
    Json r = Json::object();
    if (cmd == "clean") return r.set("ok", la::cleanTrigger(q["spec"], static_cast<int>(q["channels"].integer())));
    if (cmd == "rate") return r.set("text", la::checkTriggerRate(q["spec"], q["rate"].integer()));
    if (cmd == "describe") {
        std::vector<std::string> names;
        for (const Json& n : q["names"].items()) names.push_back(n.text());
        return r.set("text", la::describeTrigger(q["spec"], names));
    }
    const std::vector<uint8_t> a = readFile(q["file"].text());
    const int64_t n = static_cast<int64_t>(a.size()), rate = q["rate"].integer();
    if (cmd == "find") {
        auto t = la::makeTrigger(q["spec"], rate);
        Json found;
        const auto t0 = std::chrono::steady_clock::now();
        blocks(q, n, [&](int64_t from, int64_t len) {
            const int64_t i = t->find(a.data() + from, len);
            if (i >= 0) found = Json(from + i);
            return i < 0;
        });
        return r.set("found", found).set("seconds", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }
    auto cap = la::Capture::create(q["folder"].text());
    if (!cap) throw std::runtime_error("cannot make the capture");
    la::Recorder rec(cap, rate, q["limit"].integer(), la::makeTrigger(q["spec"], rate), q["pre"].real());
    blocks(q, n, [&](int64_t from, int64_t len) { return rec.feed(a.data() + from, len); });
    rec.close(q["error"].text(""));
    static const char* states[] = {"starting", "waiting", "running", "done", "failed"};
    r.set("count", cap->count()).set("trigger", cap->trigger() < 0 ? Json() : Json(cap->trigger()));
    return r.set("state", states[static_cast<int>(cap->state())]).set("message", cap->message()).set("seen", cap->seen());
}

}  // namespace

int main() {
    for (std::string line; std::getline(std::cin, line);) {
        Json r;
        try {
            r = answer(Json::parse(line));
        } catch (const std::exception& e) {
            r = Json::object().set("error", e.what());
        }
        std::cout << r.str() << std::endl;
    }
}
