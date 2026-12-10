#include "harness.hpp"

#include "backscroll/bloom.hpp"
#include "backscroll/coding.hpp"
#include "backscroll/crc32.hpp"
#include "backscroll/skiplist.hpp"

#include <map>
#include <random>
#include <string>

void test_crc_and_coding() {
  CHECK_EQ(backscroll::crc32("123456789"), 0xCBF43926u);

  std::string bytes;
  backscroll::append_u8(bytes, 0x7f);
  backscroll::append_u16(bytes, 0xABCD);
  backscroll::append_u32(bytes, 0x01020304u);
  backscroll::append_u64(bytes, 0x0102030405060708ull);
  backscroll::Cursor cursor(bytes);
  CHECK_EQ(cursor.u8(), 0x7f);
  CHECK_EQ(cursor.u16(), 0xABCD);
  CHECK_EQ(cursor.u32(), 0x01020304u);
  CHECK_EQ(cursor.u64(), 0x0102030405060708ull);
  CHECK_EQ(cursor.remaining(), 0u);
}

void test_bloom() {
  std::vector<backscroll::KeyHash> present;
  present.reserve(2000);
  for (int i = 0; i < 2000; ++i) {
    present.push_back(backscroll::hash_key("key-" + std::to_string(i)));
  }
  const backscroll::BloomFilter filter = backscroll::BloomFilter::build(present, 10);
  for (int i = 0; i < 2000; ++i) {
    CHECK(filter.may_contain("key-" + std::to_string(i)));
  }
  int false_positives = 0;
  for (int i = 0; i < 2000; ++i) {
    if (filter.may_contain("missing-" + std::to_string(i))) {
      ++false_positives;
    }
  }
  CHECK(false_positives < 100);

  const std::string encoded = filter.encode();
  const backscroll::BloomFilter decoded = backscroll::BloomFilter::decode(encoded);
  CHECK(decoded.may_contain("key-0"));
  CHECK_EQ(decoded.bit_count(), filter.bit_count());
}

void test_skiplist() {
  backscroll::SkipList list;
  std::map<std::string, std::pair<std::string, bool>> model;
  std::mt19937 rng(7);
  for (int i = 0; i < 500; ++i) {
    const std::string key = "k" + std::to_string(rng() % 80);
    if (rng() % 5 == 0 && model.contains(key)) {
      list.insert(key, "", static_cast<uint64_t>(i + 1), true);
      model[key] = {"", true};
    } else {
      const std::string value = "v" + std::to_string(i);
      list.insert(key, value, static_cast<uint64_t>(i + 1), false);
      model[key] = {value, false};
    }
  }

  for (const auto& [key, value] : model) {
    const backscroll::Entry* found = list.find(key);
    CHECK(found != nullptr);
    CHECK_EQ(found->value, value.first);
    CHECK_EQ(found->tombstone, value.second);
  }
  CHECK(list.find("missing") == nullptr);

  auto iterator = list.seek("");
  auto expected = model.begin();
  size_t seen = 0;
  while (iterator.valid()) {
    CHECK(expected != model.end());
    CHECK_EQ(iterator.entry().key, expected->first);
    iterator.next();
    ++expected;
    ++seen;
  }
  CHECK_EQ(seen, model.size());

  auto mid = list.seek("k5");
  CHECK(mid.valid());
  CHECK(mid.entry().key >= "k5");

  list.clear();
  CHECK(list.empty());
  CHECK_EQ(list.approximate_bytes(), 0u);
}
