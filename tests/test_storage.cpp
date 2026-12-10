#include "harness.hpp"

#include "backscroll/coding.hpp"
#include "backscroll/db.hpp"
#include "backscroll/sstable.hpp"
#include "backscroll/wal.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <fstream>
#include <map>
#include <random>
#include <vector>

namespace {

std::string be_key(uint32_t value) {
  std::string out;
  backscroll::append_u32(out, value);
  return out;
}

void expect_matches(backscroll::DB& db, const std::map<std::string, std::string>& model) {
  const std::vector<backscroll::Entry> scanned = db.scan("", std::nullopt);
  CHECK_EQ(scanned.size(), model.size());
  size_t index = 0;
  for (const auto& [key, value] : model) {
    if (index < scanned.size()) {
      CHECK_EQ(scanned[index].key, key);
      CHECK_EQ(scanned[index].value, value);
      CHECK(!scanned[index].tombstone);
    }
    const auto found = db.get(key);
    CHECK(found.has_value());
    if (found) {
      CHECK_EQ(found->value, value);
    }
    ++index;
  }
}

}  // namespace

void test_wal() {
  TempDir dir("wal");
  const std::string path = (dir.path / "wal.log").string();
  {
    backscroll::WriteAheadLog log;
    const backscroll::WalRecovery opened = log.open(path);
    CHECK(opened.records.empty());
    CHECK(!opened.tail_was_torn);
    backscroll::WalRecord record;
    record.op = backscroll::WalOp::Put;
    record.sequence = 1;
    record.key = "alpha";
    record.value = "one";
    log.append(record, true);
    record.sequence = 2;
    record.key = "beta";
    record.value = "two";
    log.append(record, true);
  }
  {
    backscroll::WriteAheadLog log;
    const backscroll::WalRecovery opened = log.open(path);
    CHECK(!opened.tail_was_torn);
    CHECK_EQ(opened.records.size(), 2u);
    CHECK_EQ(opened.records[1].key, std::string("beta"));
  }

  const auto size = std::filesystem::file_size(path);
  std::filesystem::resize_file(path, size - 5);
  {
    backscroll::WriteAheadLog log;
    const backscroll::WalRecovery opened = log.open(path);
    CHECK(opened.tail_was_torn);
    CHECK_EQ(opened.records.size(), 1u);
    CHECK_EQ(opened.records[0].value, std::string("one"));
  }

  {
    std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
    file.seekg(20);
    char byte = 0;
    file.read(&byte, 1);
    file.seekp(20);
    byte = static_cast<char>(byte ^ 0x5a);
    file.write(&byte, 1);
  }
  {
    backscroll::WriteAheadLog log;
    const backscroll::WalRecovery opened = log.open(path);
    CHECK(opened.tail_was_torn);
    CHECK(opened.records.empty());
  }
}

void test_sstable() {
  TempDir dir("sst");
  const std::string path = (dir.path / "1.sst").string();
  {
    backscroll::TableWriter writer(path, 10, 64);
    for (uint32_t i = 0; i < 50; ++i) {
      writer.add(be_key(i), "value-" + std::to_string(i), i + 1, false);
    }
    writer.add(be_key(80), std::string(20000, 'x'), 51, false);
    const backscroll::TableInfo info = writer.finish();
    CHECK(info.entries == 51);
    CHECK_EQ(info.smallest, be_key(0));
    CHECK_EQ(info.largest, be_key(80));
  }

  backscroll::TableReader reader(path);
  CHECK_EQ(reader.entry_count(), 51u);
  for (uint32_t i = 0; i < 50; ++i) {
    const backscroll::BlockLookup found = reader.get(be_key(i));
    CHECK(found.entry.has_value());
    CHECK(!found.bloom_rejected);
    if (found.entry) {
      CHECK_EQ(found.entry->value, "value-" + std::to_string(i));
    }
  }
  const backscroll::BlockLookup missing = reader.get(be_key(60));
  CHECK(!missing.entry.has_value());
  const backscroll::BlockLookup huge = reader.get(be_key(80));
  CHECK(huge.entry.has_value());
  if (huge.entry) {
    CHECK_EQ(huge.entry->value.size(), 20000u);
  }

  auto iterator = reader.seek(be_key(10));
  CHECK(iterator.valid());
  CHECK_EQ(iterator.entry().key, be_key(10));
  auto past = reader.seek(be_key(100));
  CHECK(!past.valid());

  const std::string copy = (dir.path / "broken.sst").string();
  std::filesystem::copy_file(path, copy);
  const auto bytes = std::filesystem::file_size(copy);
  {
    std::fstream file(copy, std::ios::in | std::ios::out | std::ios::binary);
    file.seekp(static_cast<std::streamoff>(bytes - 8));
    file.write("XXXX", 4);
  }
  bool threw = false;
  try {
    backscroll::TableReader broken(copy);
    (void)broken;
  } catch (const std::runtime_error&) {
    threw = true;
  }
  CHECK(threw);

  {
    std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
    char byte = 0;
    file.read(&byte, 1);
    file.seekp(0);
    byte = static_cast<char>(byte ^ 0xff);
    file.write(&byte, 1);
  }
  bool corrupt = false;
  try {
    backscroll::TableReader damaged(path);
    (void)damaged.get(be_key(0));
  } catch (const std::runtime_error&) {
    corrupt = true;
  }
  CHECK(corrupt);
}

