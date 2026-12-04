#pragma once
#include <cstdio>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace lsm {

class WalWriter {
public:
    WalWriter(const std::string& path, bool sync);
    ~WalWriter();
    WalWriter(const WalWriter&) = delete;
    WalWriter& operator=(const WalWriter&) = delete;

    std::size_t append(std::string_view key, std::optional<std::string_view> value);
    void flush();

private:
    std::FILE* f_;
    bool sync_;
    std::string buf_;
};

using WalVisitor = std::function<void(std::string_view key, std::optional<std::string_view> value)>;

std::size_t replay_wal(const std::string& path, const WalVisitor& visit);

}
