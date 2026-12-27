#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>

#include "client.h"
#include "http.h"
#include "vault.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <limits>
#include <mutex>
#include <thread>
#include <unordered_set>

namespace quark {
namespace {

using namespace std::chrono_literals;
using nlohmann::json;
using detail::Clock;
using detail::Credential;
using detail::Request;
using detail::Response;
using detail::Transport;
using detail::check_cancel;

constexpr std::string_view api_base = "https://drive.quark.cn/1/clouddrive";
constexpr std::string_view client_query = "?pr=ucpro&fr=pc";
constexpr std::uint64_t range_window = 32ull * 1024 * 1024;
constexpr std::size_t max_json = 4 * 1024 * 1024;

const char* message(ErrorKind kind) noexcept {
    switch (kind) {
    case ErrorKind::cancelled: return "夸克请求已取消。";
    case ErrorKind::credential: return "无法读取或保存受保护的夸克凭证。";
    case ErrorKind::invalid: return "Cookie 格式或夸克资源标识无效。";
    case ErrorKind::login: return "夸克网盘尚未登录或 Cookie 已失效，请重新验证。";
    case ErrorKind::denied: return "夸克网盘拒绝访问，请检查权限及登录状态。";
    case ErrorKind::expired: return "夸克网盘原文件地址已失效。";
    case ErrorKind::missing: return "夸克网盘中的文件或目录已不存在。";
    case ErrorKind::network: return "夸克网盘连接中断或超时，请稍后重试。";
    case ErrorKind::protocol: return "夸克网盘返回的数据格式无效。";
    case ErrorKind::host: return "夸克网盘返回了不受信任的地址或证书。";
    case ErrorKind::range: return "夸克网盘返回的字节范围与文件信息不符。";
    case ErrorKind::rate: return "夸克网盘暂时限制了请求频率，请稍后再试。";
    case ErrorKind::large: return "夸克网盘目录超过可浏览的条目上限。";
    case ErrorKind::changed: return "夸克网盘原文件在读取期间发生变化，请重新打开。";
    case ErrorKind::upstream: return "夸克网盘暂时无法完成请求。";
    }
    return "夸克网盘请求失败。";
}

std::string_view trim(std::string_view input) {
    const auto first = input.find_first_not_of(" \t");
    if (first == std::string_view::npos) return {};
    return input.substr(first, input.find_last_not_of(" \t") - first + 1);
}

char lower(char c) noexcept { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; }

std::string lower_ascii(std::string input) {
    std::transform(input.begin(), input.end(), input.begin(), lower);
    return input;
}

template<typename T>
std::optional<T> number(std::string_view value, int base = 10) {
    if (value.empty()) return std::nullopt;
    T out{};
    const auto result = std::from_chars(value.data(), value.data() + value.size(), out, base);
    if (result.ec != std::errc{} || result.ptr != value.data() + value.size()) return std::nullopt;
    return out;
}

std::chrono::seconds retry_after(std::string_view header) {
    constexpr auto max_cooldown = std::chrono::seconds(24ll * 3600 * 365 * 100);
    const auto numeric = number<std::uint64_t>(trim(header));
    if (numeric) {
        const auto bounded = (std::min)(*numeric, static_cast<std::uint64_t>(max_cooldown.count()));
        return (std::max)(1s, std::chrono::seconds(bounded));
    }
    if (header.size() > 64 || !std::all_of(header.begin(), header.end(), [](char c) { return c >= 0x20 && c < 0x7f; })) return 30s;
    const std::wstring wide(header.begin(), header.end());
    SYSTEMTIME date{};
    FILETIME future{}, present{};
    if (!WinHttpTimeToSystemTime(wide.c_str(), &date) || !SystemTimeToFileTime(&date, &future)) return 30s;
    GetSystemTimeAsFileTime(&present);
    const auto ticks = [](FILETIME value) {
        return static_cast<std::uint64_t>(value.dwHighDateTime) << 32 | value.dwLowDateTime;
    };
    if (ticks(future) <= ticks(present)) return 1s;
    return (std::min)(max_cooldown, std::chrono::seconds((ticks(future) - ticks(present) + 9999999) / 10000000));
}

std::string listing_query(std::string_view parent, int page, int count) {
    // A validated FID contains only ASCII unreserved characters.
    return "&pdir_fid=" + std::string(parent) + "&_page=" + std::to_string(page) +
        "&_size=" + std::to_string(count) + "&_fetch_total=1&fetch_all_file=1&fetch_risk_file_name=1";
}

std::string rotated_cookie(const Response& response) {
    for (const auto& cookie : response.headers("Set-Cookie")) {
        std::string_view parts(cookie);
        const auto semicolon = parts.find(';');
        auto pair = trim(parts.substr(0, semicolon));
        if (pair.substr(0, 7) != "__puus=") continue;
        pair.remove_prefix(7);
        if (pair.empty() || pair == "\"\"" || !detail::valid_cookie_value(pair)) continue;
        bool deleted = false;
        while (parts.find(';') != std::string_view::npos) {
            parts.remove_prefix(parts.find(';') + 1);
            const auto directive = trim(parts.substr(0, parts.find(';')));
            if (lower_ascii(std::string(directive.substr(0, 8))) == "max-age=") {
                const auto age = number<std::int64_t>(directive.substr(8));
                deleted = age && *age <= 0;
            }
        }
        if (!deleted) return std::string(pair);
    }
    return {};
}

const json& require_list(const json& reply) {
    const auto data = reply.find("data");
    if (data == reply.end() || !data->is_object()) throw Error(ErrorKind::protocol);
    const auto list = data->find("list");
    if (list == data->end() || !list->is_array()) throw Error(ErrorKind::protocol);
    return *list;
}

std::optional<std::uint64_t> json_uint(const json& obj) {
    if (obj.is_number_unsigned()) return obj.get<std::uint64_t>();
    if (obj.is_number_integer() && obj.get<std::int64_t>() >= 0) return obj.get<std::int64_t>();
    return std::nullopt;
}

std::int64_t int_field(const json& obj, const char* field) {
    const auto it = obj.find(field);
    if (it == obj.end() || it->is_null()) return 0;
    if (!it->is_number_integer() || (it->is_number_unsigned() &&
        it->get<std::uint64_t>() > static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)()))) {
        throw Error(ErrorKind::protocol);
    }
    return it->get<std::int64_t>();
}

