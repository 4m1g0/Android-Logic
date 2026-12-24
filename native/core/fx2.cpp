// FX2 logic analyzers (Saleae Logic and clones) through libusb, on the file descriptor that Android gives. From weblogic/fx2.py.
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <new>
#include <thread>

#include "device.h"
#include "libusb.h"

namespace la {
namespace {

constexpr uint8_t kVendorOut = 0x40, kVendorIn = 0xc0, kCmdVersion = 0xb0, kCmdStart = 0xb1, kCmdRam = 0xa0, kEpIn = 0x82;
constexpr uint16_t kCpuCs = 0xe600;
constexpr int kQueued = 32;
constexpr size_t kMostMemory = 256u << 20;          // of buffers waiting to be stored

const char* const kNotConnected = "The analyzer is not connected.";
const char* const kUnplugged = "The analyzer was unplugged.";

std::string usbError(int code) {
    switch (code) {
        case LIBUSB_ERROR_BUSY: return "Another app is using the analyzer.";
        case LIBUSB_ERROR_NO_DEVICE: return kUnplugged;
        case LIBUSB_ERROR_ACCESS: return "No permission to use the USB device. Unplug the analyzer, plug it in again and allow the access.";
        default: return std::string("USB error: ") + libusb_error_name(code);
    }
}

/** What the USB thread (the one of run) and the storing thread share. */
struct Stream {
    struct Slot {
        Stream* stream;
        libusb_transfer* transfer = nullptr;
        bool submitted = false;
    };
    struct Chunk {
        uint8_t* data;
        int length;
    };
    int size = 0;
    std::vector<Slot> slots;
    // only the USB thread
    int live = 0, accepted = 0, empty = 0;
    std::string error;
    size_t allocated = 0;
    std::vector<std::unique_ptr<uint8_t[]>> buffers;
    // both
    std::atomic<bool> end{false};
    std::mutex lock;
    std::condition_variable arrived;
    std::vector<uint8_t*> spare;
    std::vector<Chunk> filled;
    bool closed = false;
    std::string storeError;                          // read after joining

    uint8_t* buffer() {
        {
            std::lock_guard<std::mutex> g(lock);
            if (!spare.empty()) {
                uint8_t* b = spare.back();
                spare.pop_back();
                return b;
            }
        }
        if (allocated + size > kMostMemory) return nullptr;
        std::unique_ptr<uint8_t[]> b(new (std::nothrow) uint8_t[size]);
        if (!b) return nullptr;
        allocated += size;
        buffers.push_back(std::move(b));
        return buffers.back().get();
    }

    void fail(const std::string& text) {
        error = text;
        end = true;
    }

    void store(Recorder& rec) {
        std::vector<Chunk> batch;
        bool full = false;
        for (;;) {
            {
                std::unique_lock<std::mutex> g(lock);
                arrived.wait(g, [this] { return closed || !filled.empty(); });
                if (filled.empty()) return;          // closed, and what arrived before an error is kept
                batch.swap(filled);
            }
            for (const Chunk& c : batch) {
                try {
                    if (!full && !rec.feed(c.data, c.length)) full = true, end = true;
                } catch (const std::exception& e) {
                    storeError = std::string("The capture could not be written: ") + e.what();
                    full = true, end = true;
                }
                std::lock_guard<std::mutex> g(lock);
                spare.push_back(c.data);
            }
            batch.clear();
        }
    }

