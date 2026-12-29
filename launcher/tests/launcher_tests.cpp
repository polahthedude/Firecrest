// Tests of the builder's logic: no window, no network (a fake HTTP client answers), nothing outside a temporary folder.
#include "animation_reader.hpp"
#include "cards.hpp"
#include "romfs.hpp"
#include "game_files.hpp"
#include "http.hpp"
#include "legacy4j.hpp"
#include "package.hpp"
#include "packs.hpp"
#include "sha1.hpp"
#include "tables.hpp"
#include "util.hpp"
#ifdef _WIN32
#include "app.hpp"
#include "hbl.hpp"
#include "wad.hpp"
#endif

#include "falcon/assets/zip_archive.hpp"
#include "falcon/render/keyframe_animation.hpp"

#include <nlohmann/json.hpp>
#include <stb_image.h>
#include <stb_image_write.h>

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#else
#include <stdlib.h>
#include <sys/stat.h>
#define _putenv_s(name, value) setenv((name), (value), 1)  // (the Windows name for it, which the tests use)
#endif

#include <atomic>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>

using namespace launcher;
using json = nlohmann::json;
namespace fs = std::filesystem;

namespace {

int g_failures = 0;
#define CHECK(condition)                                                                       \
    do {                                                                                       \
        if (!(condition)) {                                                                    \
            std::fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #condition);        \
            ++g_failures;                                                                      \
        }                                                                                      \
    } while (0)

// ---- a network that answers from a table ----------------------------------------------------------------------------------

class FakeHttp final : public HttpClient {
public:
    struct Call {
        std::string method, url, body;
        HttpHeaders headers;
    };
    // The replies for "METHOD url", given out in order; the last one repeats.
    void on(const std::string& method, const std::string& url, std::vector<HttpResponse> replies) {
        std::lock_guard<std::mutex> lock(mutex_);
        routes_[method + " " + url] = std::move(replies);
    }
    static HttpResponse reply(int status, std::string body) {
        HttpResponse r;
        r.status = status;
        r.body = std::move(body);
        return r;
    }
    static HttpResponse unreachable() {
        HttpResponse r;
        r.error = "no internet";
        return r;
    }
    [[nodiscard]] std::vector<Call> calls() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return calls_;
    }
    [[nodiscard]] int count(const std::string& method, const std::string& url) const {
        int n = 0;
        for (const Call& c : calls()) n += c.method == method && c.url == url ? 1 : 0;
        return n;
    }
    [[nodiscard]] Call last(const std::string& method, const std::string& url) const {
        Call found;
        for (const Call& c : calls()) {
            if (c.method == method && c.url == url) found = c;
        }
        return found;
    }

    HttpResponse request(const std::string& method, const std::string& url, const HttpHeaders& headers, const std::string& body) override {
        std::lock_guard<std::mutex> lock(mutex_);
        calls_.push_back({method, url, body, headers});
        return next(method, url);
    }
    HttpResponse download(const std::string& url, const fs::path& to, const std::function<void(std::uint64_t, std::uint64_t)>& progress,
                          const std::atomic<bool>* cancel) override {
        std::lock_guard<std::mutex> lock(mutex_);
        calls_.push_back({"DOWNLOAD", url, {}, {}});
        if (cancel != nullptr && cancel->load()) {
            HttpResponse r;
            r.error = "cancelled";
            return r;
        }
        HttpResponse r = next("GET", url);
        if (r.ok()) {
            std::error_code ec;
            fs::create_directories(to.parent_path(), ec);
            std::ofstream out(to, std::ios::binary | std::ios::trunc);
            out.write(r.body.data(), static_cast<std::streamsize>(r.body.size()));
            if (progress) progress(r.body.size(), r.body.size());
        }
        return r;
    }

private:
    HttpResponse next(const std::string& method, const std::string& url) {
        const auto it = routes_.find(method + " " + url);
        if (it == routes_.end() || it->second.empty()) return reply(404, "{}");
        HttpResponse r = it->second.front();
        if (it->second.size() > 1) it->second.erase(it->second.begin());
        return r;
    }
    mutable std::mutex mutex_;
    std::map<std::string, std::vector<HttpResponse>> routes_;
    std::vector<Call> calls_;
};

fs::path freshFolder(const char* name) {
    const fs::path dir = fs::temp_directory_path() / (std::string("falcon_launcher_test_") + name);
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    return dir;
}

// ---- a zip, as the platform vendor's client archive is one ------------------------------------------------------------------------------------

