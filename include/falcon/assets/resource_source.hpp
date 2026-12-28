#pragma once

#include "falcon/assets/resource_location.hpp"
#include "falcon/assets/zip_archive.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace falcon {

// A whole file in one read (nullopt: there is none). Read letter by letter through a stream it came 1 KB at a time, each a call to a console's card.
[[nodiscard]] std::optional<std::vector<unsigned char>> readWholeFile(const std::filesystem::path& file);
// A test aid for what a console's card does to a frame: from this call on, every file this thread reads takes `ms` more and is named in the log.
void slowReadsOfThisThread(int ms);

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
    // The namespaces under assets/ (each may bring its own translations).
    [[nodiscard]] virtual std::vector<std::string> namespaces() const { return {}; }
    // What tells this pack from another, or from itself changed: its name, size and date. A folder is walked for it (not on the main thread).
    [[nodiscard]] virtual std::string stamp() const { return {}; }
};

// A pack that is a folder.
[[nodiscard]] std::shared_ptr<const ResourceSource> makeDirectoryPack(std::filesystem::path packRoot);
// A pack that is a .zip (see ZipArchive: nothing is loaded until a file is asked for).
[[nodiscard]] std::shared_ptr<const ResourceSource> makeZipPack(ZipArchive zip);

}  // namespace falcon
