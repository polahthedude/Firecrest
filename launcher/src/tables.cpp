#include "tables.hpp"

#include "sha1.hpp"
#include "util.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <thread>

namespace launcher {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

// The version's list of libraries, and Mojang's Java for Windows (java-runtime-epsilon 25.0.5.1): named by their hashes, so they do not change.
constexpr const char* kVersionSha1 = "2e78ccd27d8b41f8450ba452a9d47689ee544578";
constexpr const char* kVersionUrl = "https://piston-meta.mojang.com/v1/packages/2e78ccd27d8b41f8450ba452a9d47689ee544578/26.4.1.json";
constexpr const char* kJavaSha1 = "d441e0e6d05f3cb87d3c522fa257734ea3c4260c";
constexpr const char* kJavaUrl = "https://piston-meta.mojang.com/v1/packages/d441e0e6d05f3cb87d3c522fa257734ea3c4260c/manifest.json";
#ifdef _WIN32
constexpr const char* kJavaProgram = "bin/java.exe";
#else
constexpr const char* kJavaProgram = "bin/java";
#endif

json parseJson(const std::string& text) { return json::parse(text, nullptr, /*allow_exceptions=*/false); }

fs::path folderOf(const char* variable) {
#ifdef _WIN32
    const wchar_t* value = _wgetenv(widen(variable).c_str());
#else
    const char* value = std::getenv(variable);
#endif
    return value != nullptr ? fs::path(value) : fs::path();
}

// What a launcher keeps beside the game: its folder is one of those above the .jar.
std::vector<fs::path> above(const fs::path& jar) {
    std::vector<fs::path> all;
    fs::path up = jar.parent_path();
    for (int i = 0; i < 8 && up.has_relative_path(); ++i, up = up.parent_path()) all.push_back(up);
    return all;
}

fs::path findJava(const fs::path& jar) {
    std::vector<fs::path> places;
    for (const fs::path& up : above(jar)) {
        for (const char* name : {"java", "runtime", "java_versions"}) places.push_back(up / name);
    }
    const auto add = [&](const char* variable, std::initializer_list<const char*> under) {
        if (const fs::path root = folderOf(variable); !root.empty()) {
            for (const char* u : under) places.push_back(root / u);
        }
    };
    add("APPDATA", {".minecraft/runtime", "PrismLauncher/java", "ModrinthApp/meta/java_versions", "PandoraLauncher/runtime"});
    add("LOCALAPPDATA", {"Packages/Microsoft.4297127D64EC6_8wekyb3d8bbwe/LocalCache/Local/runtime"});  // (the Minecraft Launcher from the Store)
    add("USERPROFILE", {"curseforge/minecraft/Install/runtime"});
    add("ProgramFiles(x86)", {"Minecraft Launcher/runtime"});
    add("ProgramFiles", {"Java", "Eclipse Adoptium", "Microsoft", "Zulu"});
    if (const fs::path home = folderOf("JAVA_HOME"); !home.empty()) places.push_back(home);
    for (const fs::path& p : places) {
        if (const fs::path java = javaIn(p); !java.empty()) return java;
    }
    return {};
}

struct Download {
    std::string url, sha1;
    fs::path to;
};

// Several at a time; what is there and whole already is left.
Result<bool> fetchAll(HttpClient& http, const std::vector<Download>& all, const std::string& label, const ProgressFn& progress, const std::atomic<bool>& cancel) {
    using R = Result<bool>;
    std::atomic<std::size_t> next{0};
    std::size_t finished = 0;
    std::mutex mutex;
    Error problem;
    const auto work = [&] {
        for (std::size_t i; (i = next.fetch_add(1)) < all.size() && !cancel.load();) {
            const Download& d = all[i];
            HttpResponse r;
            bool whole = sha1FileHex(d.to) == d.sha1;
            for (int attempt = 0; !whole && attempt < 3 && !cancel.load(); ++attempt) {
                if (attempt > 0) std::this_thread::sleep_for(std::chrono::milliseconds(400 * attempt));
                r = http.download(d.url, d.to, nullptr, &cancel);
                whole = r.ok() && sha1FileHex(d.to) == d.sha1;
            }
            std::lock_guard<std::mutex> lock(mutex);
            if (!whole) {
                if (problem.code.empty()) problem = {r.status == 0 ? "network" : "service", label + " did not work: " + (r.error.empty() ? "status " + std::to_string(r.status) : r.error) + "."};
                next = all.size();  // (the others stop too)
                return;
            }
            if (progress) progress({label, ++finished, all.size()});
        }
    };
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) threads.emplace_back(work);
    for (std::thread& t : threads) t.join();
    if (cancel.load()) return R::fail("cancelled", "Cancelled.");
    if (!problem.code.empty()) return R::fail(problem);
    return R::success(true);
}

