// Runs a script of operations on a Capture and prints one line per result, for compare_capture.py.
// capture_cli FOLDER SAMPLES UNIT RATE LIMIT SCRIPT
#include <cstdio>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>

#include "capture.h"

int main(int argc, char** argv) {
    if (argc != 7) return 2;
    const std::string folder = argv[1];
    std::ifstream in(argv[2], std::ios::binary);
    const std::vector<char> samples((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const int unit = std::stoi(argv[3]);
    auto cap = la::Capture::create(folder);
    if (!cap || !cap->begin(unit, std::stoll(argv[4]), std::stoll(argv[5]))) return 3;
    std::ifstream script(argv[6]);
    size_t at = 0;
    std::vector<uint32_t> a(1 << 16), o(1 << 16);
    for (std::string line; std::getline(script, line);) {
        std::istringstream s(line);
        std::string op;
        s >> op;
        if (op == "write") {
            int64_t n;
            s >> n;
            const bool more = cap->write(samples.data() + at, n);
            at += static_cast<size_t>(n) * unit;
            std::cout << cap->count() << ' ' << more << '\n';
        } else if (op == "update") {
            cap->update();
        } else if (op == "cols") {
            int k, n;
            int64_t first;
            s >> k >> first >> n;
            const int got = cap->columns(k, first, n, a.data(), o.data());
            std::cout << got;
            for (int i = 0; i < got; ++i) std::cout << ' ' << a[i] << ',' << o[i];
            std::cout << '\n';
        } else if (op == "next" || op == "prev") {
            int ch;
            int64_t i;
            s >> ch >> i;
            std::cout << (op == "next" ? cap->nextEdge(ch, i) : cap->prevEdge(ch, i)) << '\n';
        } else if (op == "stats") {
            int64_t from, to;
            int n;
            s >> from >> to >> n;
            std::cout << cap->stats(from, to, n).str() << '\n';
        } else if (op == "finish") {
            cap->finish();
        } else if (op == "reopen") {
            cap.reset();
            cap = la::Capture::open(folder);
            if (!cap) return 4;
            std::cout << cap->count() << ' ' << cap->unit() << ' ' << cap->rate() << ' ' << static_cast<int>(cap->state()) << '\n';
        }
    }
    return 0;
}
