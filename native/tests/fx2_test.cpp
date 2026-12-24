// The FX2 source against an imitation of libusb and of the analyzer. From the root of the project:
//   g++ -std=c++17 -Wall -Wextra -O2 -Inative/core -Inative/third_party/libusb native/core/{fx2,capture,trigger,triggers}.cpp
//       native/tests/fx2_test.cpp -o build/host/fx2_test -pthread && build/host/fx2_test
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <thread>

#include "device.h"
#include "libusb.h"

// ---------------------------------------------------------------- the imitation
/** An FX2 that behaves like the real one: without firmware it only accepts memory writes; with it, it disconnects and comes back. */
struct Fake {
    bool loaded = false, denied = false, busy = false;
    int64_t diesAfter = -1, unpluggedAt = -1;       // samples after which it sends nothing, or is gone
    int accepts = 1000;                             // transfers that fit in the memory of usbfs
    bool shortOnes = false;                         // every transfer comes incomplete, with a timeout
    la::Capture* stopIn = nullptr;                  // asks for the stop after stopAt samples
    int64_t stopAt = 0;
    // what happened
    std::vector<uint8_t> ram = std::vector<uint8_t>(65536), cmd;
    std::vector<int> writes;                        // lengths of the memory writes
    int cpu = 1, loads = 0, released = 0, most = 0, freed = 0, allocated = 0;
    bool noDiscovery = false, orderOk = true;
    int64_t sent = 0;
    std::deque<libusb_transfer*> queue;
    std::set<libusb_transfer*> cancelled;
};
static Fake fake;
static int dummy;

extern "C" {
int LIBUSB_CALLV libusb_set_option(libusb_context* ctx, libusb_option option, ...) {
    fake.noDiscovery = !ctx && option == LIBUSB_OPTION_NO_DEVICE_DISCOVERY;
    return 0;
}
int libusb_init(libusb_context** ctx) { return *ctx = reinterpret_cast<libusb_context*>(&dummy), 0; }
void libusb_exit(libusb_context*) {}
int libusb_wrap_sys_device(libusb_context*, intptr_t, libusb_device_handle** h) {
    if (fake.denied) return LIBUSB_ERROR_ACCESS;
    return *h = reinterpret_cast<libusb_device_handle*>(&dummy), 0;
}
void libusb_close(libusb_device_handle*) {}
int libusb_set_auto_detach_kernel_driver(libusb_device_handle*, int) { return 0; }
libusb_device* libusb_get_device(libusb_device_handle*) { return reinterpret_cast<libusb_device*>(&dummy); }
int libusb_get_device_descriptor(libusb_device*, libusb_device_descriptor* d) {
    *d = {};
    d->idVendor = 0x0925, d->idProduct = 0x3881;
    d->iManufacturer = fake.loaded ? 1 : 0, d->iProduct = fake.loaded ? 2 : 0;
    return 0;
}
int libusb_get_string_descriptor_ascii(libusb_device_handle*, uint8_t index, unsigned char* data, int length) {
    return std::snprintf(reinterpret_cast<char*>(data), static_cast<size_t>(length), "%s", index == 1 ? "sigrok" : "fx2lafw");
}
int libusb_set_configuration(libusb_device_handle*, int) { return fake.busy ? LIBUSB_ERROR_BUSY : 0; }
int libusb_claim_interface(libusb_device_handle*, int) { return fake.busy ? LIBUSB_ERROR_BUSY : 0; }
int libusb_release_interface(libusb_device_handle*, int) { return ++fake.released, 0; }
int libusb_control_transfer(libusb_device_handle*, uint8_t type, uint8_t request, uint16_t value, uint16_t, unsigned char* data, uint16_t length, unsigned) {
    if (type == 0xc0) {
        if (request != 0xb0 || !fake.loaded || length != 2) return LIBUSB_ERROR_PIPE;
        return data[0] = 1, data[1] = 3, 2;
    }
    if (type != 0x40) return LIBUSB_ERROR_PIPE;
    if (request == 0xa0 && value == 0xe600) {
        const bool starts = fake.cpu == 1 && data[0] == 0 && std::any_of(fake.ram.begin(), fake.ram.end(), [](uint8_t b) { return b != 0; });
        fake.cpu = data[0];
        if (starts) return fake.loaded = true, ++fake.loads, LIBUSB_ERROR_NO_DEVICE;          // gone before answering
    } else if (request == 0xa0) {
        fake.orderOk = fake.orderOk && fake.cpu == 1 && value + length <= 65536;             // written with the processor stopped
        std::memcpy(fake.ram.data() + value, data, length);
        fake.writes.push_back(length);
    } else if (request == 0xb1) {
        fake.orderOk = fake.orderOk && fake.loaded && !fake.queue.empty();                   // the transfers have to be waiting
        fake.cmd.assign(data, data + length);
    }
    return length;
}
libusb_transfer* libusb_alloc_transfer(int) { return ++fake.allocated, static_cast<libusb_transfer*>(std::calloc(1, sizeof(libusb_transfer))); }
void libusb_free_transfer(libusb_transfer* t) { ++fake.freed, std::free(t); }
int libusb_submit_transfer(libusb_transfer* t) {
    if (static_cast<int>(fake.queue.size()) >= fake.accepts) return LIBUSB_ERROR_NO_MEM;
    fake.orderOk = fake.orderOk && t->endpoint == 0x82 && t->length % 512 == 0;
    fake.queue.push_back(t);
    fake.most = std::max(fake.most, static_cast<int>(fake.queue.size()));
    return 0;
}
int libusb_cancel_transfer(libusb_transfer* t) { return fake.cancelled.insert(t), 0; }
int libusb_handle_events_timeout(libusb_context*, timeval*) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    // nothing arrives before the start command, but what is cancelled always comes back
    for (int i = 0; i < 4 && !(fake.cmd.empty() && fake.cancelled.empty()) && !fake.queue.empty(); ++i) {
        libusb_transfer* t = fake.queue.front();
        fake.queue.pop_front();
        t->actual_length = 0;
        if (fake.cancelled.erase(t)) {
            t->status = LIBUSB_TRANSFER_CANCELLED;
        } else if (fake.unpluggedAt >= 0 && fake.sent >= fake.unpluggedAt) {
            t->status = LIBUSB_TRANSFER_NO_DEVICE;
        } else if (fake.diesAfter >= 0 && fake.sent >= fake.diesAfter) {
            t->status = LIBUSB_TRANSFER_TIMED_OUT;
        } else {
            const int n = fake.shortOnes ? t->length / 2 + 3 : t->length;
            for (int k = 0; k < n; ++k) t->buffer[k] = static_cast<uint8_t>((fake.sent + k) >> 3);
            t->status = fake.shortOnes ? LIBUSB_TRANSFER_TIMED_OUT : LIBUSB_TRANSFER_COMPLETED;
            t->actual_length = n;
            fake.sent += n;
            if (fake.stopIn && fake.sent >= fake.stopAt) fake.stopIn->requestStop();
        }
        t->callback(t);
    }
    return 0;
}
const char* libusb_error_name(int code) { return code == LIBUSB_ERROR_IO ? "LIBUSB_ERROR_IO" : "LIBUSB_ERROR"; }
}

