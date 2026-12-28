#include "falcon/text/language.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace falcon {
namespace {

// Adds the entries of every copy of lang/<code>.json (the game's, then each pack's, a later one
// overriding single keys). Returns false if there was no usable file at all.
bool mergeLanguageFiles(const ResourceManager& resources, const std::string& code,
                        std::unordered_map<std::string, std::string>& entries) {
    const ResourceLocation loc("minecraft", "lang/" + code + ".json");
    bool anyValid = false;
    std::vector<std::string> texts = resources.readAllText(loc);
    for (const auto& pack : resources.packs()) {  // a pack's own namespaces have translations too
        for (const std::string& ns : pack->namespaces()) {
            if (ns == "minecraft") continue;
            if (const auto bytes = pack->read(ResourceLocation(ns, loc.path))) texts.emplace_back(bytes->begin(), bytes->end());
        }
    }
    for (const std::string& text : texts) {
        const nlohmann::json json = nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false);
        if (!json.is_object()) continue;  // a broken file is skipped, the rest still load
        anyValid = true;
        if (entries.empty()) entries.reserve(json.size());
        for (const auto& [key, value] : json.items()) {
            if (value.is_string()) entries.insert_or_assign(key, value.get<std::string>());
        }
    }
    return anyValid;
}

}  // namespace

Language Language::load(const ResourceManager& resources, std::string_view code) {
    // English is always loaded first; another language is laid on top, so any line it lacks stays
    // English (the game does the same).
    Language lang;
    std::unordered_map<std::string, std::string> entries;
    if (!mergeLanguageFiles(resources, "en_us", entries)) {
        throw std::runtime_error("missing or malformed language file minecraft:lang/en_us.json");
    }
    if (code != "en_us" && !code.empty()) {
        if (!mergeLanguageFiles(resources, std::string(code), entries)) {
            throw std::runtime_error("translation file for " + std::string(code) + " was empty or missing");
        }
    }
    std::vector<const std::pair<const std::string, std::string>*> sorted;
    sorted.reserve(entries.size());
    std::size_t bytes = 0;
    for (const auto& e : entries) {
        sorted.push_back(&e);
        bytes += e.first.size() + e.second.size() + 2;
    }
    std::sort(sorted.begin(), sorted.end(), [](const auto* a, const auto* b) { return a->first < b->first; });
    lang.blob_.reserve(bytes);
    lang.index_.reserve(sorted.size());
    for (const auto* e : sorted) {
        lang.index_.push_back(static_cast<std::uint32_t>(lang.blob_.size()));
        lang.blob_.append(e->first).push_back('\0');
        lang.blob_.append(e->second).push_back('\0');
    }
    return lang;
}

std::string Language::get(const std::string& key) const {
    const char* base = blob_.data();
    const auto it = std::lower_bound(index_.begin(), index_.end(), key, [base](std::uint32_t at, const std::string& k) { return std::string_view(base + at) < k; });
    if (it == index_.end() || std::string_view(base + *it) != key) return key;
    const std::size_t value = *it + key.size() + 1;
    return std::string(base + value);
}

std::vector<LanguageInfo> loadLanguageList(const ResourceManager& resources) {
    std::map<std::string, LanguageInfo> byCode;  // sorted by code, like the game's TreeMap
    std::ifstream in(resources.root() / "pack.mcmeta", std::ios::binary);
    if (in) {
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const nlohmann::json json = nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false);
        if (json.is_object() && json.contains("language") && json["language"].is_object()) {
            for (const auto& [code, info] : json["language"].items()) {
                if (!info.is_object()) continue;
                LanguageInfo l;
                l.code = code;
                l.name = info.value("name", code);
                l.region = info.value("region", std::string());
                l.rtl = info.value("bidirectional", false);
                byCode.emplace(code, std::move(l));
            }
        }
    }
    if (byCode.empty()) byCode.emplace("en_us", LanguageInfo{"en_us", "English", "US", false});  // the game's fallback
    std::vector<LanguageInfo> list;
    list.reserve(byCode.size());
    for (auto& entry : byCode) list.push_back(std::move(entry.second));
    return list;
}

}  // namespace falcon
