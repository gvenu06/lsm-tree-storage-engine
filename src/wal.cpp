#include "lsm/wal.hpp"

#include <stdexcept>
#include <unistd.h>

#include "lsm/coding.hpp"

namespace lsm {

WalWriter::WalWriter(const std::string& path, bool sync) : f_(std::fopen(path.c_str(), "ab")), sync_(sync) {
    if (!f_) throw std::runtime_error("cannot open wal " + path);
}

WalWriter::~WalWriter() {
    if (f_) std::fclose(f_);
}

std::size_t WalWriter::append(std::string_view key, std::optional<std::string_view> value) {
    buf_.clear();
    buf_.push_back(value ? 1 : 0);
    put_u32(buf_, static_cast<std::uint32_t>(key.size()));
    put_u32(buf_, value ? static_cast<std::uint32_t>(value->size()) : 0);
    buf_.append(key);
    if (value) buf_.append(*value);
    std::string rec;
    rec.reserve(buf_.size() + 8);
    put_u32(rec, crc32(buf_));
    put_u32(rec, static_cast<std::uint32_t>(buf_.size()));
    rec.append(buf_);
    std::fwrite(rec.data(), 1, rec.size(), f_);
    if (sync_) flush();
    return rec.size();
}

void WalWriter::flush() {
    std::fflush(f_);
    if (sync_) fsync(fileno(f_));
}

std::size_t replay_wal(const std::string& path, const WalVisitor& visit) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return 0;
    std::size_t n = 0;
    char hdr[8];
    std::string body;
    while (std::fread(hdr, 1, 8, f) == 8) {
        std::uint32_t crc = get_u32(hdr), len = get_u32(hdr + 4);
        body.resize(len);
        if (std::fread(body.data(), 1, len, f) != len) break;
        if (crc32(body) != crc || len < 9) break;
        bool has_value = body[0] == 1;
        std::uint32_t klen = get_u32(body.data() + 1), vlen = get_u32(body.data() + 5);
        if (9 + klen + vlen != len) break;
        std::string_view key(body.data() + 9, klen);
        if (has_value) visit(key, std::string_view(body.data() + 9 + klen, vlen));
        else visit(key, std::nullopt);
        ++n;
    }
    std::fclose(f);
    return n;
}

}
