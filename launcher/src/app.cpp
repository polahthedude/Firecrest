#include "app.hpp"

#include "legacy4j.hpp"
#include "package.hpp"
#include "packs.hpp"
#include "tables.hpp"
#include "util.hpp"
#include "wii.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <vector>

namespace launcher {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

fs::path workFolder() { return dataRoot() / "builder"; }
fs::path settingsFile() { return dataRoot() / "builder.json"; }
fs::path packsKnownFile() { return workFolder() / "packs" / "known.json"; }
std::string textOf(const fs::path& p) { return narrow(p.wstring()); }
fs::path pathOf(const json& j, const char* key) { return j.is_object() && j.contains(key) && j[key].is_string() ? fs::path(widen(j[key].get<std::string>())) : fs::path(); }

std::vector<fs::path> removableDrives() {
    std::vector<fs::path> drives;
    const DWORD mask = GetLogicalDrives();
    for (int i = 2; i < 26; ++i) {
        const std::wstring root = {static_cast<wchar_t>(L'A' + i), L':', L'\\'};
        if ((mask >> i & 1) != 0 && GetDriveTypeW(root.c_str()) == DRIVE_REMOVABLE) drives.emplace_back(root);
    }
    return drives;
}

PackKind kindOf(const std::string& kind) { return kind == "datapack" ? PackKind::Data : PackKind::Resource; }
fs::path cardOf(const json& state) { return pathOf(state, "card"); }

// For work that reports every few KB: the page needs to hear of it ten times a second at most.
ProgressFn sparing(ProgressFn say) {
    return [say = std::move(say), said = ULONGLONG{0}](const Progress& p) mutable {
        const ULONGLONG now = GetTickCount64();
        if (now - said >= 100 || p.done == p.total) said = now, say(p);
    };
}

// BootMii's keys.bin, for the channel: on the card that is built onto, or another one in this PC.
std::optional<WiiKey> findKey(const fs::path& card) {
    std::vector<fs::path> places = removableDrives();
    if (!card.empty()) places.insert(places.begin(), card);
    std::error_code ec;
    for (const fs::path& place : places) {
        if (!fs::is_regular_file(place / "keys.bin", ec)) continue;
        if (const auto key = commonKeyFrom(place / "keys.bin")) return *key;
    }
    return std::nullopt;
}

}  // namespace

App::App(HttpClient& http, AppOptions options, AppHooks hooks) : http_(http), options_(std::move(options)), hooks_(std::move(hooks)) {
    state_ = {{"version", FALCON_LAUNCHER_VERSION},
              // The consoles there are; a new port goes here, and in build() with what its package needs.
              {"consoles", json::array({{{"id", "wii"}, {"name", "Wii"}, {"ready", true}}, {{"id", "3ds"}, {"name", "Nintendo 3DS"}, {"ready", false}}})},
              {"console", "wii"},
              {"busy", false},
              {"minecraftVersion", gameVersion().id},
              {"minecraft", {{"status", "working"}, {"text", ""}, {"error", ""}}},  // working, found, missing
              {"legacy4j", {{"path", ""}, {"status", "none"}, {"text", ""}}},       // none, ok, error
              {"output", {{"kind", "zip"}, {"path", ""}}},                          // zip, folder
              {"build", {{"status", "idle"}, {"text", ""}, {"done", 0}, {"total", 0}, {"channel", false}}},  // idle, working, done, error
              {"play", {{"status", "idle"}, {"text", ""}, {"done", 0}, {"total", 0}}},  // idle, working, started, error
              {"note", ""}};
    for (const char* kind : {"resourcepack", "datapack"}) {
        state_["packs"][kind] = {{"query", ""}, {"total", -1}, {"items", json::array()}, {"onCard", json::array()},  // (total -1: not asked yet)
                                 {"status", "idle"}, {"text", ""}, {"done", 0}, {"total_bytes", 0}};                 // idle, working, done, error
    }
    // (offered: Firecrest has an application at Microsoft to sign in with. status: idle, working, code, done, error)
    state_["accounts"] = {{"offered", falcon::net::signInOffered()}, {"onCard", json::array()}, {"status", "idle"}, {"text", ""}, {"code", ""}, {"url", ""}};
    state_["pack"] = {{"id", ""}, {"status", "idle"}, {"text", ""}};  // the pack whose page is open: working, ready, error
    state_["card"] = "";  // where packs go: the card the game is built onto, unless that is a .zip
    state_["worlds"] = json::array(), state_["world"] = "";  // (the world a data pack goes into; empty: the list for new worlds)
}

