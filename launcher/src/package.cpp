#include "package.hpp"

#include "util.hpp"

#ifdef _WIN32
#include <set>
#include <map>
#include <iterator>
#include <windows.h>
#endif

#include <algorithm>
#include <array>
#include <cstdlib>
#include <fstream>

// (stb_image_write's own deflate, which its header does not declare; the implementation is in falcon::core)
extern "C" unsigned char* stbi_zlib_compress(unsigned char* data, int size, int* outSize, int quality);

namespace launcher {

namespace fs = std::filesystem;

namespace {

constexpr const char* kWriting = "Writing the files";

constexpr std::uint64_t kLarge = 32 << 20;  // from here on a file is written a piece at a time

bool load(const PackageFile& file, std::vector<unsigned char>& bytes) {
    if (file.from.empty()) {
        bytes = file.bytes;
        return true;
    }
    std::ifstream in(file.from, std::ios::binary | std::ios::ate);
    if (!in) return false;
    bytes.resize(static_cast<std::size_t>(in.tellg()));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(in);
}

std::uint64_t sizeOf(const PackageFile& file) {
    std::error_code ec;
    const std::uint64_t size = file.from.empty() ? file.bytes.size() : fs::file_size(file.from, ec);
    return ec ? 0 : size;
}

std::uint32_t crc32(const std::vector<unsigned char>& bytes) {
    static const std::array<std::uint32_t, 256> table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    std::uint32_t c = 0xFFFFFFFFu;
    for (const unsigned char b : bytes) c = table[(c ^ b) & 0xFF] ^ (c >> 8);
    return ~c;
}

void put(std::string& out, std::uint64_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) out.push_back(static_cast<char>(value >> (8 * i)));
}

bool same(const fs::path& file, const std::vector<unsigned char>& bytes) {
    std::error_code ec;
    if (fs::file_size(file, ec) != bytes.size() || ec) return false;
    std::ifstream in(file, std::ios::binary);
    std::vector<char> there(bytes.size());
    return in.read(there.data(), static_cast<std::streamsize>(there.size())) && std::equal(there.begin(), there.end(), reinterpret_cast<const char*>(bytes.data()));
}

// A large file from this PC onto the card, unless it is there: a piece at a time, and under its own name only when it is whole. "", "read", "write" or "cancelled".
const char* putLarge(const fs::path& from, const fs::path& to, const std::function<void(std::uint64_t)>& moved, const std::atomic<bool>& cancel) {
    std::vector<char> piece(1 << 20), there(piece.size());
    const auto each = [&](std::istream& in, const auto& use) {
        while (in.read(piece.data(), static_cast<std::streamsize>(piece.size())), in.gcount() > 0) {
            if (cancel.load()) return false;
            if (!use(in.gcount())) return false;
        }
        return in.eof();
    };
    std::error_code ec;
    if (const auto size = fs::file_size(to, ec); !ec && size == fs::file_size(from, ec) && !ec) {
        std::ifstream in(from, std::ios::binary), old(to, std::ios::binary);
        if (each(in, [&](std::streamsize n) { return old.read(there.data(), n) && std::equal(there.begin(), there.begin() + n, piece.begin()); })) return "";
    }
    fs::path part = to;
    part += ".part";
    std::ifstream in(from, std::ios::binary);
    std::ofstream out(part, std::ios::binary | std::ios::trunc);
    std::uint64_t done = 0;
    const bool whole = each(in, [&](std::streamsize n) { return out.write(piece.data(), n) && (moved(done += static_cast<std::uint64_t>(n)), true); });
    out.close();
    if (whole && out) {
        fs::remove(to, ec);
        fs::rename(part, to, ec);
        return ec ? "write" : "";
    }
    const char* why = cancel.load() ? "cancelled" : !out ? "write" : "read";
    fs::remove(part, ec);
    return why;
}

}  // namespace

