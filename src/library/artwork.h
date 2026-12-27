#pragma once

#include "library.h"

namespace foo_quark::library {

struct ArtKey {
    std::string account, directory, album;
};

struct ArtFile {
    std::string id;
    Id size{}, modified{};
};

struct ArtLookup {
    std::vector<std::uint8_t> bytes;
    bool fresh{};
};

struct ArtFolder {
    std::string id, name, parent;
};

// Derived artwork has its own database. Existing music libraries and earlier
// component versions can continue using the unchanged v5 schema.
class ArtworkCache final {
public:
    explicit ArtworkCache(const std::filesystem::path& path);
    ~ArtworkCache();
    ArtLookup find(const ArtKey& key) const;
    std::vector<std::uint8_t> find_image(std::string_view account, const ArtFile& image) const;
    void save(const ArtKey& key, const ArtFile& image, const std::vector<std::uint8_t>& bytes);
    void observe(std::string_view account, std::string_view parent, const std::vector<ArtFolder>& folders);
    std::optional<ArtFolder> folder(std::string_view account, std::string_view id) const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace foo_quark::library
