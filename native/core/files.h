// Reading and writing captures: sigrok sessions (.sr), VCD, CSV and raw samples. From weblogic/files.py.
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "capture.h"
#include "json.h"

namespace la {

/**
 * Imports a file into a new capture (Capture::create, not begun), and finishes it. name: the original one, for the extension.
 * opts: {"rate", "channels"} for CSV and raw. Returns {"names": [...], "used": [...]?, "setup": {...}|null}.
 * Throws std::runtime_error with a text for the user.
 */
Json loadFile(const std::string& path, const std::string& name, Capture& cap, const Json& opts);

struct SaveChannel { int bit; std::string name; };
/** fmt: "sr", "vcd", "csv" or "raw"; samples [a, b); every: CSV with all the samples and not only the changes. Throws std::runtime_error. */
void saveFile(const Capture& cap, const std::string& path, const std::string& fmt, const std::vector<SaveChannel>& chans, int64_t a, int64_t b,
              const Json& setup, bool every);

}  // namespace la
