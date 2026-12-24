#pragma once

#include "falcon/assets/resource_manager.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace falcon {

// Translation table built from ns:lang/<code>.json.
class Language {
public:
    // Loads English first and then `code` on top of it (so a missing line stays English); packs'
    // language files are merged in too. Throws std::runtime_error if English, or the requested
    // language, has no usable file.
    static Language load(const ResourceManager& resources, std::string_view code);

    // Returns the translation, or the key itself when it is missing (like the game does).
    [[nodiscard]] std::string get(const std::string& key) const;
    [[nodiscard]] std::size_t size() const { return index_.size(); }

private:
    // Packed (a map of ~8500 strings was ~1.6 MB of the Wii's heap): "key\0value\0" pairs in one buffer, and where each starts, by key.
    std::string blob_;
    std::vector<std::uint32_t> index_;
};

// One language the game ships, from the `language` section of the assets' pack.mcmeta.
struct LanguageInfo {
    std::string code;    // "de_de"
    std::string name;    // "Deutsch"
    std::string region;  // "Deutschland"
    bool rtl = false;    // written right to left

    // "Deutsch (Deutschland)": how the list shows it.
    [[nodiscard]] std::string display() const { return name + " (" + region + ")"; }
};

// All the languages, ordered by code (not by name), like the game's language manager; only
// English if the assets carry no language list.
[[nodiscard]] std::vector<LanguageInfo> loadLanguageList(const ResourceManager& resources);

}  // namespace falcon
