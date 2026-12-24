// Guess the protocols of a capture (weblogic/detect.py) and find what changed between two (weblogic/compare.py).
#pragma once
#include <cstdint>
#include <string>
#include <tuple>
#include <vector>

#include "capture.h"
#include "json.h"

namespace la {

/** detect.detect(): {"found": [...], "unknown": [...], "quiet": [...], "notes": [...]}, with the same keys and texts as the original. b = -1: to the end. */
Json detect(const Capture& cap, const std::vector<std::string>& names, const std::vector<int>& chans, int64_t a = 0, int64_t b = -1);

/** compare.zero(): the sample of each capture that is the same moment. align: "trigger" or "activity". */
int64_t compareZero(Capture& cap, const std::string& align, const std::vector<int>& chans);
/** compare.signals() */
Json compareSignals(Capture& a, Capture& b, const std::vector<int>& chans, const std::vector<std::string>& names, int64_t za, int64_t zb);
struct Message { int64_t start, end; int decoder, row; std::string text; };        // as DecodeStore::sequence gives them
/** compare.decoded() */
Json compareDecoded(const std::vector<Message>& a, const std::vector<Message>& b, double ra, double rb, int64_t za, int64_t zb, bool more);

}  // namespace la
