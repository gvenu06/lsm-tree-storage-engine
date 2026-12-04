# LSM-Tree Storage Engine

A crash-recoverable log-structured merge tree key-value store in C++20.

## Design

- **Write path**: every put/delete is appended to a CRC-checked write-ahead log, then applied to a sorted in-memory memtable. When the memtable passes its size limit it is flushed to an immutable SSTable in L0 and the WAL is reset.
- **SSTables**: 4 KB data blocks, a block index of last keys, and a per-table Bloom filter (10 bits/key), followed by a fixed footer. Deletes are stored as tombstones.
- **Read path**: memtable, then L0 newest to oldest, then one candidate file per level found by binary search on key ranges. Each table is checked against its Bloom filter before any block is read, and blocks are served from a shared LRU block cache.
- **Compaction**: leveled, L0 to L3. L0 compacts into L1 after 4 files, and each deeper level compacts one file at a time (round robin) into the next once it passes its size budget (16 MB, x10 per level). A k-way merge keeps the newest version of each key and drops tombstones at the bottom level.
- **Recovery**: a manifest listing the live files per level is rewritten atomically (write + rename) after every flush and compaction. On open, the manifest restores the tables and the WAL is replayed. A torn final WAL record fails its CRC and is ignored.

```
include/lsm/  db.hpp  sstable.hpp  wal.hpp  bloom.hpp  lru_cache.hpp  coding.hpp
src/          db.cpp  sstable.cpp  wal.cpp
bench/        bench_lsm.cpp  rocksdb_compare.cpp  workload.hpp
tests/        test_lsm.cpp
```

## Build

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/lsm_tests
./build/lsm_bench 1000000
```

RocksDB comparison (needs a RocksDB build):

```
cmake -S . -B build -DLSM_ROCKSDB_COMPARE=ON -DROCKSDB_ROOT=/path/to/rocksdb
cmake --build build --target rocksdb_compare && ./build/rocksdb_compare 1000000
```

## Results

2-vCPU Intel Xeon @ 2.30GHz cloud VM, 16-byte keys, 100-byte values, 1M operations, WAL on without fsync per write.

| Workload | Result |
|---|---|
| Random writes | 275K-300K ops/s |
| Random write amplification (SSTable bytes / user bytes) | 6.4x |
| Zipfian writes (theta 0.99) | 763K ops/s, 1.04x write amplification |
| Reads, Bloom filter + LRU cache | 538K ops/s, 1.86 µs mean, 79% block cache hit rate |
| Reads, no Bloom filter, no cache | 427K ops/s, 2.34 µs mean |
| Table probes skipped by Bloom filters | 320K over 500K reads |
| RocksDB 9.7 random writes (same workload, no compression, Bloom filter on) | 620K-670K ops/s |

RocksDB is about 2x faster on random writes here. The main gap is that this engine flushes and compacts on the writer's thread, while RocksDB runs both in the background. The dataset fits in the OS page cache, so the uncached read path still mostly hits memory and the Bloom filter and cache gain is modest (1.3x).