// A small file of Mojang's, checked.
Result<std::string> fetchText(HttpClient& http, const char* url, const char* sha1) {
    const HttpResponse r = http.get(url);
    if (!r.ok()) return Result<std::string>::fail(r.status == 0 ? "network" : "service", "Mojang's list of the game's libraries could not be downloaded. Is this PC online?");
    if (sha1Hex(r.body) != sha1) return Result<std::string>::fail("corrupt", "A downloaded list did not match its checksum. Try again.");
    return Result<std::string>::success(r.body);
}

Result<fs::path> downloadJava(HttpClient& http, const fs::path& to, const ProgressFn& progress, const std::atomic<bool>& cancel) {
    using R = Result<fs::path>;
#ifdef _WIN32
    const auto text = fetchText(http, kJavaUrl, kJavaSha1);
    if (!text) return R::fail(text.error);
    const json list = parseJson(*text);
    std::vector<Download> files;
    if (list.is_object() && list.contains("files") && list["files"].is_object()) {
        for (const auto& [name, f] : list["files"].items()) {
            if (f.value("type", "") != "file" || !GameFiles::isSafeRelativePath(name)) continue;
            const json raw = f.value("downloads", json::object()).value("raw", json::object());
            files.push_back({raw.value("url", ""), raw.value("sha1", ""), to / widen(name)});
        }
    }
    if (const auto done = fetchAll(http, files, "Getting Java from Mojang", progress, cancel); !done) return R::fail(done.error);
    const fs::path java = javaIn(to);
    if (java.empty()) return R::fail("java", "Mojang's Java was not what was expected.");
    return R::success(java);
#else
    (void)http, (void)to, (void)progress, (void)cancel;
    return R::fail("java", "Java 25 was not found (JAVA_HOME).");
#endif
}

