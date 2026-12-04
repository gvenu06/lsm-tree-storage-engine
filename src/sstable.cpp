#include "lsm/sstable.hpp"

#include <fcntl.h>
#include <stdexcept>
#include <unistd.h>

#include "lsm/coding.hpp"

namespace lsm {

namespace {
constexpr std::uint64_t kMagic = 0x4C534D5353544231ull;
constexpr std::size_t kFooter = 6 * 8;

void read_exact(int fd, char* buf, std::size_t n, std::uint64_t off) {
    std::size_t done = 0;
    while (done < n) {
        ssize_t r = pread(fd, buf + done, n - done, static_cast<off_t>(off + done));
        if (r <= 0) throw std::runtime_error("short read");
        done += static_cast<std::size_t>(r);
    }
}
}

SSTableWriter::SSTableWriter(const std::string& path, std::size_t block_size, int bloom_bits)
    : f_(std::fopen(path.c_str(), "wb")), block_size_(block_size), bloom_(bloom_bits) {
    if (!f_) throw std::runtime_error("cannot create " + path);
}

SSTableWriter::~SSTableWriter() {
    if (f_) std::fclose(f_);
}

void SSTableWriter::add(std::string_view key, std::optional<std::string_view> value) {
    put_u32(block_, static_cast<std::uint32_t>(key.size()));
    put_u32(block_, value ? static_cast<std::uint32_t>(value->size()) : 0xFFFFFFFFu);
    block_.append(key);
    if (value) block_.append(*value);
    bloom_.add(key);
    last_key_.assign(key);
    ++count_;
    if (block_.size() >= block_size_) flush_block();
}

void SSTableWriter::flush_block() {
    if (block_.empty()) return;
    std::fwrite(block_.data(), 1, block_.size(), f_);
    put_u32(index_, static_cast<std::uint32_t>(last_key_.size()));
    index_.append(last_key_);
    put_u64(index_, offset_);
    put_u32(index_, static_cast<std::uint32_t>(block_.size()));
    offset_ += block_.size();
    block_.clear();
}

std::uint64_t SSTableWriter::finish() {
    flush_block();
    std::string bloom = bloom_.finish();
    std::uint64_t bloom_off = offset_;
    std::fwrite(bloom.data(), 1, bloom.size(), f_);
    std::uint64_t index_off = bloom_off + bloom.size();
    std::fwrite(index_.data(), 1, index_.size(), f_);
    std::string footer;
    put_u64(footer, bloom_off);
    put_u64(footer, bloom.size());
    put_u64(footer, index_off);
    put_u64(footer, index_.size());
    put_u64(footer, count_);
    put_u64(footer, kMagic);
    std::fwrite(footer.data(), 1, footer.size(), f_);
    std::fflush(f_);
    fsync(fileno(f_));
    std::fclose(f_);
    f_ = nullptr;
    return index_off + index_.size() + footer.size();
}

std::shared_ptr<SSTable> SSTable::open(const std::string& path, std::uint32_t id, BlockCache* cache, bool use_bloom) {
    auto t = std::shared_ptr<SSTable>(new SSTable());
    t->path_ = path;
    t->id_ = id;
    t->cache_ = cache;
    t->use_bloom_ = use_bloom;
    t->fd_ = ::open(path.c_str(), O_RDONLY);
    if (t->fd_ < 0) throw std::runtime_error("cannot open " + path);
    off_t size = lseek(t->fd_, 0, SEEK_END);
    t->file_size_ = static_cast<std::uint64_t>(size);
    char footer[kFooter];
    read_exact(t->fd_, footer, kFooter, t->file_size_ - kFooter);
    if (get_u64(footer + 40) != kMagic) throw std::runtime_error("bad sstable " + path);
    std::uint64_t bloom_off = get_u64(footer), bloom_size = get_u64(footer + 8);
    std::uint64_t index_off = get_u64(footer + 16), index_size = get_u64(footer + 24);
    t->count_ = get_u64(footer + 32);
    std::string bloom(bloom_size, '\0');
    read_exact(t->fd_, bloom.data(), bloom_size, bloom_off);
    t->bloom_ = BloomFilter(std::move(bloom));
    std::string idx(index_size, '\0');
    read_exact(t->fd_, idx.data(), index_size, index_off);
    for (std::size_t p = 0; p < idx.size();) {
        std::uint32_t klen = get_u32(idx.data() + p);
        IndexEntry e{std::string(idx.data() + p + 4, klen), get_u64(idx.data() + p + 4 + klen),
                     get_u32(idx.data() + p + 12 + klen)};
        p += 16 + klen;
        t->index_.push_back(std::move(e));
    }
    if (!t->index_.empty()) {
        t->largest_ = t->index_.back().last_key;
        auto first = t->read_block(0);
        std::uint32_t klen = get_u32(first->data());
        t->smallest_.assign(first->data() + 8, klen);
    }
    return t;
}

SSTable::~SSTable() {
    if (fd_ >= 0) ::close(fd_);
}

std::shared_ptr<const std::string> SSTable::read_block(std::size_t i) const {
    std::uint64_t key = (static_cast<std::uint64_t>(id_) << 32) | i;
    if (cache_) {
        if (auto b = cache_->get(key)) return b;
    }
    auto b = std::make_shared<std::string>(index_[i].size, '\0');
    read_exact(fd_, b->data(), index_[i].size, index_[i].offset);
    if (cache_) cache_->put(key, b);
    return b;
}

Lookup SSTable::get(std::string_view key, std::string* value) const {
    if (index_.empty() || key < smallest_ || key > largest_) return Lookup::NotFound;
    if (use_bloom_ && !bloom_.may_contain(key)) {
        ++bloom_skips;
        return Lookup::NotFound;
    }
    std::size_t lo = 0, hi = index_.size();
    while (lo < hi) {
        std::size_t mid = (lo + hi) / 2;
        if (index_[mid].last_key < key) lo = mid + 1;
        else hi = mid;
    }
    if (lo == index_.size()) return Lookup::NotFound;
    auto block = read_block(lo);
    const char* p = block->data();
    const char* end = p + block->size();
    while (p < end) {
        std::uint32_t klen = get_u32(p), vlen = get_u32(p + 4);
        std::string_view k(p + 8, klen);
        bool tomb = vlen == 0xFFFFFFFFu;
        std::size_t vl = tomb ? 0 : vlen;
        if (k == key) {
            if (tomb) return Lookup::Deleted;
            value->assign(p + 8 + klen, vl);
            return Lookup::Found;
        }
        if (k > key) break;
        p += 8 + klen + vl;
    }
    return Lookup::NotFound;
}

SSTable::Iterator::Iterator(const SSTable* t) : t_(t) {
    if (!t_->index_.empty()) {
        load_block();
        parse();
    }
}

void SSTable::Iterator::load_block() {
    std::uint64_t key = (static_cast<std::uint64_t>(t_->id_) << 32) | block_idx_;
    auto cached = t_->cache_ ? t_->cache_->get(key) : nullptr;
    if (cached) {
        block_ = cached;
    } else {
        auto b = std::make_shared<std::string>(t_->index_[block_idx_].size, '\0');
        read_exact(t_->fd_, b->data(), b->size(), t_->index_[block_idx_].offset);
        block_ = b;
    }
    pos_ = 0;
}

void SSTable::Iterator::parse() {
    const char* p = block_->data() + pos_;
    std::uint32_t klen = get_u32(p), vlen = get_u32(p + 4);
    has_value_ = vlen != 0xFFFFFFFFu;
    key_ = std::string_view(p + 8, klen);
    value_ = std::string_view(p + 8 + klen, has_value_ ? vlen : 0);
    valid_ = true;
}

void SSTable::Iterator::next() {
    pos_ += 8 + key_.size() + value_.size();
    if (pos_ >= block_->size()) {
        if (++block_idx_ >= t_->index_.size()) {
            valid_ = false;
            return;
        }
        load_block();
    }
    parse();
}

}