// ---------------------------------------------------------------- the tests
static int failures = 0;
static void check(bool ok, const char* what, const std::string& got = "") {
    std::printf("%s %s %s\n", ok ? "ok  " : "FAIL", what, got.c_str());
    failures += !ok;
}

static std::string folder;
static std::shared_ptr<la::Capture> newCapture() {
    static int n = 0;
    auto c = la::Capture::create(folder + "/c" + std::to_string(n++));
    if (!c) std::exit(1);
    return c;
}

static std::shared_ptr<la::Capture> sample(std::shared_ptr<la::Capture> c, int64_t rate = 24000000, int64_t limit = 1000000, const char* trigger = nullptr) {
    la::Recorder rec(c, rate, limit, trigger ? la::makeTrigger(la::Json::parse(trigger), rate) : nullptr, 0.1);
    std::string error;
    {
        la::Fx2 a;
        error = a.open(7);
        if (error.empty()) error = a.run(rate, rec);
    }
    rec.close(error);
    check(fake.freed == fake.allocated && fake.orderOk, "transfers freed, everything in order");
    return c;
}

static void reset(bool loaded = true) {
    fake = Fake();
    fake.loaded = loaded;
}

// The samples are the ones sent, from `from`, without holes.
static bool counts(const la::Capture& c, int64_t from = 0) {
    for (int64_t i = 0; i < c.count(); ++i)
        if (c.data()[i] != static_cast<uint8_t>((from + i) >> 3)) return false;
    return true;
}

