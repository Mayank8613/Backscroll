# Backscroll

Backscroll is a C++ replay index for a live channel. It keeps the minute a stream blows up: the viewer jump, the chat around it, and a clip marker. If the process dies in the middle of that minute, the journal still has it.

I built it after watching a raid land on a small stream. Chat goes quiet, then another channel sends its audience over and the room is unreadable. The thing people want right after that is the backscroll: when the count jumped, and what was said. A flat log makes that question a reread of the whole stream. Rewriting a sorted file on every message falls over at the same moment the room gets busy. This store takes the fast append and still answers a time range.

It is a model of that problem, in the shape of a Twitch or YouTube raid, but it is not those systems.

## Run it

From the Desktop copy:

```bash
cd "$HOME/Desktop/Backscroll"
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/backscroll demo
```

The same folder can also run the tests and the benchmark:

```bash
./build/backscroll_tests
./build/backscroll bench
```

`demo` writes a scripted raid, stops the writer without a clean shutdown, reopens the channel from the journal, and prints the minute around the viewer jump. It resets its directory (`demo-data` by default).

`bench` compares three ways of keeping the same chat:

- append to a flat log, then reread the whole file for every window
- rewrite a sorted snapshot on every message
- Backscroll

The bench checks that the flat log and Backscroll return the same messages for every window. If they disagree, it exits with an error.

You need a C++20 compiler and CMake 3.16 or newer.

## What the demo is showing

`northstar` is a quiet speedrun, about 120 viewers. At 20:14:00 HarborDesk raids it and the count goes to 6,400. One chat line is removed by a mod. One earlier line sits outside the 20 second window, so the backscroll does not print it, and a full scan of the channel still finds it. HarborDesk's own channel is stored in the same database and is not part of the northstar lookup.

The writer syncs every line to the journal and then exits without flushing memory. The next open replays the journal. That is the crash path. The tests also do it with `fork` and `_exit`, so the writer's destructors never run.

## My Pitch

Live chat is quiet until it isn't. A raid writes more in a minute than the rest of the hour, and the read people want is not "the latest line." It is a range: the viewer samples that show the jump, and the chat in the seconds around it. A moderator delete has to stay deleted after files get merged. A crash mid-raid cannot take the last minute with it.

A single growing log makes that range a scan of everything ever said. Keeping one big sorted file and rewriting it on every message is fine while the room is quiet and gets worse exactly when the raid hits, because every new line rewrites the history. I wanted the write path to stay an append, and the read path to touch the minute I asked for.

The index is an LSM tree. New moments go into a skip list in memory and a write-ahead log on disk. When the skip list fills, it is written as an immutable sorted file with a bloom filter in front of it, so a lookup can skip files that cannot contain the key. Overlapping files get merged with a heap. The merge is where a moderated message finally disappears: the delete only wins once every older copy of that key is in the merge. Keys are ordered by channel, then kind, then time, so viewer samples and chat are separate ranges. Finding the spike does not read the chat, and reading one minute of chat does not read the other channel.

A durable chat line does not get its own disk sync. Lines share a sync in groups of 32. The group is safe to acknowledge once that sync returns, including a short tail that did not fill a group. One sync per line is still available, and the demo uses that.

The tests pin that down: a model of random writes against `std::map` across flushes and compaction, a torn journal tail, a real `_exit` without destructors, a corrupted sorted-file block, and the northstar raid still pointing at 20:14:00 after compaction and reopen.

## One release run

```text
./build/backscroll bench --messages 200000 --sync-messages 400 --snapshot-messages 2000
```

```text
Appending the chat
  flat log                        0.015 s       13,684,786 rows/s
  backscroll                      0.608 s          328,716 rows/s

Looking up a 5 second window
  flat log, read whole file       3.428 s
  backscroll, read the window     0.104 s

Journal durability, 400 appends
  fsync every write               0.038 s    400 syncs
  group commit, 32 per sync       0.002 s     13 syncs
  fsync off                       <0.001 s      0 syncs

Rewriting a sorted file on every chat line, 2,000 messages
  sorted snapshot                 0.292 s
  backscroll, same messages       0.004 s

flushes 13, compactions 3, level 0 1, level 1 6
write amplification 4.41 (sorted-run bytes / user bytes)
window lookup was 32.8x faster than rereading the flat log
```

The flat log is the faster append. It is the wrong shape for the question. Asking for 400 different 5 second windows was about 33 times faster here, because each lookup reads that window instead of the whole channel. Rewriting a sorted snapshot on every line was already much slower at 2,000 messages, and that cost grows with the square of the history. Durability is the other gap: one sync per line took 0.038 seconds for 400 appends, and one sync per 32 lines took 0.002 seconds. Both of those runs are durable. The 13 syncs cover every line, including the short tail after the last full group. Write amplification is 4.41 on this run because compaction rewrites sorted files. A bigger memtable lowers it. Numbers will move on another machine. Re-run the command rather than quoting these.

## Layout

| Piece | Where |
| --- | --- |
| Skip list, bloom filter, journal, sorted files, merge | `include/backscroll`, `src/db.cpp`, `src/sstable.cpp`, `src/wal.cpp` |
| Channel keys, raid lookup, moderation | `src/channel_log.cpp` |
| The scripted stream | `src/scenario.cpp` |
| Demo and benchmark | `src/cli.cpp`, `src/bench.cpp` |
| Requirements, file format, and what I left out | `DESIGN.md` |

## Tests

`backscroll_tests` covers the structures, the storage engine, crash recovery, and the raid. `ctest --test-dir build` also runs the demo.

Sanitizers:

```bash
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DBACKSCROLL_SANITIZE=ON
cmake --build build-asan -j
./build-asan/backscroll_tests
```
