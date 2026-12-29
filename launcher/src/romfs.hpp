#pragma once

#include "package.hpp"

namespace launcher {

// All of `files` in one file that a 3DS mounts as a folder (RomFS, its innermost level, as devkitPro's mkromfs3ds writes it). The same files make the same bytes.
[[nodiscard]] Result<bool> writeRomfs(const std::vector<PackageFile>& files, const std::filesystem::path& to, const ProgressFn& progress, const std::atomic<bool>& cancel);

}  // namespace launcher
