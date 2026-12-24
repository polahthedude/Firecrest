#include "wad.hpp"

#include "sha1.hpp"
#include "util.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstring>
#include <string>

namespace launcher {

namespace fs = std::filesystem;
using Bytes = std::vector<unsigned char>;

namespace {

constexpr std::uint64_t kTitle = 0x00010001464C434Eull;  // 00010001 "FLCN"
constexpr std::uint64_t kSystem = 0x0000000100000000ull | 58;  // IOS 58

void put(unsigned char* at, std::uint64_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) at[i] = static_cast<unsigned char>(value >> (8 * (bytes - 1 - i)));
}
std::uint32_t be32(const unsigned char* p) { return static_cast<std::uint32_t>(p[0]) << 24 | static_cast<std::uint32_t>(p[1]) << 16 | static_cast<std::uint32_t>(p[2]) << 8 | p[3]; }
void padTo(Bytes& b, std::size_t n) { b.resize((b.size() + n - 1) / n * n); }
void append(Bytes& to, const Bytes& b) { to.insert(to.end(), b.begin(), b.end()); }

std::array<unsigned char, 20> sha1(const unsigned char* data, std::size_t size) {
    std::array<unsigned char, 20> digest{};
    BCryptHash(BCRYPT_SHA1_ALG_HANDLE, nullptr, 0, const_cast<PUCHAR>(data), static_cast<ULONG>(size), digest.data(), static_cast<ULONG>(digest.size()));
    return digest;
}

// AES-128 in CBC mode; the data is padded with zeros to whole blocks.
Bytes encrypt(const WiiKey& key, WiiKey iv, Bytes data) {
    padTo(data, 16);
    Bytes out(data.size());
    BCRYPT_KEY_HANDLE handle = nullptr;
    ULONG written = 0;
    const bool ok = BCryptGenerateSymmetricKey(BCRYPT_AES_CBC_ALG_HANDLE, &handle, nullptr, 0, const_cast<PUCHAR>(key.data()), static_cast<ULONG>(key.size()), 0) == 0 &&
                    BCryptEncrypt(handle, data.data(), static_cast<ULONG>(data.size()), nullptr, iv.data(), static_cast<ULONG>(iv.size()), out.data(), static_cast<ULONG>(out.size()), &written, 0) == 0;
    if (handle != nullptr) BCryptDestroyKey(handle);
    return ok && written == out.size() ? out : Bytes{};
}

// No signature, and a spare field turned until the SHA-1 of the signed part begins with 0: what the old IOS's check took for a match.
bool fakesign(Bytes& b, std::size_t spare) {
    for (unsigned n = 0; n < 65536; ++n) {
        put(&b[spare], n, 2);
        if (sha1(&b[0x140], b.size() - 0x140)[0] == 0) return true;
    }
    return false;
}

}  // namespace

Result<WiiKey> commonKeyFrom(const fs::path& keysBin) {
    using R = Result<WiiKey>;
    std::string file;
    WiiKey key{};
    if (!readFile(keysBin, file) || file.size() < 0x124) return R::fail("keys", "That is not a keys.bin of BootMii.");
    std::memcpy(key.data(), file.data() + 0x114, key.size());  // (the console's one-time memory from 0x100 on, its common key at 0x14)
    if (sha1Hex(std::string_view(reinterpret_cast<const char*>(key.data()), key.size())) != "ebeae6d2762d4d3ea160a6d8327fac9a25f8062b") {
        return R::fail("keys", "That keys.bin does not hold a Wii's common key. Choose the one BootMii saved with your NAND backup.");
    }
    return R::success(key);
}

Result<Bytes> wiiCertificates(HttpClient& http, const fs::path& work) {
    using R = Result<Bytes>;
    constexpr const char* kSha1 = "e508784de7c84ad790036e655e2079c9074eb372";
    const fs::path kept = work / "wii-certificates.bin";
    std::string all;
    if (!readFile(kept, all) || sha1Hex(all) != kSha1) {
        // They follow the ticket and the title metadata of any system title: XS (the tickets'), CA (the root's), CP (the metadata's).
        const std::string base = "http://nus.cdn.shop.wii.com/ccs/download/0000000100000002/";  // (it speaks no https; the checksum below is what counts)
        const HttpResponse ticket = http.get(base + "cetk"), metadata = http.get(base + "tmd.513");
        if (!ticket.ok() || !metadata.ok()) return R::fail("network", "Nintendo's update server did not answer, so the channel's certificates could not be fetched. Try again later, or build without keys.bin.");
        if (ticket.body.size() >= 0x2A4 + 0x700 && metadata.body.size() > 0x1E0) {
            const std::size_t after = 0x1E4 + 36 * (static_cast<std::size_t>(static_cast<unsigned char>(metadata.body[0x1DE])) << 8 | static_cast<unsigned char>(metadata.body[0x1DF]));
            if (metadata.body.size() >= after + 0x300) all = ticket.body.substr(0x2A4, 0x700) + metadata.body.substr(after, 0x300);
        }
        if (sha1Hex(all) != kSha1) return R::fail("bad_response", "The channel's certificates did not match their checksum. Try again later, or build without keys.bin.");
        writeFileAtomic(kept, all);
    }
    return R::success(Bytes(all.begin(), all.end()));
}