std::uint32_t crc32(const std::string& data) {
    std::uint32_t table[256];
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        table[i] = c;
    }
    std::uint32_t crc = 0xFFFFFFFFu;
    for (const unsigned char b : data) crc = table[(crc ^ b) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

std::string makeZip(const std::vector<std::pair<std::string, std::string>>& files) {
    std::string out, central;
    const auto u16 = [](std::string& s, unsigned v) { s.push_back(static_cast<char>(v & 0xFF)); s.push_back(static_cast<char>((v >> 8) & 0xFF)); };
    const auto u32 = [&](std::string& s, std::uint32_t v) { u16(s, v & 0xFFFF); u16(s, v >> 16); };
    for (const auto& [name, data] : files) {
        const std::uint32_t offset = static_cast<std::uint32_t>(out.size());
        const std::uint32_t crc = crc32(data);
        u32(out, 0x04034b50); u16(out, 20); u16(out, 0); u16(out, 0); u16(out, 0); u16(out, 0);
        u32(out, crc); u32(out, static_cast<std::uint32_t>(data.size())); u32(out, static_cast<std::uint32_t>(data.size()));
        u16(out, static_cast<unsigned>(name.size())); u16(out, 0);
        out += name + data;
        u32(central, 0x02014b50); u16(central, 20); u16(central, 20); u16(central, 0); u16(central, 0); u16(central, 0); u16(central, 0);
        u32(central, crc); u32(central, static_cast<std::uint32_t>(data.size())); u32(central, static_cast<std::uint32_t>(data.size()));
        u16(central, static_cast<unsigned>(name.size())); u16(central, 0); u16(central, 0); u16(central, 0); u16(central, 0); u32(central, 0); u32(central, offset);
        central += name;
    }
    const std::uint32_t centralOffset = static_cast<std::uint32_t>(out.size());
    out += central;
    u32(out, 0x06054b50); u16(out, 0); u16(out, 0); u16(out, static_cast<unsigned>(files.size())); u16(out, static_cast<unsigned>(files.size()));
    u32(out, static_cast<std::uint32_t>(central.size())); u32(out, centralOffset); u16(out, 0);
    return out;
}

// ---- tests -----------------------------------------------------------------------------------------------------------------------

void test_hash_and_encoding() {
    CHECK(sha1Hex("abc") == "a9993e364706816aba3e25717850c26c9cd0d89d");
    CHECK(sha1Hex("") == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    const fs::path dir = freshFolder("hash");
    writeFileAtomic(dir / "f.bin", "abc");
    CHECK(sha1FileHex(dir / "f.bin") == "a9993e364706816aba3e25717850c26c9cd0d89d" && sha1FileHex(dir / "missing").empty());
    CHECK(formEncode({{"a b", "c&d=e"}, {"x", "~ok-_."}}) == "a%20b=c%26d%3De&x=~ok-_.");
    CHECK(urlEncode("é") == "%C3%A9");
    CHECK(narrow(widen("Falcon é ✓")) == "Falcon é ✓");
    CHECK(randomHex(8).size() == 16 && randomHex(8) != randomHex(8));
}

void test_safe_paths_and_urls() {
    CHECK(GameFiles::isSafeRelativePath("assets/minecraft/lang/en_us.json") && GameFiles::isSafeRelativePath("a"));
    for (const char* bad : {"", "/etc", "../x", "a/../b", "a//b", "a/./b", "C:/x", "a\\b", "a/", ".."}) CHECK(!GameFiles::isSafeRelativePath(bad));
    CHECK(isSafeWebUrl("https://www.microsoft.com/link") && !isSafeWebUrl("http://x.com") && !isSafeWebUrl("file:///c:/x") && !isSafeWebUrl("https://x.com/a b") &&
          !isSafeWebUrl("javascript:alert(1)") && !isSafeWebUrl("https://") && !isSafeWebUrl("https://x.com/\"onclick"));
}

// ---- the player's files ----------------------------------------------------------------------------------------------------------

std::string number(std::uint64_t value, int bytes, bool bigEndian) {
    std::string s;
    for (int i = 0; i < bytes; ++i) s.push_back(static_cast<char>(value >> (8 * (bigEndian ? bytes - 1 - i : i))));
    return s;
}

void test_menu_pictures() {
    const char* names[] = {"structures", "decoration", "Redstone_and_Transport", "Materials", "food", "tools", "brewing", "misc", "armour", "mechanisms", "transport"};
    std::vector<unsigned char> pixels(32 * 32 * 4, 0);
    for (std::size_t i = 0; i < pixels.size(); i += 4) pixels[i] = 200, pixels[i + 2] = 10, pixels[i + 3] = 255;
    std::string png;
    stbi_write_png_to_func([](void* to, void* data, int size) { static_cast<std::string*>(to)->append(static_cast<const char*>(data), static_cast<std::size_t>(size)); }, &png, 32, 32, 4, pixels.data(), 128);
    const fs::path dir = freshFolder("mod");
    std::vector<std::pair<std::string, std::string>> mod;
    for (const char* n : names) mod.emplace_back("assets/legacy/textures/gui/sprites/icon/" + lowerCase(n) + "_small.png", png);
    mod.emplace_back("assets/legacy/sounds/focus.ogg", "OggS focus");
    mod.emplace_back("assets/legacy/sounds/back.ogg", "not a sound");
    writeFileAtomic(dir / "mod.jar", makeZip(mod));
    const auto legacy = readLegacy4J(dir / "mod.jar");
    CHECK(legacy.ok() && legacy->pictures.size() == std::size(names) && legacy->pictures.contains("lce:icon_Redstone_and_Transport"));
    if (legacy) {
        CHECK(legacy->pictures.at("lce:icon_food").rgba[0] == 200);
        CHECK(legacy->sounds.size() == 1 && legacy->sounds.contains("falcon:ui.focus"));
        const auto on = menuSoundFiles(legacy->sounds), off = menuSoundFiles({});
        CHECK(on.size() == 2 && on[0].name == "falcon/data/assets/minecraft/sounds/falcon_ui/focus.ogg" && on[1].name == off[0].name);
        CHECK(std::string(on[1].bytes.begin(), on[1].bytes.end()) == R"({"falcon:ui.focus":{"sounds":["falcon_ui/focus"]}})");
        CHECK(off.size() == 1 && std::string(off[0].bytes.begin(), off[0].bytes.end()) == "{}");  // (the list is emptied when the mod is taken out)
    }
    // the older .jars for 1.21 keep some of it under other names
    mod[0].first = "assets/legacy/textures/gui/sprites/icon/structures.png";
    mod.emplace_back("assets/minecraft/sounds/ui/press.ogg", "OggS press");
    writeFileAtomic(dir / "older.jar", makeZip(mod));
    const auto older = readLegacy4J(dir / "older.jar");
    CHECK(older.ok() && older->pictures.contains("lce:icon_structures") && older->sounds.contains("falcon:ui.press"));
    mod.erase(mod.begin());
    writeFileAtomic(dir / "other.jar", makeZip(mod));
    writeFileAtomic(dir / "text.jar", "text");
    CHECK(readLegacy4J(dir / "other.jar").error.code == "no_art" && readLegacy4J(dir / "text.jar").error.code == "unknown" && !readLegacy4J(dir / "none.jar").ok());
}

void test_tables() {
    const std::string sha(40, 'a');
    const auto one = [&](const char* path, const char* more) { return std::string(R"({"downloads":{"artifact":{"path":")") + path + R"(","sha1":")" + sha + R"(","url":"https://v/x"}})" + more + "}"; };
    const auto found = parseLibraries(R"({"libraries":[)" + one("a/b/1/b-1.jar", "") + "," + one("a/c/1/c-1-natives.jar", R"(,"rules":[{"action":"allow","os":{"name":"windows"}}])") + "," + one("../evil.jar", "") + "]}");
    CHECK(found.size() == 1 && found[0].path == "a/b/1/b-1.jar" && found[0].sha1 == sha && parseLibraries("text").empty());

    const fs::path dir = freshFolder("java");
    const auto install = [&](const fs::path& home, const char* release) {
        writeFileAtomic(home / "release", release);
        writeFileAtomic(home / "bin" / "java.exe", "");
        writeFileAtomic(home / "bin" / "java", "");
    };
    install(dir / "jdk-21", "JAVA_VERSION=\"21.0.2\"\nMODULES=\"java.base jdk.compiler\"");
    install(dir / "jre-25", "JAVA_VERSION=\"25.0.3\"\nMODULES=\"java.base\"");  // (without the compiler)
    CHECK(javaIn(dir).empty() && javaIn(dir / "none").empty());
    install(dir / "epsilon" / "windows-x64" / "epsilon", "JAVA_VERSION=\"25.0.1\"\nMODULES=\"java.base jdk.compiler\"");
    CHECK(javaIn(dir).parent_path().parent_path() == dir / "epsilon" / "windows-x64" / "epsilon");
}

void test_game_files() {
    const fs::path dir = freshFolder("game");
    const std::string jar = makeZip({{"assets/minecraft/a.json", "{}"}, {"data/minecraft/b.json", "[]"}, {"com/mojang/Code.class", "code"}, {"assets/../../evil", "no"}});
    const std::string sound = "a sound", hash = sha1Hex(sound);
    const std::string index = R"({"objects":{"minecraft/sounds/x.ogg":{"hash":")" + hash + R"(","size":7},"minecraft/lang/de_de.json":{"hash":")" + hash + R"(","size":7},"icons/i.png":{"hash":")" + hash +
                              R"(","size":7},"minecraft/../../y":{"hash":")" + hash + R"(","size":7}}})";
    const GameVersion version{"1.0", "https://v/client.jar", sha1Hex(jar), "7", "https://v/7.json", sha1Hex(index)};
    const std::string object = "https://resources.download.minecraft.net/" + hash.substr(0, 2) + "/" + hash;
    int madeTables = 0;
    const TableMaker maker{"one", [&](const fs::path& from, const fs::path& into, const ProgressFn&, const std::atomic<bool>&) {
                               ++madeTables;
                               return sha1FileHex(from) == sha1Hex(jar) && writeFileAtomic(into / "registries.json", "{}") ? Result<bool>::success(true) : Result<bool>::fail("tables", "no");
                           }};
    std::atomic<bool> cancel{false};
    std::string text;

    FakeHttp http;
    http.on("GET", version.clientUrl, {FakeHttp::reply(200, "not the game"), FakeHttp::reply(200, jar)});
    http.on("GET", version.indexUrl, {FakeHttp::reply(200, index)});
    http.on("GET", object, {FakeHttp::reply(200, "changed!"), FakeHttp::reply(200, sound)});
    GameFiles files(http, dir / "work", maker, version);
    CHECK(files.prepare(nullptr, nullptr, cancel).error.code == "corrupt" && !fs::exists(dir / "work" / "client.jar"));  // a changed download is refused
    const auto made = files.prepare(nullptr, nullptr, cancel);
    CHECK(made.ok() && made->objects.size() == 1 && made->objects[0].first == "minecraft/sounds/x.ogg" && sha1FileHex(made->objects[0].second) == hash);
    CHECK(readFile(dir / "work" / "1.0" / "assets" / "minecraft" / "a.json", text) && text == "{}" && fs::exists(dir / "work" / "1.0" / "data" / "minecraft" / "b.json") && fs::exists(dir / "work" / "1.0" / "registries.json"));
    CHECK(!fs::exists(dir / "work" / "1.0" / "com") && !fs::exists(dir / "evil") && !fs::exists(dir / "work" / "evil"));
    const std::size_t before = http.calls().size();
    CHECK(files.prepare(nullptr, nullptr, cancel).ok() && http.calls().size() == before && madeTables == 1);  // nothing is fetched or made twice
    const TableMaker broken{"two", [](const fs::path&, const fs::path&, const ProgressFn&, const std::atomic<bool>&) { return Result<bool>::fail("tables", "no"); }};
    CHECK(GameFiles(http, dir / "work", broken, version).prepare(nullptr, nullptr, cancel).error.code == "tables" && files.prepare(nullptr, nullptr, cancel).ok() && madeTables == 2);

    // from a launcher's folder: nothing is downloaded
    writeFileAtomic(dir / "mc" / "versions" / "client.jar", jar);
    writeFileAtomic(dir / "mc" / "assets" / "indexes" / "7.json", index);
    writeFileAtomic(dir / "mc" / "assets" / "objects" / hash.substr(0, 2) / hash, sound);
    const GameInstance instance{"a launcher", dir / "mc" / "versions" / "client.jar", dir / "mc" / "assets"};
    FakeHttp silent;
    const auto copied = GameFiles(silent, dir / "work2", maker, version).prepare(&instance, nullptr, cancel);
    CHECK(copied.ok() && silent.calls().empty() && copied->objects[0].second == instance.assets / "objects" / hash.substr(0, 2) / hash);
    CHECK(instanceFromJar(instance.jar).error.code == "wrong_jar");
    cancel = true;
    CHECK(GameFiles(silent, dir / "work3", maker, version).prepare(&instance, nullptr, cancel).error.code == "cancelled");
}

