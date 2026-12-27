#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>

#include "http.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <mutex>
#include <unordered_map>

#pragma comment(lib, "winhttp.lib")

namespace quark::detail {
namespace {

constexpr wchar_t user_agent[] = L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) quark-cloud-drive/2.5.20 Chrome/100.0.4896.160 Electron/18.3.5.4-b478491100 Safari/537.36 Channel/pckk_other_ch";

std::wstring wide(std::string_view text) {
    if (text.empty()) return {};
    if (text.size() > INT_MAX) throw Error(ErrorKind::protocol);
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                            static_cast<int>(text.size()), nullptr, 0);
    if (!length) throw Error(ErrorKind::protocol);
    std::wstring result(length, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                        static_cast<int>(text.size()), result.data(), length);
    return result;
}

std::string narrow(std::wstring_view text) {
    if (text.empty()) return {};
    const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
                                           static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (!length) throw Error(ErrorKind::protocol);
    std::string result(length, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
                        result.data(), length, nullptr, nullptr);
    return result;
}

struct Url {
    std::string host, resource;
};

bool url_char(char c) {
    const auto ch = static_cast<unsigned char>(c);
    return ch > 0x20 && ch != 0x7f && ch != '\\' && ch != '#';
}

Url parse_url(std::string_view url) {
    if (url.substr(0, 8) != "https://" || url.size() > 32768 ||
        !std::all_of(url.begin(), url.end(), url_char)) {
        throw Error(ErrorKind::host);
    }
    url.remove_prefix(8);
    const auto end = url.find_first_of("/?");
    std::string host(url.substr(0, end));
    const auto colon = host.find(':');
    if (colon != std::string::npos) {
        if (host.substr(colon) != ":443") throw Error(ErrorKind::host);
        host.resize(colon);
    }
    for (char& ch : host) {
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '.')) {
            throw Error(ErrorKind::host);
        }
    }
    if (host != "quark.cn" && (host.size() <= 9 || host.substr(host.size() - 9) != ".quark.cn")) {
        throw Error(ErrorKind::host);
    }
    if (host.front() == '.' || host.find("..") != std::string::npos) throw Error(ErrorKind::host);

    std::string resource = end == std::string_view::npos ? "/" : std::string(url.substr(end));
    if (resource.front() == '?') resource.insert(0, 1, '/');
    return {std::move(host), std::move(resource)};
}

void http_error(DWORD code) {
    throw Error(code == ERROR_WINHTTP_SECURE_FAILURE ? ErrorKind::host : ErrorKind::network);
}

struct HttpClose {
    void operator()(void* handle) const noexcept { WinHttpCloseHandle(handle); }
};

struct HandleClose {
    void operator()(void* handle) const noexcept { CloseHandle(handle); }
};

using HttpHandle = std::unique_ptr<void, HttpClose>;
using WinHandle = std::unique_ptr<void, HandleClose>;

