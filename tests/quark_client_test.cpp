#include "quark/client.h"
#include "quark/http.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <deque>
#include <fstream>
#include <iostream>
#include <iterator>

namespace quark::detail {

struct ClientTestAccess {
    static std::unique_ptr<Client> create(std::filesystem::path path, std::unique_ptr<Transport> transport) {
        return std::unique_ptr<Client>(new Client(std::move(path), std::move(transport)));
    }
};

} // namespace quark::detail

namespace {

using namespace quark;
using namespace quark::detail;
using nlohmann::json;

void require(bool condition, const char* description) {
    if (!condition) throw std::runtime_error(description);
}

template<typename Call>
void expect_kind(ErrorKind kind, Call call) {
    try {
        call();
    } catch (const Error& err) {
        require(err.kind() == kind, "wrong error category");
        return;
    }
    throw std::runtime_error("expected a Quark error");
}

class MockResponse final : public Response {
public:
    MockResponse(unsigned code, std::string payload, Headers headers)
        : code_(code), payload_(std::move(payload)), headers_(std::move(headers)) {}

    unsigned status() const noexcept override { return code_; }

    std::vector<std::string> headers(std::string_view name) const override {
        std::vector<std::string> result;
        for (const auto& [key, value] : headers_) if (key == name) result.push_back(value);
        return result;
    }

    std::size_t read(void* out, std::size_t size, const Cancel& cancel, Clock::time_point) override {
        check_cancel(cancel);
        const auto count = (std::min)(size, payload_.size() - position_);
        if (count) std::memcpy(out, payload_.data() + position_, count);
        position_ += count;
        return count;
    }

private:
    unsigned code_;
    std::string payload_;
    Headers headers_;
    std::size_t position_ = 0;
};

struct Exchange {
    std::string url;
    std::string cookie;
    std::string range;
    std::string body;
    unsigned status;
    std::string payload;
    Headers headers;
};

class ScriptedTransport final : public Transport {
public:
    std::deque<Exchange> exchanges;

