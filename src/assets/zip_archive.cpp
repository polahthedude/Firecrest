#include "falcon/assets/zip_archive.hpp"

#include "falcon/platform/mapped_file.hpp"

#include <stb_image.h>  // declarations only; also provides the raw-deflate decoder we reuse

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>

namespace falcon {
namespace {

std::uint16_t u16(const unsigned char* d, std::size_t at) {
    return static_cast<std::uint16_t>(d[at] | (d[at + 1] << 8));
}

std::uint32_t u32(const unsigned char* d, std::size_t at) {
    return static_cast<std::uint32_t>(d[at]) | (static_cast<std::uint32_t>(d[at + 1]) << 8) |
           (static_cast<std::uint32_t>(d[at + 2]) << 16) | (static_cast<std::uint32_t>(d[at + 3]) << 24);
}

constexpr std::uint32_t kEndOfCentralDirectory = 0x06054b50;
constexpr std::uint32_t kCentralHeader = 0x02014b50;
constexpr std::uint32_t kLocalHeader = 0x04034b50;

}  // namespace

// A zip that is read from its file piece by piece.
struct ZipArchive::File {
    std::ifstream in;
    std::mutex mutex;
};

// `n` bytes at `offset`: in the mapped file, or read into `room`. Null when they are not all there.
const unsigned char* ZipArchive::bytes(std::size_t offset, std::size_t n, std::vector<unsigned char>& room) const {
    if (offset > size_ || n > size_ - offset) return nullptr;
    if (data_ != nullptr) return data_ + offset;
    room.resize(n);
    const std::lock_guard<std::mutex> lock(file_->mutex);
    file_->in.clear();
    file_->in.seekg(static_cast<std::streamoff>(offset));
    file_->in.read(reinterpret_cast<char*>(room.data()), static_cast<std::streamsize>(n));
    return file_->in.gcount() == static_cast<std::streamsize>(n) ? room.data() : nullptr;
}

std::optional<ZipArchive> ZipArchive::open(const std::filesystem::path& file) {
    ZipArchive zip;
    if (std::getenv("FALCON_LOW_MEM") != nullptr) {  // (the Wii cannot map a file: it would be in memory whole)
        zip.file_ = std::make_shared<File>();
        zip.file_->in.open(file, std::ios::binary | std::ios::ate);
        if (!zip.file_->in) return std::nullopt;
        zip.size_ = static_cast<std::size_t>(zip.file_->in.tellg());
    } else {
        auto mapped = MappedFile::open(file);
        if (!mapped) return std::nullopt;
        zip.data_ = mapped->data();
        zip.size_ = mapped->size();
        zip.owner_ = std::move(mapped);
    }
    if (!zip.readEntries()) return std::nullopt;
    return zip;
}

std::optional<ZipArchive> ZipArchive::fromBytes(std::vector<unsigned char> bytes) {
    auto holder = std::make_shared<const std::vector<unsigned char>>(std::move(bytes));
    ZipArchive zip;
    zip.data_ = holder->data();
    zip.size_ = holder->size();
    zip.owner_ = std::move(holder);
    if (!zip.readEntries()) return std::nullopt;
    return zip;
}

bool ZipArchive::readEntries() {
    if (size_ < 22) return false;

    // The end-of-central-directory record is within the last 64 KiB (it may carry a comment).
    std::vector<unsigned char> room;
    const std::size_t lowest = size_ > 65557 ? size_ - 65557 : 0, tail = size_ - lowest;
    const unsigned char* end = bytes(lowest, tail, room);
    if (end == nullptr) return false;
    std::size_t eocd = std::string::npos;
    for (std::size_t i = tail - 22 + 1; i-- > 0;) {
        if (u32(end, i) == kEndOfCentralDirectory) {
            eocd = i;
            break;
        }
    }
    if (eocd == std::string::npos) return false;

    const std::size_t count = u16(end, eocd + 10);
    const std::size_t first = u32(end, eocd + 16), size = lowest + eocd >= first ? lowest + eocd - first : 0;
    const unsigned char* data = bytes(first, size, room);
    if (data == nullptr) return false;
    std::size_t pos = 0;
    entries_.reserve(std::min(count, size / 46));
    for (std::size_t i = 0; i < count; ++i) {
        if (pos + 46 > size || u32(data, pos) != kCentralHeader) return false;
        Entry e;
        e.method = u16(data, pos + 10);
        e.compressedSize = u32(data, pos + 20);
        e.size = u32(data, pos + 24);
        const std::size_t nameLen = u16(data, pos + 28);
        const std::size_t extraLen = u16(data, pos + 30);
        const std::size_t commentLen = u16(data, pos + 32);
        e.localOffset = u32(data, pos + 42);
        if (pos + 46 + nameLen > size) return false;
        std::string name(reinterpret_cast<const char*>(data + pos + 46), nameLen);
        std::replace(name.begin(), name.end(), '\\', '/');  // some Windows tools write backslashes
        if (!name.ends_with('/')) entries_.emplace(std::move(name), e);
        pos += 46 + nameLen + extraLen + commentLen;
    }
    return true;
}

std::optional<std::vector<unsigned char>> ZipArchive::read(const std::string& name) const {
    const auto it = entries_.find(name);
    if (it == entries_.end()) return std::nullopt;
    const Entry& e = it->second;
    constexpr std::uint32_t kMost = 64u << 20;  // (no picture, sound or list is near it: a zip made to fill the memory is)
    if (e.size > kMost) return std::nullopt;

    std::vector<unsigned char> room;
    const std::size_t local = e.localOffset;
    const unsigned char* header = bytes(local, 30, room);
    if (header == nullptr || u32(header, 0) != kLocalHeader) return std::nullopt;
    const std::size_t start = local + 30 + u16(header, 26) + u16(header, 28);
    const unsigned char* payload = bytes(start, e.compressedSize, room);
    if (payload == nullptr) return std::nullopt;

    if (e.method == 0) return std::vector<unsigned char>(payload, payload + e.compressedSize);
    if (e.method != 8) return std::nullopt;  // only stored and deflate

    std::vector<unsigned char> out(e.size);
    if (e.size == 0) return out;
    const int got = stbi_zlib_decode_noheader_buffer(reinterpret_cast<char*>(out.data()), static_cast<int>(out.size()), reinterpret_cast<const char*>(payload), static_cast<int>(e.compressedSize));
    if (got != static_cast<int>(e.size)) return std::nullopt;
    return out;
}

std::vector<std::string> ZipArchive::entryNames() const {
    std::vector<std::string> names;
    names.reserve(entries_.size());
    for (const auto& entry : entries_) names.push_back(entry.first);
    std::sort(names.begin(), names.end());
    return names;
}

std::optional<std::string> ZipArchive::readText(const std::string& name) const {
    const auto bytes = read(name);
    if (!bytes) return std::nullopt;
    return std::string(bytes->begin(), bytes->end());
}

}  // namespace falcon