// A class file as javac makes the game's: one looping animation of 1.5 s, "body" turned (0, -22.5, 1) at 0.52 s and moved (0, 2, 0) by Catmull-Rom.
std::vector<unsigned char> animationClass(bool stray) {
    std::vector<unsigned char> pool, code;
    int count = 1;
    const auto put = [](std::vector<unsigned char>& to, std::uint32_t v, int n) { while (n-- > 0) to.push_back(static_cast<unsigned char>(v >> (8 * n))); };
    const auto utf = [&](const std::string& s) { put(pool, 1, 1), put(pool, static_cast<std::uint32_t>(s.size()), 2), pool.insert(pool.end(), s.begin(), s.end()); return count++; };
    const auto pair = [&](int tag, int a, int b) { put(pool, static_cast<std::uint32_t>(tag), 1), put(pool, static_cast<std::uint32_t>(a), 2), put(pool, static_cast<std::uint32_t>(b), 2); return count++; };
    const auto single = [&](int tag, int a) { put(pool, static_cast<std::uint32_t>(tag), 1), put(pool, static_cast<std::uint32_t>(a), 2); return count++; };
    const auto member = [&](const std::string& owner, const std::string& name) { const int c = single(7, utf("net/minecraft/client/animation/" + owner)); return pair(10, c, pair(12, utf(name), utf("()V"))); };
    const auto op = [&](int o, int index) { put(code, static_cast<std::uint32_t>(o), 1), put(code, static_cast<std::uint32_t>(index), 2); };
    const auto real = [&](float v) { put(pool, 4, 1), put(pool, std::bit_cast<std::uint32_t>(v), 4); op(0x13, count++); };
    const auto small = [&](int v) { code.push_back(static_cast<unsigned char>(0x0B + v)); };
    const int init = utf("<clinit>"), codeName = utf("Code");
    const int vec[2] = {member("KeyframeAnimations", "degreeVec"), member("KeyframeAnimations", "posVec")}, key = member("Keyframe", "<init>");
    const int target[2] = {member("AnimationChannel$Targets", "ROTATION"), member("AnimationChannel$Targets", "POSITION")};
    const int way[2] = {member("AnimationChannel$Interpolations", "LINEAR"), member("AnimationChannel$Interpolations", "CATMULLROM")};
    const int body = single(8, utf("body"));
    real(1.5f), op(0xB8, member("AnimationDefinition$Builder", "withLength")), op(0xB6, member("AnimationDefinition$Builder", "looping"));
    for (int i = 0; i < 2; ++i) {
        op(0x13, body), op(0xB2, target[i]);
        code.push_back(0x59), code.push_back(0x03);  // dup, iconst_0
        if (i == 0) real(0.52f), small(0), real(-22.5f), small(1);
        else small(0), small(0), small(2), small(0);
        op(0xB8, vec[i]), op(0xB2, way[i]), op(0xB7, key), code.push_back(0x53);
        op(0xB6, member("AnimationDefinition$Builder", "addAnimation"));
    }
    if (stray) code.push_back(0x60);  // iadd: nothing the game's have
    op(0xB6, member("AnimationDefinition$Builder", "build")), op(0xB3, member("definitions/WardenAnimation", "WARDEN_DIG")), code.push_back(0xB1);
    std::vector<unsigned char> out;
    put(out, 0xCAFEBABE, 4), put(out, 65, 4), put(out, static_cast<std::uint32_t>(count), 2), out.insert(out.end(), pool.begin(), pool.end());
    put(out, 0, 6), put(out, 0, 2), put(out, 0, 2), put(out, 1, 2);  // no interfaces or fields, one method
    put(out, 8, 2), put(out, static_cast<std::uint32_t>(init), 2), put(out, 0, 2), put(out, 1, 2), put(out, static_cast<std::uint32_t>(codeName), 2);
    put(out, static_cast<std::uint32_t>(code.size() + 12), 4), put(out, 8, 2), put(out, 0, 2), put(out, static_cast<std::uint32_t>(code.size()), 4), out.insert(out.end(), code.begin(), code.end());
    put(out, 0, 4), put(out, 0, 2);
    return out;
}