App::~App() {
    cancel_ = true;
    if (worker_.joinable()) worker_.join();
}

json App::state() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_;
}

void App::set(const std::function<void(json&)>& change) {
    std::string text;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        change(state_);
        text = state_.dump(-1, ' ', false, json::error_handler_t::replace);
    }
    if (hooks_.emit) hooks_.emit(text);
}

bool App::begin(std::function<void()> work) {
    if (busy_.exchange(true)) return false;
    if (worker_.joinable()) worker_.join();
    cancel_ = false;
    set([](json& s) { s["busy"] = true, s["note"] = ""; });
    worker_ = std::thread([this, work = std::move(work)] {
        try {
            work();
        } catch (const std::exception& e) {  // (out of memory, a file system error of a drive taken out)
            logLine(std::string("the work stopped: ") + e.what());
            set([&](json& s) {
                s["note"] = std::string("Something went wrong: ") + e.what();
                if (s["play"]["status"] == "working") s["play"]["status"] = "error", s["play"]["text"] = s["note"];
                if (s["build"]["status"] == "working") s["build"]["status"] = "error", s["build"]["text"] = s["note"];
                if (s["accounts"]["status"] == "working" || s["accounts"]["status"] == "code") s["accounts"]["status"] = "error", s["accounts"]["text"] = s["note"];
                for (json& packs : s["packs"]) {
                    if (packs["status"] == "working") packs["status"] = "error", packs["text"] = s["note"];
                }
            });
        }
        busy_ = false;
        set([](json& s) { s["busy"] = false; });
    });
    return true;
}

void App::wait() {
    if (worker_.joinable()) worker_.join();
}

void App::save() const {
    const json s = state();
    writeFileAtomic(settingsFile(), json{{"jar", instance_ && instance_->launcher.empty() ? textOf(instance_->jar) : ""}, {"legacy4j", s["legacy4j"]["path"]}, {"output", s["output"]}, {"card", s["card"]}}.dump(2, ' ', false, json::error_handler_t::replace));
}

void App::start() {
    begin([this] {
        std::string text;
        const json last = readFile(settingsFile(), text) ? json::parse(text, nullptr, false) : json();
        std::error_code ec;
        if (const json known = readFile(packsKnownFile(), text) ? json::parse(text, nullptr, false) : json(); known.is_object()) {
            for (const auto& [id, pack] : known.items()) {
                if (pack.is_object() && pack.contains("id") && pack.contains("name")) packsKnown_[id] = pack;
            }
        }
        if (const fs::path card = pathOf(last, "card"); !card.empty() && fs::exists(card, ec)) set([&](json& s) { s["card"] = textOf(card); });
        if (last.is_object() && last.contains("output") && last["output"].is_object()) {
            const fs::path to = pathOf(last["output"], "path");
            const bool folder = last["output"].value("kind", "") == "folder";
            if (!to.empty() && fs::exists(folder ? to : to.parent_path(), ec)) {
                set([&](json& s) {
                    s["output"] = {{"kind", folder ? "folder" : "zip"}, {"path", textOf(to)}};
                    if (folder && s["card"] == "") s["card"] = textOf(to);
                });
            }
        }
        if (const fs::path mod = pathOf(last, "legacy4j"); !mod.empty() && fs::exists(mod, ec)) useLegacy4J(mod);
        if (const fs::path jar = pathOf(last, "jar"); !jar.empty() && fs::exists(jar, ec)) useJar(jar);
        if (!instance_) findMinecraft();
    });
}

