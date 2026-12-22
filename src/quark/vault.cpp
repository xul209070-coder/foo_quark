#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include "vault.h"

#include <algorithm>
#include <array>
#include <limits>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "crypt32.lib")

namespace quark::detail {
namespace {

constexpr std::size_t max_blob = 128 * 1024;

std::string random_token() {
    std::array<unsigned char, 32> random{};
    if (BCryptGenRandom(nullptr, random.data(), static_cast<ULONG>(random.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
        throw Error(ErrorKind::credential);
    }
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(random.size() * 2);
    for (const auto byte : random) {
        result.push_back(hex[byte >> 4]);
        result.push_back(hex[byte & 0xf]);
    }
    return result;
}

class Handle final {
public:
    explicit Handle(HANDLE handle) noexcept : handle_(handle) {}
    ~Handle() { close(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    explicit operator bool() const noexcept { return handle_ && handle_ != INVALID_HANDLE_VALUE; }
    operator HANDLE() const noexcept { return handle_; }
    void close() noexcept {
        if (*this) CloseHandle(handle_);
        handle_ = nullptr;
    }

private:
    HANDLE handle_;
};

class StorageLock final {
public:
    explicit StorageLock(const std::wstring& name) : handle_(CreateMutexW(nullptr, FALSE, name.c_str())) {
        if (!handle_) throw Error(ErrorKind::credential);
        const auto wait = WaitForSingleObject(handle_, 5000);
        if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) throw Error(ErrorKind::credential);
    }
    ~StorageLock() { ReleaseMutex(handle_); }

private:
    Handle handle_;
};

struct DpapiBlob {
    DATA_BLOB value{};
    ~DpapiBlob() {
        if (value.pbData) {
            SecureZeroMemory(value.pbData, value.cbData);
            LocalFree(value.pbData);
        }
    }
};

struct WipeString {
    std::string& value;
    ~WipeString() { SecureZeroMemory(value.data(), value.size()); }
};

struct TempFile {
    std::filesystem::path path;
    ~TempFile() { DeleteFileW(path.c_str()); }
};

std::string_view trim_cookie(std::string_view input, std::string_view spaces = " \t") {
    const auto first = input.find_first_not_of(spaces);
    if (first == std::string_view::npos) return {};
    return input.substr(first, input.find_last_not_of(spaces) - first + 1);
}

bool is_name_char(char c) {
    constexpr std::string_view punctuation = "!#$%&'*+-.^_`|~";
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           punctuation.find(c) != std::string_view::npos;
}

struct CookiePart {
    std::string_view name, value;
};

std::vector<CookiePart> cookie_parts(std::string_view input) {
    std::vector<CookiePart> parts;
    while (!input.empty()) {
        const auto semicolon = input.find(';');
        const auto field = trim_cookie(input.substr(0, semicolon));
        const auto equal = field.find('=');
        if (equal == std::string_view::npos || equal == 0) throw Error(ErrorKind::invalid);
        const auto name = field.substr(0, equal);
        const auto value = field.substr(equal + 1);
        if (!std::all_of(name.begin(), name.end(), is_name_char) || !valid_cookie_value(value)) {
            throw Error(ErrorKind::invalid);
        }
        parts.push_back({name, value});
        if (semicolon == std::string_view::npos) break;
        input.remove_prefix(semicolon + 1);
    }
    return parts;
}

} // namespace

bool valid_cookie_value(std::string_view value) {
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
        value.remove_prefix(1);
        value.remove_suffix(1);
    }
    return std::all_of(value.begin(), value.end(), [](char c) {
        return c >= ' ' && c < 0x7f && c != '"' && c != ';' && c != '\\';
    });
}

std::string normalize_cookie(std::string_view input) {
    input = trim_cookie(input, " \t\r\n");
    if (input.size() >= 7 && (input[0] == 'C' || input[0] == 'c')) {
        std::string prefix(input.substr(0, 7));
        for (auto& c : prefix) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (prefix == "cookie:") input = trim_cookie(input.substr(7), " \t\r\n");
    }
    if (input.empty() || input.size() > 16384 || cookie_parts(input).empty()) throw Error(ErrorKind::invalid);
    return std::string(input);
}

std::string rotate_cookie(std::string_view original, std::string_view updated) {
    if (updated.empty() || !valid_cookie_value(updated)) return std::string(original);
    std::string next;
    for (const auto& part : cookie_parts(original)) {
        if (part.name == "__puus") {
            if (part.value == updated) return std::string(original);
            continue;
        }
        next += part.name;
        next += '=';
        next += part.value;
        next += "; ";
    }
    next += "__puus=";
    next += updated;
    if (next.size() > 16384) return std::string(original);
    return next;
}

Vault::Vault(std::filesystem::path dir) {
    std::error_code error;
    path_ = std::filesystem::absolute(dir / L"cookie.dpapi", error).lexically_normal();
    if (error) throw Error(ErrorKind::credential);
    auto canonical = path_.native();
    CharLowerBuffW(canonical.data(), static_cast<DWORD>(canonical.size()));
    std::uint64_t hash = 14695981039346656037ull;
    for (const auto ch : canonical) {
        hash ^= static_cast<std::uint64_t>(ch);
        hash *= 1099511628211ull;
    }
    mutex_name_ = L"Local\\foo_quark_cookie_" + std::to_wstring(hash);
}

std::optional<Credential> Vault::read_unlocked() const {
    Handle file(CreateFileW(path_.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) {
        const auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return std::nullopt;
        throw Error(ErrorKind::credential);
    }
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file, &length) || length.QuadPart <= 0 || length.QuadPart > max_blob) {
        throw Error(ErrorKind::credential);
    }
    std::vector<BYTE> data(static_cast<std::size_t>(length.QuadPart));
    DWORD read = 0;
    if (!ReadFile(file, data.data(), static_cast<DWORD>(data.size()), &read, nullptr) || read != data.size()) {
        throw Error(ErrorKind::credential);
    }
    DATA_BLOB input{read, data.data()};
    DpapiBlob output;
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output.value)) {
        throw Error(ErrorKind::credential);
    }
    const std::string_view plain(reinterpret_cast<char*>(output.value.pbData), output.value.cbData);
    if (plain.size() < 66 || plain[64] != '\n' || !valid_id(plain.substr(0, 64))) throw Error(ErrorKind::credential);
    try {
        return Credential{normalize_cookie(plain.substr(65)), std::string(plain.substr(0, 64))};
    } catch (const Error&) {
        throw Error(ErrorKind::credential);
    }
}

