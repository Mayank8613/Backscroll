#include "backscroll/sstable.hpp"

#include "backscroll/coding.hpp"
#include "backscroll/crc32.hpp"
#include "io.hpp"

#include <filesystem>
#include <utility>

namespace backscroll {
namespace {

constexpr char kMagic[4] = {'B', 'S', 'S', 'T'};
constexpr uint32_t kVersion = 1;
constexpr size_t kFooterSize = 64;
constexpr uint32_t kMaxKey = 16 * 1024 * 1024;
constexpr uint32_t kMaxValue = 64 * 1024 * 1024;
constexpr uint32_t kMaxBlock = 64 * 1024 * 1024;

std::string encode_entry(std::string_view key, std::string_view value, uint64_t sequence,
                         bool tombstone) {
  if (key.size() > kMaxKey || value.size() > kMaxValue) {
    fail("sstable entry is too large");
  }
  std::string out;
  append_u32(out, static_cast<uint32_t>(key.size()));
  out.append(key);
  append_u32(out, static_cast<uint32_t>(value.size()));
  out.append(value);
  append_u64(out, sequence);
  append_u8(out, tombstone ? 1 : 0);
  return out;
}

std::vector<Entry> decode_entries(std::string_view payload) {
  std::vector<Entry> entries;
  Cursor cursor(payload);
  while (cursor.remaining() > 0) {
    Entry entry;
    const uint32_t key_len = cursor.u32();
    if (key_len > kMaxKey) {
      fail("corrupt sstable key length");
    }
    entry.key = cursor.str(key_len);
    const uint32_t value_len = cursor.u32();
    if (value_len > kMaxValue) {
      fail("corrupt sstable value length");
    }
    entry.value = cursor.str(value_len);
    entry.sequence = cursor.u64();
    entry.tombstone = cursor.u8() != 0;
    entries.push_back(std::move(entry));
  }
  return entries;
}

std::string checked_section(std::string payload) {
  const uint32_t sum = crc32(payload);
  append_u32(payload, sum);
  return payload;
}

std::string_view verify_section(std::string_view bytes, const char* what) {
  if (bytes.size() < 4) {
    fail(std::string("corrupt sstable ") + what);
  }
  const std::string_view payload = bytes.substr(0, bytes.size() - 4);
  Cursor crc_cursor(bytes.substr(bytes.size() - 4));
  const uint32_t expected = crc_cursor.u32();
  if (crc32(payload) != expected) {
    fail(std::string("corrupt sstable ") + what);
  }
  return payload;
}

}  // namespace

TableWriter::TableWriter(std::string path, int bits_per_key, size_t block_bytes)
    : path_(std::move(path)),
      bits_per_key_(bits_per_key),
      block_bytes_(block_bytes == 0 ? 4096 : block_bytes) {
  fd_ = ::open(path_.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd_ < 0) {
    io_fail("open " + path_);
  }
}

TableWriter::~TableWriter() {
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }
  if (!finished_) {
    std::error_code ignored;
    std::filesystem::remove(path_, ignored);
  }
}

void TableWriter::add(std::string_view key, std::string_view value, uint64_t sequence,
                      bool tombstone) {
  if (finished_) {
    fail("sstable writer is already finished");
  }
  if (have_last_ && key <= std::string_view(last_key_)) {
    fail("sstable keys must be added in sorted order");
  }
  const std::string encoded = encode_entry(key, value, sequence, tombstone);
  if (!block_.empty() && block_.size() + encoded.size() > block_bytes_) {
    flush_block();
  }
  if (block_.empty()) {
    first_of_block_ = std::string(key);
  }
  if (!have_last_) {
    smallest_ = std::string(key);
  }
  block_.append(encoded);
  hashes_.push_back(hash_key(key));
  last_key_ = std::string(key);
  largest_ = last_key_;
  have_last_ = true;
  ++count_;
}

void TableWriter::flush_block() {
  if (block_.empty()) {
    return;
  }
  const std::string framed = checked_section(block_);
  if (framed.size() > kMaxBlock) {
    fail("sstable block is too large");
  }
  pwrite_full(fd_, framed.data(), framed.size(), offset_);
  BlockRef ref;
  ref.first_key = first_of_block_;
  ref.offset = offset_;
  ref.size = static_cast<uint32_t>(framed.size());
  index_.push_back(std::move(ref));
  offset_ += framed.size();
  block_.clear();
  first_of_block_.clear();
}

TableInfo TableWriter::finish() {
  if (finished_) {
    fail("sstable writer is already finished");
  }
  if (count_ == 0) {
    fail("refusing to write an empty sstable");
  }
  flush_block();

  const BloomFilter bloom = BloomFilter::build(hashes_, bits_per_key_);
  hashes_.clear();
  const std::string bloom_section = checked_section(bloom.encode());
  const uint64_t bloom_off = offset_;
  pwrite_full(fd_, bloom_section.data(), bloom_section.size(), offset_);
  offset_ += bloom_section.size();

  std::string index;
  append_u32(index, static_cast<uint32_t>(smallest_.size()));
  index.append(smallest_);
  append_u32(index, static_cast<uint32_t>(largest_.size()));
  index.append(largest_);
  append_u32(index, static_cast<uint32_t>(index_.size()));
  for (const BlockRef& block : index_) {
    append_u32(index, static_cast<uint32_t>(block.first_key.size()));
    index.append(block.first_key);
    append_u64(index, block.offset);
    append_u32(index, block.size);
  }
  const std::string index_section = checked_section(std::move(index));
  const uint64_t index_off = offset_;
  pwrite_full(fd_, index_section.data(), index_section.size(), offset_);
  offset_ += index_section.size();

  std::string footer;
  append_u64(footer, index_off);
  append_u64(footer, index_section.size());
  append_u64(footer, bloom_off);
  append_u64(footer, bloom_section.size());
  append_u64(footer, count_);
  append_u32(footer, kVersion);
  append_u32(footer, static_cast<uint32_t>(block_bytes_));
  append_u64(footer, 0);
  footer.append(kMagic, 4);
  append_u32(footer, 0);
  if (footer.size() != kFooterSize) {
    fail("internal footer size mismatch");
  }
  pwrite_full(fd_, footer.data(), footer.size(), offset_);
  offset_ += footer.size();
  fsync_fd(fd_);
  ::close(fd_);
  fd_ = -1;
  finished_ = true;

  std::filesystem::path parent = std::filesystem::path(path_).parent_path();
  if (parent.empty()) {
    parent = ".";
  }
  sync_directory(parent);

  TableInfo info;
  info.path = path_;
  info.smallest = smallest_;
  info.largest = largest_;
  info.bytes = offset_;
  info.entries = count_;
  return info;
}