bool App::buildNow(const Choices& c) {
    keys_ = c.keys;
    if (c.jar.empty()) findMinecraft();
    else useJar(c.jar);
    if (!c.legacy4j.empty()) useLegacy4J(c.legacy4j);
    set([&](json& s) { s["output"] = {{"kind", lowerCase(textOf(c.output.extension())) == ".zip" ? "zip" : "folder"}, {"path", textOf(c.output)}}; });
    build();
    return state()["build"]["status"] == "done";
}

void App::handle(const std::string& message, const fs::path& dropped) {
    const json m = json::parse(message, nullptr, false);
    if (!m.is_object() || !m.contains("do") || !m["do"].is_string()) return;
    const std::string what = m["do"];
    if (what == "ready") return set([](json&) {});  // (the page is up: it is sent the state)
    if (what == "cancel") {
        cancel_ = true;
        return;
    }
    if (busy_.load()) return;
    const auto pick = [&](const char* kind) { return hooks_.pick ? hooks_.pick(kind) : std::nullopt; };
    if (what == "legacy4j") {
        if (const auto path = dropped.empty() ? pick("legacy4j") : std::optional(dropped)) begin([this, path] { useLegacy4J(*path), save(); });
    } else if (what == "legacy4jClear") {
        set([](json& s) { s["legacy4j"] = {{"path", ""}, {"status", "none"}, {"text", ""}}; });
        save();
    } else if (what == "jar") {
        if (const auto path = pick("jar")) begin([this, path] { useJar(*path), save(); });
    } else if (what == "find") {
        begin([this] { findMinecraft(); });
    } else if (what == "zip" || what == "folder") {
        const auto path = pick(what.c_str());
        if (!path) return;
        set([&](json& s) { s["output"] = {{"kind", what}, {"path", textOf(*path)}}, s["build"]["status"] = "idle"; });
        save();
        if (what == "folder") useCard(*path);
    } else if (what == "card") {
        if (const auto path = pick("card")) useCard(*path);
    } else if (what == "packs" || what == "search" || what == "pack" || what == "addPack" || what == "addPackFile" || what == "removePack" || what == "world") {
        const auto text = [&](const char* key) { return m.contains(key) && m[key].is_string() ? m[key].get<std::string>() : std::string(); };
        const std::string kind = text("kind") == "datapack" ? "datapack" : "resourcepack", id = text("id"), name = text("name"), query = text("query");
        const bool more = m.contains("more") && m["more"] == true;
        const std::optional<fs::path> file = what != "addPackFile" ? fs::path() : dropped.empty() ? pick("pack") : std::optional(dropped);
        if (!file) return;
        if ((what == "addPack" || what == "addPackFile") && cardOf(state()).empty()) {  // (asked for when it is needed, and then the pack goes on)
            const auto path = pick("card");
            if (!path) return;
            useCard(*path), wait();
        }
        begin([=, this] {
            if (what == "pack") return showPack(kind, id);
            if (what == "world") set([&](json& s) { s["world"] = name, s["packs"][kind]["status"] = "idle", s["packs"][kind]["text"] = ""; });
            if (what == "addPack" || what == "addPackFile") addPack(kind, id, *file);
            if (what == "removePack") removePack(kind, name);
            lookAtCard(kind);
            const json packs = state()["packs"][kind];
            if (what == "search") searchPacks(kind, more ? packs["query"].get<std::string>() : query, more ? static_cast<int>(packs["items"].size()) : 0);
            else if (what == "packs" && packs["total"] == -1) searchPacks(kind, "", 0);
        });
    } else if (what == "accounts" || what == "addAccount" || what == "removeAccount") {
        if (!falcon::net::signInOffered()) return;
        const std::string id = m.contains("id") && m["id"].is_string() ? m["id"].get<std::string>() : std::string();
        if (what == "addAccount" && cardOf(state()).empty()) {  // (asked for when it is needed)
            const auto path = pick("card");
            if (!path) return;
            useCard(*path), wait();
        }
        begin([=, this] {
            if (what == "addAccount") return addAccount();
            const auto accounts = accountsOnCard();
            if (what != "removeAccount" || !accounts) return;
            accounts->remove(id);
            const auto left = accountsOnCard()->list();
            const bool gone = std::none_of(left.begin(), left.end(), [&](const auto& who) { return who.uuid == id; });
            set([&](json& s) { s["accounts"]["status"] = gone ? "done" : "error", s["accounts"]["text"] = gone ? "The account was removed from the card." : "It could not be removed. Is the card locked?"; });
        });
    } else if (what == "play") {
        begin([this] { play(); });
    } else if (what == "build") {
        begin([this] { build(); });
    } else if (what == "open") {
        const fs::path path = pathOf(state()["output"], "path");
        if (!path.empty()) openFolder(state()["output"]["kind"] == "zip" ? path.parent_path() : path);
    }
}

