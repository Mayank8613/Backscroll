#include "harness.hpp"

#include "backscroll/channel_log.hpp"
#include "backscroll/scenario.hpp"

#include <string>

namespace {

bool contains_text(const std::vector<backscroll::Moment>& moments, const std::string& text) {
  for (const backscroll::Moment& moment : moments) {
    if (moment.text == text) {
      return true;
    }
  }
  return false;
}

}  // namespace

void test_northstar_raid() {
  TempDir dir("northstar");
  backscroll::Options options;
  options.sync_writes = false;
  options.memtable_bytes = 1;
  options.table_bytes = 180;
  options.block_bytes = 64;
  options.l0_compaction_trigger = 4;

  auto log = backscroll::ChannelLog::open(dir.str(), options);
  const backscroll::NorthstarScript script = backscroll::load_northstar(log);
  const auto jump = log.jump_to_raid(backscroll::NorthstarScript::kChannel,
                                     backscroll::NorthstarScript::kWindowMs);
  CHECK(jump.has_value());
  if (!jump) {
    return;
  }
  CHECK_EQ(jump->at_ms, script.raid_ms);
  CHECK_EQ(jump->before_ms, script.before_ms);
  CHECK_EQ(jump->viewers_before, script.viewers_before);
  CHECK_EQ(jump->viewers_after, script.viewers_after);
  CHECK(contains_text(jump->around, script.kept_text));
  CHECK(!contains_text(jump->around, script.removed_text));
  CHECK(!contains_text(jump->around, script.outside_text));

  const auto all_chat = log.scan(backscroll::NorthstarScript::kChannel, backscroll::MomentKind::Chat, 0,
                                 static_cast<uint64_t>(-1));
  CHECK(contains_text(all_chat, script.outside_text));
  CHECK(!contains_text(all_chat, script.removed_text));

  const auto other = log.scan(backscroll::NorthstarScript::kOther, backscroll::MomentKind::Chat, 0,
                              static_cast<uint64_t>(-1));
  CHECK_EQ(other.size(), 1u);
  for (const backscroll::Moment& moment : all_chat) {
    CHECK_EQ(moment.channel, std::string(backscroll::NorthstarScript::kChannel));
  }

  log.compact();
  const auto after = log.jump_to_raid(backscroll::NorthstarScript::kChannel,
                                      backscroll::NorthstarScript::kWindowMs);
  CHECK(after.has_value());
  if (after) {
    CHECK_EQ(after->at_ms, script.raid_ms);
    CHECK(contains_text(after->around, script.kept_text));
    CHECK(!contains_text(after->around, script.removed_text));
  }
  for (const backscroll::Entry& entry : log.inspect_disk()) {
    CHECK(!entry.tombstone);
    CHECK(entry.value.find(script.removed_text) == std::string::npos);
  }

  log = backscroll::ChannelLog::open(dir.str(), options);
  const auto reopened = log.jump_to_raid(backscroll::NorthstarScript::kChannel,
                                         backscroll::NorthstarScript::kWindowMs);
  CHECK(reopened.has_value());
  if (reopened) {
    CHECK_EQ(reopened->viewers_after, script.viewers_after);
    CHECK(!contains_text(reopened->around, script.removed_text));
  }
}

void test_flat_viewers_are_not_a_raid() {
  TempDir dir("flat");
  backscroll::Options options;
  options.sync_writes = false;
  auto log = backscroll::ChannelLog::open(dir.str(), options);
  log.append_viewers("quiet", 1000, 40);
  log.append_viewers("quiet", 2000, 40);
  log.append_viewers("quiet", 3000, 39);
  CHECK(!log.jump_to_raid("quiet", 1000).has_value());
}
