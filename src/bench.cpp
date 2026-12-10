#include "bench.hpp"

#include "backscroll/channel_log.hpp"

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <format>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace backscroll {
namespace {

struct Line {
  uint64_t timestamp_ms = 0;
  std::string text;
};

double seconds_since(std::chrono::steady_clock::time_point start) {
  const auto elapsed = std::chrono::steady_clock::now() - start;
  return std::chrono::duration<double>(elapsed).count();
}

std::string commas(uint64_t value) {
  const std::string digits = std::to_string(value);
  std::string out;
  int group = 0;
  for (int i = static_cast<int>(digits.size()) - 1; i >= 0; --i) {
    if (group == 3) {
      out.push_back(',');
      group = 0;
    }
    out.push_back(digits[static_cast<size_t>(i)]);
    ++group;
  }
  std::reverse(out.begin(), out.end());
  return out;
}

void print_rate(const std::string& label, double seconds, uint64_t rows) {
  const double rate = seconds > 0 ? static_cast<double>(rows) / seconds : 0;
  std::cout << std::format("  {:<28} {:>8.3f} s   {:>14} rows/s\n", label, seconds, commas(static_cast<uint64_t>(rate)));
}

void print_time(const std::string& label, double seconds) {
  if (seconds < 0.001) {
    std::cout << std::format("  {:<28}    <0.001 s\n", label);
    return;
  }
  std::cout << std::format("  {:<28} {:>8.3f} s\n", label, seconds);
}

void print_durability(const std::string& label, double seconds, uint64_t syncs) {
  const std::string sync_label = std::to_string(syncs) + (syncs == 1 ? " sync" : " syncs");
  if (seconds < 0.001) {
    std::cout << std::format("  {:<28}    <0.001 s   {:>10}\n", label, sync_label);
    return;
  }
  std::cout << std::format("  {:<28} {:>8.3f} s   {:>10}\n", label, seconds, sync_label);
}

struct SyncRun {
  double seconds = 0;
  uint64_t syncs = 0;
};

SyncRun time_durable_appends(const std::filesystem::path& path, Options options,
                             const std::vector<Line>& lines, uint64_t count) {
  SyncRun run;
  auto log = ChannelLog::open(path.string(), options);
  const auto start = std::chrono::steady_clock::now();
  for (uint64_t i = 0; i < count; ++i) {
    log.append_chat("bench", lines[i].timestamp_ms, lines[i].text);
  }
  log.sync();
  run.seconds = seconds_since(start);
  run.syncs = log.stats().wal_syncs;
  return run;
}

std::filesystem::path make_bench_dir(const std::string& name) {
  const auto path =
      std::filesystem::temp_directory_path() / ("backscroll-bench-" + name + "-" + std::to_string(::getpid()));
  std::filesystem::remove_all(path);
  std::filesystem::create_directories(path);
  return path;
}

uint64_t count_flat(const std::filesystem::path& path, uint64_t start, uint64_t end) {
  std::ifstream in(path);
  if (!in) {
    throw std::runtime_error("could not read flat log");
  }
  uint64_t count = 0;
  std::string line;
  while (std::getline(in, line)) {
    const auto gap = line.find(' ');
    if (gap == std::string::npos) {
      continue;
    }
    const uint64_t timestamp = std::stoull(line.substr(0, gap));
    if (timestamp >= start && timestamp <= end) {
      ++count;
    }
  }
  return count;
}

}  // namespace

void run_bench(const BenchConfig& config) {
  if (config.messages < 2 || config.windows < 1) {
    throw std::runtime_error("bench needs at least 2 messages and 1 window");
  }

  std::vector<Line> lines;
  lines.reserve(static_cast<size_t>(config.messages));
  for (uint64_t i = 0; i < config.messages; ++i) {
    lines.push_back(Line{i * 10, "chat line " + std::to_string(i)});
  }
  const uint64_t last_ts = lines.back().timestamp_ms;

  std::mt19937 rng(1);
  std::uniform_int_distribution<uint64_t> window_start(0, last_ts > 5000 ? last_ts - 5000 : 0);
  std::vector<uint64_t> windows;
  windows.reserve(static_cast<size_t>(config.windows));
  for (int i = 0; i < config.windows; ++i) {
    windows.push_back(window_start(rng));
  }

  const auto root = make_bench_dir("main");
  const auto flat_path = root / "chat.log";

  const auto flat_write_start = std::chrono::steady_clock::now();
  {
    std::ofstream out(flat_path);
    for (const Line& line : lines) {
      out << line.timestamp_ms << ' ' << line.text << '\n';
    }
  }
  const double flat_write = seconds_since(flat_write_start);

  const auto flat_read_start = std::chrono::steady_clock::now();
  std::vector<uint64_t> flat_counts;
  flat_counts.reserve(windows.size());
  for (uint64_t start : windows) {
    flat_counts.push_back(count_flat(flat_path, start, start + 5000));
  }
  const double flat_read = seconds_since(flat_read_start);

  Options options;
  options.sync_writes = false;
  // Small enough that this load flushes and compacts, large enough to be a real run.
  options.memtable_bytes = 1024 * 1024;
  options.table_bytes = 2 * 1024 * 1024;
  const auto store_path = root / "store";
  std::vector<uint64_t> store_counts;
  Stats stats;
  double store_write = 0;
  double store_read = 0;
  {
    auto log = ChannelLog::open(store_path.string(), options);
    const auto store_write_start = std::chrono::steady_clock::now();
    for (const Line& line : lines) {
      log.append_chat("bench", line.timestamp_ms, line.text);
    }
    log.flush();
    store_write = seconds_since(store_write_start);

    const auto store_read_start = std::chrono::steady_clock::now();
    for (uint64_t start : windows) {
      store_counts.push_back(log.scan("bench", MomentKind::Chat, start, start + 5000).size());
    }
    store_read = seconds_since(store_read_start);
    stats = log.stats();
  }

  for (size_t i = 0; i < windows.size(); ++i) {
    if (flat_counts[i] != store_counts[i]) {
      throw std::runtime_error("bench mismatch at window " + std::to_string(windows[i]) + ": flat " +
                               std::to_string(flat_counts[i]) + ", backscroll " +
                               std::to_string(store_counts[i]));
    }
  }

  const auto sync_root = make_bench_dir("sync");
  const uint64_t sync_n = std::min(config.sync_messages, config.messages);
  Options durable = options;
  durable.sync_writes = true;
  durable.group_commit_records = 1;
  durable.memtable_bytes = 1024 * 1024 * 1024;
  const SyncRun sync_on =
      time_durable_appends(sync_root / "on", durable, lines, sync_n);

  Options grouped = durable;
  const int group_records = std::max(config.group_commit_records, 1);
  grouped.group_commit_records = group_records;
  const SyncRun sync_group =
      time_durable_appends(sync_root / "group", grouped, lines, sync_n);

  Options loose = durable;
  loose.sync_writes = false;
  const SyncRun sync_off =
      time_durable_appends(sync_root / "off", loose, lines, sync_n);

  const uint64_t snapshot_n = std::min(config.snapshot_messages, config.messages);
  const auto snapshot_path = root / "snapshot.log";
  const auto snapshot_start = std::chrono::steady_clock::now();
  {
    std::map<uint64_t, std::string> ordered;
    for (uint64_t i = 0; i < snapshot_n; ++i) {
      ordered[lines[i].timestamp_ms] = lines[i].text;
      std::ofstream out(snapshot_path, std::ios::trunc);
      for (const auto& [timestamp, text] : ordered) {
        out << timestamp << ' ' << text << '\n';
      }
    }
  }
  const double snapshot_seconds = seconds_since(snapshot_start);

  const auto small_start = std::chrono::steady_clock::now();
  {
    auto log = ChannelLog::open((root / "small").string(), options);
    for (uint64_t i = 0; i < snapshot_n; ++i) {
      log.append_chat("bench", lines[i].timestamp_ms, lines[i].text);
    }
    log.flush();
  }
  const double small_seconds = seconds_since(small_start);

  const double write_amp =
      stats.user_bytes == 0 ? 0 : static_cast<double>(stats.sst_bytes) / static_cast<double>(stats.user_bytes);

  std::cout << "Backscroll bench\n";
  std::cout << commas(config.messages) << " chat lines on one channel, then " << config.windows
            << " lookups of a 5 second window.\n";
  std::cout << "Memtable 1 MB, sorted files about 2 MB, compaction after 4 level-0 files. "
            << "The main load does not fsync.\n\n";
  std::cout << "Appending the chat\n";
  print_rate("flat log", flat_write, config.messages);
  print_rate("backscroll", store_write, config.messages);
  std::cout << "\nLooking up a 5 second window\n";
  print_time("flat log, read whole file", flat_read);
  print_time("backscroll, read the window", store_read);
  std::cout << "\nJournal durability, " << commas(sync_n) << " appends\n";
  print_durability("fsync every write", sync_on.seconds, sync_on.syncs);
  print_durability("group commit, " + std::to_string(group_records) + " per sync", sync_group.seconds,
                   sync_group.syncs);
  print_durability("fsync off", sync_off.seconds, sync_off.syncs);
  std::cout << "\nRewriting a sorted file on every chat line, " << commas(snapshot_n) << " messages\n";
  print_time("sorted snapshot", snapshot_seconds);
  print_time("backscroll, same messages", small_seconds);
  std::cout << "\nSorted runs written for the " << commas(config.messages) << " line load\n";
  std::cout << "  flushes " << stats.flushes << ", compactions " << stats.compactions << ", level 0 "
            << stats.l0_files << ", level 1 " << stats.l1_files << '\n';
  std::cout << "  journal " << commas(stats.wal_bytes) << " bytes, sorted runs " << commas(stats.sst_bytes)
            << " bytes, user bytes " << commas(stats.user_bytes) << '\n';
  std::cout << std::format("  write amplification {:.2f} (sorted-run bytes / user bytes)\n", write_amp);
  if (store_read > 0 && flat_read > store_read) {
    std::cout << std::format("  window lookup was {:.1f}x faster than rereading the flat log\n",
                             flat_read / store_read);
  }
  std::cout << "\nThe flat log wins on raw appends. It loses the moment you ask for one minute of a long stream.\n";

  std::filesystem::remove_all(root);
  std::filesystem::remove_all(sync_root);
}

}  // namespace backscroll