void App::useLegacy4J(const fs::path& path) {
    const auto mod = readLegacy4J(path);
    set([&](json& s) {
        s["legacy4j"] = {{"path", textOf(path)}, {"status", mod ? "ok" : "error"},
                         {"text", mod ? std::to_string(mod->pictures.size()) + " menu pictures and " + std::to_string(mod->sounds.size()) + " menu sounds found" : mod.error.message}};
    });
}

void App::useJar(const fs::path& path) {
    auto found = instanceFromJar(path);
    if (!found) return set([&](json& s) { s["minecraft"] = {{"status", instance_ ? "found" : "missing"}, {"text", s["minecraft"]["text"]}, {"error", found.error.message}}; });
    instance_ = std::move(*found);
    instance_->launcher.clear();  // (chosen, not found: remembered)
    set([&](json& s) { s["minecraft"] = {{"status", "found"}, {"text", textOf(path)}, {"error", ""}}; });
}

// The player's own installed copy, and only that: the builder does not download the game for someone it cannot tell owns it.
void App::findMinecraft() {
    set([](json& s) { s["minecraft"] = {{"status", "working"}, {"text", ""}, {"error", ""}}; });
    instance_ = findInstance();
    logLine(instance_ ? "Minecraft found: " + textOf(instance_->jar) : "Minecraft was not found");
    set([&](json& s) { s["minecraft"] = {{"status", instance_ ? "found" : "missing"}, {"text", instance_ ? "Found in " + instance_->launcher + "." : ""}, {"error", ""}}; });
}

// What is on the card: it may have been changed, or taken out, since the last look.
void App::lookAtCard(const std::string& kind) {
    const json s = state();
    const fs::path card = cardOf(s);
    const auto worlds = worldsOnCard(card);
    std::string world = s["world"];
    if (std::find(worlds.begin(), worlds.end(), world) == worlds.end()) world.clear();
    json packs = json::array();  // (with what is known of those that were sent from here)
    for (const std::string& name : packsOnCard(card, kindOf(kind), world)) {
        json pack = {{"name", name}, {"title", name}, {"id", ""}};
        for (const auto& [id, known] : packsKnown_) {
            if (id.starts_with(kind) && known["name"] == name) pack = known;
        }
        packs.push_back(std::move(pack));
    }
    set([&](json& j) { j["worlds"] = worlds, j["world"] = world, j["packs"][kind]["onCard"] = packs; });
}

