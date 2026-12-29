#include "falcon/assets/file_bundle.hpp"

#include "falcon/assets/resource_source.hpp"
#include "falcon/util/log.hpp"

#include <stb_image.h>  // (the declaration of stbi_zlib_decode_buffer)

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <system_error>
#include <utility>

extern "C" unsigned char* stbi_zlib_compress(unsigned char* data, int size, int* outSize, int quality);  // (stb_image_write)

namespace falcon::bundle {
namespace fs = std::filesystem;

namespace {

constexpr std::size_t kBlock = 32 * 1024;
using Bytes = std::vector<unsigned char>;

std::uint32_t hashOf(std::string_view name, std::uint32_t seed) {  // (FNV-1a, stirred)
    std::uint32_t h = 2166136261u ^ seed;
    for (const char c : name) h = (h ^ static_cast<unsigned char>(c)) * 16777619u;
    h ^= h >> 15;
    h *= 2246822519u;
    return h ^ h >> 13;
}

std::uint32_t get32(const unsigned char* b) { return static_cast<std::uint32_t>(b[0]) | static_cast<std::uint32_t>(b[1]) << 8 | static_cast<std::uint32_t>(b[2]) << 16 | static_cast<std::uint32_t>(b[3]) << 24; }
void put16(Bytes& out, std::size_t v) { out.push_back(static_cast<unsigned char>(v)), out.push_back(static_cast<unsigned char>(v >> 8)); }
void put32(Bytes& out, std::size_t v) { put16(out, v & 0xFFFF), put16(out, v >> 16); }

struct Open {
    struct Block {
        std::uint32_t where = 0, packed = 0, size = 0;
    };
    std::string root;  // "sd:/falcon/data/"
    std::uint32_t seed = 0;
    std::vector<Block> blocks;
    std::vector<std::uint32_t> hashes;
    std::vector<std::uint16_t> in;
    std::FILE* file = nullptr;
    std::mutex mutex;  // of what follows and the file
    std::list<std::pair<std::uint16_t, std::shared_ptr<const Bytes>>> kept;  // the one used last first
    std::size_t most = 2;
    std::vector<std::string> loose;

    ~Open() {
        if (file != nullptr) std::fclose(file);
    }

