// What the decoders found, in compact arrays that can be searched while more arrives. From the server side of weblogic/decode.py.
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "analysis.h"
#include "json.h"

namespace la {

using RowKey = std::pair<int, int>;                                 // (level in the stack, row of that decoder)

/** The decoder thread adds; the others read. Thread-safe. */
class DecodeStore {
public:
    // ---- the decoder
    /** texts: from the longest to the shortest. The equal ones are stored once. */
    void annotation(RowKey key, int64_t ss, int64_t es, int cls, const std::vector<std::string>& texts);
    void binary(int decoder, int cls, int64_t ss, const void* data, size_t n);
    void meta(int decoder, const std::string& name, Json value);
    void progress(int64_t pos);
    void finish(const std::string& error = "");

    // ---- the rest
    /** Decode.status(): {pos, done, error, version, counts: {"0.1": n}, binary: {"0.0": n}, meta: [[decoder, name, value]...]} */
    Json status() const;
    uint64_t version() const;
    bool done() const;
    /** Decode.view(): what there is to draw in [a, b) when a pixel is spp samples: {"0.1": {"a": [[start, end, class, [texts]]...], "b": [[start, end, n, class]...]}} */
    Json view(double a, double b, double spp) const;
    struct Query {
        bool all = true;                                            // or only `rows`
        std::set<RowKey> rows;
        std::string text;                                           // contained in the longest text, without looking at the case
        int64_t from = 0, to = -1;                                  // samples; to = -1: everything
        std::set<std::pair<int, int>> skip;                         // (decoder, class)
    };
    /** Decode.table(): {total, offset, items: [[start, end, decoder, row, class, text]...], at}. at >= 0: around that sample. */
    Json table(const Query& q, int64_t offset, int limit, double at = -1) const;
    /** Decode.sequence(). more: there were others after the limit. */
    std::vector<Message> sequence(const Query& q, size_t limit, bool& more) const;
    std::vector<uint8_t> bytes(int decoder, int cls, int64_t offset, int64_t limit, int64_t& total, int64_t& sample) const;
    /** server.h_table_csv(): the whole table in a file; info: the description of each decoder of the stack. False if it cannot be written. */
    bool saveCsv(const std::string& path, const Query& q, const Json& info, double rate) const;

private:
    struct Chunk { int64_t width, gap, end; };                     // of 256 annotations: lets view() take them at once
    struct Row {
        std::vector<int64_t> ss, es, far;                           // far: the furthest end so far
        std::vector<uint16_t> cls;
        std::vector<uint32_t> txt;
        std::vector<Chunk> chunks;
        size_t clean = 0;                                           // sorted and with far up to here; the rest as it arrived
        void fix();                                                 // put in order what arrived since the last time
    };
    struct Bytes { std::vector<uint8_t> data; std::vector<int64_t> at, ss; };
    mutable std::mutex lock_;
    mutable std::map<RowKey, Row> rows_;                           // sorted when somebody reads
    std::vector<std::vector<std::string>> texts_;
    std::unordered_multimap<size_t, uint32_t> known_;              // hash of the texts -> index
    std::map<std::pair<int, int>, Bytes> bins_;
    std::vector<std::pair<std::pair<int, std::string>, Json>> metas_;
    int64_t pos_ = 0;
    uint64_t version_ = 0;
    bool done_ = false;
    std::string error_;
    // the last sorted table: scrolling asks for it many times
    struct Sorted;
    mutable std::shared_ptr<Sorted> sorted_;
};

}  // namespace la