void App::searchPacks(const std::string& kind, const std::string& query, int offset) {
    set([&](json& s) { s["packs"][kind]["status"] = "working", s["packs"][kind]["text"] = "Asking Modrinth", s["packs"][kind]["total_bytes"] = 0; });
    const auto found = launcher::searchPacks(http_, kindOf(kind), query, offset);
    set([&](json& s) {
        json& packs = s["packs"][kind];
        packs["status"] = found ? "idle" : "error", packs["text"] = found.error.message;
        if (!found) return;
        if (offset == 0) packs["items"] = json::array();
        for (const json& item : (*found)["items"]) packs["items"].push_back(item);
        packs["query"] = query, packs["total"] = (*found)["total"];
    });
}

void App::showPack(const std::string& kind, const std::string& id) {
    set([&](json& s) { s["pack"] = {{"id", id}, {"status", "working"}, {"text", ""}}; });
    const auto page = packPage(http_, kindOf(kind), id);
    set([&](json& s) {
        if (page) s["pack"] = *page;
        s["pack"]["status"] = page ? "ready" : "error", s["pack"]["text"] = page.error.message;
    });
}

void App::useCard(const fs::path& card) {
    set([&](json& s) {
        s["card"] = textOf(card);
        if (s["output"]["path"] == "") s["output"] = {{"kind", "folder"}, {"path", textOf(card)}};
    });
    save();
    begin([this] {
        lookAtCard("resourcepack"), lookAtCard("datapack");
        set([](json& s) { s["accounts"]["status"] = "idle", s["accounts"]["text"] = ""; });
        if (falcon::net::signInOffered()) (void)accountsOnCard();
    });
}

void App::addPack(const std::string& kind, const std::string& id, const fs::path& file) {
    const json before = state();
    const fs::path card = cardOf(before);
    const auto end = [&](const char* status, const std::string& text) { set([&](json& s) { s["packs"][kind]["status"] = status, s["packs"][kind]["text"] = text; }); };
    if (card.empty()) return end("error", "Choose your SD card first.");
    const ProgressFn progress = sparing([&](const Progress& p) {
        set([&](json& s) { json& packs = s["packs"][kind]; packs["text"] = p.label, packs["done"] = p.done, packs["total_bytes"] = p.total; });
    });
    set([&](json& s) { json& packs = s["packs"][kind]; packs["status"] = "working", packs["text"] = file.empty() ? "Asking Modrinth" : "Looking at the file", packs["total_bytes"] = 0; });
    const auto pack = file.empty() ? fetchPack(http_, kindOf(kind), id, card, before["world"], workFolder() / "packs", progress, cancel_) : packFromFile(kindOf(kind), file, textOf(file.filename()), card, before["world"]);
    const auto written = pack ? writeFolder(pack->files, card, progress, cancel_) : Result<bool>::fail(pack.error);
    if (!written) {
        logLine("no pack " + (file.empty() ? id : textOf(file)) + ": " + written.error.message);
        return end(written.error.code == "cancelled" ? "idle" : "error", written.error.message);
    }
    logLine("pack " + pack->name + " put on " + textOf(card));
    const std::string more = pack->note.empty() ? "" : " " + pack->note;
    if (!file.empty()) {  // (one of that name from Modrinth is written over: its page is no longer this one's)
        std::erase_if(packsKnown_, [&](const auto& one) { return one.first.starts_with(kind) && one.second["name"] == pack->name; });
        writeFileAtomic(packsKnownFile(), json(packsKnown_).dump(-1, ' ', false, json::error_handler_t::replace));
        return end("done", pack->name + " is on the card." + more);
    }
    json known = {{"id", id}, {"title", pack->name}};
    if (before["pack"]["id"] == id && before["pack"]["status"] == "ready") {
        for (const char* key : {"title", "about", "icon", "downloads"}) known[key] = before["pack"][key];
    }
    for (const json& item : before["packs"][kind]["items"]) {  // (has the author too)
        if (item["id"] == id) known = item;
    }
    known["name"] = pack->name;
    packsKnown_[kind + id] = known;
    writeFileAtomic(packsKnownFile(), json(packsKnown_).dump(-1, ' ', false, json::error_handler_t::replace));
    end("done", known["title"].get<std::string>() + " is on the card." + (pack->needsMore ? " It asks for something else as well, often a mod, so it may change little in Firecrest." : "") + more);
}