Result<bool> writeZip(const std::vector<PackageFile>& all, const fs::path& zip, const ProgressFn& progress, const std::atomic<bool>& cancel) {
    using R = Result<bool>;
    std::vector<PackageFile> files;  // (nothing to take away in a new .zip)
    std::copy_if(all.begin(), all.end(), std::back_inserter(files), [](const PackageFile& f) { return !f.gone; });
    std::uint64_t total = 0, done = 0;
    for (const PackageFile& f : files) total += sizeOf(f);
    if (files.size() > 0xFFFE || total > 0xF0000000ull) return R::fail("size", "The game is too large for a .zip. Choose an SD card or a folder instead.");  // ponytail: no zip64
    fs::path part = zip;
    part += ".part";
    std::error_code ec;
    if (!zip.parent_path().empty()) fs::create_directories(zip.parent_path(), ec);
    std::ofstream out(part, std::ios::binary | std::ios::trunc);
    const auto stop = [&](const char* code, const std::string& why) {
        out.close();
        fs::remove(part, ec);
        return R::fail(code, why);
    };
    std::string directory;
    std::uint64_t at = 0;
    std::vector<unsigned char> bytes;
    for (const PackageFile& f : files) {
        if (cancel.load()) return stop("cancelled", "Cancelled.");
        if (!load(f, bytes)) return stop("disk", "Could not read " + narrow(f.from.wstring()) + ".");
        // Sounds and pictures are compressed already.
        const bool packed = !f.name.ends_with(".romfs") && !f.name.ends_with(".ogg") && !f.name.ends_with(".png") && bytes.size() > 64 && bytes.size() < 0x40000000;
        int deflated = 0;
        unsigned char* zlib = packed ? stbi_zlib_compress(bytes.data(), static_cast<int>(bytes.size()), &deflated, 5) : nullptr;
        const bool deflate = zlib != nullptr && deflated > 6 && static_cast<std::size_t>(deflated - 6) < bytes.size();
        const char* data = deflate ? reinterpret_cast<const char*>(zlib) + 2 : reinterpret_cast<const char*>(bytes.data());  // (without zlib's header and checksum)
        const std::size_t size = deflate ? static_cast<std::size_t>(deflated - 6) : bytes.size();
        std::string common;  // what the local header and the directory's entry share
        put(common, 20, 2);
        put(common, 0x0800, 2);  // (names are UTF-8)
        put(common, deflate ? 8 : 0, 2);
        put(common, 0, 2);
        put(common, 0x5C21, 2);  // (1 January 2026: the same files make the same .zip)
        put(common, crc32(bytes), 4);
        put(common, size, 4);
        put(common, bytes.size(), 4);
        put(common, f.name.size(), 2);
        put(common, 0, 2);
        const std::string local = "PK\x03\x04" + common + f.name;
        out.write(local.data(), static_cast<std::streamsize>(local.size()));
        out.write(data, static_cast<std::streamsize>(size));
        std::free(zlib);
        directory += "PK\x01\x02";
        put(directory, 20, 2);
        directory += common;
        put(directory, 0, 10);
        put(directory, at, 4);
        directory += f.name;
        at += local.size() + size;
        if (!out) return stop("disk", "Could not write " + narrow(zip.wstring()) + " (is the disk full?).");
        done += bytes.size();
        if (progress) progress({kWriting, done, total});
    }
    std::string end = "PK\x05\x06";
    put(end, 0, 4);
    put(end, files.size(), 2);
    put(end, files.size(), 2);
    put(end, directory.size(), 4);
    put(end, at, 4);
    put(end, 0, 2);
    out << directory << end;
    out.close();
    if (!out) return stop("disk", "Could not write " + narrow(zip.wstring()) + " (is the disk full?).");
    fs::rename(part, zip, ec);
    if (ec) return stop("disk", "Could not write " + narrow(zip.wstring()) + ": is it open in another program?");
    return R::success(true);
}

