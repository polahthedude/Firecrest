#pragma once

// Data packs over the game's own data: "this file from the packs, else the game's". A pack is a folder or a .zip with a pack.mcmeta.
// The open world's packs are set once, before its generator and rules are read (use), and every reader of <dataRoot>/data/... asks here.

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace falcon::datapacks {

inline constexpr int kDataFormat = 129;  // 26.4.1's version.json, pack_version.data_major

struct PackInfo {
    std::filesystem::path path;
    std::string description;
    std::string problem;  // why it may not work: not made for this version, or no pack.mcmeta / not a zip (then it is not used)
    bool usable = false;
};
// What pack.mcmeta of one pack says (a folder or a .zip).
[[nodiscard]] PackInfo inspect(const std::filesystem::path& pack);
// The folders with a pack.mcmeta and the .zip files in `folder`, by name.
[[nodiscard]] std::vector<std::filesystem::path> discover(const std::filesystem::path& folder);

// Packs opened for a reader of its own (functions, predicates), the lowest first, without the game's data under them.
struct Stack;
class Set {
public:
    Set() = default;
    explicit Set(const std::vector<std::filesystem::path>& lowestFirst);
    // Every file of a folder ("function", "tags/function") in every namespace: "ns:path" -> the packs' texts of it, the lowest first (what a
    // pack's filter takes away is gone).
    [[nodiscard]] std::map<std::string, std::vector<std::string>> files(std::string_view folder, std::string_view ending) const;
    [[nodiscard]] std::vector<std::string> names(std::string_view folder, std::string_view ending) const;  // of the same, sorted, without reading any
    [[nodiscard]] std::optional<std::string> read(const std::string& ns, const std::string& rel) const;  // the highest pack's
private:
    std::shared_ptr<const Stack> stack_;
};

// What in a pack is not read ("carver, dimension_type"), for telling the player; "" when everything in it is.
[[nodiscard]] std::string unread(const std::filesystem::path& pack);

// The packs that are read over `dataRoot`, the lowest first: later ones win. An empty list: the game's own files only.
void use(const std::filesystem::path& dataRoot, const std::vector<std::filesystem::path>& lowestFirst);
[[nodiscard]] bool active();

// A file under <dataRoot>/data/<namespace>/...: the packs' (the highest that has it), else the game's. A tag (tags/...) is every file of it put
// together. A name of another namespace may stand where the game's file name would: ".../worldgen/noise/terralith:x.json" is that pack's noise x.
// Any other path is read as it is. nullopt: there is no such file.
[[nodiscard]] std::optional<std::string> read(const std::filesystem::path& file);
[[nodiscard]] bool exists(const std::filesystem::path& file);
// One of the packs in use has the file (the game's own does not count): for what is only read when a pack changes it.
[[nodiscard]] bool provided(const std::filesystem::path& file);
// read() as a stream, where an ifstream was read: it tests false when there is no such file.
[[nodiscard]] inline std::istringstream open(const std::filesystem::path& file) {
    std::optional<std::string> text = read(file);
    std::istringstream in(text ? std::move(*text) : std::string());
    if (!text) in.setstate(std::ios::failbit);
    return in;
}
// Another number for every set of packs in use (0: none): what was read once for the whole run reads again when it changes.
[[nodiscard]] std::uint64_t revision();
// folder / (name + ending) for a name that may have a namespace: path's own "/" takes "c:x" for a drive on Windows and drops the folder.
[[nodiscard]] std::filesystem::path in(const std::filesystem::path& folder, std::string_view name, std::string_view ending = ".json");
// Every file with `ending` under a folder of <dataRoot>/data/minecraft (folders within included), the packs' with it, as paths read() takes.
// Sorted by id.
[[nodiscard]] std::vector<std::filesystem::path> list(const std::filesystem::path& folder, std::string_view ending = ".json");
// "ns:sub/name" of a path list() gave for `folder` ("minecraft:..." unless it says otherwise).
[[nodiscard]] std::string idOf(const std::filesystem::path& folder, const std::filesystem::path& file);

}  // namespace falcon::datapacks
