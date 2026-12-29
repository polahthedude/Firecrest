#include "falcon/render/icon_cache.hpp"

#include "falcon/game/creative_tabs.hpp"
#include "falcon/render/item_icons.hpp"
#include "falcon/world/item_registry.hpp"

#include <stb_image.h>  // (the declaration of stbi_zlib_decode_buffer)

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <system_error>

extern "C" unsigned char* stbi_zlib_compress(unsigned char* data, int size, int* outSize, int quality);  // (stb_image_write)

namespace falcon {
namespace fs = std::filesystem;

namespace {

std::FILE* openFile(const fs::path& file, const char* mode) {
#ifdef _WIN32
    return _wfopen(file.c_str(), std::wstring(mode, mode + std::strlen(mode)).c_str());
#else
    return std::fopen(file.c_str(), mode);
#endif
}

std::mutex gPackMutex;
std::shared_ptr<const PackPictures> gPackIcons;

std::uint64_t hashOf(const std::string& s) {  // (FNV-1a)
    std::uint64_t h = 14695981039346656037ull;
    for (const char c : s) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    return h;
}

}  // namespace

std::shared_ptr<IconFile> IconFile::open(const fs::path& path) {
    std::shared_ptr<IconFile> out(new IconFile);
    std::FILE* f = openFile(path, "rb");
    if (f == nullptr) return nullptr;
    out->file_ = f;
    const auto u32 = [&](std::uint32_t& v) {
        unsigned char b[4];
        if (std::fread(b, 1, 4, f) != 4) return false;
        v = static_cast<std::uint32_t>(b[0]) | static_cast<std::uint32_t>(b[1]) << 8 | static_cast<std::uint32_t>(b[2]) << 16 | static_cast<std::uint32_t>(b[3]) << 24;
        return true;
    };
    char magic[4] = {};
    std::uint32_t size = 0, count = 0;
    bool ok = std::fread(magic, 1, 4, f) == 4 && (std::memcmp(magic, "FIC1", 4) == 0 || std::memcmp(magic, "FIC2", 4) == 0) && u32(size) && u32(count) && size > 0 && size <= 64 && count < 100000;
    const bool packed = magic[3] == '2';
    std::uint64_t end = 0;  // where the last picture ends, from where they start
    if (ok) out->index_.reserve(count);
    for (std::uint32_t i = 0; ok && i < count; ++i) {
        unsigned char len[2];
        std::string k;
        std::uint32_t offset = 0;
        ok = std::fread(len, 1, 2, f) == 2;
        if (ok) {
            k.resize(static_cast<std::size_t>(len[0] | len[1] << 8));
            ok = k.size() < 4096;
        }
        ok = ok && std::fread(k.data(), 1, k.size(), f) == k.size() && u32(offset);
        if (ok && packed) ok = std::fread(len, 1, 2, f) == 2;
        if (!ok) break;
        const std::uint16_t length = static_cast<std::uint16_t>(packed ? len[0] | len[1] << 8 : 0);
        end = std::max<std::uint64_t>(end, static_cast<std::uint64_t>(offset) + (length != 0 ? length : size * size * 4));
        out->index_.push_back(At{hashOf(k), offset, length});
    }
    if (!ok) return nullptr;
    std::sort(out->index_.begin(), out->index_.end(), [](const At& a, const At& b) { return a.key < b.key; });
    out->size_ = static_cast<int>(size);
    out->pixels_ = std::ftell(f);
    if (std::fseek(f, 0, SEEK_END) != 0 || static_cast<std::uint64_t>(std::ftell(f)) < static_cast<std::uint64_t>(out->pixels_) + end) return nullptr;  // (cut off)
    std::fclose(f);  // (again without a buffer, which on the Wii read a whole cluster of the card for each picture)
    if ((out->file_ = openFile(path, "rb")) == nullptr) return nullptr;
    std::setvbuf(out->file_, nullptr, _IONBF, 0);
    return out;
}

IconFile::~IconFile() {
    if (file_ != nullptr) std::fclose(file_);
}

const IconFile::At* IconFile::find(const std::string& key) const {
    const std::uint64_t hash = hashOf(key);
    const auto it = std::lower_bound(index_.begin(), index_.end(), hash, [](const At& at, std::uint64_t h) { return at.key < h; });
    return it != index_.end() && it->key == hash ? &*it : nullptr;
}

bool IconFile::read(const std::string& key, Image& out) {
    const At* const found = find(key);
    if (found == nullptr) return false;
    Image image;
    image.width = image.height = size_;
    image.rgba.resize(static_cast<std::size_t>(size_) * static_cast<std::size_t>(size_) * 4);
    const std::lock_guard<std::mutex> lock(mutex_);
    constexpr long kWindow = 32 * 1024;
    const At& b = *found;
    const long at = pixels_ + static_cast<long>(b.offset), length = b.length != 0 ? b.length : static_cast<long>(image.rgba.size());
    if (at < windowAt_ || at + length > windowAt_ + static_cast<long>(window_.size())) {
        long from = at / kWindow * kWindow;
        if (at + length > from + kWindow) from = at / 512 * 512;
        window_.resize(static_cast<std::size_t>(kWindow));
        windowAt_ = from;
        window_.resize(std::fseek(file_, from, SEEK_SET) == 0 ? std::fread(window_.data(), 1, window_.size(), file_) : 0);
        if (at + length > from + static_cast<long>(window_.size())) return false;
    }
    const unsigned char* const from = window_.data() + (at - windowAt_);
    if (b.length == 0) std::copy_n(from, image.rgba.size(), image.rgba.data());
    else if (stbi_zlib_decode_buffer(reinterpret_cast<char*>(image.rgba.data()), static_cast<int>(image.rgba.size()), reinterpret_cast<const char*>(from), b.length) != static_cast<int>(image.rgba.size())) return false;
    out = std::move(image);
    return true;
}

std::shared_ptr<IconFile> PackPictures::file(const std::string& key) const {
    const auto it = std::find_if(files.begin(), files.end(), [&](const auto& f) { return f->has(key); });
    return it != files.end() ? *it : nullptr;
}

std::string packIconFile(const std::string& stamp) { return iconCacheName({stamp}, kPackIconSize, "26.4.1/1"); }  // (another number when the pictures change)

void setPackIcons(std::shared_ptr<const PackPictures> pictures) {
    const std::lock_guard<std::mutex> lock(gPackMutex);
    gPackIcons = std::move(pictures);
}

std::shared_ptr<const PackPictures> packIcons() {
    const std::lock_guard<std::mutex> lock(gPackMutex);
    return gPackIcons;
}

std::vector<ItemStack> iconStacks(const CreativeTabs& tabs, const ItemRegistry& items) {
    std::vector<ItemStack> stacks;
    for (const CreativeTab& tab : tabs.tabs()) stacks.push_back(tab.icon);
    for (const CreativeTab& tab : tabs.tabs()) {
        for (const CreativeEntry& e : tab.entries) stacks.push_back(e.stack);
    }
    for (std::size_t id = 1; id < items.size(); ++id) stacks.emplace_back(static_cast<Item>(id));
    return stacks;
}

std::string iconCacheName(const std::vector<std::string>& stamps, int size, const std::string& version) {
    std::uint64_t h = 1469598103934665603ull;  // FNV-1a
    const auto mix = [&](const std::string& s) {
        for (const char c : s) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
        h = (h ^ 0x1Fu) * 1099511628211ull;  // (so that "ab","c" is not "a","bc")
    };
    mix(version);
    mix(std::to_string(size));
    for (const std::string& s : stamps) mix(s);
    char name[24];
    std::snprintf(name, sizeof name, "%08x%08x.bin", static_cast<unsigned>(h >> 32), static_cast<unsigned>(h & 0xFFFFFFFFu));
    return name;
}

std::string writeIconFile(const fs::path& file, int size, const std::vector<ItemStack>& stacks, const std::function<ItemIcons&(int)>& icons,
                          std::atomic<int>& done, std::atomic<int>& total, const std::atomic<bool>& cancel) {
    // Which pictures there are to make, in the menus' order: ~40 that lie side by side on screen come with one read.
    std::vector<std::pair<std::string, const ItemStack*>> wanted;
    std::map<std::string, std::pair<std::uint32_t, std::uint16_t>> index;  // key -> offset, length
    std::size_t indexBytes = 12;
    for (const ItemStack& s : stacks) {
        if (s.isEmpty()) continue;
        std::string key = ItemIcons::iconKey(s);
        if (!index.try_emplace(key).second) continue;
        indexBytes += 2 + key.size() + 6;
        wanted.emplace_back(std::move(key), &s);
    }
    total = static_cast<int>(wanted.size());
    done = 0;

    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    static std::atomic<unsigned> serial{0};
    const fs::path part = fs::path(file) += "." + std::to_string(serial++) + ".tmp";
    std::FILE* out = openFile(part, "wb");
    if (out == nullptr) return "cannot write " + file.filename().string();
    const auto fail = [&](std::string why) {
        std::fclose(out);
        std::error_code ignored;
        fs::remove(part, ignored);
        return why;
    };
    const std::string full = "the card or disk is full, or was taken out";
    // Room for the index first: it is written last, so a file that stopped half way has no header.
    const std::vector<unsigned char> room(indexBytes, 0);
    if (std::fwrite(room.data(), 1, room.size(), out) != room.size()) return fail(full);

    std::uint32_t at = 0;
    for (const auto& [key, stack] : wanted) {
        if (cancel.load()) return fail("cancelled");
        const Image image = icons(done.load()).render(*stack, size);
        if (image.width != size || image.height != size) return fail("a picture of the wrong size: " + key);
        std::vector<unsigned char> rgba = image.rgba;
        int length = 0;
        unsigned char* const packed = stbi_zlib_compress(rgba.data(), static_cast<int>(rgba.size()), &length, 8);
        if (packed == nullptr) return fail("out of memory");
        const bool ok = std::fwrite(packed, 1, static_cast<std::size_t>(length), out) == static_cast<std::size_t>(length);
        std::free(packed);
        if (!ok) return fail(full);
        index[key] = {at, static_cast<std::uint16_t>(length)};
        at += static_cast<std::uint32_t>(length);
        done.fetch_add(1);
    }

    std::vector<unsigned char> head = {'F', 'I', 'C', '2'};
    head.reserve(indexBytes);
    const auto put = [&](std::uint32_t v, int bytes) {
        for (int i = 0; i < bytes; ++i) head.push_back(static_cast<unsigned char>(v >> (8 * i)));
    };
    put(static_cast<std::uint32_t>(size), 4);
    put(static_cast<std::uint32_t>(index.size()), 4);
    for (const auto& [key, where] : index) {
        put(static_cast<std::uint32_t>(key.size()), 2);
        head.insert(head.end(), key.begin(), key.end());
        put(where.first, 4);
        put(where.second, 2);
    }
    if (std::fflush(out) != 0 || std::fseek(out, 0, SEEK_SET) != 0 || std::fwrite(head.data(), 1, head.size(), out) != head.size()) return fail(full);
    if (std::fclose(out) != 0) {
        fs::remove(part, ec);
        return full;
    }
    fs::remove(file, ec);  // (a FAT card does not rename over a file)
    fs::rename(part, file, ec);
    if (ec) {
        fs::remove(part, ec);
        return "cannot rename to " + file.filename().string();
    }
    return {};
}

void trimIconCache(const fs::path& folder, std::size_t most) {
    std::error_code ec;
    std::vector<std::pair<fs::file_time_type, fs::path>> files;
    std::vector<fs::path> leftovers;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code ignored;
        if (it->path().extension() == ".tmp") leftovers.push_back(it->path());
        else if (it->path().extension() == ".bin") files.emplace_back(fs::last_write_time(it->path(), ignored), it->path());
    }
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (std::size_t i = most; i < files.size(); ++i) leftovers.push_back(files[i].second);
    for (const fs::path& p : leftovers) fs::remove(p, ec);
}

}  // namespace falcon
