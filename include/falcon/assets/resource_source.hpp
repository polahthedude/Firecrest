#pragma once

#include "falcon/assets/resource_location.hpp"
#include "falcon/assets/zip_archive.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

namespace falcon {

// A whole file in one read (nullopt: there is none). Read letter by letter through a stream it came 1 KB at a time, each a call to a console's card.
[[nodiscard]] std::optional<std::vector<unsigned char>> readWholeFile(const std::filesystem::path& file);

// One resource pack's files. A location like ns:textures/gui/title/logo.png is
// <pack>/assets/<namespace>/textures/gui/title/logo.png inside the pack. Reading is thread-safe.
class ResourceSource {
public:
    virtual ~ResourceSource() = default;
    [[nodiscard]] virtual bool contains(const ResourceLocation& loc) const = 0;
    [[nodiscard]] virtual std::optional<std::vector<unsigned char>> read(
        const ResourceLocation& loc) const = 0;
    // Whether it has anything an item's picture is made from (High Contrast has only the menus').
    [[nodiscard]] virtual bool changesItems() const { return true; }
};

// A pack that is a folder.
[[nodiscard]] std::shared_ptr<const ResourceSource> makeDirectoryPack(std::filesystem::path packRoot);
// A pack that is a .zip (see ZipArchive: nothing is loaded until a file is asked for).
[[nodiscard]] std::shared_ptr<const ResourceSource> makeZipPack(ZipArchive zip);

}  // namespace falcon