void App::removePack(const std::string& kind, const std::string& name) {
    const json s = state();
    const bool gone = launcher::removePack(cardOf(s), kindOf(kind), s["world"], name);
    set([&](json& j) { j["packs"][kind]["status"] = gone ? "done" : "error", j["packs"][kind]["text"] = name + (gone ? " was removed from the card." : " could not be removed (is the card locked, or was it taken out?)."); });
}

std::shared_ptr<falcon::net::Accounts> App::accountsOnCard() {
    const fs::path card = cardOf(state());
    std::error_code ec;
    const bool there = !card.empty() && fs::is_directory(card / "falcon", ec);
    auto accounts = !there ? nullptr : std::make_shared<falcon::net::Accounts>(card / "falcon" / "game" / "accounts", falcon::net::signInClientId(),
        [&http = http_](const std::string& method, const std::string& url, const std::string& bearer, const std::string& body, bool form) {
            HttpHeaders headers = {{"Accept", "application/json"}};
            if (!bearer.empty()) headers.emplace_back("Authorization", "Bearer " + bearer);
            if (!body.empty()) headers.emplace_back("Content-Type", form ? "application/x-www-form-urlencoded" : "application/json");
            const HttpResponse got = http.request(method, url, headers, body);
            falcon::HttpAnswer answer;
            answer.status = got.status, answer.body = got.body, answer.error = got.error;
            return answer;
        });
    json list = json::array();
    if (accounts) {
        for (const auto& who : accounts->list()) list.push_back({{"id", who.uuid}, {"name", who.name}});
    }
    set([&](json& s) { s["accounts"]["onCard"] = list; });
    return accounts;
}

// Microsoft's page opens in the player's browser; here it is watched whether they are done.
void App::addAccount() {
    const auto say = [&](const char* status, const std::string& text, const std::string& code = {}, const std::string& url = {}) {
        set([&](json& s) { json& a = s["accounts"]; a["status"] = status, a["text"] = text, a["code"] = code, a["url"] = url; });
    };
    const auto accounts = accountsOnCard();
    if (!accounts) return say("error", "Firecrest is not on this card yet. Build it onto the card first.");
    say("working", "Asking Microsoft for a code");
    using Phase = falcon::net::Accounts::Phase;
    if (!accounts->begin()) return say("error", "The sign-in could not start.");
    for (Phase shown = Phase::Asking;; std::this_thread::sleep_for(std::chrono::milliseconds(100))) {
        const auto now = accounts->progress();
        if (now.phase == Phase::Failed) return say("error", now.message);
        if (now.phase == Phase::Done) break;  // (before a Cancel that came too late: the account is there)
        if (cancel_.load()) {
            accounts->cancel();
            return say("idle", "");
        }
        if (now.phase == shown) continue;
        shown = now.phase;
        if (shown == Phase::Checking) say("working", "Checking the account");
        if (shown == Phase::Code) say("code", "", now.code, now.url), openInBrowser(now.url);
    }
    const std::string name = accounts->current() ? accounts->current()->name : std::string();
    (void)accountsOnCard();
    say("done", name + " is on the card.");
}