std::optional<std::uint32_t> html_entity(std::string_view entity) {
    if (entity == "amp") return '&';
    if (entity == "lt") return '<';
    if (entity == "gt") return '>';
    if (entity == "quot") return '"';
    if (entity == "apos") return '\'';
    if (entity == "nbsp") return 0xa0;
    if (entity.empty() || entity.front() != '#') return std::nullopt;
    entity.remove_prefix(1);
    const bool hex = !entity.empty() && lower(entity.front()) == 'x';
    if (hex) entity.remove_prefix(1);
    auto value = number<std::uint32_t>(entity, hex ? 16 : 10);
    if (value && (*value == 0 || *value > 0x10ffff || (*value >= 0xd800 && *value <= 0xdfff))) return 0xfffd;
    return value;
}

void append_utf8(std::string& out, std::uint32_t c) {
    if (c < 0x80) out.push_back(c < 0x20 || c == 0x7f ? ' ' : static_cast<char>(c));
    else if (c < 0x800) {
        out.push_back(static_cast<char>(0xc0 | (c >> 6)));
        out.push_back(static_cast<char>(0x80 | (c & 0x3f)));
    } else if (c < 0x10000) {
        out.push_back(static_cast<char>(0xe0 | (c >> 12)));
        out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (c & 0x3f)));
    } else {
        out.push_back(static_cast<char>(0xf0 | (c >> 18)));
        out.push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (c & 0x3f)));
    }
}

std::string display_name(std::string_view source) {
    std::string out;
    out.reserve(source.size());
    while (!source.empty()) {
        if (source.front() == '&') {
            const auto end = source.substr(0, 12).find(';');
            if (end != std::string_view::npos) {
                const auto entity = html_entity(source.substr(1, end - 1));
                if (entity) {
                    append_utf8(out, *entity);
                    source.remove_prefix(end + 1);
                    continue;
                }
            }
        }
        const auto byte = static_cast<unsigned char>(source.front());
        out.push_back(byte < 0x20 || byte == 0x7f ? ' ' : source.front());
        source.remove_prefix(1);
    }
    return out;
}

