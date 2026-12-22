#pragma once

#include <foobar2000/SDK/foobar2000.h>

#include "library/library.h"
#include "quark/client.h"

namespace foo_quark {

const std::filesystem::path& data_directory();
library::Library& music_library();
quark::Client& drive_client();
std::string media_uri(const library::Source& source);

}  // namespace foo_quark
