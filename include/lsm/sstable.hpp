#pragma once
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "lsm/bloom.hpp"
#include "lsm/lru_cache.hpp"

namespace lsm {

enum class Lookup { NotFound, Found, Deleted };

class SSTableWriter {
public:
    SSTableWriter(const std::string& path, std::size_t block_size, int bloom_bits);
    ~SSTableWriter();

    void add(std::string_view key, std::optional<std::string_view> value);
    std::uint64_t finish();
    std::uint64_t bytes_so_far() const { return offset_ + block_.size(); }
    std::uint64_t entries() const { return count_; }

private:
    void flush_block();

    std::FILE* f_;
    std::size_t block_size_;
    BloomBuilder bloom_;
    std::string block_;
    std::string last_key_;
    std::string index_;
    std::uint64_t offset_ = 0;
    std::uint64_t count_ = 0;
};

class SSTable {
public:
    struct Entry {
        std::string key;
        std::optional<std::string> value;
    };

    class Iterator {
    public:
        explicit Iterator(const SSTable* t);
        bool valid() const { return valid_; }
        void next();
        std::string_view key() const { return key_; }
        std::optional<std::string_view> value() const {
            return has_value_ ? std::optional<std::string_view>(value_) : std::nullopt;
        }

    private:
        void load_block();
        void parse();

        const SSTable* t_;
        std::size_t block_idx_ = 0;
        std::shared_ptr<const std::string> block_;
        std::size_t pos_ = 0;
        bool valid_ = false;
        std::string_view key_;
        std::string_view value_;
        bool has_value_ = false;
    };

    static std::shared_ptr<SSTable> open(const std::string& path, std::uint32_t id, BlockCache* cache, bool use_bloom);
    ~SSTable();

    Lookup get(std::string_view key, std::string* value) const;
    Iterator iter() const { return Iterator(this); }

    std::uint32_t id() const { return id_; }
    const std::string& smallest() const { return smallest_; }
    const std::string& largest() const { return largest_; }
    std::uint64_t file_size() const { return file_size_; }
    std::uint64_t entries() const { return count_; }
    const std::string& path() const { return path_; }

    mutable std::uint64_t bloom_skips = 0;

private:
    struct IndexEntry {
        std::string last_key;
        std::uint64_t offset;
        std::uint32_t size;
    };

    std::shared_ptr<const std::string> read_block(std::size_t i) const;

    std::string path_;
    std::uint32_t id_ = 0;
    int fd_ = -1;
    BlockCache* cache_ = nullptr;
    bool use_bloom_ = true;
    BloomFilter bloom_;
    std::vector<IndexEntry> index_;
    std::string smallest_;
    std::string largest_;
    std::uint64_t file_size_ = 0;
    std::uint64_t count_ = 0;
};

}
