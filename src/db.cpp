#include "backscroll/db.hpp"

#include "backscroll/coding.hpp"
#include "backscroll/crc32.hpp"
#include "io.hpp"

#include <charconv>
#include <functional>
#include <queue>
#include <unordered_set>
#include <utility>

namespace backscroll {
namespace {

class Source {
 public:
  virtual ~Source() = default;
  virtual bool valid() const = 0;
  virtual const Entry& current() const = 0;
  virtual void next() = 0;
};

class MemSource : public Source {
 public:
  MemSource(SkipList::Iterator iterator, std::optional<std::string> end)
      : iterator_(iterator), end_(std::move(end)) {
    settle();
  }
  bool valid() const override { return valid_; }
  const Entry& current() const override { return iterator_.entry(); }
  void next() override {
    iterator_.next();
    settle();
  }

 private:
  void settle() {
    valid_ = iterator_.valid() &&
             (!end_ || std::string_view(iterator_.entry().key) <= std::string_view(*end_));
  }

  SkipList::Iterator iterator_;
  std::optional<std::string> end_;
  bool valid_ = false;
};

class TableSource : public Source {
 public:
  TableSource(TableReader::Iterator iterator, std::optional<std::string> end)
      : iterator_(std::move(iterator)), end_(std::move(end)) {
    settle();
  }
  bool valid() const override { return valid_; }
  const Entry& current() const override { return iterator_.entry(); }
  void next() override {
    iterator_.next();
    settle();
  }

 private:
  void settle() {
    valid_ = iterator_.valid() &&
             (!end_ || std::string_view(iterator_.entry().key) <= std::string_view(*end_));
  }

