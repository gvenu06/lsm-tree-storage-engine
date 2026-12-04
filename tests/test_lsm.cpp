#include <gtest/gtest.h>

#include <filesystem>
#include <map>
#include <random>

#include "lsm/bloom.hpp"
#include "lsm/db.hpp"
#include "lsm/lru_cache.hpp"

namespace fs = std::filesystem;
using namespace lsm;

namespace {
std::string tmpdir(const std::string& name) {
    auto p = fs::temp_directory_path() / ("lsm_test_" + name);
    fs::remove_all(p);
    return p.string();
}

Options small() {
    Options o;
    o.memtable_bytes = 16 << 10;
    o.block_size = 512;
    o.level1_bytes = 64 << 10;
    o.target_file_bytes = 16 << 10;
    o.block_cache_bytes = 32 << 10;
    return o;
}
}

TEST(Bloom, NoFalseNegativesAndLowFalsePositives) {
    BloomBuilder b(10);
    for (int i = 0; i < 10000; ++i) b.add("key" + std::to_string(i));
    BloomFilter f(b.finish());
    for (int i = 0; i < 10000; ++i) EXPECT_TRUE(f.may_contain("key" + std::to_string(i)));
    int fp = 0;
    for (int i = 0; i < 10000; ++i) fp += f.may_contain("other" + std::to_string(i));
    EXPECT_LT(fp, 300);
}

TEST(Cache, EvictsLeastRecentlyUsed) {
    BlockCache c(30);
    auto blk = [](char ch) { return std::make_shared<const std::string>(10, ch); };
    c.put(1, blk('a'));
    c.put(2, blk('b'));
    c.put(3, blk('c'));
    EXPECT_NE(c.get(1), nullptr);
    c.put(4, blk('d'));
    EXPECT_EQ(c.get(2), nullptr);
    EXPECT_NE(c.get(1), nullptr);
    EXPECT_NE(c.get(4), nullptr);
}

TEST(DB, PutGetDelete) {
    auto db = DB::open(tmpdir("basic"), small());
    db->put("a", "1");
    db->put("b", "2");
    EXPECT_EQ(db->get("a"), "1");
    db->del("a");
    EXPECT_FALSE(db->get("a").has_value());
    EXPECT_EQ(db->get("b"), "2");
    EXPECT_FALSE(db->get("zzz").has_value());
}

TEST(DB, MatchesReferenceAcrossFlushesAndCompactions) {
    auto db = DB::open(tmpdir("model"), small());
    std::map<std::string, std::string> ref;
    std::mt19937 rng(5);
    for (int i = 0; i < 40000; ++i) {
        std::string k = "k" + std::to_string(rng() % 5000);
        if (rng() % 7 == 0) {
            db->del(k);
            ref.erase(k);
        } else {
            std::string v = "v" + std::to_string(i) + std::string(rng() % 40, 'x');
            db->put(k, v);
            ref[k] = v;
        }
    }
    auto lv = db->files_per_level();
    EXPECT_GT(lv[1] + lv[2] + lv[3], 0u);
    for (int i = 0; i < 5000; ++i) {
        std::string k = "k" + std::to_string(i);
        auto it = ref.find(k);
        auto got = db->get(k);
        if (it == ref.end()) EXPECT_FALSE(got.has_value()) << k;
        else EXPECT_EQ(got, it->second) << k;
    }
}

TEST(DB, RecoversFromWalAfterCrash) {
    auto dir = tmpdir("wal");
    {
        auto db = DB::open(dir, small());
        db->put("x", "1");
        db->put("y", "2");
        db->del("x");
    }
    auto db = DB::open(dir, small());
    EXPECT_FALSE(db->get("x").has_value());
    EXPECT_EQ(db->get("y"), "2");
}

TEST(DB, RecoversTablesFromManifest) {
    auto dir = tmpdir("manifest");
    {
        auto db = DB::open(dir, small());
        for (int i = 0; i < 5000; ++i) db->put("key" + std::to_string(i), std::string(30, 'a' + i % 26));
        db->flush();
    }
    auto db = DB::open(dir, small());
    for (int i = 0; i < 5000; i += 97) EXPECT_EQ(db->get("key" + std::to_string(i)), std::string(30, 'a' + i % 26));
}

TEST(DB, TornWalTailIsIgnored) {
    auto dir = tmpdir("torn");
    {
        auto db = DB::open(dir, small());
        db->put("a", "1");
        db->put("b", "2");
    }
    auto wal = dir + "/wal.log";
    fs::resize_file(wal, fs::file_size(wal) - 3);
    auto db = DB::open(dir, small());
    EXPECT_EQ(db->get("a"), "1");
    EXPECT_FALSE(db->get("b").has_value());
}
