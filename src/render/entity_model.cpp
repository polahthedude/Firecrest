#include "falcon/render/entity_model.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <fstream>
#include <map>
#include <mutex>
#include <unordered_map>
#include <iterator>
#include <vector>

namespace falcon {

namespace fs = std::filesystem;
using json = nlohmann::json;

EntityPart* EntityPart::find(std::string_view childName) {
    for (EntityPart& c : children) {
        if (c.name == childName) return &c;
    }
    return nullptr;
}

EntityPart* EntityPart::findDeep(std::string_view childName) {
    if (name == childName) return this;
    for (EntityPart& c : children) {
        if (EntityPart* found = c.findDeep(childName)) return found;
    }
    return nullptr;
}

namespace {

EntityPart parsePart(const std::string& name, const json& j) {
    EntityPart part;
    part.name = name;
    if (const auto pose = j.find("pose"); pose != j.end() && pose->is_array() && pose->size() >= 9) {
        for (int i = 0; i < 3; ++i) {
            part.offset[static_cast<std::size_t>(i)] = (*pose)[static_cast<std::size_t>(i)].get<float>();
            part.rotation[static_cast<std::size_t>(i)] = (*pose)[static_cast<std::size_t>(3 + i)].get<float>();
            part.scale[static_cast<std::size_t>(i)] = (*pose)[static_cast<std::size_t>(6 + i)].get<float>();
        }
    }
    const auto polygons = j.find("polygons");
    const auto normals = j.find("normals");
    if (polygons != j.end() && polygons->is_array()) {
        for (std::size_t p = 0; p < polygons->size(); ++p) {
            const json& poly = (*polygons)[p];
            if (!poly.is_array() || poly.size() != 4) continue;
            EntityPolygon out;
            for (std::size_t v = 0; v < 4; ++v) {
                for (std::size_t k = 0; k < 5; ++k) out.vertex[v][k] = poly[v][k].get<float>();
            }
            if (normals != j.end() && normals->is_array() && p < normals->size()) {
                for (std::size_t k = 0; k < 3; ++k) out.normal[k] = (*normals)[p][k].get<float>();
            }
            part.polygons.push_back(out);
        }
    }
    if (const auto children = j.find("children"); children != j.end() && children->is_object()) {
        for (auto it = children->begin(); it != children->end(); ++it) part.children.push_back(parsePart(it.key(), it.value()));
    }
    return part;
}

}  // namespace

namespace {

// Where each model's object starts in the file ({"<model>":{...},...}; nothing in it is a string with a brace or quote), found in one
// pass the first time: a lookup then reads only its model (a scan of the 2.4 MB for each was ~0.4 s on the Wii's SD card, mid-game).
const std::unordered_map<std::string, std::uint32_t>& modelOffsets(const fs::path& file) {
    static std::mutex mutex;
    static std::map<fs::path, std::unordered_map<std::string, std::uint32_t>> byFile;
    std::lock_guard<std::mutex> lock(mutex);
    if (const auto it = byFile.find(file); it != byFile.end()) return it->second;
    auto& offsets = byFile[file];
    std::ifstream in(file, std::ios::binary);
    std::vector<char> block(64 * 1024);
    std::string key;
    int depth = 0;
    bool inKey = false, keyDone = false;
    std::uint32_t at = 0;
    while (in.read(block.data(), static_cast<std::streamsize>(block.size())) || in.gcount() > 0) {
        for (std::streamsize i = 0; i < in.gcount(); ++i, ++at) {
            const char c = block[static_cast<std::size_t>(i)];
            if (inKey) {
                if (c == '"') inKey = false, keyDone = true;
                else key += c;
            } else if (c == '{') {
                if (depth++ == 1 && keyDone) offsets.emplace(key, at);
                keyDone = false;
            } else if (c == '}') {
                --depth;
            } else if (c == '"' && depth == 1 && !keyDone) {
                inKey = true, key.clear();
            }
        }
    }
    return offsets;
}

}  // namespace

void indexEntityModels(const fs::path& dir) { (void)modelOffsets(dir / "entity-models.json"); }

std::optional<EntityPart> loadEntityModel(const fs::path& dir, const std::string& key, std::string& error) {
    const fs::path file = dir / "entity-models.json";
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        error = "entity-models.json is not in " + dir.string();
        return std::nullopt;
    }
    const auto& offsets = modelOffsets(file);
    const auto found = offsets.find(key);
    if (found == offsets.end()) {
        error = "the model " + key + " is not in entity-models.json";
        return std::nullopt;
    }
    in.seekg(found->second);
    // Its object, taken by balancing the braces; a block at a time (the Wii has no 2.4 MB block to spare).
    std::string model;
    std::vector<char> block(16 * 1024);
    int depth = 0;
    while (in.read(block.data(), static_cast<std::streamsize>(block.size())) || in.gcount() > 0) {
        for (std::streamsize i = 0; i < in.gcount(); ++i) {
            const char c = block[static_cast<std::size_t>(i)];
            model += c;
            if (c == '{') ++depth;
            else if (c == '}' && --depth == 0) {
                const json doc = json::parse(model, nullptr, /*allow_exceptions=*/false);
                if (!doc.is_object()) {
                    error = "the model " + key + " is unreadable";
                    return std::nullopt;
                }
                return parsePart("root", doc);
            }
        }
    }
    error = "the model " + key + " is cut off";
    return std::nullopt;
}

}  // namespace falcon
