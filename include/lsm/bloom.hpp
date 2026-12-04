#pragma once
#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

#include "lsm/coding.hpp"

namespace lsm {

class BloomBuilder {
public:
    explicit BloomBuilder(int bits_per_key) : bits_per_key_(bits_per_key) {}

    void add(std::string_view key) { hashes_.push_back(hash64(key)); }

    std::string finish() const {
        std::size_t bits = std::max<std::size_t>(64, hashes_.size() * bits_per_key_);
        std::size_t bytes = (bits + 7) / 8;
        bits = bytes * 8;
        int k = std::clamp(static_cast<int>(std::round(bits_per_key_ * 0.69)), 1, 30);
        std::string out(bytes, '\0');
        for (std::uint64_t h : hashes_) {
            std::uint32_t h1 = static_cast<std::uint32_t>(h), h2 = static_cast<std::uint32_t>(h >> 32);
            for (int i = 0; i < k; ++i) {
                std::size_t b = (h1 + static_cast<std::uint64_t>(i) * h2) % bits;
                out[b / 8] |= static_cast<char>(1 << (b % 8));
            }
        }
        out.push_back(static_cast<char>(k));
        return out;
    }

private:
    int bits_per_key_;
    std::vector<std::uint64_t> hashes_;
};

class BloomFilter {
public:
    BloomFilter() = default;
    explicit BloomFilter(std::string data) : data_(std::move(data)) {}

    bool may_contain(std::string_view key) const {
        if (data_.size() < 2) return true;
        int k = data_.back();
        std::size_t bits = (data_.size() - 1) * 8;
        std::uint64_t h = hash64(key);
        std::uint32_t h1 = static_cast<std::uint32_t>(h), h2 = static_cast<std::uint32_t>(h >> 32);
        for (int i = 0; i < k; ++i) {
            std::size_t b = (h1 + static_cast<std::uint64_t>(i) * h2) % bits;
            if (!(data_[b / 8] & (1 << (b % 8)))) return false;
        }
        return true;
    }

    std::size_t bytes() const { return data_.size(); }

private:
    std::string data_;
};

}
