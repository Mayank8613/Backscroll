#include "bench.hpp"

#include "backscroll/scenario.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <iostream>
#include <string>
#include <string_view>

namespace backscroll {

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

void usage() {
  std::cerr << "usage:\n"
            << "  backscroll demo [--dir PATH]\n"
            << "  backscroll bench [--messages N] [--sync-messages N] [--snapshot-messages N]\n";
}

std::filesystem::path require_reset_dir(std::filesystem::path dir) {
  if (dir.empty()) {
    throw std::runtime_error("missing directory");
  }
  dir = std::filesystem::absolute(dir);
  if (std::distance(dir.begin(), dir.end()) < 2) {
    throw std::runtime_error("refusing to reset " + dir.string());
  }
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  return dir;
}

bool take_value(int argc, char** argv, int& index, std::string& out) {
  if (index + 1 >= argc) {
    return false;
  }
  ++index;
  out = argv[index];
  return true;
}

void run_demo(const std::filesystem::path& directory) {
  const pid_t pid = ::fork();
  if (pid < 0) {
    throw std::runtime_error("fork failed");
  }
  if (pid == 0) {
    try {
      Options options;
      options.sync_writes = true;
      options.flush_on_close = false;
      options.memtable_bytes = 64 * 1024 * 1024;
      auto log = ChannelLog::open(directory.string(), options);
      load_northstar(log);
      _exit(0);
    } catch (const std::exception& ex) {
      std::cerr << "demo writer: " << ex.what() << '\n';
      _exit(1);
    }
  }

  int status = 0;
  if (::waitpid(pid, &status, 0) < 0) {
    throw std::runtime_error("waitpid failed");
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    throw std::runtime_error("the writer process did not exit cleanly");
  }

  Options options;
  options.sync_writes = false;
  auto log = ChannelLog::open(directory.string(), options);
  const Stats recovered = log.stats();
  NorthstarScript script;
  script.raid_ms = NorthstarScript::kRaidMs;
  script.before_ms = NorthstarScript::kBeforeMs;
  script.viewers_before = NorthstarScript::kViewersBefore;
  script.viewers_after = NorthstarScript::kViewersAfter;
  script.outside_text = NorthstarScript::kOutside;
  script.removed_text = NorthstarScript::kRemoved;
  script.kept_text = NorthstarScript::kKept;

  const auto jump = log.jump_to_raid(NorthstarScript::kChannel, NorthstarScript::kWindowMs);
  if (!jump) {
    throw std::runtime_error("no viewer jump found after recovery");
  }
  if (jump->at_ms != script.raid_ms || jump->viewers_before != script.viewers_before ||
      jump->viewers_after != script.viewers_after) {
    throw std::runtime_error("recovered raid does not match the stream");
  }
  bool saw_kept = false;
  for (const Moment& moment : jump->around) {
    if (moment.text == script.removed_text || moment.text == script.outside_text) {
      throw std::runtime_error("backscroll contains a line it should have left out");
    }
    if (moment.text == script.kept_text) {
      saw_kept = true;
    }
  }
  if (!saw_kept) {
    throw std::runtime_error("backscroll is missing the raid chat");
  }
  const auto full_chat =
      log.scan(NorthstarScript::kChannel, MomentKind::Chat, 0, static_cast<uint64_t>(-1));
  bool saw_outside = false;
  for (const Moment& moment : full_chat) {
    if (moment.text == script.outside_text) {
      saw_outside = true;
    }
  }
  if (!saw_outside) {
    throw std::runtime_error("earlier chat was lost");
  }

  std::cout << "northstar was a quiet speedrun, until HarborDesk raided the channel.\n\n";
  std::cout << "The writer stopped without flushing, after every line had been synced to the journal.\n";
  std::cout << "Reopened the channel from " << commas(recovered.recovered_records)
            << " journal records"
            << (recovered.wal_tail_was_torn ? " (a torn tail was ignored)" : "") << ".\n\n";
  std::cout << "Viewer jump\n";
  std::cout << "  " << format_clock(jump->before_ms) << "   " << std::format("{:>7}", commas(jump->viewers_before))
            << " viewers\n";
  std::cout << "  " << format_clock(jump->at_ms) << "   " << std::format("{:>7}", commas(jump->viewers_after))
            << " viewers   (+" << commas(jump->viewers_after - jump->viewers_before) << ")\n\n";
  std::cout << "Backscroll, 20 seconds around " << format_clock(jump->at_ms) << "\n";
  for (const Moment& moment : jump->around) {
    std::cout << "  " << format_clock(moment.timestamp_ms) << "  " << std::format("{:<5}", kind_name(moment.kind))
              << "  " << moment.text << '\n';
  }
  std::cout << "\nA mod removed \"" << script.removed_text << "\". It is not in the backscroll.\n";
  std::cout << "\"" << script.outside_text << "\" is still in the channel, and outside this window.\n";

  log.flush();
  const Stats flushed = log.stats();
  std::cout << "\nFlushed the journal into " << flushed.l0_files + flushed.l1_files << " sorted run";
  if (flushed.l0_files + flushed.l1_files != 1) {
    std::cout << "s";
  }
  std::cout << ":\n";
  for (const auto& entry : std::filesystem::directory_iterator(directory)) {
    if (entry.path().extension() == ".sst") {
      std::cout << "  " << entry.path().filename().string() << "   " << commas(entry.file_size())
                << " bytes\n";
    }
  }
  std::cout << "HarborDesk's own channel is a separate key range, so this lookup never reads it.\n";
}

}  // namespace backscroll

int main(int argc, char** argv) {
  try {
    if (argc < 2) {
      backscroll::usage();
      return 2;
    }
    const std::string command = argv[1];
    std::string dir = "demo-data";
    backscroll::BenchConfig bench;
    for (int i = 2; i < argc; ++i) {
      const std::string flag = argv[i];
      std::string value;
      if (flag == "--dir") {
        if (!backscroll::take_value(argc, argv, i, value)) {
          backscroll::usage();
          return 2;
        }
        dir = value;
      } else if (flag == "--messages" || flag == "--sync-messages" || flag == "--snapshot-messages") {
        if (!backscroll::take_value(argc, argv, i, value)) {
          backscroll::usage();
          return 2;
        }
        const uint64_t parsed = std::stoull(value);
        if (flag == "--messages") {
          bench.messages = parsed;
        } else if (flag == "--sync-messages") {
          bench.sync_messages = parsed;
        } else {
          bench.snapshot_messages = parsed;
        }
      } else {
        backscroll::usage();
        return 2;
      }
    }

    if (command == "demo") {
      const auto directory = backscroll::require_reset_dir(dir);
      backscroll::run_demo(directory);
      return 0;
    }
    if (command == "bench") {
      backscroll::run_bench(bench);
      return 0;
    }
    backscroll::usage();
    return 2;
  } catch (const std::exception& ex) {
    std::cerr << "backscroll: " << ex.what() << '\n';
    return 1;
  }
}
