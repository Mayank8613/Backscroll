# Design

## Requirements

The store has to do five things.

1. Append chat lines, viewer samples, and clip markers for more than one channel, in time order.
2. Answer "what happened on this channel between these two timestamps" without reading the rest of the history.
3. Find the biggest upward jump in the viewer count, then return the chat and clips in a window around it.
4. Hide a moderated message, including after sorted files are merged.
5. Reopen after a crash and still have every write that was synced. A torn last record is ignored. A bad checksum is not treated as data.

The workload that matters is a raid: a burst of appends, then a short range read, with a crash allowed in the middle.

## Why an LSM tree

Chat is append-heavy and time-ordered. The reads are ranges, not random updates of old keys. A structure that writes new data in order, and merges it later, matches that.

A B+ tree would also answer the range. It would do more random page writes during the burst, which is the moment this has to stay fast. The LSM keeps the burst as a sequential journal plus an in-memory ordered index.

## Keys

A key is big-endian so byte order is time order:

```
channel length (u16) | channel | kind (u8) | timestamp ms (u64) | event id (u64)
```

`kind` is chat, viewers, or clip. It sits before the timestamp, so all viewer samples for a channel are one contiguous range and all chat is another. The raid lookup scans viewers only. The backscroll scans chat and clips for a window. Another channel cannot fall inside that range, because the channel bytes are part of the prefix.

The event id is the store-wide sequence number, reserved before the key is built so the id inside the key and the id in the journal record are the same. A moderation delete writes a tombstone at the original key with a newer sequence. The higher sequence wins.

Viewer counts are an 8-byte value. Chat and clip labels are the raw text.

## Write path

`put` and `erase` append one record to the journal, then insert it into a skip list. The skip list is the memtable: expected O(log n) search and insert, height grows with probability 1/4, capped at 12.

If `sync_writes` is on, a journal fsync happens before a write is durable. `group_commit_records` is how many records share that fsync. The default is 1, so every put syncs before it returns. At 32, the put that fills the group syncs once for all 32, and that is the moment those lines are safe to acknowledge. A group that is not full yet is synced by `sync()`, by a flush, or by a clean shutdown. Turning `sync_writes` off skips the fsync. The benchmark reports all three: one sync per line, one sync per group, and no sync.

When the memtable passes its byte budget, it is written to a level-0 sorted file in key order, the manifest is updated, the memtable is cleared, and the journal is truncated back to its header. Level-0 files can overlap, because a later minute of the same channel sorts into the middle of an earlier file's key range.

## Sorted files

Each file is one immutable run:

- data blocks of about 4 KB, each with a CRC-32
- a bloom filter over every key in the file
- an index of the first key of each block, also checksummed
- a fixed footer with the offsets and the magic `BSST`

A point read checks the key range, asks the bloom filter, binary-searches the index, and reads one block. The filter is allowed to say "maybe" when the key is absent. It is not allowed to say "no" when the key is present. The tests insert thousands of keys and require every one of them to come back.

## Reads and the merge

A point read checks the memtable, then level-0 files from newest to oldest, then the one level-1 file whose range contains the key. The first hit wins, and a tombstone hit means the key is gone.

A range read is a k-way merge of the memtable and every file that overlaps the range. A heap orders the current head of each source. Equal keys collapse to the highest sequence. Tombstones are not returned.

With the level-0 trigger at 4, the fan-in stays small. The heap is the same algorithm you would use for a much larger fan-in.

## Compaction

When level 0 reaches the trigger, every level-0 file and every level-1 file are merged into new level-1 files of about `table_bytes`. Level-1 files do not overlap, because they are written in order and split on key boundaries.

Tombstones are dropped in this merge, and only in this merge. That is safe because the inputs are the entire older history of every key. A compaction that left an older file out would not be allowed to drop a delete, or the old value would come back. This store never does a partial merge, and the design depends on that.

The manifest is written to a temporary file, fsynced, and renamed over `MANIFEST`. Sorted files that are not in the manifest are deleted on the next open.

## Recovery

On open:

1. Load the manifest and check its checksum.
2. Open the sorted files it names, and delete any `.sst` it does not name.
3. Read the journal. A short or checksum-failed tail stops the replay. The valid prefix is kept and the torn tail is truncated so later appends do not get stranded behind it.
4. Replay those records into the memtable, using the sequence numbers already in the journal. `next_id` becomes one past the highest sequence seen.

A crash after a sorted file is in the manifest but before the journal is truncated replays records that are also on disk. The merge treats the equal sequence as one key. A crash before the manifest rename leaves the new file as an orphan and the journal as the source of truth.

The demo and `test_crash_keeps_synced_writes` take the hard version of this: the writer syncs, then `_exit`s, so destructors and the flush-on-close path do not run.

## Complexity

| Operation | Cost |
| --- | --- |
| Memtable search or insert | O(log n) expected |
| Point read | memtable, plus up to 4 overlapping files, plus one level-1 file. Each file is a bloom check and a binary search of its index |
| Range of R results across F files | O(R log F) for the heap merge, plus the blocks those results live in |
| Flush | O(M log M) already paid on insert, then a sequential write of the memtable |
| Compaction | a sequential rewrite of the files being merged |

Write amplification is sorted-run bytes written divided by the bytes of keys and values submitted. Compaction is why that number is greater than 1. A larger memtable flushes less often and lowers it. The benchmark prints the number for the run you just did.

## What I left out

These are the next pieces, not secrets in the current code.

- A block cache. Repeated reads of the same minute currently reread the blocks.
- Background flush and compaction. Both run on the write that crosses the threshold, and they hold the single mutex. A second thread would need a version switch so readers keep using the old files until the manifest publish.
- Compression and prefix encoding. Keys in one channel share a long prefix.
- More than two levels. Two levels are enough while level 0 is capped and level 1 is split into non-overlapping files. A third level is the same merge with a rule for when tombstones may be dropped.

## Concurrency

One mutex covers the database. Callers are single-threaded. The skip list is not safe to share without that lock. I did not pretend it was lock-free.