void App::play() {
    const auto say = [&](const char* status, const std::string& text) { set([&](json& s) { s["play"] = {{"status", status}, {"text", text}, {"done", 0}, {"total", 0}}; }); };
    const auto stop = [&](const Error& error) { logLine("not started: " + error.message), say(error.code == "cancelled" ? "idle" : "error", error.message); };
    if (!instance_) return stop({"no_game", "Minecraft " + gameVersion().id + " was not found on this PC."});
    if (options_.pcGame.empty()) return stop({"game", "The PC game is missing from this program."});
    say("working", "Getting the game ready");
    const ProgressFn progress = sparing([&](const Progress& p) { set([&](json& s) { s["play"]["text"] = p.label, s["play"]["done"] = p.done, s["play"]["total"] = p.total; }); });
    GameFiles games(http_, workFolder(), tableMaker(http_, workFolder() / "tables", options_.tables));
    const auto content = games.prepare(&*instance_, progress, cancel_);
    if (!content) return stop(content.error);
    // The game reads its sounds beside its other files. (Copies: a link would let a later unpacking write into the player's own Minecraft.)
    std::vector<PackageFile> sounds;
    for (const auto& [name, from] : content->objects) sounds.push_back({"assets/" + name, {}, from, false});
    if (const auto written = writeFolder(sounds, content->root, progress, cancel_); !written) return stop(written.error);

    const fs::path program = workFolder() / "Firecrest.exe", home = dataRoot() / "play";
    const std::string bytes(reinterpret_cast<const char*>(options_.pcGame.data), options_.pcGame.size);
    std::string there;
    if (!(readFile(program, there) && there == bytes) && !writeFileAtomic(program, bytes)) return stop({"disk", "The game could not be updated. Is it still running?"});
    std::error_code ec;
    fs::create_directories(home, ec);
    if (!startProgram(program, {"--data", content->root, "--assets", content->root / "assets", "--game-dir", home})) return stop({"start", "Firecrest did not start. Its log is in " + textOf(dataRoot() / "logs") + "."});
    logLine("Firecrest started on this PC");
    say("started", "Firecrest has started.");
}

void App::build() {
    const json s = state();
    const fs::path output = pathOf(s["output"], "path"), mod = pathOf(s["legacy4j"], "path");
    const auto stop = [&](const Error& error) {
        logLine("the build stopped: " + error.message);
        set([&](json& j) { j["build"]["status"] = error.code == "cancelled" ? "idle" : "error", j["build"]["text"] = error.message; });
    };
    const ProgressFn progress = [&](const Progress& p) {
        set([&](json& j) { j["build"]["text"] = p.label, j["build"]["done"] = p.done, j["build"]["total"] = p.total; });
    };
    set([&](json& j) { j["build"] = {{"status", "working"}, {"text", "Starting"}, {"done", 0}, {"total", 0}, {"channel", false}}; });
    if (output.empty()) return stop({"output", "Choose where to save it first."});
    if (!instance_) {
        const std::string why = s["minecraft"]["error"];
        return stop({"no_game", why.empty() ? "Minecraft " + gameVersion().id + " was not found on this PC." : why});
    }

    WiiInput input;
    input.game = options_.wiiGame;
    input.channel = options_.wiiChannel;
    if (!keys_.empty()) {
        const auto key = commonKeyFrom(keys_);
        if (!key) return stop(key.error);
        input.key = *key;
    } else {
        input.key = findKey(s["output"]["kind"] == "folder" ? output : fs::path());
    }
    set([&](json& j) { j["build"]["channel"] = input.key.has_value(); });
    if (!mod.empty()) {
        auto found = readLegacy4J(mod);
        if (!found) return stop(found.error);
        input.pictures = std::move(found->pictures);
        input.sounds = std::move(found->sounds);
    }
    GameFiles games(http_, workFolder(), tableMaker(http_, workFolder() / "tables", options_.tables));
    const auto content = games.prepare(&*instance_, progress, cancel_);
    if (!content) return stop(content.error);
    const auto files = wiiPackage(input, *content, workFolder(), http_, progress, cancel_);
    if (!files) return stop(files.error);
    logLine("writing " + std::to_string(files->size()) + " files");
    const auto written = s["output"]["kind"] == "zip" ? writeZip(*files, output, sparing(progress), cancel_) : writeFolder(*files, output, sparing(progress), cancel_);
    if (!written) return stop(written.error);
    logLine("built: " + textOf(output));
    set([](json& j) { j["build"]["status"] = "done", j["build"]["text"] = ""; });
}

}  // namespace launcher
