#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace quark {

enum class ErrorKind {
    cancelled, credential, invalid, login, denied, expired, missing,
    network, protocol, host, range, rate, upstream, large, changed
};

class Error final : public std::runtime_error {
public:
    explicit Error(ErrorKind kind);
    ErrorKind kind() const noexcept { return kind_; }

private:
    ErrorKind kind_;
};

using Cancel = std::function<bool()>;

struct File {
    std::string id, name;
    bool folder = false;
    std::uint64_t size = 0, modified = 0;
};

struct Source {
    std::string id;
    std::uint64_t size = 0, modified = 0;
};

struct TransferStats {
    std::uint64_t bytes{}, requests{}, small_ranges{}, medium_ranges{}, large_ranges{}, http2{}, http1{}, handle_reuse{};
};

class Reader;
namespace detail { class Transport; struct ClientTestAccess; }

class Client final {
public:
    explicit Client(std::filesystem::path data_dir);
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    // The verified API does not expose a verified account ID. This ID names
    // the single local credential slot and survives credential replacement.
    std::string account_id() const;
    bool has_cookie() const;
    void set_cookie(std::string cookie, const Cancel& cancel = {});
    void clear_cookie();
    void check(const Cancel& cancel = {});
    std::vector<File> list(std::string_view parent, const Cancel& cancel = {});
    std::unique_ptr<Reader> open(Source source, std::uint64_t window = 0);
    TransferStats transfer_stats() const;

private:
    Client(std::filesystem::path data_dir, std::unique_ptr<detail::Transport> transport);
    struct Impl;
    std::shared_ptr<Impl> impl_;
    friend class Reader;
    friend struct detail::ClientTestAccess;
};

class Reader final {
public:
    ~Reader();
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;

    // Serialized by its caller. An offset change cancels the current range.
    // Beyond EOF is invalid. Reading from EOF returns zero.
    std::size_t read_at(std::uint64_t offset, void* out, std::size_t size,
                        const Cancel& cancel = {});
    void reset() noexcept;
    std::string_view credential_generation() const noexcept;
    void check_active(const Cancel& cancel = {}) const;
    std::unique_ptr<Reader> fork(std::uint64_t window) const;

private:
    struct Impl;
    explicit Reader(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
    friend class Client;
};

bool valid_id(std::string_view id) noexcept;

} // namespace quark