void test_animations() {
    std::string error;
    const auto text = falcon::readAnimationClass(animationClass(false), "WardenAnimation", error);
    CHECK(text == "@WardenAnimation.WARDEN_DIG 1.5 1\nbody R 0.52 0 -22.5 1 l\nbody P 0 0 2 0 c\n");
    CHECK(!falcon::readAnimationClass(animationClass(true), "WardenAnimation", error) && error == "WardenAnimation: an unexpected instruction");
    const std::vector<unsigned char> whole = animationClass(false);
    for (std::size_t n = 0; n + 8 < whole.size(); ++n) CHECK(!falcon::readAnimationClass({whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(n)}, "x", error));  // cut off anywhere: refused

    // the game reads it back; the others are missing, which it says
    const fs::path dir = freshFolder("animations");
    writeFileAtomic(dir / "keyframe-animations.txt", "@Unknown.ONE 1 0\nhead R 0 1 1 1 l\n" + text.value_or(""));
    CHECK(!falcon::loadKeyframeAnimations(dir) && falcon::kWardenEmerge.channels.empty() && falcon::kWardenDig.looping && falcon::kWardenDig.length == 1.5f && falcon::kWardenDig.channels.size() == 2);
    const auto& channels = falcon::kWardenDig.channels;
    CHECK(channels.size() == 2 && channels[0].part == "body" && channels[0].target == 'R' && channels[0].keys.size() == 1 && channels[0].keys[0].time == 0.52f && channels[0].keys[0].y == -22.5f && !channels[0].keys[0].catmullRom);
    CHECK(channels.size() == 2 && channels[1].target == 'P' && channels[1].keys.size() == 1 && channels[1].keys[0].y == 2.0f && channels[1].keys[0].catmullRom);
}

void test_package() {
    const fs::path dir = freshFolder("package");
    const std::atomic<bool> cancel{false}, stopped{true};
    const auto bytes = [](const std::string& s) { return std::vector<unsigned char>(s.begin(), s.end()); };
    writeFileAtomic(dir / "from.ogg", std::string(3000, 'o'));
    const std::vector<PackageFile> files = {{"falcon/a.json", bytes(std::string(9000, 'a')), {}, false}, {"falcon/s.ogg", {}, dir / "from.ogg", false}, {"falcon/game/options.txt", bytes("ours"), {}, true}, {"empty", {}, {}, false}};
    CHECK(writeZip(files, dir / "out.zip", nullptr, cancel).ok() && fs::file_size(dir / "out.zip") < 5000 && !fs::exists(dir / "out.zip.part"));
    const auto zip = falcon::ZipArchive::open(dir / "out.zip");
    CHECK(zip && zip->entryCount() == 4 && zip->readText("falcon/a.json") == std::string(9000, 'a') && zip->readText("falcon/s.ogg") == std::string(3000, 'o') && zip->readText("empty") == "");
    CHECK(writeZip(files, dir / "no.zip", nullptr, stopped).error.code == "cancelled" && !fs::exists(dir / "no.zip") && !fs::exists(dir / "no.zip.part"));

    // onto a card with a world on it: the player's own things stay, and what is the same is not written again
    const fs::path card = dir / "card";
    std::string text;
    writeFileAtomic(card / "falcon" / "game" / "options.txt", "theirs");
    writeFileAtomic(card / "falcon" / "game" / "saves" / "w" / "level.dat", "world");
    writeFileAtomic(card / "falcon" / "a.json", "old");
    CHECK(writeFolder(files, card, nullptr, cancel).ok());
    CHECK(readFile(card / "falcon" / "game" / "options.txt", text) && text == "theirs" && readFile(card / "falcon" / "game" / "saves" / "w" / "level.dat", text) && text == "world");
    CHECK(readFile(card / "falcon" / "a.json", text) && text == std::string(9000, 'a') && fs::file_size(card / "falcon" / "s.ogg") == 3000);
    const auto then = fs::file_time_type::clock::now() - std::chrono::hours(5);
    fs::last_write_time(card / "falcon" / "a.json", then);
    CHECK(writeFolder(files, card, nullptr, cancel).ok() && fs::last_write_time(card / "falcon" / "a.json") == then);

    // What is one file now is taken off a card of before, its empty folders too; what the player put beside it stays.
    writeFileAtomic(card / "falcon" / "data" / "x" / "one.json", "1"), writeFileAtomic(card / "falcon" / "data" / "y" / "two.json", "2"), writeFileAtomic(card / "falcon" / "data" / "y" / "mine.txt", "3");
    const std::vector<PackageFile> newer = {{"falcon/data/files.fcb", bytes("all"), {}, false}, {"falcon/data/x/one.json", {}, {}, false, true}, {"falcon/data/y/two.json", {}, {}, false, true}, {"falcon/data/z/none.json", {}, {}, false, true}};
    CHECK(writeFolder(newer, card, nullptr, cancel).ok() && fs::exists(card / "falcon" / "data" / "files.fcb") && !fs::exists(card / "falcon" / "data" / "x"));
    CHECK(!fs::exists(card / "falcon" / "data" / "y" / "two.json") && fs::exists(card / "falcon" / "data" / "y" / "mine.txt") && !fs::exists(card / "falcon" / "data" / "z"));
    CHECK(writeZip(newer, dir / "newer.zip", nullptr, cancel).ok() && falcon::ZipArchive::open(dir / "newer.zip")->entryCount() == 1);
}

void test_cards() {
    const fs::path dir = freshFolder("cards");
    writeFileAtomic(dir / "ours" / "apps" / "falcon_game" / "boot.dol", "x");
    writeFileAtomic(dir / "ours" / "apps" / "falcon_game" / "meta.xml", "<app><version>0.27.0</version></app>");
    fs::create_directories(dir / "homebrew" / "apps"), fs::create_directories(dir / "3ds" / "Nintendo 3DS"), fs::create_directories(dir / "blank");
    const auto at = [&](const char* name, const char* format = "FAT32") { Card c = lookAtFolders(dir / name); c.format = format; return c; };
    const Card ours = at("ours"), homebrew = at("homebrew"), n3ds = at("3ds"), blank = at("blank"), exfat = at("ours", "exFAT");
    CHECK(ours.firecrest && ours.version == "0.27.0" && ours.about(Console::Wii).find("0.27.0") != std::string::npos && homebrew.homebrew && !homebrew.firecrest && n3ds.n3ds && !blank.homebrew);
    CHECK(bestCard({}, Console::Wii) == -1 && bestCard({blank}, Console::Wii) == 0 && bestCard({blank, homebrew, ours}, Console::Wii) == 2 && bestCard({homebrew, blank}, Console::Wii) == 0);
    CHECK(bestCard({blank, blank}, Console::Wii) == -1 && bestCard({ours, ours, blank}, Console::Wii) == -1);           // (two as likely: the player chooses)
    CHECK(bestCard({exfat}, Console::Wii) == -1 && bestCard({n3ds}, Console::Wii) == -1 && bestCard({exfat, blank}, Console::Wii) == 1);  // (one the Wii cannot read, or another console's)
    CHECK(bestCard({ours, n3ds, blank}, Console::N3ds) == 1 && bestCard({ours}, Console::N3ds) == -1 && bestCard({blank}, Console::N3ds) == 0);
    writeFileAtomic(dir / "played" / "3ds" / "Firecrest.3dsx", "x");
    CHECK(bestCard({n3ds, at("played")}, Console::N3ds) == 1);
    CHECK(exfat.about(Console::Wii).find("FAT32") != std::string::npos);
}

