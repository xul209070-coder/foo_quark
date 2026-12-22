#pragma once

#include "component.h"

namespace foo_quark::foobox {

bool enabled();
void flush_edits();
void refresh();
void detach();
void apply_command(const std::function<void(library::Id)>& browse);

}  // namespace foo_quark::foobox
