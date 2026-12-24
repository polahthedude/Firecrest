#pragma once

#include "game_files.hpp"
#include "http.hpp"
#include "package.hpp"
#include "result.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <filesystem>
#include <string>
#include <vector>

namespace launcher {

// Resource packs and data packs from Modrinth, whose API answers without a key (CurseForge's does not: 403, 2026-12-23), and where they go on
// the card. A resource pack stays a .zip in falcon/game/resourcepacks; a data pack belongs to one world and is unpacked, as the game reads folders only.
enum class PackKind { Resource, Data };

// {"total": n, "items": [{"id", "title", "author", "about", "downloads", "icon"}]}, 20 at a time: the most downloaded ones when `query` is empty.
// Only what says it is for the game's version; of the resource packs only those of 16x and less, for the console's memory.
[[nodiscard]] Result<nlohmann::json> searchPacks(HttpClient& http, PackKind kind, const std::string& query, int offset);

// A pack's own page: what searchPacks() says, and "followers", "updated", "license", "web" (its address), "body" (Markdown with HTML in it, by
// whoever made the pack), "gallery" [{"small", "large", "title"}]; and of the file that would be sent "name", "version", "size", "needsMore", or
// "problem": why there is none.
[[nodiscard]] Result<nlohmann::json> packPage(HttpClient& http, PackKind kind, const std::string& id);

struct FetchedPack {
    std::string name;                // the file or folder it is on the card
    std::vector<PackageFile> files;  // for writeFolder
    bool needsMore = false;          // it says that it needs another project (often a mod)
};
// Downloads the newest one for the game's version into `work` (checked against its SHA-1; not again when it is there).
[[nodiscard]] Result<FetchedPack> fetchPack(HttpClient& http, PackKind kind, const std::string& id, const std::string& world, const std::filesystem::path& work,
                                            const ProgressFn& progress, const std::atomic<bool>& cancel);

[[nodiscard]] std::vector<std::string> worldsOnCard(const std::filesystem::path& card);
[[nodiscard]] std::vector<std::string> packsOnCard(const std::filesystem::path& card, PackKind kind, const std::string& world);
// Only what packsOnCard() lists.
bool removePack(const std::filesystem::path& card, PackKind kind, const std::string& world, const std::string& name);

}  // namespace launcher
