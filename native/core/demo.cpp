// A pretend analyzer with real protocols on its inputs, to try everything without hardware. From weblogic/demo.py.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>

#include "device.h"

// The times have to be rounded as Python does, or an edge can fall one sample away.
#ifdef __clang__
#pragma clang fp contract(off)
#endif

namespace la {
namespace {

constexpr double kPeriod = 0.2;

struct Line {
    int start, level;
    std::vector<double> edges;
    explicit Line(int v) : start(v), level(v) {}
    void to(double t, int v) {
        if (v != level) edges.push_back(t), level = v;
    }
};

void uart(Line& line, double t, const std::string& data, double baud) {
    for (unsigned char b : data)
        for (int k = 0; k < 10; ++k) {
            line.to(t, k == 0 ? 0 : k == 9 ? 1 : b >> (k - 1) & 1);
            t += 1 / baud;
        }
}

void i2c(Line& scl, Line& sda, double t, int addr, bool read, const std::vector<uint8_t>& data, double f = 100000) {
    const double q = 0.25 / f;
    sda.to(t, 1); scl.to(t + q, 1); sda.to(t + 2 * q, 0); scl.to(t + 3 * q, 0);
    t += 4 * q;
    for (size_t i = 0; i <= data.size(); ++i) {
        const int b = i ? data[i - 1] : addr << 1 | read;
        const int ack = read && i == data.size() ? 1 : 0;
        for (int k = 7; k >= -1; --k) {
            sda.to(t, k < 0 ? ack : b >> k & 1); scl.to(t + q, 1); scl.to(t + 3 * q, 0);
            t += 4 * q;
        }
    }
    sda.to(t, 0); scl.to(t + q, 1); sda.to(t + 2 * q, 1);
}

double spi(Line& cs, Line& clk, Line& mosi, Line& miso, double t, const std::string& out, const std::string& back, double f = 1000000) {
    cs.to(t, 0);
    t += 2 / f;
    for (size_t i = 0; i < std::min(out.size(), back.size()); ++i) {
        const int a = static_cast<unsigned char>(out[i]), b = static_cast<unsigned char>(back[i]);
        for (int k = 7; k >= 0; --k) {
            mosi.to(t, a >> k & 1); miso.to(t, b >> k & 1);
            clk.to(t + 0.5 / f, 1); clk.to(t + 1 / f, 0);
            t += 1 / f;
        }
        t += 0.5 / f;
    }
    cs.to(t + 1 / f, 1);
    return t + 4 / f;
}

}  // namespace

std::vector<uint8_t> demoPattern(int64_t rate) {
    const int64_t total = std::llrint(kPeriod * static_cast<double>(rate));
    if (total <= 0) return {};
    std::vector<Line> lines;
    for (int v : {1, 1, 1, 1, 0, 0, 0, 0}) lines.emplace_back(v);
    Line &tx = lines[0], &scl = lines[1], &sda = lines[2], &cs = lines[3], &clk = lines[4], &mosi = lines[5], &miso = lines[6], &pwm = lines[7];
    for (int i = 0; i < 4; ++i) {
        const double base = 0.004 + i * 0.049, temp = 21.5 + i * 0.25;
        char line[32];
        std::snprintf(line, sizeof line, "temp=%.2fC ok\r\n", temp);
        uart(tx, base, line, 115200);
        const int raw = static_cast<int>(temp * 2) << 7;
        i2c(scl, sda, base + 0.004, 0x48, true, {static_cast<uint8_t>(raw >> 8), static_cast<uint8_t>(raw)});
        const double t = spi(cs, clk, mosi, miso, base + 0.008, std::string("\x9f\0\0\0", 4), std::string("\0\xc2\x20\x15", 4));
        const std::string text = "Lizard Logic demo page " + std::to_string(i);
        spi(cs, clk, mosi, miso, t + 20e-6, std::string{3, 0, static_cast<char>(i), 0} + std::string(text.size(), '\0'), std::string(4, '\0') + text);
    }
    const int n = static_cast<int>(std::llrint(kPeriod * 1000));
    for (int i = 0; i < n; ++i) {
        const double duty = 0.5 + 0.4 * std::sin(2 * 3.141592653589793 * i / n);
        pwm.to(i * 1e-3 + 1e-5, 1); pwm.to((i + duty) * 1e-3, 0);
    }
    std::vector<uint8_t> a(static_cast<size_t>(total), 0), flips;
    for (int ch = 0; ch < 8; ++ch) {
        flips.assign(a.size(), 0);
        for (double t : lines[ch].edges) flips[std::min<int64_t>(static_cast<int64_t>(std::ceil(t * static_cast<double>(rate))), total - 1)] ^= 1;
        int level = lines[ch].start;
        for (size_t i = 0; i < a.size(); ++i) {
            level ^= flips[i];
            a[i] |= static_cast<uint8_t>(level << ch);
        }
    }
    return a;
}

void runDemo(int64_t rate, Recorder& rec) {
    const std::vector<uint8_t> p = demoPattern(rate);
    if (p.empty()) return;
    const int64_t len = static_cast<int64_t>(p.size()), step = std::max<int64_t>(1, rate / 50);
    std::vector<uint8_t> chunk;
    const auto t0 = std::chrono::steady_clock::now();
    for (int64_t i = 0;;) {
        chunk.clear();
        for (int64_t at = i % len; static_cast<int64_t>(chunk.size()) < step; at = 0)
            chunk.insert(chunk.end(), p.begin() + at, p.begin() + std::min<int64_t>(len, at + step - static_cast<int64_t>(chunk.size())));
        if (!rec.feed(chunk.data(), step)) return;
        i += step;
        std::this_thread::sleep_until(t0 + std::chrono::duration<double>(static_cast<double>(i) / static_cast<double>(rate)));
    }
}

}  // namespace la
