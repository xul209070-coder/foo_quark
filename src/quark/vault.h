#pragma once

#include "client.h"

#include <optional>

namespace quark::detail {

struct Credential {
    std::string cookie, generation;
};

class Vault final {
public:
    explicit Vault(std::filesystem::path dir);
    std::optional<Credential> read() const;
    void save(std::string cookie) const;
    void clear() const;
    void rotate(const Credential& used, std::string_view updated) const;

private:
    std::optional<Credential> read_unlocked() const;
    void write_unlocked(const Credential& credential) const;

    std::filesystem::path path_;
    std::wstring mutex_name_;
};

std::string normalize_cookie(std::string_view input);
bool valid_cookie_value(std::string_view value);
std::string rotate_cookie(std::string_view original, std::string_view updated);

} // namespace quark::detail