int main() {
    const char* tmp = std::getenv("TMPDIR");
    std::string pattern = std::string(tmp ? tmp : "/tmp") + "/fx2_test.XXXXXX";
    if (!mkdtemp(&pattern[0])) return 1;
    folder = pattern;

    std::ifstream in("native/third_party/fx2lafw/fx2lafw-saleae-logic.fw", std::ios::binary);
    const std::vector<uint8_t> fw{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    check(!fw.empty(), "firmware read");
    reset(false);
    {
        la::Fx2 a;
        check(a.open(7).empty() && fake.noDiscovery, "opens without looking for devices");
        check(!a.ready(), "without firmware");
        const std::string e = a.load(fw);
        check(e.empty(), "firmware loaded although the device leaves at the last write", e);
        check(fake.loads == 1 && fake.cpu == 0 && std::equal(fw.begin(), fw.end(), fake.ram.begin()), "memory and processor");
        bool pieces = fake.writes.size() == (fw.size() + 4095) / 4096;
        for (size_t i = 0; i + 1 < fake.writes.size(); ++i) pieces = pieces && fake.writes[i] == 4096;
        check(pieces && fake.orderOk, "in pieces of 4096");
        check(a.open(8).empty() && a.ready(), "comes back ready");
    }
    reset(false);
    fake.busy = true;
    {
        la::Fx2 a;
        a.open(7);
        const std::string e = a.load(fw);
        check(e.find("Another app") != std::string::npos, "busy", e);
    }

    reset();
    auto c = sample(newCapture());
    check(c->state() == la::State::Done && c->count() == 1000000 && counts(*c), "a good capture", c->message());
    check(fake.cmd == std::vector<uint8_t>({0x40, 0, 1}) && fake.most == 32 && fake.released == 1, "48 MHz / 2, 32 transfers, released");

    for (int64_t rate : {20000, 25000, 50000, 100000, 200000, 250000, 500000, 1000000, 2000000, 3000000, 4000000, 6000000, 8000000, 12000000, 16000000, 24000000}) {
        const std::vector<uint8_t> cmd = la::fx2StartCommand(rate);
        bool ok = cmd.size() == 3;
        if (ok) ok = ((cmd[0] & 0x40) ? 48000000 : 30000000) == rate * ((cmd[1] << 8 | cmd[2]) + 1) && cmd[1] < 6;
        reset();
        c = sample(newCapture(), rate, 2000);
        check(ok && fake.cmd == cmd && c->count() == 2000 && counts(*c), "rate", std::to_string(rate) + " " + c->message());
    }
    check(la::fx2StartCommand(7000000).empty() && la::fx2StartCommand(0).empty(), "impossible rates");

    reset();
    c = sample(newCapture(), 24000000, 5000, R"({"7": "r"})");
    check(c->count() == 5000 && c->trigger() == 500 && !(c->data()[499] >> 7) && c->data()[500] >> 7, "trigger", c->message());

    reset();
    fake.diesAfter = 600000;
    c = sample(newCapture(), 24000000, 5000000);
    check(c->state() == la::State::Failed && c->message().find("stopped sending") != std::string::npos && c->count() > 0 && counts(*c), "it stops sending",
          c->message());
    reset();
    fake.unpluggedAt = 600000;
    c = sample(newCapture(), 24000000, 5000000);
    check(c->state() == la::State::Failed && c->message().find("unplugged") != std::string::npos && c->count() > 0 && counts(*c), "unplugged", c->message());
    reset();
    fake.denied = true;
    c = sample(newCapture());
    check(c->state() == la::State::Failed && c->message().find("No permission") != std::string::npos && !c->count(), "no permission", c->message());

    reset();
    fake.shortOnes = true;
    c = sample(newCapture());
    check(c->state() == la::State::Done && c->count() == 1000000 && counts(*c), "short transfers", c->message());

    reset();
    fake.accepts = 3;
    c = sample(newCapture());
    check(c->state() == la::State::Done && c->count() == 1000000 && counts(*c) && fake.most == 3, "little usbfs memory", c->message());
    reset();
    fake.accepts = 1;
    c = sample(newCapture());
    check(c->state() == la::State::Failed && c->message().find("USB memory") != std::string::npos, "no usbfs memory", c->message());

    reset();
    c = newCapture();
    fake.stopIn = c.get();
    fake.stopAt = 1000000;
    sample(c, 24000000, 50000000);
    check(c->state() == la::State::Done && c->count() > 0 && c->count() < 50000000 && counts(*c), "stopped", c->message());

    std::filesystem::remove_all(folder);
    std::puts(failures ? "FX2: FAILURES" : "FX2: ALL OK");
    return failures != 0;
}
