#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <unistd.h>

#include "lsm/db.hpp"
#include "workload.hpp"

namespace fs = std::filesystem;
using clk = std::chrono::steady_clock;

static double secs(clk::time_point a) { return std::chrono::duration<double>(clk::now() - a).count(); }

int main(int argc, char** argv) {
    std::size_t n = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 1'000'000;
    std::size_t value_size = 100;
    std::string dir = "/tmp/lsm_bench";
    fs::remove_all(dir);

    auto keys = bench::uniform_keys(n, n * 4, 1);
    std::mt19937_64 rng(7);
    std::vector<std::string> values(1024);
    for (auto& v : values) v = bench::make_value(rng, value_size);

    {
        auto db = lsm::DB::open(dir);
        auto t0 = clk::now();
        for (std::size_t i = 0; i < n; ++i) db->put(bench::make_key(keys[i]), values[i & 1023]);
        db->flush();
        double s = secs(t0);
        auto st = db->stats();
        auto lv = db->files_per_level();
        std::printf("random_write  n=%zu  %.0f ops/s  write_amp(sst)=%.2fx  write_amp(+wal)=%.2fx  files L0..L3=%zu/%zu/%zu/%zu\n",
                    n, n / s, st.write_amplification(), st.write_amplification_with_wal(), lv[0], lv[1], lv[2], lv[3]);
    }

    auto reads = bench::zipf_keys(n / 2, n * 4, 0.99, 3);
    for (std::size_t i = 0; i < reads.size(); i += 2) reads[i] = keys[reads[i] % n];

    auto drop_page_cache = [&] {
        for (auto& e : fs::directory_iterator(dir)) {
            int fd = ::open(e.path().c_str(), O_RDONLY);
            if (fd < 0) continue;
            fdatasync(fd);
            posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
            ::close(fd);
        }
    };

    auto run_reads = [&](const char* label, lsm::Options o) {
        drop_page_cache();
        auto db = lsm::DB::open(dir, o);
        db->reset_read_stats();
        std::size_t found = 0;
        auto t0 = clk::now();
        for (auto k : reads) found += db->get(bench::make_key(k)).has_value();
        double s = secs(t0);
        auto st = db->stats();
        double hit = st.cache_hits + st.cache_misses ? 100.0 * st.cache_hits / double(st.cache_hits + st.cache_misses) : 0;
        std::printf("%-26s %.0f ops/s  mean=%.2fus  found=%zu  cache_hit=%.1f%%  bloom_skips=%llu\n", label,
                    reads.size() / s, s / reads.size() * 1e6, found, hit, (unsigned long long)st.bloom_skips);
        return s;
    };

    lsm::Options plain;
    plain.use_bloom = false;
    plain.block_cache_bytes = 0;
    lsm::Options full;
    double a = run_reads("read (no bloom, no cache)", plain);
    double b = run_reads("read (bloom + lru cache)", full);
    std::printf("read speedup from bloom + cache: %.1fx\n", a / b);

    fs::remove_all(dir);
    {
        auto skew = bench::zipf_keys(n, n, 0.99, 11);
        auto db = lsm::DB::open(dir);
        auto t0 = clk::now();
        for (std::size_t i = 0; i < n; ++i) db->put(bench::make_key(skew[i]), values[i & 1023]);
        db->flush();
        double s = secs(t0);
        auto st = db->stats();
        std::printf("zipf_write    n=%zu  %.0f ops/s  write_amp(sst)=%.2fx  write_amp(+wal)=%.2fx  compactions=%llu\n", n,
                    n / s, st.write_amplification(), st.write_amplification_with_wal(),
                    (unsigned long long)st.compactions);
    }
    fs::remove_all(dir);
}
