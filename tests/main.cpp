#include "harness.hpp"

#include <iostream>

void test_crc_and_coding();
void test_bloom();
void test_skiplist();
void test_wal();
void test_sstable();
void test_db_matches_a_map();
void test_tombstone_is_dropped();
void test_torn_journal_reopens();
void test_crash_keeps_synced_writes();
void test_group_commit_counts();
void test_group_commit_survives_crash();
void test_northstar_raid();
void test_flat_viewers_are_not_a_raid();

int main() {
  try {
    test_crc_and_coding();
    test_bloom();
    test_skiplist();
    test_wal();
    test_sstable();
    test_db_matches_a_map();
    test_tombstone_is_dropped();
    test_torn_journal_reopens();
    test_crash_keeps_synced_writes();
    test_group_commit_counts();
    test_group_commit_survives_crash();
    test_northstar_raid();
    test_flat_viewers_are_not_a_raid();
  } catch (const std::exception& ex) {
    std::cerr << "exception: " << ex.what() << '\n';
    return 1;
  }
  return test_result();
}
