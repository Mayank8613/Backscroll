#pragma once

#include <cstdint>
#include <string>

namespace backscroll {

// One ordered record in the memtable or in a sorted run.
// `sequence` is the store-wide order of the write. A higher sequence wins.
// A tombstone hides the key until a full compaction can drop it.
struct Entry {
  std::string key;
  std::string value;
  uint64_t sequence = 0;
  bool tombstone = false;
};

}  // namespace backscroll
