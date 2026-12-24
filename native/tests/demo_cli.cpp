// For compare_demo.py: `demo_cli RATE` writes one period of the demo signals; `demo_cli RATE N FOLDER`, the N samples that runDemo records.
#include <cstdio>
#include <cstdlib>

#include "device.h"

int main(int argc, char** argv) {
    if (argc != 2 && argc != 4) return 2;
    const int64_t rate = std::atoll(argv[1]);
    if (argc == 2) {
        const std::vector<uint8_t> p = la::demoPattern(rate);
        return std::fwrite(p.data(), 1, p.size(), stdout) != p.size();
    }
    auto cap = la::Capture::create(argv[3]);
    if (!cap) return 1;
    la::Recorder rec(cap, rate, std::atoll(argv[2]), nullptr, 0);
    la::runDemo(rate, rec);
    rec.close();
    const size_t n = static_cast<size_t>(cap->count());
    return std::fwrite(cap->data(), 1, n, stdout) != n;
}
