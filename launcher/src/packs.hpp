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
// the card: a .zip in the game folder's resourcepacks or datapacks. A data pack in datapacks can be chosen for a new world; in a world's own
// datapacks folder it is on there. `world` is that world's folder, empty for new worlds.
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
    std::string note;                // what the player should know of it: what of it the game does not use, that its pictures go along ...
};
// A .zip of the player's own. Refused when it is not a pack, or one of the other kind.
[[nodiscard]] Result<FetchedPack> packFromFile(PackKind kind, const std::filesystem::path& zip, const std::string& name, const std::filesystem::path& card, const std::string& world);
// Downloads the newest one for the game's version into `work` (checked against its SHA-1; not again when it is there).
[[nodiscard]] Result<FetchedPack> fetchPack(HttpClient& http, PackKind kind, const std::string& id, const std::filesystem::path& card, const std::string& world,
                                            const std::filesystem::path& work, const ProgressFn& progress, const std::atomic<bool>& cancel);

// The game's folder on a Wii's card, or on a New 3DS's.
[[nodiscard]] std::string gameFolder(const std::filesystem::path& card);
[[nodiscard]] std::vector<std::string> worldsOnCard(const std::filesystem::path& card);
[[nodiscard]] std::vector<std::string> packsOnCard(const std::filesystem::path& card, PackKind kind, const std::string& world);
// Only what packsOnCard() lists.
bool removePack(const std::filesystem::path& card, PackKind kind, const std::string& world, const std::string& name);

}  // namespace launcher
