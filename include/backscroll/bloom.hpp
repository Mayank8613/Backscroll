#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace backscroll {

struct KeyHash {
  uint64_t h1 = 0;
  uint64_t h2 = 0;
};

KeyHash hash_key(std::string_view key);

// A bloom filter answers "this key is definitely not here" or "it might be".
// A "yes" can be wrong. A "no" is never wrong, which is what makes it safe on the read path.
class BloomFilter {
 public:
  BloomFilter() = default;

  static BloomFilter build(const std::vector<KeyHash>& keys, int bits_per_key);

  bool may_contain(std::string_view key) const;
  std::string encode() const;
  static BloomFilter decode(std::string_view bytes);

  size_t bit_count() const { return bit_count_; }
  int probes() const { return probes_; }

 private:
  void set_bit(size_t index);
  bool get_bit(size_t index) const;
  bool may_contain_hash(KeyHash hash) const;

  std::vector<uint8_t> bits_;
  size_t bit_count_ = 0;
  int probes_ = 0;
};

}  // namespace backscroll
