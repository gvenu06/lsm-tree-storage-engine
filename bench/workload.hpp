#pragma once
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

namespace bench {

inline std::string make_key(std::uint64_t k) {
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(k));
    return std::string(buf, 16);
}

inline std::string make_value(std::mt19937_64& rng, std::size_t n) {
    std::string v(n, '\0');
    for (std::size_t i = 0; i < n; i += 8) {
        std::uint64_t r = rng();
        for (std::size_t j = 0; j < 8 && i + j < n; ++j) v[i + j] = static_cast<char>('a' + ((r >> (j * 8)) % 26));
    }
    return v;
}

inline std::vector<std::uint64_t> uniform_keys(std::size_t n, std::uint64_t space, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::uniform_int_distribution<std::uint64_t> d(0, space - 1);
    std::vector<std::uint64_t> out(n);
    for (auto& k : out) k = d(rng);
    return out;
}

inline std::vector<std::uint64_t> zipf_keys(std::size_t n, std::uint64_t space, double theta, std::uint64_t seed) {
    std::vector<double> cdf(space);
    double sum = 0;
    for (std::uint64_t i = 0; i < space; ++i) sum += 1.0 / std::pow(double(i + 1), theta);
    double acc = 0;
    for (std::uint64_t i = 0; i < space; ++i) {
        acc += 1.0 / std::pow(double(i + 1), theta) / sum;
        cdf[i] = acc;
    }
    std::mt19937_64 rng(seed);
    std::uniform_real_distribution<double> u(0, 1);
    std::vector<std::uint64_t> perm(space);
    for (std::uint64_t i = 0; i < space; ++i) perm[i] = i;
    std::shuffle(perm.begin(), perm.end(), rng);
    std::vector<std::uint64_t> out(n);
    for (auto& k : out) {
        auto it = std::lower_bound(cdf.begin(), cdf.end(), u(rng));
        k = perm[std::min<std::size_t>(it - cdf.begin(), space - 1)];
    }
    return out;
}

}