Result<Bytes> channelWad(const Blob& packed, const WiiKey& commonKey, const Bytes& certificates) {
    using R = Result<Bytes>;
    std::vector<Bytes> contents;
    const std::size_t count = packed.size >= 4 ? be32(packed.data) : 0;
    std::size_t at = 4 + 4 * count;
    if (count == 0 || count > 16 || at > packed.size) return R::fail("channel", "The channel is missing from this program.");
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t size = be32(packed.data + 4 + 4 * i);
        if (size > packed.size - at) return R::fail("channel", "The channel is missing from this program.");
        contents.emplace_back(packed.data + at, packed.data + at + size);
        at += size;
    }
    WiiKey titleKey{}, titleIv{};
    const std::string seed = "falcon channel";
    const auto digest = sha1(reinterpret_cast<const unsigned char*>(seed.data()), seed.size());
    std::copy_n(digest.begin(), titleKey.size(), titleKey.begin());  // (any key will do: it goes in the ticket, encrypted)
    put(titleIv.data(), kTitle, 8);

    Bytes ticket(0x2A4);
    put(&ticket[0], 0x00010001, 4);
    std::memcpy(&ticket[0x140], "Root-CA00000001-XS00000003", 26);
    const Bytes wrapped = encrypt(commonKey, titleIv, Bytes(titleKey.begin(), titleKey.end()));
    if (wrapped.size() != 16) return R::fail("channel", "The channel could not be encrypted.");
    std::copy(wrapped.begin(), wrapped.end(), ticket.begin() + 0x1BF);
    put(&ticket[0x1DC], kTitle, 8);
    put(&ticket[0x1E4], 0xFFFF, 2);
    std::fill_n(ticket.begin() + 0x222, 0x40, static_cast<unsigned char>(0xFF));

    Bytes metadata(0x1E4 + 36 * contents.size()), data;
    put(&metadata[0], 0x00010001, 4);
    std::memcpy(&metadata[0x140], "Root-CA00000001-CP00000004", 26);
    put(&metadata[0x184], kSystem, 8);
    put(&metadata[0x18C], kTitle, 8);
    put(&metadata[0x194], 1, 4);
    put(&metadata[0x19C], 3, 2);  // (any region)
    put(&metadata[0x1DC], 1, 2);  // (version 1; the program, content 1, boots)
    put(&metadata[0x1DE], contents.size(), 2);
    put(&metadata[0x1E0], 1, 2);
    for (std::size_t i = 0; i < contents.size(); ++i) {
        unsigned char* entry = &metadata[0x1E4 + 36 * i];
        put(entry, i, 4);
        put(entry + 4, i, 2);
        put(entry + 6, 1, 2);
        put(entry + 8, contents[i].size(), 8);
        const auto hash = sha1(contents[i].data(), contents[i].size());
        std::copy(hash.begin(), hash.end(), entry + 16);
        WiiKey iv{};
        put(iv.data(), i, 2);
        padTo(data, 0x40);
        const Bytes secret = encrypt(titleKey, iv, contents[i]);
        if (secret.empty()) return R::fail("channel", "The channel could not be encrypted.");
        append(data, secret);
    }
    if (!fakesign(ticket, 0x262) || !fakesign(metadata, 0x1E2)) return R::fail("channel", "The channel could not be signed.");

    Bytes wad(0x20);
    put(&wad[0], 0x20, 4);
    put(&wad[4], 0x4973, 2);
    put(&wad[8], certificates.size(), 4);
    put(&wad[16], ticket.size(), 4);
    put(&wad[20], metadata.size(), 4);
    put(&wad[24], data.size(), 4);
    for (const Bytes* part : std::initializer_list<const Bytes*>{&certificates, &ticket, &metadata, &data}) {
        padTo(wad, 0x40);
        append(wad, *part);
    }
    padTo(wad, 0x40);
    return R::success(std::move(wad));
}

}  // namespace launcher
