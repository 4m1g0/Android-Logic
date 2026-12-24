// Command line of files.h for compare_files.py.
//   files_cli IN NAME FOLDER OPTIONS [OUT SPEC]
// Loads IN into a new capture in FOLDER and, with OUT, saves it as SPEC says: {"format", "channels": [[bit, name]...], "a", "b", "setup", "every"}.
// Prints {"unit", "rate", "count", "result"}, or {"error"} with status 1.
#include <clocale>
#include <cstdio>

#include "files.h"

int main(int argc, char** argv) {
    using la::Json;
    std::setlocale(LC_ALL, "");                    // numbers must not depend on it
    if (argc != 5 && argc != 7) {
        std::fprintf(stderr, "usage: files_cli IN NAME FOLDER OPTIONS [OUT SPEC]\n");
        return 2;
    }
    Json out = Json::object();
    int status = 0;
    try {
        const auto cap = la::Capture::create(argv[3]);
        if (!cap) throw std::runtime_error("cannot make the folder");
        Json result = la::loadFile(argv[1], argv[2], *cap, Json::parse(argv[4]));
        out.set("unit", cap->unit());
        out.set("rate", cap->rate());
        out.set("count", cap->count());
        out.set("result", std::move(result));
        if (argc == 7) {
            const Json spec = Json::parse(argv[6]);
            std::vector<la::SaveChannel> chans;
            for (const Json& c : spec["channels"].items()) chans.push_back({static_cast<int>(c[size_t(0)].integer()), c[size_t(1)].text()});
            la::saveFile(*cap, argv[5], spec["format"].text(), chans, spec["a"].integer(0), spec["b"].integer(cap->count()), spec["setup"],
                         spec["every"].boolean());
        }
    } catch (const std::runtime_error& e) {        // anything else is a bug: let it crash
        out = Json::object();
        out.set("error", e.what());
        status = 1;
    }
    std::puts(out.str().c_str());
    return status;
}
