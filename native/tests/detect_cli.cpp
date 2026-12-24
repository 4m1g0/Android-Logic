// Command line of detect() for compare_detect.py.
//   detect_cli SAMPLES UNIT RATE FOLDER SPEC
// Puts the raw samples of SAMPLES in a new capture in FOLDER and prints detect() of SPEC: {"names": [...], "chans": [...], "a", "b"}.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>

#include "analysis.h"

int main(int argc, char** argv) {
    using la::Json;
    if (argc != 6) {
        std::fprintf(stderr, "usage: detect_cli SAMPLES UNIT RATE FOLDER SPEC\n");
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary | std::ios::ate);
    if (!in) return 2;
    const int unit = std::atoi(argv[2]);
    const int64_t n = static_cast<int64_t>(in.tellg()) / unit;
    in.seekg(0);
    const auto cap = la::Capture::create(argv[4]);
    if (!cap || !cap->begin(unit, std::atoll(argv[3]), n > 0 ? n : 1)) return 2;
    std::vector<char> part(1 << 22);                                // in parts: some captures have gigabytes
    for (int64_t left = n; left > 0;) {
        const int64_t k = std::min<int64_t>(left, static_cast<int64_t>(part.size()) / unit);
        if (!in.read(part.data(), k * unit) || (!cap->write(part.data(), k) && cap->writeError())) return 2;
        left -= k;
    }
    cap->finish();
    const Json spec = Json::parse(argv[5]);
    std::vector<std::string> names;
    std::vector<int> chans;
    for (const Json& x : spec["names"].items()) names.push_back(x.text());
    for (const Json& x : spec["chans"].items()) chans.push_back(static_cast<int>(x.integer()));
    std::puts(la::detect(*cap, names, chans, spec["a"].integer(0), spec["b"].integer(-1)).str().c_str());
    return 0;
}