void test_db_matches_a_map() {
  TempDir dir("model");
  backscroll::Options options;
  options.sync_writes = false;
  options.memtable_bytes = 350;
  options.table_bytes = 700;
  options.block_bytes = 96;
  options.l0_compaction_trigger = 3;
  auto db = backscroll::DB::open(dir.str(), options);
  std::map<std::string, std::string> model;
  std::mt19937 rng(42);
  std::vector<std::string> live;

  for (int i = 0; i < 400; ++i) {
    const int roll = static_cast<int>(rng() % 10);
    if (roll < 2 && !live.empty()) {
      const std::string& key = live[static_cast<size_t>(rng() % live.size())];
      db->erase(key);
      model.erase(key);
      live.erase(std::remove(live.begin(), live.end(), key), live.end());
    } else {
      const std::string key = be_key(static_cast<uint32_t>(rng() % 40));
      const std::string value = "v" + std::to_string(i);
      db->put(key, value);
      if (!model.contains(key)) {
        live.push_back(key);
      }
      model[key] = value;
    }
    if (i % 40 == 0) {
      expect_matches(*db, model);
    }
    if (i % 90 == 89) {
      db.reset();
      db = backscroll::DB::open(dir.str(), options);
      expect_matches(*db, model);
    }
  }
  db->compact();
  expect_matches(*db, model);
  const backscroll::Stats stats = db->stats();
  CHECK(stats.flushes > 0);
  CHECK(stats.compactions > 0);
  CHECK(stats.l0_files == 0);
}

void test_tombstone_is_dropped() {
  TempDir dir("drop");
  backscroll::Options options;
  options.sync_writes = false;
  options.l0_compaction_trigger = 100;
  auto db = backscroll::DB::open(dir.str(), options);
  db->put("keep", "yes");
  db->put("drop", "no");
  db->flush();
  db->erase("drop");
  db->compact();
  CHECK(!db->get("drop").has_value());
  const auto kept = db->get("keep");
  CHECK(kept.has_value());
  if (kept) {
    CHECK_EQ(kept->value, std::string("yes"));
  }
  const std::vector<backscroll::Entry> disk = db->inspect_disk();
  CHECK_EQ(disk.size(), 1u);
  for (const backscroll::Entry& entry : disk) {
    CHECK(!entry.tombstone);
    CHECK(entry.key != "drop");
  }
}

void test_torn_journal_reopens() {
  TempDir dir("torn");
  backscroll::Options options;
  options.sync_writes = true;
  options.flush_on_close = false;
  options.memtable_bytes = 1024 * 1024;
  {
    auto db = backscroll::DB::open(dir.str(), options);
    db->put("a", "1");
    db->put("b", "2");
    db->put("c", "3");
  }
  std::ofstream extra(dir.path / "wal.log", std::ios::app | std::ios::binary);
  extra << "XXX";
  extra.close();

  auto db = backscroll::DB::open(dir.str(), options);
  CHECK(db->stats().wal_tail_was_torn);
  CHECK(db->get("a").has_value());
  CHECK(db->get("c").has_value());
  const auto scanned = db->scan("", std::nullopt);
  CHECK_EQ(scanned.size(), 3u);
}

