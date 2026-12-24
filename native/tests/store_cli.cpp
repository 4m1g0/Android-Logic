// Runs DecodeStore and compare for compare_store.py: one command (JSON) per line of the input, one answer per line for those that ask.
#include <fstream>
#include <iostream>
#include <iterator>

#include "analysis.h"
#include "decode.h"

using namespace la;

static DecodeStore::Query query(const Json& c) {
    DecodeStore::Query q;
    if (c["rows"].isArray()) {
        q.all = false;
        for (const Json& r : c["rows"].items()) q.rows.insert({static_cast<int>(r[size_t(0)].integer()), static_cast<int>(r[1].integer())});
    }
    q.text = c["text"].text("");
    q.from = c["from"].integer(0);
    q.to = c["to"].integer(-1);
    for (const Json& s : c["skip"].items()) q.skip.insert({static_cast<int>(s[size_t(0)].integer()), static_cast<int>(s[1].integer())});
    return q;
}

static std::shared_ptr<Capture> capture(const Json& c) {
    auto cap = Capture::create(c["folder"].text());
    std::ifstream f(c["data"].text(), std::ios::binary);
    const std::string data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    const auto n = static_cast<int64_t>(data.size());
    if (!cap || !cap->begin(1, c["rate"].integer(), n + 1) || !cap->write(data.data(), n)) throw std::runtime_error("cannot make the capture");
    cap->finish();
    if (c["trigger"].isNumber()) cap->setTrigger(c["trigger"].integer());
    return cap;
}

static std::vector<Message> messages(const Json& v) {
    std::vector<Message> out;
    for (const Json& m : v.items())
        out.push_back({m[size_t(0)].integer(), m[1].integer(), static_cast<int>(m[2].integer()), static_cast<int>(m[3].integer()), m[4].text()});
    return out;
}

int main() {
    DecodeStore store;
    std::string line;
    while (std::getline(std::cin, line)) {
        const Json c = Json::parse(line);
        const std::string op = c["op"].text();
        const auto i = [&](const char* k) { return c[k].integer(); };
        const auto small = [&](const char* k) { return static_cast<int>(c[k].integer()); };
        if (op == "ann") {
            std::vector<std::string> texts;
            for (const Json& t : c["texts"].items()) texts.push_back(t.text());
            store.annotation({small("d"), small("r")}, i("ss"), i("es"), small("cls"), texts);
        } else if (op == "bin") {
            const std::string& data = c["data"].text();
            store.binary(small("d"), small("c"), i("ss"), data.data(), data.size());
        } else if (op == "status") {
            std::cout << store.status().str() << '\n';
        } else if (op == "view") {
            std::cout << store.view(c["a"].real(), c["b"].real(), c["spp"].real()).str() << '\n';
        } else if (op == "table") {
            std::cout << store.table(query(c), i("offset"), small("limit"), c["at"].real(-1)).str() << '\n';
        } else if (op == "seq") {
            bool more = false;
            Json out = Json::array();
            for (const Message& m : store.sequence(query(c), static_cast<size_t>(i("limit")), more))
                out.push(Json::array({m.start, m.end, m.decoder, m.row, m.text}));
            std::cout << Json::array({out, more}).str() << '\n';
        } else if (op == "csv") {
            std::cout << Json(store.saveCsv(c["path"].text(), query(c), c["info"], c["rate"].real())).str() << '\n';
        } else if (op == "bytes") {
            int64_t total = 0, sample = 0;
            const auto data = store.bytes(small("d"), small("c"), i("offset"), i("limit"), total, sample);
            std::cout << Json::array({std::string(data.begin(), data.end()), total, sample}).str() << '\n';
        } else if (op == "decoded") {
            std::cout << compareDecoded(messages(c["a"]), messages(c["b"]), c["ra"].real(), c["rb"].real(), i("za"), i("zb"), c["more"].boolean()).str() << '\n';
        } else if (op == "signals") {
            auto a = capture(c["a"]), b = capture(c["b"]);
            std::vector<int> chans;
            for (const Json& x : c["chans"].items()) chans.push_back(static_cast<int>(x.integer()));
            const std::string align = c["align"].text();
            const int64_t za = compareZero(*a, align, chans), zb = compareZero(*b, align, chans);
            const std::vector<std::string> names(32, "D");
            std::cout << Json::array({za, zb, compareSignals(*a, *b, chans, names, za, zb)}).str() << '\n';
        }
    }
    return 0;
}