bool is_digit(char ch) { return ch >= '0' && ch <= '9'; }

bool natural_less(std::string_view a, std::string_view b) {
    while (!a.empty() && !b.empty()) {
        if (is_digit(a.front()) && is_digit(b.front())) {
            const auto digits = [](std::string_view s) {
                const auto n = std::find_if_not(s.begin(), s.end(), is_digit);
                return s.substr(0, n - s.begin());
            };
            const auto significant = [](std::string_view s) {
                const auto first = s.find_first_not_of('0');
                return first == std::string_view::npos ? std::string_view{} : s.substr(first);
            };
            const auto a_run = digits(a), b_run = digits(b);
            const auto a_value = significant(a_run), b_value = significant(b_run);
            if (a_value.size() != b_value.size()) return a_value.size() < b_value.size();
            if (a_value != b_value) return a_value < b_value;
            if (a_run.size() != b_run.size()) return a_run.size() < b_run.size();
            a.remove_prefix(a_run.size());
            b.remove_prefix(b_run.size());
            continue;
        }
        const auto ac = static_cast<unsigned char>(lower(a.front())), bc = static_cast<unsigned char>(lower(b.front()));
        if (ac != bc) return ac < bc;
        a.remove_prefix(1);
        b.remove_prefix(1);
    }
    return a.size() < b.size();
}

std::uint64_t response_end(const Response& response, std::uint64_t first, std::uint64_t last, std::uint64_t size) {
    const auto encoding = response.headers("Content-Encoding");
    if (encoding.size() > 1 || (!encoding.empty() && lower_ascii(encoding.front()) != "identity")) {
        throw Error(ErrorKind::range);
    }
    const auto lengths = response.headers("Content-Length");
    const auto length = lengths.empty() ? std::optional<std::uint64_t>{} : number<std::uint64_t>(lengths.front());
    if (lengths.size() > 1 || (!lengths.empty() && !length)) throw Error(ErrorKind::range);
    if (response.status() == 200 && first == 0 && last == size - 1 && length == size) return last;

    const auto ranges = response.headers("Content-Range");
    if (response.status() != 206 || ranges.size() != 1 || ranges.front().compare(0, 6, "bytes ")) throw Error(ErrorKind::range);
    const std::string_view bounds(ranges.front().data() + 6, ranges.front().size() - 6);
    const auto dash = bounds.find('-'), slash = bounds.find('/');
    if (dash == std::string_view::npos || slash == std::string_view::npos || dash >= slash) throw Error(ErrorKind::range);
    const auto begin = number<std::uint64_t>(bounds.substr(0, dash));
    const auto end = number<std::uint64_t>(bounds.substr(dash + 1, slash - dash - 1));
    const auto total = number<std::uint64_t>(bounds.substr(slash + 1));
    if (begin != first || !end || *end < first || *end > last || total != size ||
        (length && *length != *end - first + 1)) throw Error(ErrorKind::range);
    return *end;
}

void retry_delay(unsigned attempt, const Cancel& cancel) {
    const auto until = Clock::now() + (attempt * attempt) * 250ms;
    do {
        check_cancel(cancel);
        std::this_thread::sleep_for(25ms);
    } while (Clock::now() < until);
}

} // namespace

Error::Error(ErrorKind kind) : std::runtime_error(message(kind)), kind_(kind) {}

bool valid_id(std::string_view id) noexcept {
    return !id.empty() && id.size() <= 128 && std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || is_digit(c) || c == '_' || c == '-';
    });
}

struct Client::Impl {
    Impl(std::filesystem::path dir, std::unique_ptr<Transport> transport)
        : vault(std::move(dir)), transport(std::move(transport)) {}

    void cooldown() {
        const std::lock_guard lock(rate_mutex);
        if (Clock::now() < until) throw Error(ErrorKind::rate);
    }

