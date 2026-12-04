#pragma once
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace lsm {

class BlockCache {
public:
    using Block = std::shared_ptr<const std::string>;

    explicit BlockCache(std::size_t capacity_bytes) : capacity_(capacity_bytes) {}

    Block get(std::uint64_t key) {
        std::lock_guard lk(mu_);
        auto it = map_.find(key);
        if (it == map_.end()) {
            ++misses_;
            return nullptr;
        }
        ++hits_;
        lru_.splice(lru_.begin(), lru_, it->second);
        return it->second->second;
    }

    void put(std::uint64_t key, Block block) {
        if (capacity_ == 0) return;
        std::lock_guard lk(mu_);
        auto it = map_.find(key);
        if (it != map_.end()) {
            used_ -= it->second->second->size();
            lru_.erase(it->second);
            map_.erase(it);
        }
        used_ += block->size();
        lru_.emplace_front(key, std::move(block));
        map_[key] = lru_.begin();
        while (used_ > capacity_ && !lru_.empty()) {
            auto& back = lru_.back();
            used_ -= back.second->size();
            map_.erase(back.first);
            lru_.pop_back();
        }
    }

    void erase_file(std::uint32_t file_id) {
        std::lock_guard lk(mu_);
        for (auto it = lru_.begin(); it != lru_.end();) {
            if (static_cast<std::uint32_t>(it->first >> 32) == file_id) {
                used_ -= it->second->size();
                map_.erase(it->first);
                it = lru_.erase(it);
            } else {
                ++it;
            }
        }
    }

    std::uint64_t hits() const { return hits_; }
    std::uint64_t misses() const { return misses_; }
    void reset_stats() { hits_ = misses_ = 0; }

private:
    std::mutex mu_;
    std::size_t capacity_;
    std::size_t used_ = 0;
    std::list<std::pair<std::uint64_t, Block>> lru_;
    std::unordered_map<std::uint64_t, std::list<std::pair<std::uint64_t, Block>>::iterator> map_;
    std::uint64_t hits_ = 0;
    std::uint64_t misses_ = 0;
};

}
