#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

#include <rocksdb/db.h>
#include <rocksdb/options.h>
#include <rocksdb/table.h>
#include <rocksdb/filter_policy.h>

#include "lsm/db.hpp"
#include "workload.hpp"

namespace fs = std::filesystem;
using clk = std::chrono::steady_clock;

int main(int argc, char** argv) {
    std::size_t n = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 1'000'000;
    auto keys = bench::uniform_keys(n, n * 4, 1);
    std::mt19937_64 rng(7);
    std::vector<std::string> values(1024);
    for (auto& v : values) v = bench::make_value(rng, 100);
    std::vector<std::string> skeys(n);
    for (std::size_t i = 0; i < n; ++i) skeys[i] = bench::make_key(keys[i]);

    double ours, theirs;
    {
        std::string dir = "/tmp/cmp_lsm";
        fs::remove_all(dir);
        auto db = lsm::DB::open(dir);
        auto t0 = clk::now();
        for (std::size_t i = 0; i < n; ++i) db->put(skeys[i], values[i & 1023]);
        db->flush();
        ours = n / std::chrono::duration<double>(clk::now() - t0).count();
        fs::remove_all(dir);
    }
    {
        std::string dir = "/tmp/cmp_rocks";
        fs::remove_all(dir);
        rocksdb::Options o;
        o.create_if_missing = true;
        o.compression = rocksdb::kNoCompression;
        o.write_buffer_size = 4 << 20;
        rocksdb::BlockBasedTableOptions t;
        t.filter_policy.reset(rocksdb::NewBloomFilterPolicy(10));
        o.table_factory.reset(rocksdb::NewBlockBasedTableFactory(t));
        rocksdb::DB* db;
        auto s = rocksdb::DB::Open(o, dir, &db);
        if (!s.ok()) {
            std::fprintf(stderr, "%s\n", s.ToString().c_str());
            return 1;
        }
        rocksdb::WriteOptions wo;
        auto t0 = clk::now();
        for (std::size_t i = 0; i < n; ++i) db->Put(wo, skeys[i], values[i & 1023]);
        db->Flush(rocksdb::FlushOptions());
        theirs = n / std::chrono::duration<double>(clk::now() - t0).count();
        delete db;
        fs::remove_all(dir);
    }
    std::printf("random_write n=%zu  lsm=%.0f ops/s  rocksdb=%.0f ops/s  ratio=%.2fx\n", n, ours, theirs, ours / theirs);
}