TableReader::TableReader(std::string path) : path_(std::move(path)) {
  fd_ = ::open(path_.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd_ < 0) {
    io_fail("open " + path_);
  }
  const uint64_t file_size = std::filesystem::file_size(path_);
  if (file_size < kFooterSize) {
    fail("sstable is too small: " + path_);
  }
  std::string footer(kFooterSize, '\0');
  pread_full(fd_, footer.data(), footer.size(), file_size - kFooterSize);
  if (footer.compare(56, 4, kMagic, 4) != 0) {
    fail("sstable magic mismatch: " + path_);
  }
  Cursor cursor(footer);
  const uint64_t index_off = cursor.u64();
  const uint64_t index_len = cursor.u64();
  const uint64_t bloom_off = cursor.u64();
  const uint64_t bloom_len = cursor.u64();
  entry_count_ = cursor.u64();
  const uint32_t version = cursor.u32();
  if (version != kVersion) {
    fail("unsupported sstable version");
  }
  if (index_len > kMaxBlock || bloom_len > kMaxBlock || index_off + index_len > file_size ||
      bloom_off + bloom_len > file_size) {
    fail("corrupt sstable footer");
  }

  std::string bloom_bytes(static_cast<size_t>(bloom_len), '\0');
  pread_full(fd_, bloom_bytes.data(), bloom_bytes.size(), bloom_off);
  bloom_ = BloomFilter::decode(verify_section(bloom_bytes, "bloom filter"));

  std::string index_bytes(static_cast<size_t>(index_len), '\0');
  pread_full(fd_, index_bytes.data(), index_bytes.size(), index_off);
  Cursor index(verify_section(index_bytes, "index"));
  const uint32_t smallest_len = index.u32();
  smallest_ = index.str(smallest_len);
  const uint32_t largest_len = index.u32();
  largest_ = index.str(largest_len);
  const uint32_t blocks = index.u32();
  if (blocks > 10 * 1000 * 1000) {
    fail("corrupt sstable index");
  }
  index_.reserve(blocks);
  for (uint32_t i = 0; i < blocks; ++i) {
    IndexEntry entry;
    const uint32_t key_len = index.u32();
    if (key_len > kMaxKey) {
      fail("corrupt sstable index key");
    }
    entry.first_key = index.str(key_len);
    entry.offset = index.u64();
    entry.size = index.u32();
    if (entry.size < 4 || entry.size > kMaxBlock || entry.offset + entry.size > file_size) {
      fail("corrupt sstable block pointer");
    }
    index_.push_back(std::move(entry));
  }
  if (index.remaining() != 0) {
    fail("corrupt sstable index trailing bytes");
  }
}

TableReader::~TableReader() {
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }
}

size_t TableReader::find_block(std::string_view key) const {
  size_t lo = 0;
  size_t hi = index_.size();
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (std::string_view(index_[mid].first_key) <= key) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  return lo == 0 ? 0 : lo - 1;
}

std::vector<Entry> TableReader::read_block(size_t block_index) const {
  if (block_index >= index_.size()) {
    return {};
  }
  const IndexEntry& ref = index_[block_index];
  std::string bytes(ref.size, '\0');
  pread_full(fd_, bytes.data(), bytes.size(), ref.offset);
  return decode_entries(verify_section(bytes, "data block"));
}

BlockLookup TableReader::get(std::string_view key) const {
  BlockLookup result;
  if (index_.empty() || key < std::string_view(smallest_) || key > std::string_view(largest_)) {
    return result;
  }
  result.consulted_bloom = true;
  if (!bloom_.may_contain(key)) {
    result.bloom_rejected = true;
    return result;
  }
  const std::vector<Entry> block = read_block(find_block(key));
  for (const Entry& entry : block) {
    if (entry.key == key) {
      result.entry = entry;
      return result;
    }
  }
  return result;
}

void TableReader::Iterator::load(size_t block_index) {
  block_index_ = block_index;
  pos_ = 0;
  if (table_ == nullptr || block_index >= table_->index_.size()) {
    block_.clear();
    armed_ = false;
    return;
  }
  block_ = table_->read_block(block_index);
  armed_ = true;
}

void TableReader::Iterator::next() {
  if (!valid()) {
    return;
  }
  ++pos_;
  if (pos_ >= block_.size()) {
    load(block_index_ + 1);
  }
}

TableReader::Iterator TableReader::seek(std::string_view key) const {
  Iterator iterator;
  iterator.table_ = this;
  if (index_.empty()) {
    return iterator;
  }
  const size_t block =
      key <= std::string_view(index_.front().first_key) ? 0 : find_block(key);
  iterator.load(block);
  while (iterator.valid() && std::string_view(iterator.entry().key) < key) {
    iterator.next();
  }
  return iterator;
}

}  // namespace backscroll
