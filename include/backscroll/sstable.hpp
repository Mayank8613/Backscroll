#pragma once

#include "backscroll/bloom.hpp"
#include "backscroll/entry.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace backscroll {

struct TableInfo {
  std::string path;
  std::string smallest;
  std::string largest;
  uint64_t bytes = 0;
  uint64_t entries = 0;
};

// Builds one immutable, sorted run. Keys must be added in order.
class TableWriter {
 public:
  TableWriter(std::string path, int bits_per_key, size_t block_bytes);
  ~TableWriter();

  TableWriter(const TableWriter&) = delete;
  TableWriter& operator=(const TableWriter&) = delete;

  void add(std::string_view key, std::string_view value, uint64_t sequence, bool tombstone);
  TableInfo finish();

  size_t pending_bytes() const { return offset_ + block_.size(); }
  uint64_t count() const { return count_; }

 private:
  void flush_block();

  std::string path_;
  int fd_ = -1;
  int bits_per_key_ = 10;
  size_t block_bytes_ = 4096;
  bool finished_ = false;
  bool have_last_ = false;
  uint64_t offset_ = 0;
  uint64_t count_ = 0;
  std::string block_;
  std::string first_of_block_;
  std::string last_key_;
  std::string smallest_;
  std::string largest_;
  std::vector<KeyHash> hashes_;

  struct BlockRef {
    std::string first_key;
    uint64_t offset = 0;
    uint32_t size = 0;
  };
  std::vector<BlockRef> index_;
};

struct BlockLookup {
  bool consulted_bloom = false;
  bool bloom_rejected = false;
  std::optional<Entry> entry;
};

// Reads one sorted run. The index and the bloom filter stay in memory.
// Data blocks are read when a lookup needs them.
class TableReader {
 public:
  explicit TableReader(std::string path);
  ~TableReader();

  TableReader(const TableReader&) = delete;
  TableReader& operator=(const TableReader&) = delete;

  BlockLookup get(std::string_view key) const;

  class Iterator {
   public:
    Iterator() = default;
    bool valid() const { return armed_ && pos_ < block_.size(); }
    const Entry& entry() const { return block_[pos_]; }
    void next();

   private:
    friend class TableReader;
    const TableReader* table_ = nullptr;
    size_t block_index_ = 0;
    size_t pos_ = 0;
    bool armed_ = false;
    std::vector<Entry> block_;
    void load(size_t block_index);
  };

  Iterator seek(std::string_view key) const;

  const std::string& smallest() const { return smallest_; }
  const std::string& largest() const { return largest_; }
  uint64_t entry_count() const { return entry_count_; }
  const std::string& path() const { return path_; }

 private:
  friend class Iterator;

  struct IndexEntry {
    std::string first_key;
    uint64_t offset = 0;
    uint32_t size = 0;
  };

  std::vector<Entry> read_block(size_t block_index) const;
  size_t find_block(std::string_view key) const;

  std::string path_;
  int fd_ = -1;
  std::vector<IndexEntry> index_;
  BloomFilter bloom_;
  std::string smallest_;
  std::string largest_;
  uint64_t entry_count_ = 0;
};

}  // namespace backscroll
