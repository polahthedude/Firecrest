#include "falcon/assets/zip_archive.hpp"

#include "falcon/platform/mapped_file.hpp"

#include <stb_image.h>  // declarations only; also provides the raw-deflate decoder we reuse

#include <algorithm>
#include <atomic>
#include <list>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string>
#include <system_error>
#include <fstream>
#include <mutex>
#ifdef FALCON_CONSOLE
#include <sys/stat.h>
#endif
#ifdef __3DS__
#include <3ds/types.h>
#include <3ds/result.h>
#include <3ds/archive.h>
#endif

namespace falcon {

long long writtenSecond(const std::filesystem::path& file) {
#ifdef FALCON_CONSOLE
#ifdef __3DS__
    u64 when = 0;  // (libctru's stat leaves the time of a file on the card at nought)
    return R_SUCCEEDED(archive_getmtime(file.string().c_str(), &when)) ? static_cast<long long>(when) : 0;
#else
    struct stat at {};
    return ::stat(file.string().c_str(), &at) == 0 ? static_cast<long long>(at.st_mtime) : 0;
#endif
#else
    std::error_code ec;
    return std::chrono::duration_cast<std::chrono::seconds>(std::filesystem::last_write_time(file, ec).time_since_epoch()).count();
#endif
}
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

std::uint64_t hashOf(const std::string& name) {  // (FNV-1a)
    std::uint64_t h = 14695981039346656037ull;
    for (const char c : name) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    return h;
}

}  // namespace

namespace {
std::atomic<long> gReads{0}, gFiles{0};
}  // namespace

// A zip that is read from its file piece by piece.
struct ZipArchive::File {
    std::ifstream in;
    std::mutex mutex;
    ~File();
    bool read(std::size_t offset, std::size_t n, unsigned char* to) {  // (the caller holds the mutex)
        ++gReads;
        in.clear();
        in.seekg(static_cast<std::streamoff>(offset));
        in.read(reinterpret_cast<char*>(to), static_cast<std::streamsize>(n));
        return in.gcount() == static_cast<std::streamsize>(n);
    }
};

namespace {
constexpr std::size_t kPiece = 32 * 1024;
struct Piece {
    const void* of = nullptr;
    std::size_t number = 0;
    std::vector<unsigned char> bytes;
};
std::mutex gPiecesMutex;  // (taken inside a file's)
std::list<Piece> gPieces;  // the one used last first
std::atomic<std::size_t> gMostPieces{0};
}  // namespace

ZipArchive::File::~File() {
    const std::lock_guard<std::mutex> lock(gPiecesMutex);
    std::erase_if(gPieces, [this](const Piece& p) { return p.of == this; });
}

void ZipArchive::readAhead(std::size_t pieces) {
    gMostPieces = pieces;
    const std::lock_guard<std::mutex> lock(gPiecesMutex);
    while (gPieces.size() > pieces) gPieces.pop_back();
}

long ZipArchive::readsDone() { return gReads; }
long ZipArchive::filesDone() { return gFiles; }

// `n` bytes at `offset`: in the mapped file, or read into `room`. Null when they are not all there.
const unsigned char* ZipArchive::bytes(std::size_t offset, std::size_t n, std::vector<unsigned char>& room) const {
    if (offset > size_ || n > size_ - offset) return nullptr;
    if (data_ != nullptr) return data_ + offset;
    room.resize(n);
    const std::lock_guard<std::mutex> lock(file_->mutex);
    if (gMostPieces == 0 || n > kPiece) return file_->read(offset, n, room.data()) ? room.data() : nullptr;
    const std::lock_guard<std::mutex> pieces(gPiecesMutex);
    for (std::size_t at = offset; at < offset + n;) {
        const std::size_t number = at / kPiece, from = number * kPiece;
        auto it = std::find_if(gPieces.begin(), gPieces.end(), [&](const Piece& p) { return p.of == file_.get() && p.number == number; });
        if (it == gPieces.end()) {
            Piece fresh{file_.get(), number, std::vector<unsigned char>(std::min(kPiece, size_ - from))};
            if (!file_->read(from, fresh.bytes.size(), fresh.bytes.data())) return nullptr;
            while (!gPieces.empty() && gPieces.size() >= gMostPieces) gPieces.pop_back();
            gPieces.push_front(std::move(fresh));
        } else {
            gPieces.splice(gPieces.begin(), gPieces, it);
        }
        const Piece& piece = gPieces.front();
        const std::size_t part = std::min(offset + n, from + piece.bytes.size()) - at;
        std::memcpy(room.data() + (at - offset), piece.bytes.data() + (at - from), part);
        at += part;
    }
    return room.data();
}

