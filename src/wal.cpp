#include "backscroll/wal.hpp"

#include "backscroll/coding.hpp"
#include "backscroll/crc32.hpp"
#include "io.hpp"

#include <filesystem>

namespace backscroll {
namespace {

constexpr char kMagic[4] = {'B', 'S', 'W', 'L'};
constexpr uint32_t kVersion = 1;
constexpr size_t kHeaderSize = 8;
constexpr uint32_t kMaxRecord = 64 * 1024 * 1024;

std::string encode_frame(const WalRecord& record) {
  std::string payload;
  append_u8(payload, static_cast<uint8_t>(record.op));
  append_u64(payload, record.sequence);
  if (record.key.size() > kMaxRecord || record.value.size() > kMaxRecord) {
    fail("wal record is too large");
  }
  append_u32(payload, static_cast<uint32_t>(record.key.size()));
  payload.append(record.key);
  append_u32(payload, static_cast<uint32_t>(record.value.size()));
  payload.append(record.value);

  std::string frame;
  append_u32(frame, static_cast<uint32_t>(payload.size()));
  append_u32(frame, crc32(payload));
  frame.append(payload);
  return frame;
}

void write_header(int fd) {
  std::string header;
  header.append(kMagic, 4);
  append_u32(header, kVersion);
  pwrite_full(fd, header.data(), header.size(), 0);
}

}  // namespace

WriteAheadLog::~WriteAheadLog() {
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }
}

WalRecovery WriteAheadLog::open(const std::string& path) {
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }

  const bool existed = std::filesystem::exists(path);
  fd_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
  if (fd_ < 0) {
    io_fail("open wal " + path);
  }

  WalRecovery recovery;
  if (!existed || std::filesystem::file_size(path) == 0) {
    write_header(fd_);
    fsync_fd(fd_);
    end_ = kHeaderSize;
    synced_end_ = end_;
    return recovery;
  }

  const uint64_t file_size = std::filesystem::file_size(path);
  std::string data(static_cast<size_t>(file_size), '\0');
  pread_full(fd_, data.data(), data.size(), 0);
  if (data.size() < kHeaderSize || data.compare(0, 4, kMagic, 4) != 0) {
    fail("wal " + path + " does not start with the backscroll header");
  }
  Cursor header(std::string_view(data).substr(4));
  const uint32_t version = header.u32();
  if (version != kVersion) {
    fail("unsupported wal version");
  }

  size_t pos = kHeaderSize;
  while (pos + 8 <= data.size()) {
    Cursor lengths(std::string_view(data).substr(pos, 8));
    const uint32_t payload_len = lengths.u32();
    const uint32_t expected_crc = lengths.u32();
    if (payload_len > kMaxRecord || pos + 8 + payload_len > data.size()) {
      recovery.tail_was_torn = true;
      break;
    }
    const std::string_view payload(data.data() + pos + 8, payload_len);
    if (crc32(payload) != expected_crc) {
      recovery.tail_was_torn = true;
      break;
    }
    try {
      Cursor cursor(payload);
      WalRecord record;
      const uint8_t op = cursor.u8();
      if (op != static_cast<uint8_t>(WalOp::Put) && op != static_cast<uint8_t>(WalOp::Delete)) {
        recovery.tail_was_torn = true;
        break;
      }
      record.op = static_cast<WalOp>(op);
      record.sequence = cursor.u64();
      const uint32_t key_len = cursor.u32();
      record.key = cursor.str(key_len);
      const uint32_t value_len = cursor.u32();
      record.value = cursor.str(value_len);
      if (cursor.remaining() != 0) {
        recovery.tail_was_torn = true;
        break;
      }
      recovery.records.push_back(std::move(record));
      pos += 8 + payload_len;
    } catch (const std::runtime_error&) {
      recovery.tail_was_torn = true;
      break;
    }
  }
  if (pos != data.size()) {
    recovery.tail_was_torn = true;
  }

  if (pos != data.size()) {
    if (::ftruncate(fd_, static_cast<off_t>(pos)) != 0) {
      io_fail("truncate wal");
    }
    fsync_fd(fd_);
  }
  end_ = pos;
  synced_end_ = end_;
  return recovery;
}

uint64_t WriteAheadLog::append(const WalRecord& record, bool sync) {
  if (fd_ < 0) {
    fail("wal is not open");
  }
  const std::string frame = encode_frame(record);
  pwrite_full(fd_, frame.data(), frame.size(), end_);
  end_ += frame.size();
  if (sync) {
    fsync_fd(fd_);
    synced_end_ = end_;
  }
  return frame.size();
}

void WriteAheadLog::sync() {
  if (fd_ < 0) {
    fail("wal is not open");
  }
  if (synced_end_ == end_) {
    return;
  }
  fsync_fd(fd_);
  synced_end_ = end_;
}

void WriteAheadLog::reset() {
  if (fd_ < 0) {
    fail("wal is not open");
  }
  if (::ftruncate(fd_, 0) != 0) {
    io_fail("truncate wal");
  }
  write_header(fd_);
  end_ = kHeaderSize;
  fsync_fd(fd_);
  synced_end_ = end_;
}

}  // namespace backscroll
