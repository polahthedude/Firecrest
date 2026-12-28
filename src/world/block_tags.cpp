#include "falcon/assets/data_packs.hpp"
#include "falcon/world/block_tags.hpp"

#include <nlohmann/json.hpp>

#include <fstream>
#include <set>

namespace falcon {

namespace {

std::string withoutNamespace(std::string name) {
    if (name.rfind("minecraft:", 0) == 0) name.erase(0, 10);
    return name;
}

void collect(const std::filesystem::path& dir, const BlockRegistry& registry, const std::string& tag, std::vector<std::uint8_t>& out, std::set<std::string>& seen,
             std::vector<std::size_t>* order = nullptr) {
    if (!seen.insert(tag).second) return;
    const auto text = datapacks::read(datapacks::in(dir, tag));
    if (!text) return;
    const nlohmann::json doc = nlohmann::json::parse(*text, nullptr, /*allow_exceptions=*/false);
    if (!doc.is_object() || !doc.contains("values") || !doc["values"].is_array()) return;
    for (const nlohmann::json& v : doc["values"]) {
        std::string id;
        if (v.is_string()) id = v.get<std::string>();
        else if (v.is_object() && v.contains("id") && v["id"].is_string()) id = v["id"].get<std::string>();
        if (id.empty()) continue;
        if (id[0] == '#') {
            collect(dir, registry, withoutNamespace(id.substr(1)), out, seen, order);
        } else if (const auto block = registry.findBlock(id)) {
            const std::size_t i = static_cast<std::size_t>(*block);
            if (order != nullptr && out[i] == 0) order->push_back(i);
            out[i] = 1;
        }
    }
}

}  // namespace

const std::vector<std::uint8_t>& BlockTags::members(const std::string& tag) const {
    const std::lock_guard<std::mutex> lock(mutex_);
    auto it = cache_.find(tag);
    if (it != cache_.end()) return it->second;
    std::vector<std::uint8_t> out(registry_.blocks().size(), 0);
    std::set<std::string> seen;
    collect(dir_, registry_, tag, out, seen);
    return cache_.emplace(tag, std::move(out)).first->second;
}

bool BlockTags::contains(std::string_view tag, std::size_t blockIndex) const {
    std::string name(tag);
    if (!name.empty() && name[0] == '#') name.erase(0, 1);
    name = withoutNamespace(std::move(name));
    const std::vector<std::uint8_t>& set = members(name);
    return blockIndex < set.size() && set[blockIndex] != 0;
}

std::vector<std::size_t> BlockTags::inOrder(std::string_view tag) const {
    if (!tag.empty() && tag[0] == '#') tag.remove_prefix(1);
    std::vector<std::uint8_t> members(registry_.blocks().size(), 0);
    std::set<std::string> seen;
    std::vector<std::size_t> order;
    collect(dir_, registry_, withoutNamespace(std::string(tag)), members, seen, &order);
    return order;
}

}  // namespace falcon