    [[noreturn]] void limited(std::string_view header) {
        const auto next = Clock::now() + retry_after(header);
        const std::lock_guard lock(rate_mutex);
        until = (std::max)(until, next);
        throw Error(ErrorKind::rate);
    }

    void status(std::int64_t status, const Response& response) {
        if (status == 429) limited(response.header("Retry-After"));
        if (status == 401) throw Error(ErrorKind::login);
        if (status == 403) throw Error(ErrorKind::denied);
        if (status == 404) throw Error(ErrorKind::missing);
        if (status == 410) throw Error(ErrorKind::expired);
        if (status == 416) throw Error(ErrorKind::range);
        if (status >= 500 || status == 408) throw Error(ErrorKind::network);
        if (status >= 300) throw Error(ErrorKind::upstream);
    }

    Credential use(std::string_view generation = {}) {
        auto credential = vault.read();
        if (!credential || (!generation.empty() && credential->generation != generation)) throw Error(ErrorKind::login);
        return std::move(*credential);
    }

    std::pair<json, std::string> api(const Credential& cred, std::string_view route, std::string_view query,
                                     std::string body, const Cancel& cancel) {
        cooldown();
        Request req;
        req.url = std::string(api_base) + std::string(route) + std::string(client_query) + std::string(query);
        req.headers = {{"Cookie", cred.cookie}, {"Referer", "https://pan.quark.cn"}, {"Accept", "application/json"}};
        req.body = std::move(body);
        if (!req.body.empty()) req.headers.emplace_back("Content-Type", "application/json");
        const auto deadline = Clock::now() + 18s;
        auto reply = transport->send(req, cancel, deadline);
        status(reply->status(), *reply);

        std::string data;
        std::array<char, 16 * 1024> buffer{};
        for (;;) {
            const auto count = reply->read(buffer.data(), buffer.size(), cancel, deadline);
            if (count == 0) break;
            if (count > buffer.size() || count > max_json - data.size()) throw Error(ErrorKind::protocol);
            data.append(buffer.data(), count);
        }
        auto parsed = json::parse(data, nullptr, false);
        if (!parsed.is_object()) throw Error(ErrorKind::protocol);
        const auto api_status = int_field(parsed, "status"), code = int_field(parsed, "code");
        if (api_status == 0 && code == 0 && !parsed.contains("data")) throw Error(ErrorKind::protocol);
        const auto msg = parsed.find("message");
        const auto what = msg != parsed.end() && msg->is_string() ? lower_ascii(msg->get<std::string>()) : std::string{};
        if (code == 401 || what.find("未登录") != std::string::npos || what.find("请登录") != std::string::npos ||
            what.find("登录失效") != std::string::npos || what.find("not logged in") != std::string::npos) {
            throw Error(ErrorKind::login);
        }
        status(api_status, *reply);
        if (code == 403 || (code != 0 && (what.find("验证码") != std::string::npos || what.find("captcha") != std::string::npos))) {
            throw Error(ErrorKind::denied);
        }
        if (code == 429) limited(reply->header("Retry-After"));
        if (code != 0) throw Error(ErrorKind::upstream);

        auto rotation = rotated_cookie(*reply);
        if (!cred.generation.empty() && !rotation.empty()) vault.rotate(cred, rotation);
        return {std::move(parsed), std::move(rotation)};
    }

    std::string validate(Credential candidate, const Cancel& cancel) {
        const auto config = api(candidate, "/config", {}, {}, cancel);
        candidate.cookie = detail::rotate_cookie(candidate.cookie, config.second);
        const auto root_cred = candidate.generation.empty() ? candidate : use(candidate.generation);
        const auto root = api(root_cred, "/file/sort", listing_query("0", 1, 1), {}, cancel);
        require_list(root.first);
        return detail::rotate_cookie(root_cred.cookie, root.second);
    }

    std::string resolve(std::string_view id, const std::string& generation, const Cancel& cancel) {
        const auto reply = api(use(generation), "/file/download", {}, json{{"fids", json::array({id})}}.dump(), cancel).first;
        const auto data = reply.find("data");
        if (data == reply.end() || !data->is_array() || data->size() != 1 || !(*data)[0].is_object()) throw Error(ErrorKind::protocol);
        const auto link = (*data)[0].find("download_url");
        if (link == (*data)[0].end() || !link->is_string() || link->get_ref<const std::string&>().empty()) throw Error(ErrorKind::protocol);
        auto url = link->get<std::string>();
        if (!detail::allowed_url(url)) throw Error(ErrorKind::host);
        return url;
    }