// One async operation is outstanding on a request at a time. Closing the
// request and waiting for its last callback also releases the caller's buffer.
class WinResponse final : public Response {
public:
    explicit WinResponse(std::shared_ptr<void> connection, const Url& url, const Request& request,
        DWORD security_flags, bool reused)
        : completed_(CreateEventW(nullptr, FALSE, FALSE, nullptr)),
          closed_(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
          connection_(std::move(connection)), reused_(reused) {
        if (!completed_ || !closed_ || !connection_) http_error(GetLastError());

        auto resource = wide(url.resource);
        handle_.reset(WinHttpOpenRequest(connection_.get(), request.body.empty() ? L"GET" : L"POST",
                                         resource.c_str(), nullptr, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, security_flags |
                                         WINHTTP_FLAG_ESCAPE_DISABLE | WINHTTP_FLAG_ESCAPE_DISABLE_QUERY));
        if (!handle_) http_error(GetLastError());
        DWORD disable = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
        DWORD limit = 128 * 1024;
        DWORD_PTR context = reinterpret_cast<DWORD_PTR>(this);
        if (!WinHttpSetOption(handle_.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable)) ||
            !WinHttpSetOption(handle_.get(), WINHTTP_OPTION_MAX_RESPONSE_HEADER_SIZE, &limit, sizeof(limit)) ||
            !WinHttpSetOption(handle_.get(), WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context))) {
            http_error(GetLastError());
        }
        constexpr auto notifications = WINHTTP_CALLBACK_FLAG_SENDREQUEST_COMPLETE |
            WINHTTP_CALLBACK_FLAG_HEADERS_AVAILABLE | WINHTTP_CALLBACK_FLAG_READ_COMPLETE |
            WINHTTP_CALLBACK_FLAG_REQUEST_ERROR | WINHTTP_CALLBACK_FLAG_HANDLES;
        if (WinHttpSetStatusCallback(handle_.get(), callback, notifications, 0) == WINHTTP_INVALID_STATUS_CALLBACK) {
            http_error(GetLastError());
        }
    }

    ~WinResponse() override { close(); }

    void start(const Request& request, const Cancel& cancel, Clock::time_point deadline) {
        check_cancel(cancel);
        std::wstring headers;
        for (const auto& [name, value] : request.headers) {
            headers += wide(name);
            headers += L": ";
            headers += wide(value);
            headers += L"\r\n";
        }
        const auto body_length = static_cast<DWORD>(request.body.size());
        auto* body = body_length ? const_cast<char*>(request.body.data()) : nullptr;
        call(WinHttpSendRequest(handle_.get(), headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                                static_cast<DWORD>(headers.size()), body, body_length, body_length,
                                reinterpret_cast<DWORD_PTR>(this)), cancel, deadline);
        call(WinHttpReceiveResponse(handle_.get(), nullptr), cancel, deadline);

        DWORD status = 0, length = sizeof(status);
        if (!WinHttpQueryHeaders(handle_.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &length, WINHTTP_NO_HEADER_INDEX)) {
            http_error(GetLastError());
        }
        status_ = status;
        DWORD protocol = 0, protocol_size = sizeof(protocol);
        if (WinHttpQueryOption(handle_.get(), WINHTTP_OPTION_HTTP_PROTOCOL_USED, &protocol, &protocol_size))
            protocol_ = protocol & WINHTTP_PROTOCOL_FLAG_HTTP2 ? 2 : protocol == 0 ? 1 : 0;
    }

    unsigned status() const noexcept override { return status_; }
    unsigned protocol() const noexcept override { return protocol_; }
    bool reused_connection_handle() const noexcept override { return reused_; }

    std::vector<std::string> headers(std::string_view name) const override {
        std::vector<std::string> values;
        const auto field = wide(name);
        for (DWORD index = 0;;) {
            DWORD bytes = 0, probe = index;
            if (!WinHttpQueryHeaders(handle_.get(), WINHTTP_QUERY_CUSTOM, field.c_str(), nullptr, &bytes, &probe)) {
                const auto status = GetLastError();
                if (status == ERROR_WINHTTP_HEADER_NOT_FOUND) break;
                if (status != ERROR_INSUFFICIENT_BUFFER) http_error(status);
            }
            if (!bytes || bytes > 128 * 1024) throw Error(ErrorKind::protocol);
            std::wstring value(bytes / sizeof(wchar_t), L'\0');
            if (!WinHttpQueryHeaders(handle_.get(), WINHTTP_QUERY_CUSTOM, field.c_str(), value.data(), &bytes, &index)) {
                http_error(GetLastError());
            }
            value.resize(bytes / sizeof(wchar_t));
            values.push_back(narrow(value));
        }
        return values;
    }

    std::size_t read(void* out, std::size_t size, const Cancel& cancel, Clock::time_point deadline) override {
        check_cancel(cancel);
        const auto limit = static_cast<DWORD>((std::min)(size, std::size_t{64 * 1024}));
        call(WinHttpReadData(handle_.get(), out, limit, nullptr), cancel, deadline);
        return read_length_.load(std::memory_order_relaxed);
    }

private:
    static void CALLBACK callback(HINTERNET, DWORD_PTR context, DWORD status, void* info, DWORD length) noexcept {
        auto* self = reinterpret_cast<WinResponse*>(context);
        if (!self) return;
        switch (status) {
        case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
            SetEvent(self->closed_.get());
            return;
        case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
            self->error_.store(static_cast<const WINHTTP_ASYNC_RESULT*>(info)->dwError, std::memory_order_relaxed);
            break;
        case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
            self->read_length_.store(length, std::memory_order_relaxed);
            break;
        case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
        case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
            break;
        default:
            return;
        }
        SetEvent(self->completed_.get());
    }

    void call(BOOL accepted, const Cancel& cancel, Clock::time_point deadline) {
        if (!accepted) {
            DWORD error = GetLastError();
            if (error != ERROR_IO_PENDING) http_error(error);
        }
        try {
            for (;;) {
                check_cancel(cancel);
                if (Clock::now() >= deadline) throw Error(ErrorKind::network);
                const auto result = WaitForSingleObject(completed_.get(), 25);
                if (result == WAIT_OBJECT_0) break;
                if (result != WAIT_TIMEOUT) http_error(GetLastError());
            }
        } catch (...) {
            close();
            throw;
        }
        const auto code = error_.exchange(0, std::memory_order_relaxed);
        if (code) http_error(code);
    }

    void close() noexcept {
        if (handle_) {
            handle_.reset();
            WaitForSingleObject(closed_.get(), INFINITE);
        }
    }

    WinHandle completed_, closed_;
    std::shared_ptr<void> connection_;
    HttpHandle handle_;
    std::atomic<DWORD> error_{0}, read_length_{0};
    unsigned status_ = 0;
    unsigned protocol_ = 0;
    bool reused_;
};