    std::unique_ptr<Response> send(const Request& request, const Cancel& cancel, Clock::time_point) override {
        check_cancel(cancel);
        require(!exchanges.empty(), "unexpected upstream request");
        auto next = std::move(exchanges.front());
        exchanges.pop_front();
        const auto field = [&](std::string_view name) -> std::string_view {
            for (const auto& [key, value] : request.headers) if (key == name) return value;
            return {};
        };
        require(request.url == next.url, "incorrect API/manually redirected URL");
        require(field("Cookie") == next.cookie, "incorrect staged/durable Cookie");
        require(field("Referer") == "https://pan.quark.cn", "incorrect Referer");
        require(field("Range") == next.range, "incorrect Range or resume position");
        require(request.body == next.body, "incorrect POST body");
        if (!next.range.empty()) require(field("Accept-Encoding") == "identity", "incorrect original encoding");
        return std::make_unique<MockResponse>(next.status, std::move(next.payload), std::move(next.headers));
    }
};

constexpr const char* cookie = "__pus=SYNTHETIC; __puus=ROTATED";
constexpr const char* empty_root = R"({"status":200,"data":{"list":[]}})";

std::string api(std::string_view route) {
    return "https://drive.quark.cn/1/clouddrive" + std::string(route) + "?pr=ucpro&fr=pc";
}

std::string listing(int page, int size) {
    return api("/file/sort") + "&pdir_fid=0&_page=" + std::to_string(page) + "&_size=" + std::to_string(size) +
        "&_fetch_total=1&fetch_all_file=1&fetch_risk_file_name=1";
}

Exchange sign(std::string url) {
    return {api("/file/download"), cookie, {}, R"({"fids":["aa"]})", 200,
            json{{"status", 200}, {"data", json::array({{{"download_url", std::move(url)}}})}}.dump(), {}};
}

void run(const std::filesystem::path& directory) {
    require(allowed_url("https://Quark.cn:443/res?sig=%26"), "rejected allowed origin");
    require(allowed_url("https://pds.quark.cn/res"), "rejected allowed CDN host");
    for (const auto location : {"https://evil-quark.cn/a", "https://quark.cn.evil.example/a",
                                "https://quark.cn@evil.example/a", "https://quark.cn:444/a", "http://quark.cn/a",
                                "https://quark.cn/a#f", "https://quark.cn\\@evil.example/a"}) {
        require(!allowed_url(location), "accepted disallowed origin");
    }

    auto transport = std::make_unique<ScriptedTransport>();
    auto& script = transport->exchanges;
    auto client = ClientTestAccess::create(directory, std::move(transport));
    require(!client->has_cookie(), "unexpected credential fixture");
    expect_kind(ErrorKind::invalid, [&] { client->set_cookie("a=one\r\na=two"); });
    script.push_back({api("/config"), "__pus=SYNTHETIC; __puus=FIRST", {}, {}, 200, R"({"status":200})",
                      {{"Set-Cookie", "__puus=OLD; Max-Age=0"}, {"Set-Cookie", "__puus=ROTATED; Path=/"}}});
    script.push_back({listing(1, 1), cookie, {}, {}, 200, empty_root, {}});
    client->set_cookie("Cookie: __pus=SYNTHETIC; __puus=FIRST");
    require(client->has_cookie(), "credentials were not saved");
    std::ifstream sealed(directory / "cookie.dpapi", std::ios::binary);
    const std::string stored((std::istreambuf_iterator<char>(sealed)), std::istreambuf_iterator<char>());
    sealed.close();
    require(!stored.empty() && stored.find("SYNTHETIC") == std::string::npos, "plaintext was persisted");

    script.push_back({api("/config"), "__pus=NEW", {}, {}, 200, R"({"status":200})", {}});
    script.push_back({listing(1, 1), "__pus=NEW", {}, {}, 200, R"({"status":200,"message":"登录失效"})", {}});
    expect_kind(ErrorKind::login, [&] { client->set_cookie("__pus=NEW"); });

    json first_page = json::array({{{"fid", "x10"}, {"file_name", "song 10.flac"}, {"file", true}},
                                  {{"fid", "dir"}, {"file_name", "x &amp; y"}, {"file", false}}});
    for (int i = 2; i < 100; ++i) {
        first_page.push_back({{"fid", "item" + std::to_string(i)}, {"file_name", "x"}, {"file", true}});
    }
    const auto listing_reply = [](json entries) {
        return json{{"status", 200}, {"data", {{"list", std::move(entries)}}}, {"metadata", {{"_total", 102}}}}.dump();
    };
    script.push_back({listing(1, 100), cookie, {}, {}, 200, listing_reply(std::move(first_page)), {}});
    script.push_back({listing(2, 100), cookie, {}, {}, 200,
                      listing_reply(json::array({{{"fid", "x2"}, {"file_name", "song 2.flac"}, {"file", true},
                                                   {"size", 20}, {"updated_at", 1720000000000ull}},
                                                  {{"fid", "x10"}, {"file_name", "duplicate"}, {"file", true}}})), {}});
    const auto entries = client->list("0");
    require(entries.size() == 101 && entries.front().folder && entries.front().name == "x & y", "wrong directory pages or entities");
    require(entries[1].id == "x2" && entries[1].size == 20 && entries[1].modified == 1720000000000ull && entries[2].id == "x10",
            "wrong natural ordering or metadata");

    auto reader = client->open({"aa", 20, 0});
    script.push_back(sign("https://cdn.quark.cn/old"));
    script.push_back({"https://cdn.quark.cn/old", cookie, "bytes=3-19", {}, 206, "defghi",
                      {{"Content-Range", "bytes 3-19/20"}, {"Content-Length", "17"}, {"ETag", "\"v1\""}}});
    std::array<char, 17> bytes{};
    require(reader->read_at(3, bytes.data(), 4) == 4 && std::string_view(bytes.data(), 4) == "defg", "first decoder read changed bytes");
    script.push_back({"https://cdn.quark.cn/old", cookie, "bytes=9-19", {}, 403, {}, {}});
    script.push_back(sign("https://cdn.quark.cn/new"));
    script.push_back({"https://cdn.quark.cn/new", cookie, "bytes=9-19", {}, 302, {}, {{"Location", "/new2"}}});
    script.push_back({"https://cdn.quark.cn/new2", cookie, "bytes=9-19", {}, 206, "jklmnopqrst",
                      {{"Content-Range", "bytes 9-19/20"}, {"Content-Length", "11"}, {"ETag", "\"v1\""}}});
    require(reader->read_at(7, bytes.data() + 4, 13) == 13, "short decoder read after renewal");
    require(std::string_view(bytes.data(), bytes.size()) == "defghijklmnopqrst", "duplicate or lost bytes after renewal");
    require(!reader->read_at(20, bytes.data(), 1), "EOF did not return zero");
    expect_kind(ErrorKind::invalid, [&] { reader->read_at(21, bytes.data(), 1); });
    expect_kind(ErrorKind::cancelled, [&] { reader->read_at(0, bytes.data(), 1, [] { return true; }); });

    script.push_back({"https://cdn.quark.cn/new", cookie, "bytes=5-19", {}, 206, "x", {{"Content-Range", "bytes 4-19/20"}}});
    expect_kind(ErrorKind::range, [&] { reader->read_at(5, bytes.data(), 1); });
    script.push_back({"https://cdn.quark.cn/new", cookie, "bytes=5-19", {}, 302, {}, {{"Location", "https://untrusted.example/private"}}});
    expect_kind(ErrorKind::host, [&] { reader->read_at(5, bytes.data(), 1); });
    script.push_back({"https://cdn.quark.cn/new", cookie, "bytes=5-19", {}, 206, "x",
                      {{"Content-Range", "bytes 5-19/20"}, {"ETag", "\"v2\""}}});
    expect_kind(ErrorKind::changed, [&] { reader->read_at(5, bytes.data(), 1); });

    auto huge_reader = client->open({"aa", 6000000000ull, 0});
    script.push_back(sign("https://cdn.quark.cn/huge"));
    script.push_back({"https://cdn.quark.cn/huge", cookie, "bytes=5000000000-5033554431", {}, 206, "X",
                      {{"Content-Range", "bytes 5000000000-5033554431/6000000000"}}});
    require(huge_reader->read_at(5000000000ull, bytes.data(), 1) == 1 && bytes.front() == 'X', "64-bit read was wrong");

    script.push_back({listing(1, 100), cookie, {}, {}, 429, {}, {{"Retry-After", "30"}}});
    expect_kind(ErrorKind::rate, [&] { client->list("0"); });
    expect_kind(ErrorKind::rate, [&] { client->list("0"); });
    require(script.empty(), "unconsumed expected requests");
    client->clear_cookie();
    require(!client->has_cookie(), "clear left persisted credential");
    expect_kind(ErrorKind::login, [&] { huge_reader->read_at(5000000001ull, bytes.data(), 1); });
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc != 2) throw std::runtime_error("pass the path of a new isolated credential fixture");
        const std::filesystem::path path = argv[1];
        require(std::filesystem::create_directory(path), "fixture path must be a new directory");
        run(path);
        std::filesystem::remove(path);
        std::cout << "Quark client contract passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