    std::unique_ptr<Response> original(const std::string& generation, std::string url, std::uint64_t start,
                                       std::uint64_t end, bool& resign, const Cancel& cancel, bool pool) {
        cooldown();
        const auto cred = use(generation);
        Request req{std::move(url), {{"Cookie", cred.cookie}, {"Referer", "https://pan.quark.cn"}, {"Accept-Encoding", "identity"},
                                    {"Range", "bytes=" + std::to_string(start) + '-' + std::to_string(end)}}, {}, pool};
        for (unsigned redirects = 0;; ++redirects) {
            if (!detail::allowed_url(req.url)) throw Error(ErrorKind::host);
            ++requests;
            const auto length = end - start + 1;
            if (length <= 512 * 1024) ++small;
            else if (length <= 2 * 1024 * 1024) ++medium;
            else ++large;
            auto reply = transport->send(req, cancel, Clock::now() + 12s);
            if (reply->reused_connection_handle()) ++handle_reuse;
            if (reply->protocol() == 2) ++http2;
            else if (reply->protocol() == 1) ++http1;
            const auto code = reply->status();
            if (code >= 300 && code < 400) {
                const auto locations = reply->headers("Location");
                if (redirects == 3 || locations.size() != 1) throw Error(ErrorKind::host);
                req.url = detail::redirect_url(req.url, locations.front());
                continue;
            }
            resign = code == 403 || code == 410;
            status(code, *reply);
            return reply;
        }
    }

    detail::Vault vault;
    std::unique_ptr<Transport> transport;
    std::mutex rate_mutex, auth_mutex;
    std::atomic<std::uint64_t> epoch{0};
    std::atomic_uint64_t bytes{}, requests{}, small{}, medium{}, large{}, http2{}, http1{}, handle_reuse{};
    Clock::time_point until{};
};

struct Reader::Impl {
    struct Identity {
        std::timed_mutex mutex;
        std::string signature, etag;
    };

    Impl(std::shared_ptr<Client::Impl> client, Source source, std::string generation, std::uint64_t epoch,
        std::uint64_t window)
        : client(std::move(client)), source(std::move(source)), generation(std::move(generation)),
          epoch(epoch), window(window ? window : range_window) {}

    std::shared_ptr<Client::Impl> client;
    Source source;
    std::string generation, signature, etag;
    std::unique_ptr<Response> range;
    std::uint64_t epoch, next = 0, end = 0;
    std::uint64_t window;
    std::shared_ptr<Identity> shared;
    std::optional<std::uint64_t> window_end;
    unsigned short_responses = 0;
    bool denied = false;
};

Client::Client(std::filesystem::path dir) : Client(std::move(dir), detail::make_winhttp()) {}

Client::Client(std::filesystem::path dir, std::unique_ptr<Transport> transport)
    : impl_(std::make_shared<Impl>(std::move(dir), std::move(transport))) {}

Client::~Client() = default;

TransferStats Client::transfer_stats() const {
    return {impl_->bytes, impl_->requests, impl_->small, impl_->medium, impl_->large, impl_->http2, impl_->http1,
        impl_->handle_reuse};
}

std::string Client::account_id() const { return "default"; }

bool Client::has_cookie() const { return impl_->vault.read().has_value(); }

void Client::set_cookie(std::string cookie, const Cancel& cancel) {
    const auto revision = impl_->epoch.load();
    auto validated = impl_->validate({detail::normalize_cookie(cookie), {}}, cancel);
    const std::lock_guard lock(impl_->auth_mutex);
    check_cancel(cancel);
    if (impl_->epoch.load() != revision) throw Error(ErrorKind::cancelled);
    impl_->vault.save(std::move(validated));
    ++impl_->epoch;
}

void Client::clear_cookie() {
    const std::lock_guard lock(impl_->auth_mutex);
    impl_->vault.clear();
    ++impl_->epoch;
}

