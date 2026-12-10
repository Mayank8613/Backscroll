#pragma once

#include "backscroll/channel_log.hpp"

#include <cstdint>
#include <string>

namespace backscroll {

struct NorthstarScript {
  static constexpr const char* kChannel = "northstar";
  static constexpr const char* kOther = "harbordesk";
  static constexpr uint64_t kWindowMs = 20000;
  static constexpr uint64_t kBeforeMs = (20 * 3600 + 13 * 60 + 50) * 1000ull;
  static constexpr uint64_t kRaidMs = (20 * 3600 + 14 * 60) * 1000ull;
  static constexpr uint64_t kViewersBefore = 118;
  static constexpr uint64_t kViewersAfter = 6400;
  static constexpr const char* kOutside = "starting the run";
  static constexpr const char* kRemoved = "free prime in bio";
  static constexpr const char* kKept = "we brought snacks";

  uint64_t raid_ms = 0;
  uint64_t before_ms = 0;
  uint64_t viewers_before = 0;
  uint64_t viewers_after = 0;
  std::string outside_text;
  std::string removed_text;
  std::string kept_text;
};

// A quiet speedrun, then a raid. The moderated line is deleted before this returns.
NorthstarScript load_northstar(ChannelLog& log);

std::string format_clock(uint64_t timestamp_ms);

}  // namespace backscroll