void Vault::write_unlocked(const Credential& cred) const {
    std::string plain = cred.generation + '\n' + cred.cookie;
    const WipeString wipe{plain};
    DATA_BLOB input{static_cast<DWORD>(plain.size()), reinterpret_cast<BYTE*>(plain.data())};
    DpapiBlob output;
    if (!CryptProtectData(&input, L"foo_quark", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output.value)) {
        throw Error(ErrorKind::credential);
    }

    std::error_code error;
    std::filesystem::create_directories(path_.parent_path(), error);
    if (error) throw Error(ErrorKind::credential);
    const auto token = random_token();
    const TempFile temp{path_.parent_path() / (L".cookie-" + std::wstring(token.begin(), token.end()))};
    Handle file(CreateFileW(temp.path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    DWORD written = 0;
    if (!file || !WriteFile(file, output.value.pbData, output.value.cbData, &written, nullptr) ||
        written != output.value.cbData || !FlushFileBuffers(file)) {
        throw Error(ErrorKind::credential);
    }
    file.close();
    if (!MoveFileExW(temp.path.c_str(), path_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        throw Error(ErrorKind::credential);
    }
}

std::optional<Credential> Vault::read() const {
    const StorageLock lock(mutex_name_);
    return read_unlocked();
}

void Vault::save(std::string cookie) const {
    Credential credential{normalize_cookie(cookie), random_token()};
    const WipeString wipe{credential.cookie};
    const WipeString wipe_input{cookie};
    const StorageLock lock(mutex_name_);
    write_unlocked(credential);
}

void Vault::clear() const {
    const StorageLock lock(mutex_name_);
    if (!DeleteFileW(path_.c_str())) {
        const auto error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) throw Error(ErrorKind::credential);
    }
}

void Vault::rotate(const Credential& used, std::string_view updated) const {
    auto next = rotate_cookie(used.cookie, updated);
    if (next == used.cookie) return;
    try {
        const StorageLock lock(mutex_name_);
        const auto current = read_unlocked();
        if (current && current->generation == used.generation && current->cookie == used.cookie) {
            write_unlocked({std::move(next), used.generation});
        }
    } catch (const Error&) {
        // A failed rotation keeps the prior valid credential intact.
    }
}

} // namespace quark::detail
