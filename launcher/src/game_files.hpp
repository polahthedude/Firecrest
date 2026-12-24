#pragma once

#include "http.hpp"
#include "resources.hpp"
#include "result.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace launcher {

struct Progress {
    std::string label;  // what to tell the player
    std::uint64_t done = 0, total = 0;  // total 0: not known
};
using ProgressFn = std::function<void(const Progress&)>;

// The one version of the game that Falcon plays. The addresses are the vendor's own and are named by the files' hashes, so they do not change.
struct GameVersion {
    std::string id, clientUrl, clientSha1, indexId, indexUrl, indexSha1;
};
[[nodiscard]] const GameVersion& gameVersion();

// A copy of that version on this computer: the client's .jar (checked against its SHA-1), and the launcher's folder of sounds ("assets",
// with indexes/ and objects/), when there is one beside it.
struct GameInstance {
    std::string launcher;  // "Prism Launcher"
    std::filesystem::path jar;
    std::filesystem::path assets;  // empty: the sounds are downloaded
};
// Looks where the usual launchers keep it. The first one whose jar is whole.
[[nodiscard]] std::optional<GameInstance> findInstance();
[[nodiscard]] Result<GameInstance> instanceFromJar(const std::filesystem::path& jar);

// What makes Firecrest's data tables from the game's .jar into a folder (tables.hpp). Another `id`: they are made anew.
struct TableMaker {
    std::string id;
    std::function<Result<bool>(const std::filesystem::path& jar, const std::filesystem::path& into, const ProgressFn& progress, const std::atomic<bool>& cancel)> make;
};

// The game's files, ready to be put on a console's card.
struct GameContent {
    std::filesystem::path root;  // assets/, data/ and Falcon's data tables, unpacked: what the PC game takes as --data
    std::vector<std::pair<std::string, std::filesystem::path>> objects;  // "minecraft/sounds/..." and the file it is in; not in root
};

class GameFiles {
public:
    // Everything is kept in `work`, so a second build only does what is missing.
    GameFiles(HttpClient& http, std::filesystem::path work, TableMaker tables, const GameVersion& version = gameVersion())
        : http_(http), work_(std::move(work)), tables_(std::move(tables)), version_(version) {}

    // From `instance`, or downloaded when it is null (the caller has seen that the account owns the game).
    [[nodiscard]] Result<GameContent> prepare(const GameInstance* instance, const ProgressFn& progress, const std::atomic<bool>& cancel);

    struct AssetObject {
        std::string key, hash;
        std::uint64_t size = 0;
    };
    // The sounds, and what else of the asset index the game reads; the other languages are left out (the consoles play in English).
    [[nodiscard]] static Result<std::vector<AssetObject>> parseAssetIndex(const std::string& json);
    // A path inside a folder: relative, '/'-separated, no "..", no drive letter, no empty parts.
    [[nodiscard]] static bool isSafeRelativePath(std::string_view path);

private:
    [[nodiscard]] Result<bool> unpack(const std::filesystem::path& jar, const ProgressFn& progress, const std::atomic<bool>& cancel);

    HttpClient& http_;
    std::filesystem::path work_;
    TableMaker tables_;
    GameVersion version_;
};

}  // namespace launcher
