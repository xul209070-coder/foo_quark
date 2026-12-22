#pragma once

#include "component.h"

namespace foo_quark {

bool vfs_diagnostics_enabled() noexcept;
void vfs_diagnostic(const char* operation, std::uint64_t position,
    std::uint64_t requested, std::size_t returned, std::size_t fetched, int kind = -1) noexcept;

} // namespace foo_quark
