#include "lsm/db.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <queue>
#include <sstream>

namespace fs = std::filesystem;

namespace lsm {

DB::DB(std::string dir, Options opts) : dir_(std::move(dir)), opts_(opts), cache_(opts.block_cache_bytes) {}

std::unique_ptr<DB> DB::open(const std::string& dir, Options opts) {
    fs::create_directories(dir);
    auto db = std::unique_ptr<DB>(new DB(dir, opts));
    db->load_manifest();
    replay_wal(db->wal_path(), [&](std::string_view k, std::optional<std::string_view> v) {
        db->mem_bytes_ += k.size() + (v ? v->size() : 0) + 16;
        db->mem_[std::string(k)] = v ? std::optional<std::string>(std::string(*v)) : std::nullopt;
    });
    db->wal_ = std::make_unique<WalWriter>(db->wal_path(), opts.sync_wal);
    return db;
}

DB::~DB() {
    if (wal_) wal_->flush();
}

std::string DB::table_path(std::uint32_t id) const {
    char name[32];
    std::snprintf(name, sizeof(name), "/%06u.sst", id);
    return dir_ + name;
}

void DB::put(std::string_view key, std::string_view value) { write(key, value); }
void DB::del(std::string_view key) { write(key, std::nullopt); }

void DB::write(std::string_view key, std::optional<std::string_view> value) {
    std::lock_guard lk(mu_);
    stats_.user_bytes += key.size() + (value ? value->size() : 0);
    stats_.wal_bytes += wal_->append(key, value);
    auto it = mem_.find(key);
    std::size_t add = key.size() + (value ? value->size() : 0) + 16;
    if (it == mem_.end()) {
        mem_.emplace(std::string(key), value ? std::optional<std::string>(std::string(*value)) : std::nullopt);
        mem_bytes_ += add;
    } else {
        mem_bytes_ -= it->first.size() + (it->second ? it->second->size() : 0) + 16;
        it->second = value ? std::optional<std::string>(std::string(*value)) : std::nullopt;
        mem_bytes_ += add;
    }
    if (mem_bytes_ >= opts_.memtable_bytes) flush_locked();
}

std::optional<std::string> DB::get(std::string_view key) {
    std::lock_guard lk(mu_);
    auto it = mem_.find(key);
    if (it != mem_.end()) return it->second;
    std::string value;
    for (auto t = levels_[0].rbegin(); t != levels_[0].rend(); ++t) {
        auto r = (*t)->get(key, &value);
        if (r == Lookup::Found) return value;
        if (r == Lookup::Deleted) return std::nullopt;
    }
    for (int l = 1; l < kLevels; ++l) {
        auto& files = levels_[l];
        auto f = std::lower_bound(files.begin(), files.end(), key,
                                  [](const std::shared_ptr<SSTable>& t, std::string_view k) { return t->largest() < k; });
        if (f == files.end()) continue;
        auto r = (*f)->get(key, &value);
        if (r == Lookup::Found) return value;
        if (r == Lookup::Deleted) return std::nullopt;
    }
    return std::nullopt;
}

void DB::flush() {
    std::lock_guard lk(mu_);
    flush_locked();
}

void DB::flush_locked() {
    if (mem_.empty()) return;
    std::uint32_t id = next_id_++;
    SSTableWriter w(table_path(id), opts_.block_size, opts_.bloom_bits_per_key);
    for (auto& [k, v] : mem_) w.add(k, v ? std::optional<std::string_view>(*v) : std::nullopt);
    stats_.flush_bytes += w.finish();
    ++stats_.flushes;
    levels_[0].push_back(SSTable::open(table_path(id), id, &cache_, opts_.use_bloom));
    mem_.clear();
    mem_bytes_ = 0;
    maybe_compact();
    save_manifest();
    wal_.reset();
    fs::remove(wal_path());
    wal_ = std::make_unique<WalWriter>(wal_path(), opts_.sync_wal);
}

std::uint64_t DB::level_limit(int level) const {
    std::uint64_t limit = opts_.level1_bytes;
    for (int i = 1; i < level; ++i) limit *= opts_.level_multiplier;
    return limit;
}

std::uint64_t DB::level_bytes(int level) const {
    std::uint64_t total = 0;
    for (auto& t : levels_[level]) total += t->file_size();
    return total;
}

void DB::maybe_compact() {
    bool again = true;
    while (again) {
        again = false;
        if (levels_[0].size() >= opts_.l0_compaction_trigger) {
            compact_level(0);
            again = true;
            continue;
        }
        for (int l = 1; l < kLevels - 1; ++l) {
            if (level_bytes(l) > level_limit(l)) {
                compact_level(l);
                again = true;
                break;
            }
        }
    }
}

void DB::compact_level(int level) {
    std::vector<std::shared_ptr<SSTable>> inputs;
    std::string lo, hi;
    if (level == 0) {
        inputs = levels_[0];
        lo = inputs.front()->smallest();
        hi = inputs.front()->largest();
        for (auto& t : inputs) {
            lo = std::min(lo, t->smallest());
            hi = std::max(hi, t->largest());
        }
        std::reverse(inputs.begin(), inputs.end());
    } else {
        auto& files = levels_[level];
        std::size_t pick = compact_cursor_[level] % files.size();
        inputs.push_back(files[pick]);
        lo = files[pick]->smallest();
        hi = files[pick]->largest();
        compact_cursor_[level] = pick + 1;
    }
    std::vector<std::shared_ptr<SSTable>> next_keep, next_inputs;
    for (auto& t : levels_[level + 1]) {
        if (t->largest() < lo || t->smallest() > hi) next_keep.push_back(t);
        else next_inputs.push_back(t);
    }
    std::vector<std::shared_ptr<SSTable>> all = inputs;
    all.insert(all.end(), next_inputs.begin(), next_inputs.end());
    auto outputs = write_merged(all, level + 1);

    if (level == 0) levels_[0].clear();
    else std::erase_if(levels_[level], [&](auto& t) { return t == inputs.front(); });
    next_keep.insert(next_keep.end(), outputs.begin(), outputs.end());
    std::sort(next_keep.begin(), next_keep.end(), [](auto& a, auto& b) { return a->smallest() < b->smallest(); });
    levels_[level + 1] = std::move(next_keep);
    ++stats_.compactions;
    save_manifest();
    for (auto& t : all) {
        cache_.erase_file(t->id());
        fs::remove(t->path());
    }
}

std::vector<std::shared_ptr<SSTable>> DB::write_merged(std::vector<std::shared_ptr<SSTable>> inputs, int out_level) {
    struct Cursor {
        SSTable::Iterator it;
        std::size_t rank;
    };
    std::vector<Cursor> cur;
    for (std::size_t i = 0; i < inputs.size(); ++i) cur.push_back({inputs[i]->iter(), i});
    auto cmp = [&](std::size_t a, std::size_t b) {
        int c = cur[a].it.key().compare(cur[b].it.key());
        return c != 0 ? c > 0 : cur[a].rank > cur[b].rank;
    };
    std::priority_queue<std::size_t, std::vector<std::size_t>, decltype(cmp)> pq(cmp);
    for (std::size_t i = 0; i < cur.size(); ++i)
        if (cur[i].it.valid()) pq.push(i);

    bool bottom = out_level == kLevels - 1;
    std::vector<std::shared_ptr<SSTable>> out;
    std::unique_ptr<SSTableWriter> w;
    std::uint32_t wid = 0;
    auto finish = [&] {
        if (!w) return;
        if (w->entries() > 0) {
            stats_.compaction_bytes += w->finish();
            out.push_back(SSTable::open(table_path(wid), wid, &cache_, opts_.use_bloom));
        } else {
            w->finish();
            fs::remove(table_path(wid));
        }
        w.reset();
    };
    std::string last;
    bool have_last = false;
    while (!pq.empty()) {
        std::size_t i = pq.top();
        pq.pop();
        std::string key(cur[i].it.key());
        auto value = cur[i].it.value();
        bool dup = have_last && key == last;
        if (!dup && !(bottom && !value)) {
            if (w && w->bytes_so_far() >= opts_.target_file_bytes) finish();
            if (!w) {
                wid = next_id_++;
                w = std::make_unique<SSTableWriter>(table_path(wid), opts_.block_size, opts_.bloom_bits_per_key);
            }
            w->add(key, value);
        }
        last = std::move(key);
        have_last = true;
        cur[i].it.next();
        if (cur[i].it.valid()) pq.push(i);
    }
    finish();
    return out;
}

void DB::save_manifest() {
    std::string tmp = dir_ + "/MANIFEST.tmp";
    {
        std::ofstream f(tmp, std::ios::trunc);
        f << next_id_ << "\n";
        for (int l = 0; l < kLevels; ++l) {
            f << l;
            for (auto& t : levels_[l]) f << " " << t->id();
            f << "\n";
        }
    }
    fs::rename(tmp, dir_ + "/MANIFEST");
}

void DB::load_manifest() {
    std::ifstream f(dir_ + "/MANIFEST");
    if (!f) return;
    std::string line;
    std::getline(f, line);
    next_id_ = static_cast<std::uint32_t>(std::stoul(line));
    while (std::getline(f, line)) {
        std::istringstream ss(line);
        int l;
        ss >> l;
        std::uint32_t id;
        while (ss >> id) levels_[l].push_back(SSTable::open(table_path(id), id, &cache_, opts_.use_bloom));
    }
}

Stats DB::stats() {
    std::lock_guard lk(mu_);
    Stats s = stats_;
    s.cache_hits = cache_.hits();
    s.cache_misses = cache_.misses();
    for (auto& lv : levels_)
        for (auto& t : lv) s.bloom_skips += t->bloom_skips;
    return s;
}

void DB::reset_read_stats() {
    std::lock_guard lk(mu_);
    cache_.reset_stats();
    for (auto& lv : levels_)
        for (auto& t : lv) t->bloom_skips = 0;
}

std::array<std::size_t, DB::kLevels> DB::files_per_level() {
    std::lock_guard lk(mu_);
    std::array<std::size_t, kLevels> n{};
    for (int l = 0; l < kLevels; ++l) n[l] = levels_[l].size();
    return n;
}

}
