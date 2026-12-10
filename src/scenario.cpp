#include "backscroll/scenario.hpp"

#include <format>

namespace backscroll {
namespace {

uint64_t clock_ms(int hours, int minutes, int seconds) {
  return static_cast<uint64_t>((hours * 3600 + minutes * 60 + seconds) * 1000);
}

}  // namespace

std::string format_clock(uint64_t timestamp_ms) {
  const uint64_t hours = timestamp_ms / 3600000;
  const uint64_t minutes = (timestamp_ms / 60000) % 60;
  const uint64_t seconds = (timestamp_ms / 1000) % 60;
  return std::format("{:02}:{:02}:{:02}", hours, minutes, seconds);
}

NorthstarScript load_northstar(ChannelLog& log) {
  NorthstarScript script;
  script.outside_text = NorthstarScript::kOutside;
  script.removed_text = NorthstarScript::kRemoved;
  script.kept_text = NorthstarScript::kKept;
  script.before_ms = NorthstarScript::kBeforeMs;
  script.raid_ms = NorthstarScript::kRaidMs;
  script.viewers_before = NorthstarScript::kViewersBefore;
  script.viewers_after = NorthstarScript::kViewersAfter;

  const char* channel = NorthstarScript::kChannel;
  log.append_viewers(channel, clock_ms(20, 12, 0), 102);
  log.append_viewers(channel, clock_ms(20, 12, 30), 121);
  log.append_viewers(channel, clock_ms(20, 13, 0), 130);
  log.append_viewers(channel, clock_ms(20, 13, 30), 122);
  log.append_viewers(channel, script.before_ms, script.viewers_before);
  log.append_viewers(channel, script.raid_ms, script.viewers_after);
  log.append_viewers(channel, clock_ms(20, 14, 20), 5400);

  log.append_chat(channel, clock_ms(20, 12, 5), script.outside_text);
  log.append_chat(channel, clock_ms(20, 13, 40), "one more try on this boss");
  log.append_chat(channel, clock_ms(20, 13, 48), "the run is still clean");
  log.append_chat(channel, clock_ms(20, 13, 58), "this boss is awful");
  log.append_clip(channel, script.raid_ms, "raid from HarborDesk");
  log.append_chat(channel, script.raid_ms, "HarborDesk raided with a crowd");
  log.append_chat(channel, clock_ms(20, 14, 1), script.kept_text);
  const Moment spam = log.append_chat(channel, clock_ms(20, 14, 2), script.removed_text);
  log.moderate(spam);
  log.append_chat(channel, clock_ms(20, 14, 3), "hello northstar");
  log.append_chat(channel, clock_ms(20, 14, 4), "that jump scared me");
  log.append_chat(channel, clock_ms(20, 14, 6), "clip that");
  log.append_chat(channel, clock_ms(20, 14, 20), "chat is slowing down");

  log.append_chat(NorthstarScript::kOther, clock_ms(20, 13, 55), "raiding northstar now");
  return script;
}

}  // namespace backscroll
