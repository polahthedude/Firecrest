#include "romfs.hpp"

#include "util.hpp"

#include <fstream>
#include <map>
#include <utility>

namespace launcher {

namespace fs = std::filesystem;

namespace {

constexpr std::uint32_t kNone = 0xFFFFFFFF;

struct Folder {
    std::map<std::u16string, Folder> folders;
    std::map<std::u16string, const PackageFile*> files;
    std::uint32_t at = 0, parent = 0, sibling = kNone;
};

void put32(std::string& b, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<char>(v >> (8 * i)));
}
void set32(std::string& b, std::size_t at, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) b[at + static_cast<std::size_t>(i)] = static_cast<char>(v >> (8 * i));
}
std::uint32_t get32(const std::string& b, std::size_t at) {
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= static_cast<std::uint32_t>(static_cast<unsigned char>(b[at + static_cast<std::size_t>(i)])) << (8 * i);
    return v;
}
void putName(std::string& b, const std::u16string& name) {
    put32(b, static_cast<std::uint32_t>(name.size() * 2));
    for (const char16_t c : name) b.push_back(static_cast<char>(c & 0xFF)), b.push_back(static_cast<char>(c >> 8));
    b.resize((b.size() + 3) / 4 * 4);
}
std::uint32_t sizeOfName(const std::u16string& name) { return static_cast<std::uint32_t>((name.size() * 2 + 3) / 4 * 4); }

// The console finds an entry by its parent and name: a chain of them from each slot of the table.
struct Table {
    std::vector<std::uint32_t> slots;
    explicit Table(std::size_t entries) : slots(entries | 1, kNone) {}
    // The entry at `at` goes to the front of its chain; what was there is where its own link points.
    std::uint32_t put(std::uint32_t parent, const std::u16string& name, std::uint32_t at) {
        std::uint32_t hash = parent ^ 123456789;
        for (const char16_t c : name) hash = (hash >> 5 | hash << 27) ^ c;
        return std::exchange(slots[hash % slots.size()], at);
    }
    [[nodiscard]] std::string bytes() const {
        std::string b;
        for (const std::uint32_t s : slots) put32(b, s);
        return b;
    }
};

}  // namespace

Result<bool> writeRomfs(const std::vector<PackageFile>& files, const fs::path& to, const ProgressFn& progress, const std::atomic<bool>& cancel) {
    using R = Result<bool>;
    Folder root;
    for (const PackageFile& f : files) {
        Folder* folder = &root;
        std::u16string name = fs::path(widen(f.name)).generic_u16string();
        for (std::size_t slash; (slash = name.find(u'/')) != std::u16string::npos; name.erase(0, slash + 1)) folder = &folder->folders[name.substr(0, slash)];
        folder->files[name] = &f;
    }
    // Every folder's place first (a folder's files and folders name it by that), one level after another.
    std::vector<std::pair<const std::u16string*, Folder*>> folders;
    const std::u16string none;
    folders.emplace_back(&none, &root);
    std::uint32_t end = 0;
    for (std::size_t i = 0; i < folders.size(); ++i) {
        Folder& folder = *folders[i].second;
        folder.at = end, end += 24 + sizeOfName(*folders[i].first);
        for (auto& [name, inner] : folder.folders) folders.emplace_back(&name, &inner);
    }
    for (const auto& [name, folder] : folders) {
        Folder* before = nullptr;
        for (auto& [innerName, inner] : folder->folders) {
            inner.parent = folder->at;
            if (before != nullptr) before->sibling = inner.at;
            before = &inner;
        }
    }
    Table folderTable(folders.size()), fileTable(files.size());
    std::string folderPart, filePart;
    std::vector<const PackageFile*> order;
    std::uint64_t data = 0;
    std::error_code ec;
    std::vector<std::uint64_t> sizes;
    for (const auto& [name, folder] : folders) {
        put32(folderPart, folder->parent), put32(folderPart, folder->sibling);
        put32(folderPart, folder->folders.empty() ? kNone : folder->folders.begin()->second.at);
        put32(folderPart, folder->files.empty() ? kNone : static_cast<std::uint32_t>(filePart.size()));
        put32(folderPart, folderTable.put(folder->parent, *name, folder->at));
        putName(folderPart, *name);
        std::size_t left = folder->files.size();
        for (const auto& [fileName, file] : folder->files) {
            const auto at = static_cast<std::uint32_t>(filePart.size());
            const std::uint64_t size = file->from.empty() ? file->bytes.size() : fs::file_size(file->from, ec);
            if (ec) return R::fail("disk", "Could not read " + narrow(file->from.wstring()) + ".");
            data = (data + 15) / 16 * 16;
            put32(filePart, folder->at), put32(filePart, --left == 0 ? kNone : at + 32 + sizeOfName(fileName));
            put32(filePart, static_cast<std::uint32_t>(data)), put32(filePart, static_cast<std::uint32_t>(data >> 32));
            put32(filePart, static_cast<std::uint32_t>(size)), put32(filePart, static_cast<std::uint32_t>(size >> 32));
            put32(filePart, fileTable.put(folder->at, fileName, at));
            putName(filePart, fileName);
            order.push_back(file), sizes.push_back(size);
            data += size;
        }
    }
    std::string head(40, '\0');
    std::uint32_t at = 40;
    set32(head, 0, at);
    const std::string parts[] = {folderTable.bytes(), std::move(folderPart), fileTable.bytes(), std::move(filePart)};
    for (std::size_t i = 0; i < 4; ++i) {
        set32(head, 4 + 8 * i, at), set32(head, 8 + 8 * i, static_cast<std::uint32_t>(parts[i].size()));
        at += static_cast<std::uint32_t>(parts[i].size());
    }
    at = (at + 15) / 16 * 16;
    set32(head, 36, at);
    if (at + data > 0xFFFFFFFEull) return R::fail("size", "The game's data is too large for a 3DS's card.");

    fs::create_directories(to.parent_path(), ec);
    std::ofstream out(to, std::ios::binary | std::ios::trunc);
    out << head;
    for (const std::string& part : parts) out << part;
    out << std::string(at - get32(head, 28) - parts[3].size(), '\0');
    std::uint64_t done = 0;
    std::vector<char> bytes;
    for (std::size_t i = 0; i < order.size(); ++i) {
        if (cancel.load()) return R::fail("cancelled", "Cancelled.");
        const PackageFile& f = *order[i];
        const char* from = reinterpret_cast<const char*>(f.bytes.data());
        if (!f.from.empty()) {
            bytes.resize(static_cast<std::size_t>(sizes[i]));
            std::ifstream in(f.from, std::ios::binary);
            if (!in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) return R::fail("disk", "Could not read " + narrow(f.from.wstring()) + ".");
            from = bytes.data();
        }
        const std::uint64_t padded = (done + 15) / 16 * 16;
        out.write("\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", static_cast<std::streamsize>(padded - done));
        out.write(from, static_cast<std::streamsize>(sizes[i]));
        done = padded + sizes[i];
        if (progress) progress({"Packing the game's data", done, data});
    }
    out.close();
    if (!out) return R::fail("disk", "Could not write " + narrow(to.wstring()) + " (is the disk full?).");
    return R::success(true);
}

}  // namespace launcher
