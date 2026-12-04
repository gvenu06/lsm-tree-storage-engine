#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "lsm/lru_cache.hpp"
#include "lsm/sstable.hpp"
#include "lsm/wal.hpp"

namespace lsm {

struct Options {
    std::size_t memtable_bytes = 4 << 20;
    std::size_t block_size = 4096;
    int bloom_bits_per_key = 10;
    bool use_bloom = true;
    std::size_t block_cache_bytes = 64 << 20;
    std::size_t l0_compaction_trigger = 4;
    std::uint64_t level1_bytes = 16ull << 20;
    int level_multiplier = 10;
    std::uint64_t target_file_bytes = 4ull << 20;
    bool sync_wal = false;
};

struct Stats {
    std::uint64_t user_bytes = 0;
    std::uint64_t wal_bytes = 0;
    std::uint64_t flush_bytes = 0;
    std::uint64_t compaction_bytes = 0;
    std::uint64_t flushes = 0;
    std::uint64_t compactions = 0;
    std::uint64_t cache_hits = 0;
    std::uint64_t cache_misses = 0;
    std::uint64_t bloom_skips = 0;
    double write_amplification() const {
        return user_bytes ? double(flush_bytes + compaction_bytes) / double(user_bytes) : 0.0;
    }
    double write_amplification_with_wal() const {
        return user_bytes ? double(wal_bytes + flush_bytes + compaction_bytes) / double(user_bytes) : 0.0;
    }
};

class DB {
public:
    static constexpr int kLevels = 4;

    static std::unique_ptr<DB> open(const std::string& dir, Options opts = {});
    ~DB();

    void put(std::string_view key, std::string_view value);
    void del(std::string_view key);
    std::optional<std::string> get(std::string_view key);
    void flush();
    Stats stats();
    std::array<std::size_t, kLevels> files_per_level();
    void reset_read_stats();

private:
    DB(std::string dir, Options opts);

    void write(std::string_view key, std::optional<std::string_view> value);
    void flush_locked();
    void maybe_compact();
    void compact_level(int level);
    std::vector<std::shared_ptr<SSTable>> write_merged(std::vector<std::shared_ptr<SSTable>> inputs, int out_level);
    std::uint64_t level_limit(int level) const;
    std::uint64_t level_bytes(int level) const;
    void save_manifest();
    void load_manifest();
    std::string table_path(std::uint32_t id) const;
    std::string wal_path() const { return dir_ + "/wal.log"; }

    std::string dir_;
    Options opts_;
    std::mutex mu_;
    std::map<std::string, std::optional<std::string>, std::less<>> mem_;
    std::size_t mem_bytes_ = 0;
    std::unique_ptr<WalWriter> wal_;
    BlockCache cache_;
    std::array<std::vector<std::shared_ptr<SSTable>>, kLevels> levels_;
    std::array<std::size_t, kLevels> compact_cursor_{};
    std::uint32_t next_id_ = 1;
    Stats stats_;
};

}