class WinHttp final : public Transport {
public:
#ifdef FOO_QUARK_LOOPBACK_TEST
    explicit WinHttp(INTERNET_PORT loopback_port) : WinHttp() { loopback_port_ = loopback_port; }
#endif
    WinHttp() : session_(WinHttpOpen(user_agent, WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                                      WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC)) {
        if (!session_ || !WinHttpSetTimeouts(session_.get(), 8000, 8000, 12000, 12000)) http_error(GetLastError());
        DWORD protocol = WINHTTP_PROTOCOL_FLAG_HTTP2;
        // Software running on Windows versions without this option can still use HTTP/1.1.
        WinHttpSetOption(session_.get(), WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &protocol, sizeof(protocol));
    }

    std::unique_ptr<Response> send(const Request& request, const Cancel& cancel, Clock::time_point deadline) override {
        check_cancel(cancel);
        const auto url = parse_url(request.url);
        auto host = wide(url.host);
        INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
        DWORD flags = WINHTTP_FLAG_SECURE;
#ifdef FOO_QUARK_LOOPBACK_TEST
        if (loopback_port_) {
            host = L"127.0.0.1";
            port = loopback_port_;
            flags = 0;
        }
#endif
        std::shared_ptr<void> connection;
        bool reused = false;
        const auto connect = [&] {
            auto raw = WinHttpConnect(session_.get(), host.c_str(), port, 0);
            if (!raw) http_error(GetLastError());
            return std::shared_ptr<void>(raw, HttpClose{});
        };
        if (request.pool_connection) {
            const std::lock_guard lock(mutex_);
            auto hit = connections_.find(url.host);
            if (hit != connections_.end()) {
                connection = hit->second;
                reused = true;
            }
            else {
                if (connections_.size() >= 8) connections_.erase(connections_.begin());
                connection = connect();
                connections_.emplace(url.host, connection);
            }
        } else connection = connect();
        auto response = std::make_unique<WinResponse>(std::move(connection), url, request, flags, reused);
        response->start(request, cancel, deadline);
        return response;
    }

private:
    HttpHandle session_;
    std::mutex mutex_;
    std::unordered_map<std::string, std::shared_ptr<void>> connections_;
#ifdef FOO_QUARK_LOOPBACK_TEST
    INTERNET_PORT loopback_port_{};
#endif
};

} // namespace

std::string Response::header(std::string_view name) const {
    auto values = headers(name);
    return values.empty() ? std::string{} : std::move(values.front());
}

std::unique_ptr<Transport> make_winhttp() { return std::make_unique<WinHttp>(); }

#ifdef FOO_QUARK_LOOPBACK_TEST
std::unique_ptr<Transport> make_loopback_winhttp(std::uint16_t port) { return std::make_unique<WinHttp>(port); }
#endif

bool allowed_url(std::string_view url) {
    try {
        parse_url(url);
        return true;
    } catch (const Error&) {
        return false;
    }
}

std::string redirect_url(std::string_view current, std::string_view location) {
    if (location.empty() || !std::all_of(location.begin(), location.end(), url_char)) {
        throw Error(ErrorKind::host);
    }
    std::string next;
    const auto delimiter = location.find_first_of(":/?");
    if (delimiter != std::string_view::npos && location[delimiter] == ':') {
        next = std::string(location);
    } else if (location.substr(0, 2) == "//") {
        next = "https:" + std::string(location);
    } else {
        const auto base = parse_url(current);
        next = "https://" + base.host;
        const auto path = base.resource.substr(0, base.resource.find('?'));
        if (location.front() == '?') next += path;
        else if (location.front() != '/') next += path.substr(0, path.rfind('/') + 1);
        next += location;
    }
    if (!allowed_url(next)) throw Error(ErrorKind::host);
    return next;
}

void check_cancel(const Cancel& cancel) {
    if (cancel && cancel()) throw Error(ErrorKind::cancelled);
}

} // namespace quark::detail
