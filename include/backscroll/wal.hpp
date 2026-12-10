#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace backscroll {

enum class WalOp : uint8_t { Put = 1, Delete = 2 };

struct WalRecord {
  WalOp op = WalOp::Put;
  uint64_t sequence = 0;
  std::string key;
  std::string value;
};

struct WalRecovery {
  std::vector<WalRecord> records;
  bool tail_was_torn = false;
};

// The journal of writes that are not in a sorted run yet.
// A crash keeps every record that was synced, and ignores a torn last record.
class WriteAheadLog {
 public:
  WriteAheadLog() = default;
  ~WriteAheadLog();

  WriteAheadLog(const WriteAheadLog&) = delete;
  WriteAheadLog& operator=(const WriteAheadLog&) = delete;

  // Opens the log, chops a torn tail, and returns the records that are still valid.
  WalRecovery open(const std::string& path);
  // Returns the number of bytes appended, including the frame header.
  // `sync` forces this record to disk before returning. Otherwise the bytes sit
  // in the file until `sync()` so several records can share one fsync.
  uint64_t append(const WalRecord& record, bool sync);
  void sync();
  void reset();
  uint64_t size() const { return end_; }
  bool is_open() const { return fd_ >= 0; }

 private:
  int fd_ = -1;
  uint64_t end_ = 0;
  uint64_t synced_end_ = 0;
};

}  // namespace backscroll