    std::shared_ptr<const Bytes> block(std::uint16_t n);
};

std::unique_ptr<Open> g;
std::atomic<long> gBundled{0}, gBlocks{0}, gLoose{0};

std::shared_ptr<const Bytes> Open::block(std::uint16_t n) {
    const std::lock_guard<std::mutex> lock(mutex);
    for (auto it = kept.begin(); it != kept.end(); ++it) {
        if (it->first != n) continue;
        kept.splice(kept.begin(), kept, it);
        return it->second;
    }
    const Block& b = blocks[n];
    auto out = std::make_shared<Bytes>(b.size);
    Bytes packed;
    if (b.packed != b.size) packed.resize(b.packed);
    unsigned char* const to = packed.empty() ? out->data() : packed.data();
    if (std::fseek(file, static_cast<long>(b.where), SEEK_SET) != 0 || std::fread(to, 1, b.packed, file) != b.packed) return nullptr;
    if (!packed.empty() && stbi_zlib_decode_buffer(reinterpret_cast<char*>(out->data()), static_cast<int>(b.size), reinterpret_cast<const char*>(packed.data()), static_cast<int>(b.packed)) != static_cast<int>(b.size)) return nullptr;
    ++gBlocks;
    if (b.size <= 2 * kBlock) {  // (a big file has a block of its own, which is not asked for again soon)
        kept.emplace_front(n, out);
        while (kept.size() > most) kept.pop_back();
    }
    return out;
}

// The name within the bundle, or empty: not under the root.
std::string nameOf(const fs::path& path) {
    const std::string text = path.generic_string();
    return g && text.size() > g->root.size() && text.compare(0, g->root.size(), g->root) == 0 ? text.substr(g->root.size()) : std::string();
}

int blockOf(const std::string& name) {  // -1: not in it
    if (name.empty()) return -1;
    const std::uint32_t h = hashOf(name, g->seed);
    const auto it = std::lower_bound(g->hashes.begin(), g->hashes.end(), h);
    return it != g->hashes.end() && *it == h ? static_cast<int>(g->in[static_cast<std::size_t>(it - g->hashes.begin())]) : -1;
}

std::optional<Bytes> find(const std::string& name) {
    const int n = blockOf(name);
    if (n < 0) return std::nullopt;
    const std::shared_ptr<const Bytes> block = g->block(static_cast<std::uint16_t>(n));
    if (!block) {
        log::line("files.fcb: %s cannot be read\n", name.c_str());
        return std::nullopt;
    }
    const Bytes& b = *block;
    for (std::size_t at = 0; at + 6 <= b.size();) {
        const std::size_t length = b[at] | static_cast<std::size_t>(b[at + 1]) << 8, bytes = at + 2 + length + 4;
        if (bytes > b.size()) break;
        const std::size_t size = get32(&b[bytes - 4]);
        if (size > b.size() - bytes) break;
        if (length != name.size() || std::memcmp(&b[at + 2], name.data(), length) != 0) {
            at = bytes + size;
            continue;
        }
        if (block.use_count() == 1) {  // (a big file's own block, which nobody else has: handed over as it is, not a second time beside it)
            Bytes& mine = const_cast<Bytes&>(b);
            mine.resize(bytes + size);
            mine.erase(mine.begin(), mine.begin() + static_cast<std::ptrdiff_t>(bytes));
            return std::move(mine);
        }
        return Bytes(b.begin() + static_cast<std::ptrdiff_t>(bytes), b.begin() + static_cast<std::ptrdiff_t>(bytes + size));
    }
    return std::nullopt;  // (another name with the same hash: this one is not in it)
}

}  // namespace

bool mount(const fs::path& path, const fs::path& root) {
    unmount();
    auto open = std::make_unique<Open>();
#ifdef _WIN32
    open->file = _wfopen(path.c_str(), L"rb");
#else
    open->file = std::fopen(path.string().c_str(), "rb");
#endif
    if (open->file == nullptr) return false;
    std::setvbuf(open->file, nullptr, _IONBF, 0);
    unsigned char head[16];
    if (std::fread(head, 1, 16, open->file) != 16 || std::memcmp(head, "FCB1", 4) != 0) return false;
    open->seed = get32(head + 4);
    const std::size_t files = get32(head + 8), blocks = get32(head + 12);
    if (files > 200000 || blocks > 65535) return false;
    Bytes table(blocks * 12);
    if (std::fread(table.data(), 1, table.size(), open->file) != table.size()) return false;
    std::uint64_t end = 0;
    for (std::size_t i = 0; i < blocks; ++i) {
        open->blocks.push_back({get32(&table[i * 12]), get32(&table[i * 12 + 4]), get32(&table[i * 12 + 8])});
        end = std::max<std::uint64_t>(end, std::uint64_t{open->blocks.back().where} + open->blocks.back().packed);
    }
    const auto numbers = [&](auto& out, std::size_t width) {  // (by the piece: no second copy of the whole table)
        out.reserve(files);
        table.resize(4096);
        for (std::size_t left = files * width; left > 0;) {
            const std::size_t n = std::min<std::size_t>(left, table.size());
            if (std::fread(table.data(), 1, n, open->file) != n) return false;
            for (std::size_t i = 0; i < n; i += width) out.push_back(static_cast<typename std::decay_t<decltype(out)>::value_type>(width == 4 ? get32(&table[i]) : static_cast<std::uint32_t>(table[i] | table[i + 1] << 8)));
            left -= n;
        }
        return true;
    };
    if (!numbers(open->hashes, 4) || !numbers(open->in, 2) || std::any_of(open->in.begin(), open->in.end(), [&](std::uint16_t n) { return n >= blocks; })) return false;
    if (std::fseek(open->file, 0, SEEK_END) != 0 || static_cast<std::uint64_t>(std::ftell(open->file)) < end) return false;  // (cut off)
    open->root = root.generic_string() + "/";
    g = std::move(open);
    if (const auto text = find("/loose")) {
        std::string name;
        for (const unsigned char c : *text) {
            if (c != '\n') name += static_cast<char>(c);
            else g->loose.push_back(std::exchange(name, {}));
        }
    }
    return true;
}

void unmount() { g.reset(); }
bool mounted() { return g != nullptr; }

std::optional<Bytes> read(const fs::path& file) {
    auto out = find(nameOf(file));
    if (out) ++gBundled;
    return out;
}

std::optional<std::vector<std::string>> list(const fs::path& folder) {
    std::string name = nameOf(folder);
    if (name.empty()) return std::nullopt;
    if (name.back() != '/') name += '/';
    const auto text = find(name);
    if (!text) return std::nullopt;
    std::vector<std::string> out;
    for (std::size_t at = 0; at < text->size();) {
        const auto end = std::find(text->begin() + static_cast<std::ptrdiff_t>(at), text->end(), '\n');
        out.emplace_back(text->begin() + static_cast<std::ptrdiff_t>(at), end);
        at = static_cast<std::size_t>(end - text->begin()) + 1;
    }
    return out;
}

bool missing(const fs::path& file) {
    const std::string name = nameOf(file);
    if (name.starts_with("data/") && !name.starts_with("data/minecraft/")) return true;  // (a data pack's name: the game has files for its own only)
    return !name.empty() && takes(name, 0) && std::find(g->loose.begin(), g->loose.end(), name) == g->loose.end() && blockOf(name) < 0;
}

// ponytail: by the hash alone. A name that is not in it passes for one that is about once in 200,000, and is then read from the card.
bool isFile(const fs::path& file) {
    if (blockOf(nameOf(file)) >= 0) return true;
    if (missing(file)) return false;
    std::error_code ec;
    return fs::is_regular_file(file, ec);
}

bool isFolder(const fs::path& folder) {
    if (std::string name = nameOf(folder); !name.empty()) {
        if (name.back() != '/') name += '/';
        if (blockOf(name) >= 0) return true;
        if (name.starts_with("data/") && name != "data/minecraft/" && (takes(name, 0) || missing(folder))) return false;  // (those of the game's data are all listed)
    }
    std::error_code ec;
    return fs::is_directory(folder, ec);
}

void keep(std::size_t blocks) {
    if (!g) return;
    const std::lock_guard<std::mutex> lock(g->mutex);
    g->most = std::max<std::size_t>(1, blocks);
    while (g->kept.size() > g->most) g->kept.pop_back();
}

Counts counts() { return {gBundled.load(), gBlocks.load(), gLoose.load()}; }
void countLoose() { ++gLoose; }

bool takes(std::string_view name, std::uint64_t size) {
    if (size > 128 * 1024) return false;
    if (name.starts_with("data/minecraft/")) return !name.starts_with("data/minecraft/datapacks/");  // (an experiment's pack is copied to a world as files)
    // (sounds are streamed, the panorama's size is asked for, a language is one file)
    return name.starts_with("assets/minecraft/") && !name.starts_with("assets/minecraft/lang/") && !name.starts_with("assets/minecraft/textures/gui/title/background/") && !name.starts_with("assets/minecraft/sounds/") && !name.starts_with("assets/minecraft/resourcepacks/");
}

Bytes make(const std::vector<std::pair<std::string, Bytes>>& files, const std::string& loose) {
    // The folders' lists first: they are read before what is in them.
    std::map<std::string, std::string> folders;
    const auto list = [&](const std::string& name) {
        if (!name.starts_with("data/")) return;  // (nobody asks what is in the others)
        for (std::size_t depth = 0, slash = name.find('/'); slash != std::string::npos; slash = name.find('/', slash + 1))
            if (++depth >= 3) folders[name.substr(0, slash + 1)] += name.substr(slash + 1) + "\n";
    };
    for (const auto& [name, bytes] : files) list(name);
    for (std::size_t at = 0, end = 0; (end = loose.find('\n', at)) != std::string::npos; at = end + 1) list(loose.substr(at, end - at));
    std::vector<std::pair<std::string, std::uint16_t>> in;
    std::vector<Bytes> blocks;
    const auto add = [&](const std::string& name, const unsigned char* data, std::size_t size) {
        if (blocks.empty() || blocks.back().size() + name.size() + size + 6 > kBlock) blocks.emplace_back();
        Bytes& to = blocks.back();
        put16(to, name.size());
        to.insert(to.end(), name.begin(), name.end());
        put32(to, size);
        to.insert(to.end(), data, data + size);
        in.emplace_back(name, static_cast<std::uint16_t>(blocks.size() - 1));
    };
    add("/loose", reinterpret_cast<const unsigned char*>(loose.data()), loose.size());
    for (const auto& [name, names] : folders) add(name, reinterpret_cast<const unsigned char*>(names.data()), names.size());
    for (const auto& [name, bytes] : files) add(name, bytes.data(), bytes.size());
    if (blocks.size() > 65535) return {};

    std::vector<std::pair<std::uint32_t, std::uint16_t>> index;
    std::uint32_t seed = 0;
    for (;; ++seed) {
        index.clear();
        for (const auto& [name, block] : in) index.emplace_back(hashOf(name, seed), block);
        std::sort(index.begin(), index.end());
        if (std::adjacent_find(index.begin(), index.end(), [](const auto& a, const auto& b) { return a.first == b.first; }) == index.end()) break;
        if (seed == 1000) return {};  // (a name given twice)
    }
    Bytes out = {'F', 'C', 'B', '1'};
    put32(out, seed), put32(out, index.size()), put32(out, blocks.size());
    Bytes body;
    const std::size_t start = 16 + blocks.size() * 12 + index.size() * 6;
    for (Bytes& b : blocks) {
        int size = 0;
        unsigned char* const packed = stbi_zlib_compress(b.data(), static_cast<int>(b.size()), &size, 8);
        const bool smaller = packed != nullptr && static_cast<std::size_t>(size) < b.size() - b.size() / 16;  // (pictures are packed already)
        put32(out, start + body.size()), put32(out, smaller ? static_cast<std::size_t>(size) : b.size()), put32(out, b.size());
        body.insert(body.end(), smaller ? packed : b.data(), smaller ? packed + size : b.data() + b.size());
        std::free(packed);
    }
    for (const auto& [h, block] : index) put32(out, h);
    for (const auto& [h, block] : index) put16(out, block);
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

Made makeOf(const std::vector<std::pair<std::string, fs::path>>& all) {
    Made made;
    std::string loose;
    std::map<std::string, fs::path> in;  // (in order of their names: a folder's files are read one after the other)
    for (const auto& [name, file] : all) {
        std::error_code ec;
        if (takes(name, fs::file_size(file, ec))) in.emplace(name, file);
        else if (takes(name, 0)) loose += name + "\n";
    }
    std::vector<std::pair<std::string, Bytes>> files;
    for (const auto& [name, file] : in) {
        auto bytes = readWholeFile(file);
        if (!bytes) {
            made.error = "cannot read " + name;
            return made;
        }
        files.emplace_back(name, std::move(*bytes));
        made.names.push_back(name);
    }
    made.bytes = make(files, loose);
    if (made.bytes.empty()) made.error = "too many files";
    return made;
}

Made makeOf(const fs::path& data) {
    std::vector<std::pair<std::string, fs::path>> all;
    std::error_code ec;
    const std::string root = data.generic_string() + "/";
    for (const char* top : {"data", "assets"}) {
        for (fs::recursive_directory_iterator it(data / top / "minecraft", ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code none;
            if (it->is_regular_file(none)) all.emplace_back(it->path().generic_string().substr(root.size()), it->path());
        }
        if (ec) {
            Made made;
            made.error = "cannot read " + root + top + "/minecraft";
            return made;
        }
    }
    return makeOf(all);
}

}  // namespace falcon::bundle