Result<bool> make(HttpClient& http, const fs::path& work, Blob source, const fs::path& jar, const fs::path& into, const ProgressFn& progress, const std::atomic<bool>& cancel) {
    using R = Result<bool>;
    std::error_code ec;
    // ---- the libraries, in one folder of ours: from the launcher's, else from Mojang ----
    std::string text;
    if (!readFile(fs::path(jar).replace_extension(".json"), text) || sha1Hex(text) != kVersionSha1) {
        const auto got = fetchText(http, kVersionUrl, kVersionSha1);
        if (!got) return R::fail(got.error);
        text = *got;
    }
    const std::vector<Library> libraries = parseLibraries(text);
    if (libraries.empty()) return R::fail("bad_response", "The game's list of libraries was not understood.");
    const fs::path beside = work / "libraries";
    fs::create_directories(beside, ec);
    std::vector<Download> wanted;
    for (const Library& l : libraries) {
        const fs::path to = beside / fs::path(widen(l.path)).filename();
        for (const fs::path& up : above(jar)) {
            const fs::path from = up / "libraries" / widen(l.path);
            if (sha1FileHex(from) != l.sha1) continue;
            fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
            break;
        }
        wanted.push_back({l.url, l.sha1, to});
    }
    if (const auto done = fetchAll(http, wanted, "Getting the game's libraries", progress, cancel); !done) return done;
    if (!writeFileAtomic(work / "GameTables.java", std::string_view(reinterpret_cast<const char*>(source.data), source.size)) ||
        (fs::copy_file(jar, work / "client.jar", fs::copy_options::overwrite_existing, ec), ec)) {
        return R::fail("disk", "Cannot write to " + narrow(work.wstring()) + " (is the disk full?).");
    }

    // ---- run it: with the launcher's Java, and should that not work, with Mojang's ----
    // (Plain relative names: java.exe cannot take every letter a player's folder may have.)
    const fs::path out = work / "out", log = work / "tables.log";
    fs::path java = folderOf("FALCON_LAUNCHER_FETCH_JAVA").empty() ? findJava(jar) : fs::path();  // (the switch: to test the other way)
    for (bool own = java.empty();; own = true) {
        if (own) {
            const auto got = downloadJava(http, work / "java", progress, cancel);
            if (!got) return R::fail(got.error);
            java = *got;
        }
        if (progress) progress({"Reading the game's blocks, items and mobs", 0, 0});
        logLine("making the tables with " + narrow(java.wstring()));
        fs::remove_all(out, ec);
        fs::create_directories(out, ec);
#ifdef _WIN32
        const char* classes = "client.jar;libraries/*";
#else
        const char* classes = "client.jar:libraries/*";
#endif
        const int code = runHidden(java, {"-Xmx1G", "-Djava.awt.headless=true", "-cp", classes, "GameTables.java", "out"}, work, log, cancel);
        if (cancel.load()) return R::fail("cancelled", "Cancelled.");
        if (code == 0) break;
        std::string said;
        (void)readFile(log, said);
        logLine("the tables were not made (" + std::to_string(code) + "): " + said.substr(said.size() > 3000 ? said.size() - 3000 : 0));
        if (own) return R::fail("tables", "Minecraft's facts about its blocks and items could not be read. The log is in " + narrow((dataRoot() / "logs").wstring()) + ".");
    }
    fs::copy(out, into, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec) return R::fail("disk", "Cannot write to " + narrow(into.wstring()) + " (is the disk full?).");
    fs::remove_all(work, ec);
    return R::success(true);
}

}  // namespace

std::vector<Library> parseLibraries(const std::string& text) {
    std::vector<Library> all;
    const json j = parseJson(text);
    if (!j.is_object() || !j.contains("libraries") || !j["libraries"].is_array()) return all;
    for (const json& l : j["libraries"]) {
        if (!l.is_object() || l.contains("rules") || !l.contains("downloads")) continue;  // (a rule: one system's native code, which the tables do not need)
        const json file = l["downloads"].value("artifact", json::object());
        Library one{file.value("path", ""), file.value("sha1", ""), file.value("url", "")};
        if (GameFiles::isSafeRelativePath(one.path) && one.sha1.size() == 40) all.push_back(std::move(one));
    }
    return all;
}

fs::path javaIn(const fs::path& folder) {
    const auto good = [](const fs::path& home) {
        std::string release;
        std::error_code ec;
        return readFile(home / "release", release) && release.find("JAVA_VERSION=\"25") != std::string::npos && release.find("jdk.compiler") != std::string::npos && fs::is_regular_file(home / kJavaProgram, ec);
    };
    if (good(folder)) return folder / kJavaProgram;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code asked;
        if (!it->is_directory(asked)) continue;
        if (good(it->path())) return it->path() / kJavaProgram;
        if (it.depth() >= 2) it.disable_recursion_pending();
    }
    return {};
}

TableMaker tableMaker(HttpClient& http, fs::path work, Blob source) {
    return {sha1Hex({reinterpret_cast<const char*>(source.data), source.size}),
            [&http, work = std::move(work), source](const fs::path& jar, const fs::path& into, const ProgressFn& progress, const std::atomic<bool>& cancel) { return make(http, work, source, jar, into, progress, cancel); }};
}

}  // namespace launcher
