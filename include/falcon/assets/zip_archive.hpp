#pragma once

#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace falcon {

// When a file was last written, in whole seconds of no particular clock: for telling whether it changed. (The Wii's libfat leaves
// the parts of a second to chance, so its std::filesystem times differ from one start to the next.)
[[nodiscard]] long long writtenSecond(const std::filesystem::path& file);

// Minimal read-only .zip reader (stored and deflate entries), enough for resource packs.
//
// A zip opened from a file is memory-mapped: opening reads only the table of contents, and an
// entry is read (and inflated) when it is asked for. Reading is thread-safe. The table keeps 24 bytes
// for an entry, not its name (a server's pack has tens of thousands: megabytes of names on the Wii).
class ZipArchive {
public:
    // Nullopt if the file is missing or not a zip.
    [[nodiscard]] static std::optional<ZipArchive> open(const std::filesystem::path& file);
    // Same, from bytes already in memory (used by tests).
    [[nodiscard]] static std::optional<ZipArchive> fromBytes(std::vector<unsigned char> bytes);

    // While a world is opened a console reads its packs' files 32 KB at a time and keeps this many such pieces, for all zips together:
    // the files of a folder stand side by side, and the card is slow at finding each. 0: every file is read by itself.
    static void readAhead(std::size_t pieces);
    [[nodiscard]] static long readsDone();  // from the card, by all of them
    [[nodiscard]] static long filesDone();  // read out of them

    // Entry names use '/' (a backslash written by some Windows tools is treated as '/').
    [[nodiscard]] bool contains(const std::string& name) const { return find(name) != nullptr; }
    [[nodiscard]] std::optional<std::vector<unsigned char>> read(const std::string& name) const;
    [[nodiscard]] std::optional<std::string> readText(const std::string& name) const;
    [[nodiscard]] std::size_t entryCount() const { return entries_.size(); }
    [[nodiscard]] const std::string& stamp() const { return stamp_; }  // the file's name, size and date as it was opened
    [[nodiscard]] std::vector<std::string> entryNames() const;
    [[nodiscard]] bool anyEntry(const std::function<bool(const std::string&)>& is) const;  // (without a list of the names)

private:
    struct Entry {
        std::uint64_t name = 0;  // its hash (read() compares the name itself, in front of the entry)
        std::uint32_t compressedSize = 0;
        std::uint32_t size = 0;
        std::uint32_t localOffset = 0;
        std::uint16_t method = 0;
    };

    struct File;
    [[nodiscard]] bool readEntries();
    [[nodiscard]] bool eachEntry(const std::function<void(std::string&& name, const Entry& entry)>& each) const;  // the table in the file, piece by piece
    [[nodiscard]] const Entry* find(const std::string& name) const;
    [[nodiscard]] const unsigned char* bytes(std::size_t offset, std::size_t n, std::vector<unsigned char>& room) const;

    std::string stamp_;
    std::shared_ptr<const void> owner_;  // keeps the mapped file / byte buffer alive
    std::shared_ptr<File> file_;         // or, with FALCON_LOW_MEM, the open file
    const unsigned char* data_ = nullptr;
    std::size_t size_ = 0;
    std::size_t table_ = 0, tableSize_ = 0, tableCount_ = 0;
    std::deque<Entry> entries_;  // in the order of the hashes (a deque: no piece of memory is large)
};

}  // namespace falcon
