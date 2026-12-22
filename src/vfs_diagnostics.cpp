#include "vfs_diagnostics.h"

#include <atomic>
#include <chrono>

namespace foo_quark {

bool vfs_diagnostics_enabled() noexcept {
    try {
        std::error_code error;
        return std::filesystem::is_regular_file(data_directory() / L"vfs-diagnostics.enabled", error);
    } catch (...) {
        return false;
    }
}

void vfs_diagnostic(const char* operation, std::uint64_t position,
    std::uint64_t requested, std::size_t returned, std::size_t fetched, int kind) noexcept {
    try {
        using namespace std::chrono;
        static std::atomic<std::int64_t> last_read{0};
        const auto now = duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
        if (kind < 0 && std::string_view(operation) == "read") {
            auto previous = last_read.load(std::memory_order_relaxed);
            if (now - previous < 200 || !last_read.compare_exchange_strong(previous, now, std::memory_order_relaxed))
                return;
        }
        console::formatter message;
        message << "foo_quark VFS " << operation << " at=" << position << " requested=" << requested <<
            " returned=" << returned << " fetched=" << fetched << " error_kind=" << kind;
    } catch (...) {}
}

} // namespace foo_quark