void test_crash_keeps_synced_writes() {
  TempDir dir("crash");
  const pid_t pid = ::fork();
  if (pid < 0) {
    CHECK(false);
    return;
  }
  if (pid == 0) {
    try {
      backscroll::Options options;
      options.sync_writes = true;
      options.flush_on_close = false;
      options.memtable_bytes = 1024 * 1024;
      auto db = backscroll::DB::open(dir.str(), options);
      db->put("raid", "still here");
      db->put("after", "too");
      _exit(0);
    } catch (...) {
      _exit(1);
    }
  }
  int status = 0;
  CHECK(::waitpid(pid, &status, 0) > 0);
  CHECK(WIFEXITED(status));
  CHECK_EQ(WEXITSTATUS(status), 0);

  backscroll::Options options;
  options.sync_writes = false;
  auto db = backscroll::DB::open(dir.str(), options);
  const auto found = db->get("raid");
  CHECK(found.has_value());
  if (found) {
    CHECK_EQ(found->value, std::string("still here"));
  }
  CHECK_EQ(db->stats().recovered_records, 2u);
}

void test_group_commit_counts() {
  TempDir dir("group");
  backscroll::Options options;
  options.sync_writes = true;
  options.group_commit_records = 4;
  options.memtable_bytes = 1024 * 1024;
  options.flush_on_close = false;
  {
    auto db = backscroll::DB::open(dir.str(), options);
    for (int i = 0; i < 8; ++i) {
      db->put("k" + std::to_string(i), "v");
    }
    CHECK_EQ(db->stats().wal_syncs, 2u);
    db->sync();
    CHECK_EQ(db->stats().wal_syncs, 2u);
  }

  backscroll::Options partial = options;
  partial.group_commit_records = 10;
  {
    auto db = backscroll::DB::open((dir.path / "partial").string(), partial);
    db->put("a", "1");
    db->put("b", "2");
    db->put("c", "3");
    CHECK_EQ(db->stats().wal_syncs, 0u);
    db->sync();
    CHECK_EQ(db->stats().wal_syncs, 1u);
    db->sync();
    CHECK_EQ(db->stats().wal_syncs, 1u);
  }

  backscroll::Options each = options;
  each.group_commit_records = 1;
  {
    auto db = backscroll::DB::open((dir.path / "each").string(), each);
    for (int i = 0; i < 5; ++i) {
      db->put("k" + std::to_string(i), "v");
    }
    CHECK_EQ(db->stats().wal_syncs, 5u);
  }

  backscroll::Options unsynced = options;
  unsynced.sync_writes = false;
  {
    auto db = backscroll::DB::open((dir.path / "off").string(), unsynced);
    for (int i = 0; i < 5; ++i) {
      db->put("k" + std::to_string(i), "v");
    }
    db->sync();
    CHECK_EQ(db->stats().wal_syncs, 0u);
  }
}

void test_group_commit_survives_crash() {
  TempDir dir("group-crash");
  const pid_t pid = ::fork();
  if (pid < 0) {
    CHECK(false);
    return;
  }
  if (pid == 0) {
    try {
      backscroll::Options options;
      options.sync_writes = true;
      options.group_commit_records = 4;
      options.flush_on_close = false;
      options.memtable_bytes = 1024 * 1024;
      auto db = backscroll::DB::open(dir.str(), options);
      for (int i = 0; i < 8; ++i) {
        db->put("k" + std::to_string(i), "v" + std::to_string(i));
      }
      db->put("tail", "kept");
      db->sync();
      _exit(0);
    } catch (...) {
      _exit(1);
    }
  }
  int status = 0;
  CHECK(::waitpid(pid, &status, 0) > 0);
  CHECK(WIFEXITED(status));
  CHECK_EQ(WEXITSTATUS(status), 0);

  backscroll::Options options;
  options.sync_writes = false;
  auto db = backscroll::DB::open(dir.str(), options);
  for (int i = 0; i < 8; ++i) {
    const auto found = db->get("k" + std::to_string(i));
    CHECK(found.has_value());
    if (found) {
      CHECK_EQ(found->value, "v" + std::to_string(i));
    }
  }
  const auto tail = db->get("tail");
  CHECK(tail.has_value());
  if (tail) {
    CHECK_EQ(tail->value, std::string("kept"));
  }
  CHECK_EQ(db->stats().recovered_records, 9u);
}
