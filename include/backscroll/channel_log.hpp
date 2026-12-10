#pragma once

#include "backscroll/db.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace backscroll {

enum class MomentKind : uint8_t { Chat = 1, Viewers = 2, Clip = 3 };

struct Moment {
  std::string channel;
  MomentKind kind = MomentKind::Chat;
  uint64_t timestamp_ms = 0;
  uint64_t event_id = 0;
  std::string text;
  uint64_t viewers = 0;
};

struct RaidJump {
  uint64_t at_ms = 0;
  uint64_t before_ms = 0;
  uint64_t viewers_before = 0;
  uint64_t viewers_after = 0;
  // Chat and clip markers in [at - window, at + window], in time order.
  std::vector<Moment> around;
};

// The part you would actually describe in an interview.
// Keys are channel, then kind, then time, so "viewer samples for this channel"
// and "chat in this minute" are two short ranges, not a scan of every stream.
class ChannelLog {
 public:
  static ChannelLog open(const std::string& directory, Options options = {});

  Moment append_chat(std::string channel, uint64_t timestamp_ms, std::string text);
  Moment append_viewers(std::string channel, uint64_t timestamp_ms, uint64_t viewers);
  Moment append_clip(std::string channel, uint64_t timestamp_ms, std::string label);
  void moderate(const Moment& moment);

  std::vector<Moment> scan(std::string_view channel, MomentKind kind, uint64_t start_ms,
                           uint64_t end_ms) const;
  std::optional<RaidJump> jump_to_raid(std::string_view channel, uint64_t window_ms) const;

  void sync();
  void flush();
  void compact();
  Stats stats() const;
  std::vector<Entry> inspect_disk() const;

 private:
  explicit ChannelLog(std::unique_ptr<DB> db);
  Moment append(std::string channel, MomentKind kind, uint64_t timestamp_ms, std::string value,
                std::string text, uint64_t viewers);

  std::unique_ptr<DB> db_;
};

const char* kind_name(MomentKind kind);

}  // namespace backscroll