    void done(Slot& s) {
        libusb_transfer* t = s.transfer;
        s.submitted = false;
        if (!end) {
            const int k = t->actual_length;
            if (t->status == LIBUSB_TRANSFER_NO_DEVICE) {
                fail(kUnplugged);
            } else if (k && (t->status == LIBUSB_TRANSFER_COMPLETED || t->status == LIBUSB_TRANSFER_TIMED_OUT)) {
                empty = 0;
                uint8_t* next = buffer();
                if (!next) {
                    fail("The phone does not keep up with writing the capture at this rate: too much data is waiting. Use a lower rate.");
                } else {
                    {
                        std::lock_guard<std::mutex> g(lock);
                        filled.push_back({t->buffer, k});
                    }
                    arrived.notify_one();
                    t->buffer = next;
                }
            } else if (++empty > 2 * accepted) {
                fail("The analyzer stopped sending: at this rate the USB port or the phone does not keep up. "
                     "Use a lower rate, or connect it straight to the phone without a hub.");
            }
        }
        if (!end) {
            const int r = libusb_submit_transfer(t);
            if (!r) {
                s.submitted = true;
                return;
            }
            // Android gives little memory to usbfs: go on with fewer transfers while there are two
            if (r != LIBUSB_ERROR_NO_MEM || live <= 2) fail(usbError(r));
        }
        --live;
    }
};

void LIBUSB_CALL transferDone(libusb_transfer* t) {
    auto* s = static_cast<Stream::Slot*>(t->user_data);
    s->stream->done(*s);
}

int handleEvents(libusb_context* ctx) {
    timeval tv{0, 50000};
    const int r = libusb_handle_events_timeout(ctx, &tv);
    return r == LIBUSB_ERROR_INTERRUPTED ? 0 : r;
}

}  // namespace

struct Fx2::Impl {
    libusb_context* ctx = nullptr;
    libusb_device_handle* h = nullptr;
    bool claimed = false;
    ~Impl() {
        if (h) {
            if (claimed) libusb_release_interface(h, 0);
            libusb_close(h);
        }
        if (ctx) libusb_exit(ctx);
    }
};

Fx2::~Fx2() { delete p_; }

std::string Fx2::open(int fd) {
    delete p_;
    p_ = nullptr;
    auto p = std::make_unique<Impl>();
    libusb_set_option(nullptr, LIBUSB_OPTION_NO_DEVICE_DISCOVERY);          // Android does not let libusb look for devices
    int r = libusb_init(&p->ctx);
    if (r < 0) return usbError(r);
    r = libusb_wrap_sys_device(p->ctx, fd, &p->h);
    if (r < 0) return r == LIBUSB_ERROR_NO_DEVICE ? kNotConnected : usbError(r);
    libusb_set_auto_detach_kernel_driver(p->h, 1);
    p_ = p.release();
    return "";
}

bool Fx2::ready() {
    if (!p_) return false;
    libusb_device_descriptor d{};
    if (libusb_get_device_descriptor(libusb_get_device(p_->h), &d) < 0) return false;
    auto is = [this](uint8_t index, const char* want) {
        unsigned char s[64] = {};
        return index && libusb_get_string_descriptor_ascii(p_->h, index, s, sizeof s) > 0 && !std::strcmp(reinterpret_cast<char*>(s), want);
    };
    return is(d.iManufacturer, "sigrok") && is(d.iProduct, "fx2lafw");
}

std::string Fx2::load(const std::vector<uint8_t>& firmware) {
    if (!p_) return kNotConnected;
    auto write = [this](uint16_t address, const uint8_t* data, size_t n) {
        return libusb_control_transfer(p_->h, kVendorOut, kCmdRam, address, 0, const_cast<uint8_t*>(data), static_cast<uint16_t>(n), 500);
    };
    int r = libusb_set_configuration(p_->h, 1);
    if (r < 0) return usbError(r);
    const uint8_t stop = 1, go = 0;
    if ((r = write(kCpuCs, &stop, 1)) < 0) return usbError(r);                         // stop the processor
    for (size_t i = 0; i < firmware.size(); i += 4096)
        if ((r = write(static_cast<uint16_t>(i), firmware.data() + i, std::min<size_t>(4096, firmware.size() - i))) < 0) return usbError(r);
    r = write(kCpuCs, &go, 1);                                                         // and run what was loaded
    // it may disconnect before answering
    return r < 0 && r != LIBUSB_ERROR_NO_DEVICE && r != LIBUSB_ERROR_IO ? usbError(r) : "";
}

std::string Fx2::run(int64_t rate, Recorder& rec) {
    if (!p_) return kNotConnected;
    uint8_t version[2] = {};
    int r = libusb_control_transfer(p_->h, kVendorIn, kCmdVersion, 0, 0, version, 2, 500);
    if (r < 0) return usbError(r);
    if (r != 2 || version[0] != 1)
        return "unknown firmware version " + std::to_string(version[0]) + "." + std::to_string(version[1]) + ": unplug the analyzer and plug it in again";
    if (!p_->claimed) {
        if ((r = libusb_claim_interface(p_->h, 0)) < 0) return usbError(r);
        p_->claimed = true;
    }
    std::vector<uint8_t> cmd = fx2StartCommand(rate);
    if (cmd.empty()) return "this analyzer cannot sample at " + std::to_string(rate) + " Hz";

    const int64_t ms = std::max<int64_t>(1, rate / 1000);
    auto st = std::make_unique<Stream>();
    st->size = static_cast<int>((10 * ms + 511) / 512 * 512);                          // 10 ms each
    const int n = static_cast<int>(std::max<int64_t>(2, std::min<int64_t>(kQueued, 500 * ms / st->size)));
    const unsigned timeout = static_cast<unsigned>(st->size * static_cast<int64_t>(n) / ms * 5 / 4 + 100);
    st->slots.assign(n, Stream::Slot{st.get()});

    std::thread storing([&] { st->store(rec); });
    // after starting the other thread, which would inherit it
    const auto tid = static_cast<id_t>(syscall(SYS_gettid));
    const int priority = getpriority(PRIO_PROCESS, tid);
    setpriority(PRIO_PROCESS, tid, -16);

    for (Stream::Slot& s : st->slots) {
        uint8_t* b = st->buffer();
        s.transfer = b ? libusb_alloc_transfer(0) : nullptr;
        r = LIBUSB_ERROR_NO_MEM;
        if (s.transfer) {
            libusb_fill_bulk_transfer(s.transfer, p_->h, kEpIn, b, st->size, transferDone, &s, timeout);
            r = libusb_submit_transfer(s.transfer);
        }
        if (r) break;
        s.submitted = true;
        ++st->live;
    }
    st->accepted = st->live;
    if (st->accepted < n && (r != LIBUSB_ERROR_NO_MEM || st->accepted < 2))
        st->fail(r == LIBUSB_ERROR_NO_MEM ? "The phone has not enough USB memory for this rate. Use a lower rate." : usbError(r));
    if (!st->end) {
        r = libusb_control_transfer(p_->h, kVendorOut, kCmdStart, 0, 0, cmd.data(), static_cast<uint16_t>(cmd.size()), 500);
        if (r < 0) st->fail(usbError(r));
    }
    while (st->live && !st->end) {
        if ((r = handleEvents(p_->ctx)) < 0) st->fail(usbError(r));
        if (rec.stopped()) st->end = true;
    }

    st->end = true;
    for (Stream::Slot& s : st->slots)
        if (s.submitted) libusb_cancel_transfer(s.transfer);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (st->live > 0 && std::chrono::steady_clock::now() < until)
        if (handleEvents(p_->ctx) < 0) break;
    {
        std::lock_guard<std::mutex> g(st->lock);
        st->closed = true;
    }
    st->arrived.notify_one();
    storing.join();
    setpriority(PRIO_PROCESS, tid, priority);

    const std::string error = !st->storeError.empty() ? st->storeError : st->error;
    for (Stream::Slot& s : st->slots)
        if (s.transfer && !s.submitted) libusb_free_transfer(s.transfer);
    if (st->live > 0) st.release();                  // a transfer that never ended still points into it: leak rather than free under libusb
    return error;
}

std::vector<uint8_t> fx2StartCommand(int64_t rate) {
    for (const auto& [flag, clock] : {std::pair<uint8_t, int64_t>{0x40, 48000000}, {0x00, 30000000}})
        if (rate > 0 && clock % rate == 0 && clock / rate - 1 <= 6 * 256) {
            const int64_t delay = clock / rate - 1;
            return {flag, static_cast<uint8_t>(delay >> 8), static_cast<uint8_t>(delay)};
        }
    return {};
}

}  // namespace la