Result<bool> writeFolder(const std::vector<PackageFile>& files, const fs::path& folder, const ProgressFn& progress, const std::atomic<bool>& cancel) {
    using R = Result<bool>;
    std::error_code ec;
    std::uint64_t cluster = 4096;
#ifdef _WIN32
    const std::wstring root = folder.root_path().wstring();
    wchar_t system[32] = {};
    if (!folder.has_relative_path() && GetVolumeInformationW(root.c_str(), nullptr, 0, nullptr, nullptr, nullptr, system, static_cast<DWORD>(std::size(system))) != 0 &&
        std::wstring(system) != L"FAT32" && std::wstring(system) != L"FAT") {
        return R::fail("format", "The card is formatted as " + narrow(system) + ", which the console cannot read. Format it as FAT32, then build again.");
    }
    DWORD sectors = 0, bytes = 0, freeClusters = 0, clusters = 0;
    if (GetDiskFreeSpaceW(root.c_str(), &sectors, &bytes, &freeClusters, &clusters) != 0) cluster = std::max<std::uint64_t>(512, static_cast<std::uint64_t>(sectors) * bytes);
#endif
    const auto onDisk = [&](std::uint64_t size) { return (size + cluster - 1) / cluster * cluster; };
    fs::create_directories(folder, ec);
    std::uint64_t total = 0, done = 0, needed = 0;
    for (const PackageFile& f : files) {
        if (f.gone) continue;
        const std::uint64_t size = sizeOf(f), there = fs::file_size(folder / fs::path(widen(f.name)), ec);
        total += size;
        if (ec) needed += onDisk(size);
        else if (onDisk(size) > onDisk(there)) needed += onDisk(size) - onDisk(there);
    }
    const fs::space_info space = fs::space(folder, ec);
    if (!ec && space.available < needed) {
        return R::fail("space", "There is not enough room: " + std::to_string((needed >> 20) + 1) + " MB are needed and " + std::to_string(space.available >> 20) + " MB are free.");
    }
    std::vector<unsigned char> content;
    for (const PackageFile& f : files) {
        if (cancel.load()) return R::fail("cancelled", "Cancelled. The files written so far stay there; building again carries on from them.");
        if (f.gone) continue;
        const fs::path to = folder / fs::path(widen(f.name));
        done += sizeOf(f);
        if (progress && sizeOf(f) < kLarge) progress({kWriting, done, total});
        if (f.keep && fs::exists(to, ec)) continue;
        const auto noWrite = [&] { return R::fail("disk", "Could not write " + narrow(to.wstring()) + " (is the card locked, or was it taken out?)."); };
        if (!f.from.empty() && sizeOf(f) >= kLarge) {
            fs::create_directories(to.parent_path(), ec);
            const std::uint64_t before = done - sizeOf(f);
            const std::string_view why = putLarge(f.from, to, [&](std::uint64_t n) { if (progress) progress({kWriting, before + n, total}); }, cancel);
            if (why == "cancelled") return R::fail("cancelled", "Cancelled.");
            if (why == "write") return noWrite();
            if (why == "read") return R::fail("disk", "Could not read " + narrow(f.from.wstring()) + ".");
            continue;
        }
        if (!load(f, content)) return R::fail("disk", "Could not read " + narrow(f.from.wstring()) + ".");
        if (same(to, content)) continue;
        fs::create_directories(to.parent_path(), ec);
        std::ofstream out(to, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(content.data()), static_cast<std::streamsize>(content.size()));
        out.close();
        if (!out) return noWrite();
    }
    // What a build before put there and this one has no use for, now that all of this one is on the card.
    std::set<fs::path> folders;
    std::map<fs::path, bool> there;
    std::uint64_t cleared = 0;
    const auto gone = static_cast<std::uint64_t>(std::count_if(files.begin(), files.end(), [](const PackageFile& f) { return f.gone; }));
    for (const PackageFile& f : files) {
        if (!f.gone) continue;
        if (cancel.load()) break;  // (the game is whole: the rest goes the next time)
        ++cleared;
        const fs::path old = folder / fs::path(widen(f.name));
        const auto known = there.try_emplace(old.parent_path(), false);
        if (known.second) known.first->second = fs::is_directory(old.parent_path(), ec);
        if (!known.first->second) continue;
        if (progress) progress({"Clearing away the old small files", cleared, gone});
        if (fs::remove(old, ec)) folders.insert(old.parent_path());
    }
    for (auto it = folders.rbegin(); it != folders.rend(); ++it) {  // (the inner ones first; only a folder with nothing in it goes)
        for (fs::path at = *it; at != folder && at.has_relative_path() && fs::remove(at, ec); at = at.parent_path()) {}
    }
    return R::success(true);
}

}  // namespace launcher