std::optional<ZipArchive> ZipArchive::open(const std::filesystem::path& file) {
    ZipArchive zip;
    if (std::getenv("FALCON_LOW_MEM") != nullptr) {  // (the Wii cannot map a file: it would be in memory whole)
        zip.file_ = std::make_shared<File>();
        zip.file_->in.rdbuf()->pubsetbuf(nullptr, 0);  // (32 KB a zip for as long as it is open, and every seek empties it)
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
    // Its name, length and table of contents (which holds a checksum of every file): the same on every machine at every start,
    // which a file's date is not on the consoles.
    std::uint64_t h = 1469598103934665603ull;  // FNV-1a
    std::vector<unsigned char> room;
    for (std::size_t at = 0; at < zip.tableSize_; at += 32 * 1024) {
        const std::size_t n = std::min<std::size_t>(32 * 1024, zip.tableSize_ - at);
        const unsigned char* piece = zip.bytes(zip.table_ + at, n, room);
        if (piece == nullptr) return std::nullopt;
        for (std::size_t i = 0; i < n; ++i) h = (h ^ piece[i]) * 1099511628211ull;
    }
    zip.stamp_ = file.filename().string() + "|" + std::to_string(zip.size_) + "|" + std::to_string(h);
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

    tableCount_ = u16(end, eocd + 10);  // (65535: that many or more)
    table_ = u32(end, eocd + 16);
    tableSize_ = std::min<std::size_t>(u32(end, eocd + 12), lowest + eocd >= table_ ? lowest + eocd - table_ : 0);
    if (!eachEntry([this](std::string&& name, const Entry& e) {
            entries_.push_back(e);
            entries_.back().name = hashOf(name);
        })) return false;
    std::sort(entries_.begin(), entries_.end(), [](const Entry& x, const Entry& y) { return x.name != y.name ? x.name < y.name : x.localOffset < y.localOffset; });
    return true;
}

bool ZipArchive::eachEntry(const std::function<void(std::string&& name, const Entry& entry)>& each) const {
    constexpr std::size_t kPiece = 32 * 1024;
    std::vector<unsigned char> room;
    const unsigned char* data = nullptr;
    std::size_t from = 0, have = 0, pos = 0;  // `data` is the table's bytes from `from` on, `have` of them
    const auto need = [&](std::size_t n) {    // the n bytes at `pos`
        if (n > tableSize_ - pos) return false;
        if (data == nullptr || pos < from || pos + n > from + have) {
            from = pos;
            have = std::min(std::max(n, kPiece), tableSize_ - pos);
            data = bytes(table_ + from, have, room);
        }
        return data != nullptr;
    };
    for (std::size_t i = 0; tableCount_ == 0xFFFF ? pos < tableSize_ : i < tableCount_; ++i) {
        if (!need(46) || u32(data, pos - from) != kCentralHeader) return false;
        const unsigned char* head = data + (pos - from);
        Entry e;
        e.method = u16(head, 10);
        e.compressedSize = u32(head, 20);
        e.size = u32(head, 24);
        e.localOffset = u32(head, 42);
        const std::size_t nameLen = u16(head, 28), after = std::size_t{u16(head, 30)} + u16(head, 32);
        if (!need(46 + nameLen)) return false;
        std::string name(reinterpret_cast<const char*>(data + (pos - from) + 46), nameLen);
        std::replace(name.begin(), name.end(), '\\', '/');  // some Windows tools write backslashes
        if (!name.ends_with('/')) each(std::move(name), e);
        pos += 46 + nameLen + after;
        if (pos > tableSize_) return i + 1 == tableCount_;
    }
    return true;
}

const ZipArchive::Entry* ZipArchive::find(const std::string& name) const {
    const std::uint64_t hash = hashOf(name);
    const auto it = std::lower_bound(entries_.begin(), entries_.end(), hash, [](const Entry& e, std::uint64_t h) { return e.name < h; });
    return it != entries_.end() && it->name == hash ? &*it : nullptr;
}

std::optional<std::vector<unsigned char>> ZipArchive::read(const std::string& name) const {
    const Entry* found = find(name);
    if (found == nullptr) return std::nullopt;
    const Entry& e = *found;
    ++gFiles;
    constexpr std::uint32_t kMost = 64u << 20;  // (no picture, sound or list is near it: a zip made to fill the memory is)
    if (e.size > kMost) return std::nullopt;

    std::vector<unsigned char> room;
    const std::size_t local = e.localOffset;
    const unsigned char* header = bytes(local, 30 + name.size(), room);
    if (header == nullptr || u32(header, 0) != kLocalHeader) return std::nullopt;
    const std::size_t nameLen = u16(header, 26), start = local + 30 + nameLen + u16(header, 28);
    if (nameLen != name.size() || !std::equal(name.begin(), name.end(), header + 30, [](char a, unsigned char b) { return a == (b == '\\' ? '/' : static_cast<char>(b)); })) return std::nullopt;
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
    (void)eachEntry([&](std::string&& name, const Entry&) { names.push_back(std::move(name)); });
    std::sort(names.begin(), names.end());
    return names;
}

bool ZipArchive::anyEntry(const std::function<bool(const std::string&)>& is) const {
    bool any = false;
    (void)eachEntry([&](std::string&& name, const Entry&) { any = any || is(name); });
    return any;
}

std::optional<std::string> ZipArchive::readText(const std::string& name) const {
    const auto bytes = read(name);
    if (!bytes) return std::nullopt;
    return std::string(bytes->begin(), bytes->end());
}

}  // namespace falcon
