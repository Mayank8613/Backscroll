#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace backscroll {

inline void append_u8(std::string& out, uint8_t value) {
  out.push_back(static_cast<char>(value));
}

inline void append_u16(std::string& out, uint16_t value) {
  char bytes[2] = {static_cast<char>((value >> 8) & 0xff),
                   static_cast<char>(value & 0xff)};
  out.append(bytes, 2);
}

inline void append_u32(std::string& out, uint32_t value) {
  char bytes[4] = {static_cast<char>((value >> 24) & 0xff),
                   static_cast<char>((value >> 16) & 0xff),
                   static_cast<char>((value >> 8) & 0xff),
                   static_cast<char>(value & 0xff)};
  out.append(bytes, 4);
}

inline void append_u64(std::string& out, uint64_t value) {
  char bytes[8];
  for (int i = 7; i >= 0; --i) {
    bytes[i] = static_cast<char>(value & 0xff);
    value >>= 8;
  }
  out.append(bytes, 8);
}

// A cursor over a byte buffer. Reads are big-endian and throw if the buffer ends early.
class Cursor {
 public:
  explicit Cursor(std::string_view input) : in_(input) {}

  size_t remaining() const { return in_.size(); }
  std::string_view rest() const { return in_; }

  uint8_t u8() {
    require(1);
    uint8_t value = static_cast<uint8_t>(in_[0]);
    in_.remove_prefix(1);
    return value;
  }

  uint16_t u16() {
    require(2);
    uint16_t value = (static_cast<uint16_t>(static_cast<uint8_t>(in_[0])) << 8) |
                     static_cast<uint8_t>(in_[1]);
    in_.remove_prefix(2);
    return value;
  }

  uint32_t u32() {
    require(4);
    uint32_t value = 0;
    for (int i = 0; i < 4; ++i) {
      value = (value << 8) | static_cast<uint8_t>(in_[static_cast<size_t>(i)]);
    }
    in_.remove_prefix(4);
    return value;
  }

  uint64_t u64() {
    require(8);
    uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
      value = (value << 8) | static_cast<uint8_t>(in_[static_cast<size_t>(i)]);
    }
    in_.remove_prefix(8);
    return value;
  }

  std::string_view bytes(size_t n) {
    require(n);
    std::string_view out = in_.substr(0, n);
    in_.remove_prefix(n);
    return out;
  }

  std::string str(size_t n) { return std::string(bytes(n)); }

 private:
  void require(size_t n) const {
    if (in_.size() < n) {
      throw std::runtime_error("truncated record");
    }
  }

  std::string_view in_;
};

}  // namespace backscroll
