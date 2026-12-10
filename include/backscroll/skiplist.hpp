#pragma once

#include "backscroll/entry.hpp"

#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <utility>

namespace backscroll {

// In-memory ordered index for the writes that have not been flushed yet.
// Search and insert are O(log n) in expectation. p = 1/4, max height 12.
class SkipList {
 public:
  static constexpr int kMaxHeight = 12;

 private:
  struct Node {
    Entry entry;
    int height = kMaxHeight;
    Node* next[kMaxHeight]{};
  };

 public:
  SkipList() : rng_(std::random_device{}()) { head_ = new Node(); }

  ~SkipList() { free_nodes(); }

  SkipList(const SkipList&) = delete;
  SkipList& operator=(const SkipList&) = delete;

  void insert(std::string key, std::string value, uint64_t sequence, bool tombstone) {
    Node* update[kMaxHeight];
    Node* current = head_;
    const std::string_view probe = key;
    for (int level = kMaxHeight - 1; level >= 0; --level) {
      while (current->next[level] != nullptr &&
             std::string_view(current->next[level]->entry.key) < probe) {
        current = current->next[level];
      }
      update[level] = current;
    }
    current = current->next[0];
    if (current != nullptr && std::string_view(current->entry.key) == probe) {
      if (sequence < current->entry.sequence) {
        return;
      }
      bytes_ -= current->entry.value.size();
      current->entry.value = std::move(value);
      current->entry.sequence = sequence;
      current->entry.tombstone = tombstone;
      bytes_ += current->entry.value.size();
      return;
    }

    const int height = random_height();
    bytes_ += key.size() + value.size() + 24;
    auto* node = new Node();
    node->height = height;
    node->entry.key = std::move(key);
    node->entry.value = std::move(value);
    node->entry.sequence = sequence;
    node->entry.tombstone = tombstone;
    for (int level = 0; level < height; ++level) {
      node->next[level] = update[level]->next[level];
      update[level]->next[level] = node;
    }
    ++count_;
  }

  // Pointer stays valid until the next insert or clear. Null if the key is absent.
  const Entry* find(std::string_view key) const {
    const Node* current = head_;
    for (int level = kMaxHeight - 1; level >= 0; --level) {
      while (current->next[level] != nullptr &&
             std::string_view(current->next[level]->entry.key) < key) {
        current = current->next[level];
      }
    }
    current = current->next[0];
    if (current != nullptr && std::string_view(current->entry.key) == key) {
      return &current->entry;
    }
    return nullptr;
  }

  class Iterator {
   public:
    bool valid() const { return node_ != nullptr; }
    const Entry& entry() const { return node_->entry; }
    void next() { node_ = node_ == nullptr ? nullptr : node_->next[0]; }

   private:
    friend class SkipList;
    explicit Iterator(const Node* node) : node_(node) {}
    const Node* node_ = nullptr;
  };

  // First entry with key >= `target`, or the end.
  Iterator seek(std::string_view target) const {
    const Node* current = head_;
    for (int level = kMaxHeight - 1; level >= 0; --level) {
      while (current->next[level] != nullptr &&
             std::string_view(current->next[level]->entry.key) < target) {
        current = current->next[level];
      }
    }
    return Iterator(current->next[0]);
  }

  size_t approximate_bytes() const { return bytes_; }
  size_t size() const { return count_; }
  bool empty() const { return count_ == 0; }

  void clear() {
    free_nodes();
    head_ = new Node();
    count_ = 0;
    bytes_ = 0;
  }

 private:
  int random_height() {
    int height = 1;
    while (height < kMaxHeight && (rng_() & 3) == 0) {
      ++height;
    }
    return height;
  }

  void free_nodes() {
    if (head_ == nullptr) {
      return;
    }
    Node* current = head_->next[0];
    while (current != nullptr) {
      Node* next = current->next[0];
      delete current;
      current = next;
    }
    delete head_;
    head_ = nullptr;
  }

  Node* head_ = nullptr;
  size_t bytes_ = 0;
  size_t count_ = 0;
  std::mt19937 rng_;
};

}  // namespace backscroll
