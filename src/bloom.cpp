#include "backscroll/bloom.hpp"

#include "backscroll/coding.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace backscroll {

KeyHash hash_key(std::string_view key) {
  uint64_t h1 = 14695981039346656037ull;
  uint64_t h2 = 0x9e3779b185ebca87ull;
  for (unsigned char byte : key) {
    h1 ^= byte;
    h1 *= 1099511628211ull;
    h2 ^= byte;
    h2 *= 0x100000001b3ull;
  }
  h2 |= 1ull;
  return KeyHash{h1, h2};
}

void BloomFilter::set_bit(size_t index) {
  bits_[index / 8] =
      static_cast<uint8_t>(bits_[index / 8] | static_cast<uint8_t>(1u << (index % 8)));
}

bool BloomFilter::get_bit(size_t index) const {
  return (bits_[index / 8] & static_cast<uint8_t>(1u << (index % 8))) != 0;
}

bool BloomFilter::may_contain_hash(KeyHash hash) const {
  if (bit_count_ == 0 || probes_ == 0) {
    return true;
  }
  for (int i = 0; i < probes_; ++i) {
    const size_t bit =
        static_cast<size_t>((hash.h1 + static_cast<uint64_t>(i) * hash.h2) % bit_count_);
    if (!get_bit(bit)) {
      return false;
    }
  }
  return true;
}

BloomFilter BloomFilter::build(const std::vector<KeyHash>& keys, int bits_per_key) {
  BloomFilter filter;
  const size_t n = std::max<size_t>(keys.size(), 1);
  const int bits = std::max(bits_per_key, 1);
  filter.bit_count_ = std::max<size_t>(n * static_cast<size_t>(bits), 64);
  filter.probes_ = std::max(1, static_cast<int>(std::lround(static_cast<double>(bits) * 0.693)));
  filter.bits_.assign((filter.bit_count_ + 7) / 8, 0);
  for (const KeyHash& hash : keys) {
    for (int i = 0; i < filter.probes_; ++i) {
      const size_t bit =
          static_cast<size_t>((hash.h1 + static_cast<uint64_t>(i) * hash.h2) % filter.bit_count_);
      filter.set_bit(bit);
    }
  }
  return filter;
}

bool BloomFilter::may_contain(std::string_view key) const { return may_contain_hash(hash_key(key)); }

std::string BloomFilter::encode() const {
  std::string out;
  append_u32(out, static_cast<uint32_t>(probes_));
  append_u64(out, bit_count_);
  append_u32(out, static_cast<uint32_t>(bits_.size()));
  out.append(reinterpret_cast<const char*>(bits_.data()), bits_.size());
  return out;
}

BloomFilter BloomFilter::decode(std::string_view bytes) {
  Cursor cursor(bytes);
  BloomFilter filter;
  filter.probes_ = static_cast<int>(cursor.u32());
  filter.bit_count_ = static_cast<size_t>(cursor.u64());
  const uint32_t nbytes = cursor.u32();
  if (nbytes > 64 * 1024 * 1024) {
    throw std::runtime_error("bloom filter is unreasonably large");
  }
  std::string_view raw = cursor.bytes(nbytes);
  if (cursor.remaining() != 0) {
    throw std::runtime_error("bloom filter has trailing bytes");
  }
  filter.bits_.assign(raw.begin(), raw.end());
  const size_t expected = filter.bit_count_ == 0 ? 0 : (filter.bit_count_ + 7) / 8;
  if (filter.bits_.size() != expected) {
    throw std::runtime_error("bloom filter length does not match its bit count");
  }
  return filter;
}

}  // namespace backscroll