// The one file of the 3DS's data, read back the way the console does: by the tables of names.
void test_romfs() {
    const fs::path dir = freshFolder("romfs");
    const std::atomic<bool> cancel{false};
    std::vector<PackageFile> files;
    for (int i = 0; i < 300; ++i) {
        const std::string text(static_cast<std::size_t>(i * 7), static_cast<char>('a' + i % 26));
        files.push_back({(i % 3 == 0 ? "" : i % 3 == 1 ? "data/" : "data/deep/er/") + std::string("f") + std::to_string(i), std::vector<unsigned char>(text.begin(), text.end()), {}, false});
    }
    writeFileAtomic(dir / "from", "from a file"), files.push_back({"data/x", {}, dir / "from", false});
    CHECK(writeRomfs(files, dir / "out.romfs", nullptr, cancel).ok());
    std::string b;
    CHECK(readFile(dir / "out.romfs", b));
    const auto u32 = [&](std::size_t at) { std::uint32_t v = 0; std::memcpy(&v, b.data() + at, 4); return v; };
    const auto find = [&](std::uint32_t parent, const std::string& name, bool folder) -> std::uint32_t {
        std::uint32_t hash = parent ^ 123456789;
        for (const char c : name) hash = (hash >> 5 | hash << 27) ^ static_cast<unsigned char>(c);
        const std::size_t table = folder ? 4 : 20, link = folder ? 16 : 24;
        for (std::uint32_t at = u32(u32(table) + 4 * (hash % (u32(table + 4) / 4))); at != 0xFFFFFFFF; at = u32(u32(table + 8) + at + link)) {
            const std::size_t entry = u32(table + 8) + at;
            std::string there;
            for (std::size_t i = 0; i < u32(entry + link + 4); i += 2) there += b[entry + link + 8 + i];
            if (u32(entry) == parent && there == name) return at;
        }
        return 0xFFFFFFFF;
    };
    int right = 0;
    for (const PackageFile& f : files) {
        std::uint32_t folder = 0;
        std::string name = f.name;
        for (std::size_t slash; (slash = name.find('/')) != std::string::npos; name.erase(0, slash + 1)) folder = find(folder, name.substr(0, slash), true);
        const std::uint32_t at = find(folder, name, false);
        if (at == 0xFFFFFFFF) continue;
        const std::string want = f.from.empty() ? std::string(f.bytes.begin(), f.bytes.end()) : "from a file";
        const std::size_t entry = u32(32 - 4) + at;
        right += u32(entry + 16) == want.size() && b.substr(u32(36) + u32(entry + 8), want.size()) == want;
    }
    CHECK(right == 301);
    // A large file goes onto a card a piece at a time, and not again when it is there.
    writeFileAtomic(dir / "large", std::string(40'000'000, 'l'));
    const std::vector<PackageFile> large = {{"3ds/large", {}, dir / "large", false}};
    CHECK(writeFolder(large, dir / "card", nullptr, cancel).ok() && sha1FileHex(dir / "card" / "3ds" / "large") == sha1FileHex(dir / "large") && !fs::exists(dir / "card" / "3ds" / "large.part"));
    const auto then = fs::file_time_type::clock::now() - std::chrono::hours(5);
    fs::last_write_time(dir / "card" / "3ds" / "large", then);
    CHECK(writeFolder(large, dir / "card", nullptr, cancel).ok() && fs::last_write_time(dir / "card" / "3ds" / "large") == then);
    fs::remove_all(dir);
}

