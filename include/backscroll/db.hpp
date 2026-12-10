#pragma once

#include "backscroll/entry.hpp"
#include "backscroll/skiplist.hpp"
#include "backscroll/sstable.hpp"
#include "backscroll/wal.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace backscroll {

struct Options {
  // Flush the in-memory index once it reaches this many bytes of keys and values.
  size_t memtable_bytes = 4 * 1024 * 1024;
  // Split a compacted run into files of about this size.
  size_t table_bytes = 2 * 1024 * 1024;
  size_t block_bytes = 4096;
  // Merge level-0 files into level 1 once this many overlapping runs exist.
  int l0_compaction_trigger = 4;
  int bloom_bits_per_key = 10;
  // fsync the journal before a write is durable. Turn this off to measure the structure, not the disk.
  bool sync_writes = true;
  // How many journal records share one fsync when sync_writes is on.
  // 1 means every put fsyncs before it returns. 32 means the put that fills the
  // group fsyncs once for all 32. A group that is not full yet is synced by sync(),
  // by a flush, or by a clean shutdown.
  int group_commit_records = 1;
  // A clean shutdown flushes memory into a sorted run. A crash skips this on purpose.
  bool flush_on_close = true;
};

struct Stats {
  uint64_t writes = 0;
  uint64_t user_bytes = 0;
  uint64_t wal_bytes = 0;
  uint64_t wal_syncs = 0;
  uint64_t sst_bytes = 0;
  uint64_t flushes = 0;
  uint64_t compactions = 0;
  uint64_t recovered_records = 0;
  uint64_t point_reads = 0;
  uint64_t bloom_queries = 0;
  uint64_t bloom_rejects = 0;
  bool wal_tail_was_torn = false;
  size_t l0_files = 0;
  size_t l1_files = 0;
};

// Ordered key-value store. Writes land in a skip list and a journal.
// When the skip list fills, it becomes an immutable sorted file.
// Those files are merged so a lookup does not have to open every one of them.
class DB {
 public:
  static std::unique_ptr<DB> open(const std::string& directory, Options options = {});
  ~DB();

  DB(const DB&) = delete;
  DB& operator=(const DB&) = delete;

  uint64_t put(std::string key, std::string value);
  uint64_t erase(std::string key);

  // The channel index embeds the id in the key, so it reserves the id first.
  uint64_t reserve_id();
  void commit(std::string key, std::string value, uint64_t id);

  std::optional<Entry> get(std::string_view key) const;
  // `end` is inclusive. A null end scans through the last key.
  std::vector<Entry> scan(std::string_view start, std::optional<std::string_view> end) const;

  // Makes a partial group durable. A no-op when nothing is waiting on a sync.
  void sync();

  void flush();
  // Flush, then merge every sorted run into level 1. Tombstones are dropped here,
  // and only here, because every older version of a key is in the merge.
  void compact();

  Stats stats() const;
  // Includes tombstones. Used to prove a moderated message was really dropped.
  std::vector<Entry> inspect_disk() const;

 private:
  DB(std::filesystem::path directory, Options options);

  struct FileMeta {
    int level = 0;
    uint64_t number = 0;
    std::string smallest;
    std::string largest;
    uint64_t bytes = 0;
  };

  void load_manifest_locked();
  void write_manifest_locked();
  void gc_orphans_locked();
  void recover_wal_locked();
  void apply_locked(std::string key, std::string value, uint64_t sequence, bool tombstone);
  void sync_wal_locked();
  void flush_locked();
  void compact_locked();
  std::vector<Entry> scan_locked(std::string_view start, const std::optional<std::string>& end) const;
  std::filesystem::path table_path(uint64_t number) const;

  Options options_;
  std::filesystem::path dir_;
  mutable std::mutex mu_;
  SkipList mem_;
  WriteAheadLog wal_;
  std::vector<FileMeta> files_;
  std::vector<std::unique_ptr<TableReader>> l0_;
  std::vector<std::unique_ptr<TableReader>> l1_;
  uint64_t next_id_ = 1;
  uint64_t next_file_number_ = 1;
  uint64_t unsynced_records_ = 0;
  bool reserved_ = false;
  bool ready_ = false;
  mutable Stats stats_;
};

}  // namespace backscroll
