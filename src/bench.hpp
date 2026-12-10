#pragma once

#include <cstdint>

namespace backscroll {

struct BenchConfig {
  uint64_t messages = 100000;
  uint64_t sync_messages = 300;
  int group_commit_records = 32;
  uint64_t snapshot_messages = 1500;
  int windows = 400;
};

void run_bench(const BenchConfig& config);

}  // namespace backscroll
