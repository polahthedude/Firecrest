#pragma once

#include "falcon/util/console.hpp"

#include <filesystem>
#include <system_error>

namespace falcon {

// std::filesystem::rename that replaces an existing `to` everywhere. libfat (the Wii's SD card) refuses to rename onto an existing
// file, so there every "write a .tmp, then rename it over the old one" kept the first file it ever wrote: saves, options and caches.
// There the old file is removed first (a power cut in between loses it; the .tmp is still whole).
inline void replaceFile(const std::filesystem::path& from, const std::filesystem::path& to, std::error_code& ec) {
    std::filesystem::rename(from, to, ec);
#ifdef FALCON_CONSOLE
    std::error_code ignored;
    if (ec && std::filesystem::exists(to, ignored)) {
        std::filesystem::remove(to, ec);
        std::filesystem::rename(from, to, ec);
    }
#endif
}

}  // namespace falcon
