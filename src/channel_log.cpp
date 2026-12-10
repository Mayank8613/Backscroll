#include "backscroll/channel_log.hpp"

#include "backscroll/coding.hpp"
#include "io.hpp"

#include <algorithm>
#include <limits>

namespace backscroll {
namespace {

std::string encode_key(std::string_view channel, MomentKind kind, uint64_t timestamp_ms,
                       uint64_t event_id) {
  if (channel.empty() || channel.size() > 65535) {
    fail("channel name must be between 1 and 65535 bytes");
  }
  std::string out;
  append_u16(out, static_cast<uint16_t>(channel.size()));
  out.append(channel);
  append_u8(out, static_cast<uint8_t>(kind));
  append_u64(out, timestamp_ms);
  append_u64(out, event_id);
  return out;
}

Moment decode_moment(const Entry& entry) {
  Cursor cursor(entry.key);
  const uint16_t channel_len = cursor.u16();
  Moment moment;
  moment.channel = cursor.str(channel_len);
  const uint8_t kind = cursor.u8();
  if (kind != static_cast<uint8_t>(MomentKind::Chat) &&
      kind != static_cast<uint8_t>(MomentKind::Viewers) &&
      kind != static_cast<uint8_t>(MomentKind::Clip)) {
    fail("unknown moment kind in stored key");
  }
  moment.kind = static_cast<MomentKind>(kind);
  moment.timestamp_ms = cursor.u64();
  moment.event_id = cursor.u64();
  if (cursor.remaining() != 0) {
    fail("moment key has trailing bytes");
  }
  if (moment.kind == MomentKind::Viewers) {
    if (entry.value.size() != 8) {
      fail("viewer sample is the wrong size");
    }
    Cursor count(entry.value);
    moment.viewers = count.u64();
  } else {
    moment.text = entry.value;
  }
  return moment;
}

}  // namespace

const char* kind_name(MomentKind kind) {
  switch (kind) {
    case MomentKind::Chat:
      return "chat";
    case MomentKind::Viewers:
      return "viewers";
    case MomentKind::Clip:
      return "clip";
  }
  return "unknown";
}

ChannelLog::ChannelLog(std::unique_ptr<DB> db) : db_(std::move(db)) {}

ChannelLog ChannelLog::open(const std::string& directory, Options options) {
  return ChannelLog(DB::open(directory, std::move(options)));
}

Moment ChannelLog::append(std::string channel, MomentKind kind, uint64_t timestamp_ms,
                          std::string value, std::string text, uint64_t viewers) {
  const uint64_t id = db_->reserve_id();
  db_->commit(encode_key(channel, kind, timestamp_ms, id), value, id);
  Moment moment;
  moment.channel = std::move(channel);
  moment.kind = kind;
  moment.timestamp_ms = timestamp_ms;
  moment.event_id = id;
  moment.text = std::move(text);
  moment.viewers = viewers;
  return moment;
}

Moment ChannelLog::append_chat(std::string channel, uint64_t timestamp_ms, std::string text) {
  std::string stored = text;
  return append(std::move(channel), MomentKind::Chat, timestamp_ms, std::move(stored),
                std::move(text), 0);
}

Moment ChannelLog::append_viewers(std::string channel, uint64_t timestamp_ms, uint64_t viewers) {
  std::string stored;
  append_u64(stored, viewers);
  return append(std::move(channel), MomentKind::Viewers, timestamp_ms, std::move(stored), "",
                viewers);
}

Moment ChannelLog::append_clip(std::string channel, uint64_t timestamp_ms, std::string label) {
  std::string stored = label;
  return append(std::move(channel), MomentKind::Clip, timestamp_ms, std::move(stored),
                std::move(label), 0);
}

void ChannelLog::moderate(const Moment& moment) {
  db_->erase(encode_key(moment.channel, moment.kind, moment.timestamp_ms, moment.event_id));
}

std::vector<Moment> ChannelLog::scan(std::string_view channel, MomentKind kind, uint64_t start_ms,
                                     uint64_t end_ms) const {
  if (end_ms < start_ms) {
    return {};
  }
  const std::string start = encode_key(channel, kind, start_ms, 0);
  const std::string end = encode_key(channel, kind, end_ms, std::numeric_limits<uint64_t>::max());
  const std::vector<Entry> entries = db_->scan(start, end);
  std::vector<Moment> moments;
  moments.reserve(entries.size());
  for (const Entry& entry : entries) {
    moments.push_back(decode_moment(entry));
  }
  return moments;
}

std::optional<RaidJump> ChannelLog::jump_to_raid(std::string_view channel, uint64_t window_ms) const {
  const std::vector<Moment> viewers =
      scan(channel, MomentKind::Viewers, 0, std::numeric_limits<uint64_t>::max());
  if (viewers.size() < 2) {
    return std::nullopt;
  }
  bool found = false;
  uint64_t best_delta = 0;
  size_t best_index = 1;
  for (size_t i = 1; i < viewers.size(); ++i) {
    if (viewers[i].viewers <= viewers[i - 1].viewers) {
      continue;
    }
    const uint64_t delta = viewers[i].viewers - viewers[i - 1].viewers;
    if (!found || delta > best_delta) {
      found = true;
      best_delta = delta;
      best_index = i;
    }
  }
  if (!found) {
    return std::nullopt;
  }

  RaidJump jump;
  jump.at_ms = viewers[best_index].timestamp_ms;
  jump.before_ms = viewers[best_index - 1].timestamp_ms;
  jump.viewers_before = viewers[best_index - 1].viewers;
  jump.viewers_after = viewers[best_index].viewers;
  const uint64_t start = jump.at_ms > window_ms ? jump.at_ms - window_ms : 0;
  const uint64_t end = std::numeric_limits<uint64_t>::max() - jump.at_ms < window_ms
                           ? std::numeric_limits<uint64_t>::max()
                           : jump.at_ms + window_ms;
  jump.around = scan(channel, MomentKind::Chat, start, end);
  std::vector<Moment> clips = scan(channel, MomentKind::Clip, start, end);
  jump.around.insert(jump.around.end(), clips.begin(), clips.end());
  std::sort(jump.around.begin(), jump.around.end(), [](const Moment& a, const Moment& b) {
    if (a.timestamp_ms != b.timestamp_ms) {
      return a.timestamp_ms < b.timestamp_ms;
    }
    return a.event_id < b.event_id;
  });
  return jump;
}

void ChannelLog::sync() { db_->sync(); }

void ChannelLog::flush() { db_->flush(); }

void ChannelLog::compact() { db_->compact(); }

Stats ChannelLog::stats() const { return db_->stats(); }

std::vector<Entry> ChannelLog::inspect_disk() const { return db_->inspect_disk(); }

}  // namespace backscroll