void Client::check(const Cancel& cancel) { impl_->validate(impl_->use(), cancel); }

std::vector<File> Client::list(std::string_view parent, const Cancel& cancel) {
    if (!valid_id(parent)) throw Error(ErrorKind::invalid);
    const auto generation = impl_->use().generation;
    std::vector<File> result;
    std::unordered_set<std::string> seen;
    constexpr int page_size = 100;
    for (int page = 1; page <= 200; ++page) {
        check_cancel(cancel);
        const auto reply = impl_->api(impl_->use(generation), "/file/sort", listing_query(parent, page, page_size), {}, cancel).first;
        const auto& entries = require_list(reply);
        if (entries.size() > page_size) throw Error(ErrorKind::protocol);
        std::optional<std::uint64_t> total;
        const auto metadata = reply.find("metadata");
        if (metadata != reply.end() && !metadata->is_null()) {
            if (!metadata->is_object()) throw Error(ErrorKind::protocol);
            const auto count = metadata->find("_total");
            if (count != metadata->end() && !count->is_null()) {
                total = json_uint(*count);
                if (!total) throw Error(ErrorKind::protocol);
            }
        }
        for (const auto& raw : entries) {
            if (!raw.is_object()) throw Error(ErrorKind::protocol);
            const auto id = raw.find("fid"), name = raw.find("file_name"), file = raw.find("file");
            if (id == raw.end() || name == raw.end() || !id->is_string() || !name->is_string()) continue;
            const auto& fid = id->get_ref<const std::string&>();
            const auto& label = name->get_ref<const std::string&>();
            if (!valid_id(fid) || label.empty() || label.size() > 2048 || !seen.insert(fid).second) continue;
            if (file != raw.end() && !file->is_null() && !file->is_boolean()) throw Error(ErrorKind::protocol);
            const auto folder = file == raw.end() || file->is_null() || !file->get<bool>();
            const auto size = int_field(raw, "size"), modified = int_field(raw, "updated_at");
            if (!folder && size < 0) continue;
            result.push_back({fid, display_name(label), folder, static_cast<std::uint64_t>((std::max)(size, std::int64_t{0})),
                              static_cast<std::uint64_t>((std::max)(modified, std::int64_t{0}))});
        }
        if ((total && static_cast<unsigned>(page * page_size) >= *total) || entries.size() < page_size) {
            std::stable_sort(result.begin(), result.end(), [](const File& a, const File& b) {
                if (a.folder != b.folder) return a.folder;
                return natural_less(a.name, b.name);
            });
            return result;
        }
    }
    throw Error(ErrorKind::large);
}

std::unique_ptr<Reader> Client::open(Source source, std::uint64_t window) {
    if (!valid_id(source.id) || !source.size) throw Error(ErrorKind::invalid);
    const std::lock_guard lock(impl_->auth_mutex);
    auto generation = impl_->use().generation;
    auto state = std::make_unique<Reader::Impl>(impl_, std::move(source), std::move(generation), impl_->epoch.load(), window);
    if (window) state->shared = std::make_shared<Reader::Impl::Identity>();
    return std::unique_ptr<Reader>(new Reader(std::move(state)));
}

std::unique_ptr<Reader> Reader::fork(std::uint64_t window) const {
    check_active();
    auto state = std::make_unique<Impl>(impl_->client, impl_->source, impl_->generation, impl_->epoch, window);
    state->shared = impl_->shared;
    return std::unique_ptr<Reader>(new Reader(std::move(state)));
}