  TableReader::Iterator iterator_;
  std::optional<std::string> end_;
  bool valid_ = false;
};

void merge_entries(std::vector<std::unique_ptr<Source>>& sources,
                   const std::function<void(const Entry&)>& emit) {
  struct Item {
    std::string key;
    size_t source = 0;
    bool operator<(const Item& other) const {
      if (key != other.key) {
        return key > other.key;
      }
      return source > other.source;
    }
  };

  std::priority_queue<Item> queue;
  for (size_t i = 0; i < sources.size(); ++i) {
    if (sources[i]->valid()) {
      queue.push(Item{sources[i]->current().key, i});
    }
  }

  while (!queue.empty()) {
    const Item top = queue.top();
    queue.pop();
    Source& source = *sources[top.source];
    if (!source.valid() || source.current().key != top.key) {
      continue;
    }

    Entry best = source.current();
    source.next();
    if (source.valid()) {
      queue.push(Item{source.current().key, top.source});
    }

    while (!queue.empty()) {
      Source& other = *sources[queue.top().source];
      if (!other.valid() || other.current().key != queue.top().key) {
        queue.pop();
        continue;
      }
      if (other.current().key != best.key) {
        break;
      }
      const Item same = queue.top();
      queue.pop();
      if (other.current().sequence > best.sequence) {
        best = other.current();
      }
      other.next();
      if (other.valid()) {
        queue.push(Item{other.current().key, same.source});
      }
    }

    if (!best.tombstone) {
      emit(best);
    }
  }
}

std::string read_file(const std::filesystem::path& path) {
  const uint64_t size = std::filesystem::file_size(path);
  const int raw = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (raw < 0) {
    io_fail("open " + path.string());
  }
  Fd fd(raw);
  std::string data(static_cast<size_t>(size), '\0');
  if (size > 0) {
    pread_full(fd.get(), data.data(), data.size(), 0);
  }
  return data;
}

bool overlaps(const TableReader& reader, std::string_view start, const std::optional<std::string>& end) {
  if (std::string_view(reader.largest()) < start) {
    return false;
  }
  if (end && std::string_view(reader.smallest()) > std::string_view(*end)) {
    return false;
  }
  return true;
}

Options normalized(Options options) {
  if (options.memtable_bytes == 0) {
    options.memtable_bytes = 1;
  }
  if (options.table_bytes == 0) {
    options.table_bytes = 1;
  }
  if (options.block_bytes == 0) {
    options.block_bytes = 4096;
  }
  if (options.l0_compaction_trigger < 1) {
    options.l0_compaction_trigger = 1;
  }
  if (options.bloom_bits_per_key < 1) {
    options.bloom_bits_per_key = 1;
  }
  if (options.group_commit_records < 1) {
    options.group_commit_records = 1;
  }
  return options;
}

}  // namespace

DB::DB(std::filesystem::path directory, Options options)
    : options_(normalized(std::move(options))), dir_(std::move(directory)) {}

DB::~DB() {
  if (!ready_) {
    return;
  }
  try {
    if (options_.flush_on_close) {
      std::lock_guard lock(mu_);
      flush_locked();
    }
  } catch (...) {
  }
}

std::unique_ptr<DB> DB::open(const std::string& directory, Options options) {
  std::filesystem::create_directories(directory);
  std::unique_ptr<DB> db(new DB(directory, std::move(options)));
  db->load_manifest_locked();
  db->gc_orphans_locked();
  db->recover_wal_locked();
  db->ready_ = true;
  return db;
}

std::filesystem::path DB::table_path(uint64_t number) const {
  return dir_ / (std::to_string(number) + ".sst");
}

void DB::load_manifest_locked() {
  const auto path = dir_ / "MANIFEST";
  if (!std::filesystem::exists(path)) {
    next_id_ = 1;
    next_file_number_ = 1;
    return;
  }
  const std::string data = read_file(path);
  if (data.size() < 4 + 4) {
    fail("manifest is truncated");
  }
  const std::string_view body(data.data(), data.size() - 4);
  Cursor crc_cursor(std::string_view(data).substr(data.size() - 4));
  if (crc32(body) != crc_cursor.u32()) {
    fail("manifest checksum mismatch");
  }
  if (body.substr(0, 4) != "BSMF") {
    fail("manifest magic mismatch");
  }
  Cursor cursor(body.substr(4));
  const uint32_t version = cursor.u32();
  if (version != 1) {
    fail("unsupported manifest version");
  }
  next_id_ = cursor.u64();
  next_file_number_ = cursor.u64();
  const uint32_t count = cursor.u32();
  files_.reserve(count);
  for (uint32_t i = 0; i < count; ++i) {
    FileMeta meta;
    meta.level = static_cast<int>(cursor.u32());
    meta.number = cursor.u64();
    meta.bytes = cursor.u64();
    const uint32_t smallest_len = cursor.u32();
    meta.smallest = cursor.str(smallest_len);
    const uint32_t largest_len = cursor.u32();
    meta.largest = cursor.str(largest_len);
    if (meta.level != 0 && meta.level != 1) {
      fail("manifest has a file on an unknown level");
    }
    auto reader = std::make_unique<TableReader>(table_path(meta.number).string());
    if (reader->smallest() != meta.smallest || reader->largest() != meta.largest) {
      fail("manifest does not match sorted run " + std::to_string(meta.number));
    }
    if (meta.level == 0) {
      l0_.push_back(std::move(reader));
    } else {
      l1_.push_back(std::move(reader));
    }
    files_.push_back(std::move(meta));
  }
  if (cursor.remaining() != 0) {
    fail("manifest has trailing bytes");
  }
}

void DB::write_manifest_locked() {
  std::string blob;
  blob.append("BSMF", 4);
  append_u32(blob, 1);
  append_u64(blob, next_id_);
  append_u64(blob, next_file_number_);
  append_u32(blob, static_cast<uint32_t>(files_.size()));
  for (const FileMeta& file : files_) {
    append_u32(blob, static_cast<uint32_t>(file.level));
    append_u64(blob, file.number);
    append_u64(blob, file.bytes);
    append_u32(blob, static_cast<uint32_t>(file.smallest.size()));
    blob.append(file.smallest);
    append_u32(blob, static_cast<uint32_t>(file.largest.size()));
    blob.append(file.largest);
  }
  const uint32_t sum = crc32(blob);
  append_u32(blob, sum);
  write_file_atomic(dir_, "MANIFEST", blob);
}

void DB::gc_orphans_locked() {
  std::unordered_set<uint64_t> live;
  for (const FileMeta& file : files_) {
    live.insert(file.number);
  }
  std::error_code ignored;
  std::filesystem::remove(dir_ / "MANIFEST.tmp", ignored);
  for (const auto& entry : std::filesystem::directory_iterator(dir_)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    const std::string name = entry.path().filename().string();
    if (name.size() < 5 || name.substr(name.size() - 4) != ".sst") {
      continue;
    }
    const std::string stem = name.substr(0, name.size() - 4);
    uint64_t number = 0;
    const char* begin = stem.data();
    const char* end = stem.data() + stem.size();
    const auto parsed = std::from_chars(begin, end, number);
    if (parsed.ec != std::errc() || parsed.ptr != end) {
      continue;
    }
    if (!live.contains(number)) {
      std::filesystem::remove(entry.path(), ignored);
    }
  }
}

void DB::recover_wal_locked() {
  const WalRecovery recovery = wal_.open((dir_ / "wal.log").string());
  stats_.recovered_records = recovery.records.size();
  stats_.wal_tail_was_torn = recovery.tail_was_torn;
  for (const WalRecord& record : recovery.records) {
    mem_.insert(record.key, record.value, record.sequence, record.op == WalOp::Delete);
    if (record.sequence >= next_id_) {
      next_id_ = record.sequence + 1;
    }
  }
  if (mem_.approximate_bytes() >= options_.memtable_bytes) {
    flush_locked();
  }
}

void DB::apply_locked(std::string key, std::string value, uint64_t sequence, bool tombstone) {
  WalRecord record;
  record.op = tombstone ? WalOp::Delete : WalOp::Put;
  record.sequence = sequence;
  record.key = key;
  record.value = value;
  stats_.wal_bytes += wal_.append(record, false);
  stats_.user_bytes += key.size() + value.size();
  stats_.writes += 1;
  mem_.insert(std::move(key), std::move(value), sequence, tombstone);
  if (options_.sync_writes) {
    ++unsynced_records_;
    if (unsynced_records_ >= static_cast<uint64_t>(options_.group_commit_records)) {
      sync_wal_locked();
    }
  }
  if (mem_.approximate_bytes() >= options_.memtable_bytes) {
    flush_locked();
  }
}

void DB::sync_wal_locked() {
  if (unsynced_records_ == 0) {
    return;
  }
  wal_.sync();
  unsynced_records_ = 0;
  stats_.wal_syncs += 1;
}

void DB::sync() {
  std::lock_guard lock(mu_);
  sync_wal_locked();
}

uint64_t DB::put(std::string key, std::string value) {
  std::lock_guard lock(mu_);
  if (reserved_) {
    fail("a reserved id was not committed");
  }
  const uint64_t id = next_id_++;
  apply_locked(std::move(key), std::move(value), id, false);
  return id;
}

uint64_t DB::erase(std::string key) {
  std::lock_guard lock(mu_);
  if (reserved_) {
    fail("a reserved id was not committed");
  }
  const uint64_t id = next_id_++;
  apply_locked(std::move(key), "", id, true);
  return id;
}

uint64_t DB::reserve_id() {
  std::lock_guard lock(mu_);
  if (reserved_) {
    fail("an id is already reserved");
  }
  reserved_ = true;
  return next_id_;
}

void DB::commit(std::string key, std::string value, uint64_t id) {
  std::lock_guard lock(mu_);
  if (!reserved_ || id != next_id_) {
    fail("commit does not match the reserved id");
  }
  reserved_ = false;
  ++next_id_;
  apply_locked(std::move(key), std::move(value), id, false);
}

std::optional<Entry> DB::get(std::string_view key) const {
  std::lock_guard lock(mu_);
  ++stats_.point_reads;
  if (const Entry* found = mem_.find(key)) {
    if (found->tombstone) {
      return std::nullopt;
    }
    return *found;
  }

  auto account = [&](const BlockLookup& lookup) {
    if (lookup.consulted_bloom) {
      ++stats_.bloom_queries;
    }
    if (lookup.bloom_rejected) {
      ++stats_.bloom_rejects;
    }
  };

  for (auto it = l0_.rbegin(); it != l0_.rend(); ++it) {
    const BlockLookup lookup = (*it)->get(key);
    account(lookup);
    if (lookup.entry) {
      if (lookup.entry->tombstone) {
        return std::nullopt;
      }
      return lookup.entry;
    }
  }
  for (const auto& reader : l1_) {
    if (std::string_view(key) < std::string_view(reader->smallest()) ||
        std::string_view(key) > std::string_view(reader->largest())) {
      continue;
    }
    const BlockLookup lookup = reader->get(key);
    account(lookup);
    if (lookup.entry) {
      if (lookup.entry->tombstone) {
        return std::nullopt;
      }
      return lookup.entry;
    }
  }
  return std::nullopt;
}

std::vector<Entry> DB::scan(std::string_view start, std::optional<std::string_view> end) const {
  std::optional<std::string> owned_end;
  if (end) {
    owned_end = std::string(*end);
  }
  std::lock_guard lock(mu_);
  return scan_locked(start, owned_end);
}

std::vector<Entry> DB::scan_locked(std::string_view start, const std::optional<std::string>& end) const {
  std::vector<std::unique_ptr<Source>> sources;
  sources.push_back(std::make_unique<MemSource>(mem_.seek(start), end));
  for (const auto& reader : l0_) {
    if (overlaps(*reader, start, end)) {
      sources.push_back(std::make_unique<TableSource>(reader->seek(start), end));
    }
  }
  for (const auto& reader : l1_) {
    if (overlaps(*reader, start, end)) {
      sources.push_back(std::make_unique<TableSource>(reader->seek(start), end));
    }
  }
  std::vector<Entry> out;
  merge_entries(sources, [&](const Entry& entry) { out.push_back(entry); });
  return out;
}

void DB::flush() {
  std::lock_guard lock(mu_);
  flush_locked();
}

void DB::compact() {
  std::lock_guard lock(mu_);
  flush_locked();
  compact_locked();
}

void DB::flush_locked() {
  // A flush publishes the memtable. The journal has to be durable first, or a
  // crash while the sorted file is being written loses a group that already returned.
  sync_wal_locked();
  if (mem_.empty()) {
    return;
  }
  std::vector<Entry> entries;
  for (auto iterator = mem_.seek(""); iterator.valid(); iterator.next()) {
    entries.push_back(iterator.entry());
  }

  const uint64_t number = next_file_number_++;
  const auto path = table_path(number);
  TableInfo info;
  {
    TableWriter writer(path.string(), options_.bloom_bits_per_key, options_.block_bytes);
    for (const Entry& entry : entries) {
      writer.add(entry.key, entry.value, entry.sequence, entry.tombstone);
    }
    info = writer.finish();
  }

  FileMeta meta;
  meta.level = 0;
  meta.number = number;
  meta.smallest = info.smallest;
  meta.largest = info.largest;
  meta.bytes = info.bytes;
  try {
    auto reader = std::make_unique<TableReader>(path.string());
    files_.push_back(meta);
    l0_.push_back(std::move(reader));
    write_manifest_locked();
  } catch (...) {
    if (!files_.empty() && files_.back().number == number) {
      files_.pop_back();
    }
    if (!l0_.empty() && l0_.back() && l0_.back()->path() == path.string()) {
      l0_.pop_back();
    }
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    throw;
  }
  mem_.clear();
  wal_.reset();
  unsynced_records_ = 0;
  stats_.sst_bytes += info.bytes;
  stats_.flushes += 1;
  if (static_cast<int>(l0_.size()) >= options_.l0_compaction_trigger) {
    compact_locked();
  }
}

void DB::compact_locked() {
  if (l0_.empty()) {
    return;
  }

  std::vector<std::unique_ptr<Source>> sources;
  for (const auto& reader : l0_) {
    sources.push_back(std::make_unique<TableSource>(reader->seek(""), std::nullopt));
  }
  for (const auto& reader : l1_) {
    sources.push_back(std::make_unique<TableSource>(reader->seek(""), std::nullopt));
  }

  std::vector<FileMeta> created;
  std::vector<std::unique_ptr<TableReader>> created_readers;
  std::vector<std::filesystem::path> created_paths;
  std::unique_ptr<TableWriter> writer;
  uint64_t current_number = 0;

  auto seal = [&]() {
    if (!writer || writer->count() == 0) {
      writer.reset();
      return;
    }
    const TableInfo info = writer->finish();
    writer.reset();
    FileMeta meta;
    meta.level = 1;
    meta.number = current_number;
    meta.smallest = info.smallest;
    meta.largest = info.largest;
    meta.bytes = info.bytes;
    created_readers.push_back(std::make_unique<TableReader>(info.path));
    created.push_back(std::move(meta));
  };

  try {
    merge_entries(sources, [&](const Entry& entry) {
      if (!writer) {
        current_number = next_file_number_++;
        const auto path = table_path(current_number);
        created_paths.push_back(path);
        writer = std::make_unique<TableWriter>(path.string(), options_.bloom_bits_per_key,
                                               options_.block_bytes);
      }
      writer->add(entry.key, entry.value, entry.sequence, false);
      if (writer->pending_bytes() >= options_.table_bytes) {
        seal();
      }
    });
    seal();
  } catch (...) {
    created_readers.clear();
    std::error_code ignored;
    for (const auto& path : created_paths) {
      std::filesystem::remove(path, ignored);
    }
    throw;
  }

  const std::vector<FileMeta> previous = files_;
  std::vector<std::filesystem::path> previous_paths;
  previous_paths.reserve(files_.size());
  for (const FileMeta& file : files_) {
    previous_paths.push_back(table_path(file.number));
  }
  files_ = created;
  try {
    write_manifest_locked();
  } catch (...) {
    files_ = previous;
    created_readers.clear();
    std::error_code ignored;
    for (const auto& path : created_paths) {
      std::filesystem::remove(path, ignored);
    }
    throw;
  }

  l0_.clear();
  l1_.clear();
  l1_ = std::move(created_readers);
  std::error_code ignored;
  for (const auto& path : previous_paths) {
    std::filesystem::remove(path, ignored);
  }
  for (const FileMeta& file : files_) {
    stats_.sst_bytes += file.bytes;
  }
  stats_.compactions += 1;
}

Stats DB::stats() const {
  std::lock_guard lock(mu_);
  Stats copy = stats_;
  copy.l0_files = l0_.size();
  copy.l1_files = l1_.size();
  return copy;
}

std::vector<Entry> DB::inspect_disk() const {
  std::lock_guard lock(mu_);
  std::vector<Entry> out;
  auto pull = [&](const std::unique_ptr<TableReader>& reader) {
    auto iterator = reader->seek("");
    while (iterator.valid()) {
      out.push_back(iterator.entry());
      iterator.next();
    }
  };
  for (const auto& reader : l0_) {
    pull(reader);
  }
  for (const auto& reader : l1_) {
    pull(reader);
  }
  return out;
}

}  // namespace backscroll
