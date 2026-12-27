#pragma once

#include "client.h"

#include <chrono>
#include <utility>

namespace quark::detail {

using Clock = std::chrono::steady_clock;
using Headers = std::vector<std::pair<std::string, std::string>>;

struct Request {
    std::string url;
    Headers headers;
    std::string body;
    bool pool_connection = false;
};

class Response {
public:
    virtual ~Response() = default;
    virtual unsigned status() const noexcept = 0;
    virtual unsigned protocol() const noexcept { return 0; }
    virtual bool reused_connection_handle() const noexcept { return false; }
    virtual std::vector<std::string> headers(std::string_view name) const = 0;
    virtual std::size_t read(void* out, std::size_t size, const Cancel& cancel,
                             Clock::time_point deadline) = 0;

    std::string header(std::string_view name) const;
};

class Transport {
public:
    virtual ~Transport() = default;
    virtual std::unique_ptr<Response> send(const Request& request, const Cancel& cancel,
                                           Clock::time_point deadline) = 0;
};

std::unique_ptr<Transport> make_winhttp();
bool allowed_url(std::string_view url);
std::string redirect_url(std::string_view current, std::string_view location);
void check_cancel(const Cancel& cancel);

} // namespace quark::detail