void test_packs() {
    const fs::path dir = freshFolder("packs"), card = dir / "card", made = dir / "made.zip";
    std::atomic<bool> cancel{false};
    const auto file = [](const char* name, const std::string& text) { return PackageFile{name, std::vector<unsigned char>(text.begin(), text.end()), {}, false}; };
    const std::string id = gameVersion().id, api = "https://api.modrinth.com/v2/", cdn = "https://cdn.modrinth.com/data/a/b.zip";
    std::string zip, text;

    FakeHttp http;
    const std::string search = api + "search?" + formEncode({{"query", "a&b"}, {"facets", R"([["project_type:resourcepack"],["versions:)" + id + R"("],["categories:8x-","categories:16x"]])"}, {"index", "relevance"}, {"limit", "20"}, {"offset", "20"}});
    http.on("GET", search, {FakeHttp::reply(200, R"({"total_hits":21,"hits":[{"project_id":"P","title":"T","author":"A","description":"D","downloads":5,"icon_url":"https://elsewhere.net/x.png"},{"title":"no id"}]})")});
    const auto found = searchPacks(http, PackKind::Resource, "a&b", 20);
    CHECK(found.ok() && (*found)["total"] == 21 && (*found)["items"].size() == 1 && (*found)["items"][0]["id"] == "P" && (*found)["items"][0]["icon"] == "");
    http.on("GET", search, {FakeHttp::reply(429, "")});
    CHECK(searchPacks(http, PackKind::Resource, "a&b", 20).error.code == "busy");
    http.on("GET", search, {FakeHttp::unreachable()});
    CHECK(searchPacks(http, PackKind::Resource, "a&b", 20).error.code == "network");

    // A data pack stays a .zip too, for new worlds or in one world; its pictures go along as a resource pack. The newest release is taken, not the beta.
    const std::string meta = R"({"pack":{"description":"","min_format":1,"max_format":9999}})";
    CHECK(writeZip({file("pack.mcmeta", meta), file("data/x/function/a.mcfunction", "say 1"), file("data/x/worldgen/biome/a.json", "{}"), file("data/x/enchantment_provider/a.json", "{}"), file("assets/x.png", "no")}, made, nullptr, cancel).ok() && readFile(made, zip));
    const auto versions = [&](const std::string& name, const std::string& url, const std::string& hash, std::uint64_t size) {
        const auto one = [&](const char* type, const std::string& n) { return json{{"version_type", type}, {"dependencies", json::array({{{"dependency_type", "required"}}})}, {"files", json::array({{{"filename", n}, {"url", url}, {"size", size}, {"primary", true}, {"hashes", {{"sha1", hash}}}}})}}; };
        return FakeHttp::reply(200, json::array({one("beta", "beta.zip"), one("release", name)}).dump());
    };
    const auto address = [&](const char* loader) { return api + "project/P/version?" + formEncode({{"loaders", std::string("[\"") + loader + "\"]"}, {"game_versions", "[\"" + id + "\"]"}, {"include_changelog", "false"}}); };
    const auto fetch = [&](PackKind kind, const char* world = "My World") { return fetchPack(http, kind, "P", card, world, dir / "work", nullptr, cancel); };
    http.on("GET", address("datapack"), {versions("../Pack|1 §.ZIP", cdn, sha1Hex(zip), zip.size())});
    http.on("GET", cdn, {FakeHttp::reply(200, zip)});
    const auto data = fetch(PackKind::Data);
    CHECK(data.ok() && data->needsMore && data->name == "_Pack_1 __.zip" && data->files.size() == 2 && data->note.find("My World") != std::string::npos && data->note.find("enchantment_provider") != std::string::npos);
    CHECK(fetch(PackKind::Data, "..").error.code == "world" && fetch(PackKind::Data, "a/b").error.code == "world");
    fs::create_directories(card / "falcon" / "game" / "saves" / "My World");
    CHECK(worldsOnCard(card).empty() && writeFileAtomic(card / "falcon" / "game" / "saves" / "My World" / "level.dat", "x") && worldsOnCard(card) == std::vector<std::string>{"My World"});
    CHECK(writeFolder(data->files, card, nullptr, cancel).ok() && packsOnCard(card, PackKind::Data, "My World") == std::vector<std::string>{data->name});
    CHECK(sha1FileHex(card / "falcon" / "game" / "saves" / "My World" / "datapacks" / data->name) == sha1Hex(zip) && packsOnCard(card, PackKind::Data, "").empty());
    CHECK(packsOnCard(card, PackKind::Resource, "") == std::vector<std::string>{data->name} && removePack(card, PackKind::Resource, "", data->name));
    const auto fresh = fetch(PackKind::Data, "");  // (for new worlds: nothing of theirs can lose its ground)
    CHECK(fresh.ok() && fresh->note.find("the ground") == std::string::npos && fresh->files[0].name == "falcon/game/datapacks/" + data->name);
    CHECK(!removePack(card, PackKind::Data, "My World", "..") && !removePack(card, PackKind::Data, "My World", "") && removePack(card, PackKind::Data, "My World", data->name));
    CHECK(packsOnCard(card, PackKind::Data, "My World").empty() && fs::exists(card / "falcon" / "game" / "saves" / "My World" / "level.dat"));

    // Its page: only Modrinth's own addresses for pictures, and the file that would be sent.
    http.on("GET", api + "project/P", {FakeHttp::reply(200, R"({"title":"T","slug":"a/b","body":"# Hi","followers":3,"license":{"id":"MIT","name":""},"gallery":[{"url":"https://cdn.modrinth.com/1","raw_url":"http://x/2"},{"url":"https://x/3"}]})")});
    const auto page = packPage(http, PackKind::Data, "P");
    CHECK(page.ok() && (*page)["body"] == "# Hi" && (*page)["license"] == "MIT" && (*page)["web"] == "https://modrinth.com/datapack/a%2Fb" && (*page)["name"] == data->name && (*page)["needsMore"] == true && (*page)["problem"] == "");
    CHECK(page.ok() && (*page)["gallery"].size() == 1 && (*page)["gallery"][0]["large"] == "https://cdn.modrinth.com/1");
    CHECK(packPage(http, PackKind::Data, "none").error.code == "service");

    // One of the player's own, on a New 3DS's card; and what is no pack, or one of the other kind.
    const fs::path other = dir / "3ds card", own = dir / "own.zip";
    fs::create_directories(other / "3ds" / "falcon");
    const auto put = [&](PackKind kind, const std::vector<PackageFile>& files) { return writeZip(files, own, nullptr, cancel).ok() ? packFromFile(kind, own, "Own.zip", other, "") : Result<FetchedPack>::fail("test", ""); };
    const auto mine = put(PackKind::Data, {file("pack.mcmeta", meta), file("26_4/data/x/recipe/a.json", "{}")});
    CHECK(mine.ok() && mine->note.empty() && mine->files.size() == 1 && writeFolder(mine->files, other, nullptr, cancel).ok() && fs::exists(other / "3ds" / "falcon" / "game" / "datapacks" / "Own.zip"));
    CHECK(packsOnCard(other, PackKind::Data, "") == std::vector<std::string>{"Own.zip"});
    CHECK(put(PackKind::Resource, {file("pack.mcmeta", meta), file("data/x/recipe/a.json", "{}")}).error.code == "kind");
    CHECK(put(PackKind::Data, {file("pack.mcmeta", meta), file("assets/x/metadata/a.json", "{}")}).error.code == "kind");
    CHECK(put(PackKind::Data, {file("Own/pack.mcmeta", meta), file("Own/data/x/recipe/a.json", "{}")}).error.code == "unknown");
    CHECK(writeFileAtomic(own, "no zip") && packFromFile(PackKind::Data, own, "Own.zip", other, "").error.code == "unknown");

    // A resource pack stays a .zip.
    http.on("GET", address("minecraft"), {versions("Nice.zip", cdn, sha1Hex(zip), zip.size())});
    const auto look = fetch(PackKind::Resource);
    CHECK(look.ok() && writeFolder(look->files, card, nullptr, cancel).ok() && sha1FileHex(card / "falcon" / "game" / "resourcepacks" / "Nice.zip") == sha1Hex(zip));
    CHECK(packsOnCard(card, PackKind::Resource, "") == std::vector<std::string>{"Nice.zip"} && removePack(card, PackKind::Resource, "", "Nice.zip") && packsOnCard(card, PackKind::Resource, "").empty());
    http.on("GET", address("minecraft"), {versions("Nice.zip", cdn, sha1Hex("other"), 5)});
    CHECK(fetch(PackKind::Resource).error.code == "corrupt");
    http.on("GET", address("minecraft"), {versions("Nice.zip", cdn, sha1Hex(zip), 65ull << 20)});
    CHECK(fetch(PackKind::Resource).error.code == "size");
    http.on("GET", address("minecraft"), {versions("Nice.zip", "https://elsewhere.net/b.zip", sha1Hex(zip), 5)});
    CHECK(fetch(PackKind::Resource).error.code == "service");
    http.on("GET", address("minecraft"), {versions("Nice.jar", cdn, sha1Hex(zip), 5)});
    CHECK(fetch(PackKind::Resource).error.code == "none");

#ifdef _WIN32
    // The program: a pack that is sent before a card was chosen asks for one and goes on; the .zip chosen for the game stays chosen.
    http.on("GET", address("minecraft"), {versions("Nice.zip", cdn, sha1Hex(zip), zip.size())});
    _putenv_s("FALCON_LAUNCHER_HOME", (dir / "home").string().c_str());
    std::optional<fs::path> picked;
    std::string asked;
    App app(http, {}, {nullptr, [&](const std::string& what) { asked += what + " "; return what == "zip" ? dir / "game.zip" : picked; }});
    app.handle(R"({"do":"zip"})"), app.handle(R"({"do":"addPack","id":"P"})"), app.wait();
    CHECK(asked == "zip card " && packsOnCard(card, PackKind::Resource, "").empty());  // (closed without choosing: nothing happens)
    picked = card;
    app.handle(R"({"do":"addPack","id":"P"})"), app.wait();
    const json now = app.state();
    CHECK(packsOnCard(card, PackKind::Resource, "") == std::vector<std::string>{"Nice.zip"} && now["packs"]["resourcepack"]["status"] == "done" && now["packs"]["resourcepack"]["onCard"][0]["id"] == "P");
    CHECK(now["output"]["kind"] == "zip" && now["card"].get<std::string>().ends_with("card"));
    // A .zip of the player's own, chosen and dropped: for new worlds, then into a world.
    CHECK(writeZip({file("pack.mcmeta", meta), file("data/x/recipe/a.json", "{}")}, own, nullptr, cancel).ok());
    picked = own, asked.clear();
    app.handle(R"({"do":"addPackFile","kind":"datapack"})"), app.wait();
    app.handle(R"({"do":"world","kind":"datapack","name":"My World"})"), app.wait();
    app.handle(R"({"do":"addPackFile","kind":"datapack"})", own), app.wait();
    CHECK(asked == "pack " && packsOnCard(card, PackKind::Data, "") == std::vector<std::string>{"own.zip"} && packsOnCard(card, PackKind::Data, "My World") == std::vector<std::string>{"own.zip"});
    app.handle(R"({"do":"world","kind":"datapack","name":"gone"})"), app.wait();
    CHECK(app.state()["world"] == "" && app.state()["packs"]["datapack"]["onCard"].size() == 1 && app.state()["packs"]["datapack"]["text"] == "");
    app.handle(R"({"do":"play"})"), app.wait();  // (Firecrest on this PC needs the player's own Minecraft)
    CHECK(app.state()["play"]["status"] == "error" && !fs::exists(dir / "home" / "play"));
    CHECK(!startProgram(dir / "nothing.exe", {}));
    _putenv_s("FALCON_LAUNCHER_HOME", "");
#endif
}

#ifdef _WIN32
// The Accounts tab: nothing without an application id; then an account goes onto the card, and off it.
void test_accounts() {
    const std::string kMicrosoft = "https://login.microsoftonline.com/consumers/oauth2/v2.0/", kGame = "https://api.minecraftservices.com/", kId = "069a79f444e94726a5befca90e38aaf5";
    const fs::path dir = freshFolder("accounts"), card = dir / "card", file = card / "falcon" / "game" / "accounts" / (kId + ".json");
    fs::create_directories(card);
    _putenv_s("FALCON_LAUNCHER_HOME", (dir / "home").string().c_str());
    FakeHttp http;
    const AppHooks hooks{nullptr, [&](const std::string&) { return std::optional(card); }};
    {
        App app(http, {}, hooks);
        app.handle(R"({"do":"addAccount"})"), app.wait();
        CHECK(app.state()["accounts"]["offered"] == false && http.calls().empty());
    }
    _putenv_s("FALCON_MS_CLIENT_ID", "our-id");
    App app(http, {}, hooks);
    app.handle(R"({"do":"addAccount"})"), app.wait();
    CHECK(app.state()["accounts"]["status"] == "error" && http.calls().empty());  // (the game is not on this card)
    fs::create_directories(card / "falcon");
    http.on("POST", kMicrosoft + "devicecode", {FakeHttp::reply(200, R"({"device_code":"dev","user_code":"ABCD1234","verification_uri":"https://www.microsoft.com/link","expires_in":900,"interval":1})")});
    http.on("POST", kMicrosoft + "token", {FakeHttp::reply(400, R"({"error":"authorization_pending"})"), FakeHttp::reply(200, R"({"access_token":"ms","refresh_token":"kept"})")});
    const std::string xbox = R"({"Token":"t","DisplayClaims":{"xui":[{"uhs":"h"}]}})";
    http.on("POST", "https://user.auth.xboxlive.com/user/authenticate", {FakeHttp::reply(200, xbox)});
    http.on("POST", "https://xsts.auth.xboxlive.com/xsts/authorize", {FakeHttp::reply(200, xbox)});
    http.on("POST", kGame + "authentication/login_with_xbox", {FakeHttp::reply(200, R"({"access_token":"day-token","expires_in":86400})")});
    http.on("GET", kGame + "entitlements/mcstore", {FakeHttp::reply(200, R"({"items":[{"name":"game_minecraft"}]})")});
    http.on("GET", kGame + "minecraft/profile", {FakeHttp::reply(200, "{\"id\":\"" + kId + "\",\"name\":\"Steve\"}")});
    app.handle(R"({"do":"addAccount"})"), app.wait();
    json accounts = app.state()["accounts"];
    CHECK(accounts["status"] == "done" && accounts["text"] == "Steve is on the card." && accounts["onCard"].size() == 1 && accounts["onCard"][0]["name"] == "Steve" && accounts["code"] == "");
    CHECK(http.last("POST", kMicrosoft + "token").body.find("client_id=our-id") != std::string::npos);
    std::string text;
    CHECK(readFile(file, text) && text.find("kept") != std::string::npos && text.find("day-token") == std::string::npos);
    CHECK(app.state().dump().find("kept") == std::string::npos);  // (the page never gets it)
    app.handle("{\"do\":\"removeAccount\",\"id\":\"" + kId + "\"}"), app.wait();
    CHECK(app.state()["accounts"]["onCard"].empty() && !fs::exists(file));
    http.on("POST", kMicrosoft + "token", {FakeHttp::reply(400, R"({"error":"authorization_pending"})")});  // given up
    app.handle(R"({"do":"addAccount"})");
    for (int i = 0; i < 500 && app.state()["accounts"]["status"] != "code"; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(app.state()["accounts"]["code"] == "ABCD1234");
    app.handle(R"({"do":"cancel"})"), app.wait();
    CHECK(app.state()["accounts"]["status"] == "idle" && !fs::exists(file));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));  // (its thread sees it and ends)
    _putenv_s("FALCON_MS_CLIENT_ID", "");
    _putenv_s("FALCON_LAUNCHER_HOME", "");
}

void test_channel() {
    const std::string one(1000, '1'), two(70000, '2');
    const std::string packed = number(2, 4, true) + number(one.size(), 4, true) + number(two.size(), 4, true) + one + two;
    const Blob blob{reinterpret_cast<const unsigned char*>(packed.data()), packed.size()};
    const auto wad = channelWad(blob, std::vector<unsigned char>(2560));
    CHECK(wad.ok());
    if (!wad) return;
    // header, certificates, ticket, metadata, contents: each from a multiple of 64
    const auto at = [](std::size_t n) { return (n + 63) / 64 * 64; };
    const std::size_t ticket = 64 + at(2560), metadata = ticket + at(0x2A4), data = metadata + at(0x1E4 + 72);
    CHECK(wad->size() == data + at(1008) + at(70000));
    const std::string all(wad->begin(), wad->end());
    CHECK(sha1Hex(all.substr(ticket + 0x140, 0x2A4 - 0x140)).starts_with("00") && sha1Hex(all.substr(metadata + 0x140, 0x1E4 + 72 - 0x140)).starts_with("00"));
    CHECK(all.substr(metadata + 0x18C, 8) == std::string("\0\1\0\1FLCN", 8) && toHex(&(*wad)[metadata + 0x1E4 + 16], 20) == sha1Hex(one));
    CHECK(toHex(&(*wad)[ticket + 0x1BF], 16) == "b79a5af8ad3ad01641c345678d9febad");  // (as make_wad.py's, which had a console's key)
    CHECK(!channelWad({}, {}).ok());
}

// The SD cards in the PC: the program follows them, and chooses only when it is sure.
void test_cards_followed() {
    const fs::path dir = freshFolder("cards-followed");
    _putenv_s("FALCON_LAUNCHER_HOME", (dir / "home").string().c_str());
    std::mutex mutex;
    std::vector<Card> in;
    const auto card = [](const wchar_t* root, bool homebrew) { Card c; c.root = root, c.format = "FAT32", c.size = 32'000'000'000, c.homebrew = homebrew; return c; };
    const auto put = [&](std::vector<Card> cards) { std::lock_guard<std::mutex> lock(mutex); in = std::move(cards); };
    FakeHttp http;
    {
        App app(http, {}, {nullptr, nullptr, [&] { std::lock_guard<std::mutex> lock(mutex); return in; }});
        const auto becomes = [&](const auto& so) {
            for (int i = 0; i < 1000 && !so(app.state()); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            return so(app.state());
        };
        app.start();
        // (drives this PC does not have: a card that is gone is let go at the next look, which is what the second check sees)
        put({card(L"A:\\", false), card(L"B:\\", false)});
        CHECK(becomes([](const json& s) { return s["cards"].size() == 2 && s["output"]["path"] == "" && s["card"] == ""; }));  // (two as likely: the player's choice)
        app.handle(R"({"do":"useCard","path":"C:\\"})");  // (not one of the list)
        CHECK(app.state()["output"]["path"] == "");
        put({card(L"A:\\", false), card(L"B:\\", true)});
        CHECK(becomes([](const json& s) { return s["output"]["path"] == "B:\\" && s["output"]["kind"] == "folder" && s["card"] == "B:\\"; }));
        put({});
        CHECK(becomes([](const json& s) { return s["cards"].empty() && s["output"]["path"] == "" && s["card"] == ""; }));
    }
    _putenv_s("FALCON_LAUNCHER_HOME", "");
}

// A 3DS made of two sockets: what its Homebrew Launcher and then the game are sent, with a connection that breaks off on the way.
void test_wifi() {
    const fs::path dir = freshFolder("wifi");
    WSADATA winsock;
    WSAStartup(MAKEWORD(2, 2), &winsock);
    const auto listen = [](SOCKET& s) {
        s = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET, a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int size = sizeof a;
        bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a), ::listen(s, 1), getsockname(s, reinterpret_cast<sockaddr*>(&a), &size);
        return ntohs(a.sin_port);
    };
    const auto take = [](SOCKET s, std::size_t n) {
        std::string got(n, 0);
        for (std::size_t at = 0; at < n;) {
            const int r = recv(s, got.data() + at, static_cast<int>(n - at), 0);
            if (r <= 0) return got.substr(0, at);
            at += static_cast<std::size_t>(r);
        }
        return got;
    };
    const auto number = [&](SOCKET s) { std::uint32_t v = 0; const std::string b = take(s, 4); std::memcpy(&v, b.data(), b.size()); return v; };
    const auto answer = [](SOCKET s, std::uint32_t v) { send(s, reinterpret_cast<const char*>(&v), 4, 0); };
    SOCKET launcherSocket, dataSocket;
    N3dsLink link{"127.0.0.1", listen(launcherSocket), listen(dataSocket)};
    std::string program(100'000, 0), data(3'000'000, 0), name, line, arrived;
    for (std::size_t i = 0; i < program.size(); ++i) program[i] = static_cast<char>(i * i >> 5);
    for (std::size_t i = 0; i < data.size(); ++i) data[i] = static_cast<char>(i * 31 >> 7);
    writeFileAtomic(dir / "data", data);
    bool unpacked = false;
    int asked = 0;
    std::thread console([&] {
        const SOCKET s = accept(launcherSocket, nullptr, nullptr);
        name = take(s, number(s));
        const std::uint32_t size = number(s);
        answer(s, 0);
        std::string packed;
        for (std::uint32_t n = 16384; n == 16384;) n = number(s), packed += take(s, n);
        int length = 0;
        char* plain = stbi_zlib_decode_malloc(packed.data(), static_cast<int>(packed.size()), &length);
        unpacked = size == program.size() && plain != nullptr && std::string(plain, static_cast<std::size_t>(length)) == program;
        std::free(plain);
        answer(s, 0), line = take(s, number(s)), closesocket(s);
        for (const std::size_t upTo : {std::size_t{1'000'000}, data.size(), data.size()}) {  // (breaks off, goes on, and is asked once more with all of it there)
            const SOCKET d = accept(dataSocket, nullptr, nullptr);
            std::string hello;
            while (!hello.ends_with("\n")) hello += take(d, 1);
            asked += hello == "FALCONDATA the-id 3000000\n";
            answer(d, static_cast<std::uint32_t>(arrived.size()));
            arrived += take(d, upTo - arrived.size());
            if (arrived.size() == data.size()) answer(d, static_cast<std::uint32_t>(data.size()));
            closesocket(d);
        }
    });
    const std::atomic<bool> cancel{false}, stopped{true};
    const auto sent = sendToLauncher({reinterpret_cast<const unsigned char*>(program.data()), program.size()}, "Firecrest.3dsx", {"take-data"}, link, nullptr, cancel);
    CHECK(sent.ok() && *sent == "127.0.0.1");
    CHECK(sendGameData(dir / "data", "the-id", link, nullptr, cancel, 10).ok() && sendGameData(dir / "data", "the-id", link, nullptr, cancel, 10).ok());
    console.join();
    CHECK(name == "Firecrest.3dsx" && unpacked && line == std::string("sdmc:/3ds/Firecrest.3dsx\0take-data\0", 35) && asked == 3 && arrived == data);
    closesocket(launcherSocket), closesocket(dataSocket);
    CHECK(sendGameData(dir / "data", "the-id", link, nullptr, cancel, 1).error.code == "network" && sendToLauncher({nullptr, 0}, "x", {}, link, nullptr, stopped).error.code == "cancelled");
    CHECK(isAddress("192.168.1.20") && !isAddress("192.168.1") && !isAddress("my 3ds"));

    // The program: the other console has cards of its own, and an address that is none is not tried.
    _putenv_s("FALCON_LAUNCHER_HOME", (dir / "home").string().c_str());
    FakeHttp http;
    AppOptions options;
    {
        App without(http, options, {});
        without.handle(R"({"do":"console","id":"3ds"})");
        CHECK(without.state()["console"] == "wii");  // (a builder without the 3DS's game)
    }
    options.n3dsGame = {reinterpret_cast<const unsigned char*>(program.data()), program.size()};
    App app(http, options, {});
    app.handle(R"({"do":"console","id":"3ds"})"), app.handle(R"({"do":"way","way":"wifi","address":"my 3ds"})"), app.handle(R"({"do":"build"})"), app.wait();
    CHECK(app.state()["console"] == "3ds" && app.state()["way"] == "wifi" && app.state()["build"]["status"] == "error" && app.state()["build"]["text"].get<std::string>().find("address") != std::string::npos);
    _putenv_s("FALCON_LAUNCHER_HOME", "");
    WSACleanup();
}
#endif

}  // namespace

// falcon_launcher_tests --live <card> <resource|data> <words> [world]: by hand only, the first pack Modrinth lists for the words, put on that folder for real.
int live(const fs::path& card, const std::string& kindName, const std::string& words, const std::string& world) {
    const auto http = makeSystemHttpClient("FirecrestBuilder");
    const PackKind kind = kindName == "data" ? PackKind::Data : PackKind::Resource;
    const std::atomic<bool> cancel{false};
    const auto found = searchPacks(*http, kind, words, 0);
    if (!found.ok()) return std::printf("search: %s\n", found.error.code.c_str()), 1;
    if (found.value->at("items").empty()) return std::printf("nothing found\n"), 1;
    const auto& first = found.value->at("items").front();
    const auto pack = fetchPack(*http, kind, first.at("id").get<std::string>(), card, world, card / "work", nullptr, cancel);
    if (!pack.ok()) return std::printf("fetch: %s %s\n", pack.error.code.c_str(), pack.error.message.c_str()), 1;
    const auto put = writeFolder(pack.value->files, card, nullptr, cancel);
    std::printf("%s\n%s\n%s\n", pack.value->name.c_str(), pack.value->note.c_str(), put.ok() ? "on the card" : put.error.code.c_str());
    return put.ok() ? 0 : 1;
}

int main(int argc, char** argv) {
    _putenv_s("FALCON_LAUNCHER_NO_BROWSER", "1");
    if (argc > 4 && std::string(argv[1]) == "--live") return live(argv[2], argv[3], argv[4], argc > 5 ? argv[5] : "");
    if (argc > 1 && std::string(argv[1]) == "--cards") {  // (by hand: the SD cards in this PC, and the one that would be chosen)
        const auto cards = findCards();
        for (const Card& c : cards) std::printf("%s (%s): %s\n", c.name().c_str(), c.format.c_str(), c.about(Console::Wii).c_str());
        return std::printf("chosen: %d\n", bestCard(cards, Console::Wii)), 0;
    }
    std::printf("launcher tests\n");
    test_hash_and_encoding();
    test_safe_paths_and_urls();
    test_menu_pictures();
    test_tables();
    test_game_files();
    test_animations();
    test_package();
    test_cards();
    test_romfs();
    test_packs();
#ifdef _WIN32
    test_accounts();
    test_channel();
    test_cards_followed();
    test_wifi();
#endif
    if (g_failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all launcher tests passed\n");
    return 0;
}