Reader::Reader(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Reader::~Reader() = default;

std::string_view Reader::credential_generation() const noexcept { return impl_->generation; }

void Reader::check_active(const Cancel& cancel) const {
    if (impl_->epoch != impl_->client->epoch.load()) throw Error(ErrorKind::login);
    check_cancel(cancel);
}

void Reader::reset() noexcept {
    impl_->range.reset();
    impl_->window_end.reset();
    impl_->short_responses = 0;
}

std::size_t Reader::read_at(std::uint64_t offset, void* out, std::size_t size, const Cancel& cancel) {
    auto& reader = *impl_;
    if (offset > reader.source.size || (!out && size)) throw Error(ErrorKind::invalid);
    const auto aborted = [&] { return reader.epoch != reader.client->epoch.load() || (cancel && cancel()); };
    const auto count = static_cast<std::size_t>((std::min)(reader.source.size - offset, static_cast<std::uint64_t>(size)));
    auto* bytes = static_cast<unsigned char*>(out);
    std::size_t written = 0;
    unsigned retries = 0;
    bool renewed = false;
    try {
        check_active(cancel);
        if (reader.denied) throw Error(ErrorKind::denied);
        if (reader.next != offset) reset();
        reader.next = offset;
        while (written < count) {
            check_cancel(aborted);
            bool resign = false;
            try {
                if (!reader.range) {
                    if (reader.signature.empty()) {
                        if (reader.shared) {
                            std::unique_lock lock(reader.shared->mutex, std::defer_lock);
                            while (!lock.try_lock_for(25ms)) check_cancel(aborted);
                            check_cancel(aborted);
                            if (reader.shared->signature.empty())
                                reader.shared->signature = reader.client->resolve(reader.source.id, reader.generation, aborted);
                            reader.signature = reader.shared->signature;
                        } else reader.signature = reader.client->resolve(reader.source.id, reader.generation, aborted);
                    }
                    if (!reader.window_end || *reader.window_end < reader.next) {
                        reader.window_end = reader.next + (std::min)(reader.source.size - reader.next, reader.window) - 1;
                    }
                    auto response = reader.client->original(reader.generation, reader.signature, reader.next, *reader.window_end,
                                                            resign, aborted, !!reader.shared);
                    reader.end = response_end(*response, reader.next, *reader.window_end, reader.source.size);
                    const auto etag = response->header("ETag");
                    if (reader.shared) {
                        // Parallel responses must agree on a strong origin validator.
                        const std::lock_guard lock(reader.shared->mutex);
                        if (etag.size() <= 2 || etag.front() != '"' || etag.back() != '"' ||
                            !std::all_of(etag.begin(), etag.end(), [](char ch) { return ch >= '!' && ch <= '~'; }))
                            throw Error(reader.shared->etag.empty() ? ErrorKind::range : ErrorKind::changed);
                        if (reader.shared->etag.empty()) reader.shared->etag = etag;
                        else if (reader.shared->etag != etag) throw Error(ErrorKind::changed);
                    }
                    if (!reader.etag.empty() && !etag.empty() && etag != reader.etag) throw Error(ErrorKind::changed);
                    if (reader.etag.empty() && etag.size() > 2 && etag.front() == '"' && etag.back() == '"' &&
                        std::all_of(etag.begin(), etag.end(), [](char ch) { return ch >= '!' && ch <= '~'; })) {
                        reader.etag = etag;
                    }
                    reader.range = std::move(response);
                }
                const auto wanted = static_cast<std::size_t>((std::min)(reader.end + 1 - reader.next, static_cast<std::uint64_t>(count - written)));
                const auto amount = reader.range->read(bytes + written, wanted, aborted, Clock::now() + 20s);
                reader.client->bytes += amount;
                if (!amount) throw Error(ErrorKind::network);
                if (amount > wanted) throw Error(ErrorKind::range);
                written += amount;
                reader.next += amount;
                if (reader.next > reader.end) {
                    reader.range.reset();
                    if (reader.end < *reader.window_end && ++reader.short_responses > 4096) throw Error(ErrorKind::range);
                }
            } catch (const Error& err) {
                reader.range.reset();
                if (resign && !renewed) {
                    renewed = true;
                    if (reader.shared) {
                        const std::lock_guard lock(reader.shared->mutex);
                        if (reader.shared->signature == reader.signature) reader.shared->signature.clear();
                    }
                    reader.signature.clear();
                    continue;
                }
                if (resign && err.kind() == ErrorKind::denied) reader.denied = true;
                if (err.kind() != ErrorKind::network || retries == 3) throw;
                retry_delay(++retries, aborted);
            }
        }
        check_cancel(aborted);
    } catch (...) {
        reader.range.reset();
        throw;
    }
    return written;
}

} // namespace quark
