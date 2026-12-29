#pragma once

// The game's thousands of small files in one: finding and opening each by its name is what a console's card is slow at (a Wii spent most
// of a minute on it before the first chunk). Firecrest Builder writes it (<data>/files.fcb); without one the files are read as they are.
//
// File (little-endian): "FCB1", u32 seed, u32 files, u32 blocks; blocks x {u32 where, u32 length in the file, u32 length};
// files x u32 hash (sorted); files x u16 block; then the blocks, each packed with zlib unless the two lengths are the same. A block is
// files one after the other, each {u16 name length, name, u32 length, bytes}. A folder of data/<namespace> is in it as a file "name/" whose bytes are the
// names of all files under it, one a line, from the folder on. "/loose" lists the files of its folders that are not in it. The seed is one with which no two names have the same hash.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace falcon::bundle {

// Reads what is under `root` from `file`, from now on and for the whole run. False: there is none, or it is not whole. Once, before any thread reads.
bool mount(const std::filesystem::path& file, const std::filesystem::path& root);
void unmount();  // (the tests)
[[nodiscard]] bool mounted();

// A file under the root. nullopt: it is not in the bundle.
[[nodiscard]] std::optional<std::vector<unsigned char>> read(const std::filesystem::path& file);
// Every file under a folder (the ones in folders within too), from the folder on. nullopt: the folder is not in the bundle.
[[nodiscard]] std::optional<std::vector<std::string>> list(const std::filesystem::path& folder);
// Surely nowhere: the bundle has every name of its folders, those too that are not in it for their size. (Asking a card for a file that is not
// there is as slow as opening one, and most pictures are asked for a .mcmeta they have not.)
[[nodiscard]] bool missing(const std::filesystem::path& file);
// In the bundle or on the card.
[[nodiscard]] bool isFile(const std::filesystem::path& file);
[[nodiscard]] bool isFolder(const std::filesystem::path& folder);

// How many unpacked blocks (32 KB each, most of them) are kept: more while a world is opened, when each is asked for again and again.
void keep(std::size_t blocks);

struct Counts {
    long bundled = 0, blocks = 0, loose = 0;  // files read from it, blocks unpacked for them, files opened on the card
};
[[nodiscard]] Counts counts();
void countLoose();

// Whether a file of the game's data folder ("assets/minecraft/models/block/stone.json") goes in: not what is read piece by piece, or by
// something else than readWholeFile and datapacks, or so big that a console should not hold it twice.
[[nodiscard]] bool takes(std::string_view name, std::uint64_t size);
// The bundle's bytes. The files in the order given: those read together should stand together.
[[nodiscard]] std::vector<unsigned char> make(const std::vector<std::pair<std::string, std::vector<unsigned char>>>& files, const std::string& loose = {});
// The bundle of a data folder, and the names of what is in it. Empty bytes: `error` says why.
struct Made {
    std::vector<unsigned char> bytes;
    std::vector<std::string> names;
    std::string error;
};
[[nodiscard]] Made makeOf(const std::filesystem::path& data);
// The same of a list of files, each with where it is now; it may have ones that do not go in.
[[nodiscard]] Made makeOf(const std::vector<std::pair<std::string, std::filesystem::path>>& all);

}  // namespace falcon::bundle
