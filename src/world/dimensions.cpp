#include "falcon/world/dimensions.hpp"

#include "falcon/assets/data_packs.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdlib>
#include <fstream>

namespace falcon {
namespace {

using nlohmann::json;
namespace fs = std::filesystem;

json readJson(const fs::path& file) {
    std::istringstream in = datapacks::open(file);
    return in ? json::parse(in, nullptr, false) : json();
}

std::string full(const std::string& id) { return id.find(':') == std::string::npos ? "minecraft:" + id : id; }
std::string bare(const std::string& id) { return id.starts_with("minecraft:") ? id.substr(10) : id; }

std::optional<std::array<float, 3>> color(const json& v) {
    if (!v.is_string()) return std::nullopt;
    const std::string s = v.get<std::string>();
    if (s.size() != 7 && s.size() != 9) return std::nullopt;  // #rrggbb or #aarrggbb
    const unsigned long rgb = std::strtoul(s.c_str() + s.size() - 6, nullptr, 16);
    return std::array<float, 3>{static_cast<float>(rgb >> 16 & 255) / 255.0f, static_cast<float>(rgb >> 8 & 255) / 255.0f, static_cast<float>(rgb & 255) / 255.0f};
}

}  // namespace

DimensionRules dimensionRules(const fs::path& dataDir, const std::string& id) {
    const fs::path minecraft = dataDir / "data" / "minecraft";
    const std::string name = bare(id);
    // The game's three as they are, without reading anything: what every world had.
    DimensionRules r;
    if (name == "the_nether") {
        r.skylight = false, r.ceiling = true, r.sky = 1;
        r.waterEvaporates = r.fastLava = r.snowGolemMelts = r.anchorWorks = r.bedExplodes = true;
        r.piglinsZombify = false, r.canSleep = false;
        r.scale = 8.0, r.ambient = 0.1f, r.minY = 0, r.height = 256, r.logicalHeight = 128;
        r.monsterBlockLight = 15, r.monsterLightMin = r.monsterLightMax = 7;
    } else if (name == "the_end") {
        r.sky = 2, r.bedExplodes = true, r.canSleep = false;
        r.ambient = 0.25f, r.minY = 0, r.height = r.logicalHeight = 256;
        r.monsterLightMin = r.monsterLightMax = 15;
    }
    if (!datapacks::active()) return r;
    std::string type = full(name);
    if (const fs::path own = datapacks::in(minecraft / "dimension", name); datapacks::provided(own)) {
        const json d = readJson(own);
        if (d.is_object() && d.contains("type") && d["type"].is_string()) type = full(d["type"].get<std::string>());
        else if (d.is_object() && d.contains("type") && d["type"].is_object()) type.clear();
    }
    json t;
    if (type.empty()) {
        t = readJson(datapacks::in(minecraft / "dimension", name))["type"];  // (written out in the dimension file)
    } else {
        const fs::path file = datapacks::in(minecraft / "dimension_type", bare(type));
        if (name == bare(type) && !datapacks::provided(file)) return r;
        t = readJson(file);
    }
    if (!t.is_object()) return r;
    const auto flag = [&](const json& of, const char* key, bool otherwise) { return of.contains(key) && of[key].is_boolean() ? of[key].get<bool>() : otherwise; };
    const auto number = [&](const char* key, double otherwise) { return t.contains(key) && t[key].is_number() ? t[key].get<double>() : otherwise; };
    const json a = t.value("attributes", json::object());
    DimensionRules out;
    out.skylight = flag(t, "has_skylight", true);
    out.ceiling = flag(t, "has_ceiling", false);
    out.scale = number("coordinate_scale", 1.0);
    out.ambient = static_cast<float>(number("ambient_light", 0.0));
    out.minY = static_cast<int>(number("min_y", -64));
    out.height = static_cast<int>(number("height", 384));
    out.logicalHeight = static_cast<int>(number("logical_height", out.height));
    out.monsterBlockLight = static_cast<int>(number("monster_spawn_block_light_limit", 0));
    if (const json light = t.value("monster_spawn_light_level", json()); light.is_number()) {
        out.monsterLightMin = out.monsterLightMax = light.get<int>();
    } else if (light.is_object()) {
        out.monsterLightMin = light.value("min_inclusive", 0), out.monsterLightMax = light.value("max_inclusive", 7);
    }
    out.waterEvaporates = flag(a, "minecraft:gameplay/water_evaporates", false);
    out.fastLava = flag(a, "minecraft:gameplay/fast_lava", false);
    out.piglinsZombify = flag(a, "minecraft:gameplay/piglins_zombify", true);
    out.snowGolemMelts = flag(a, "minecraft:gameplay/snow_golem_melts", false);
    out.anchorWorks = flag(a, "minecraft:gameplay/respawn_anchor_works", false);
    if (const json bed = a.value("minecraft:gameplay/bed_rule", json()); bed.is_object()) {
        out.bedExplodes = flag(bed, "destroy_on_use", false);
        out.canSleep = bed.value("can_sleep", std::string("when_dark")) != "never";
    }
    const std::string sky = t.value("skybox", std::string("overworld"));
    out.sky = sky == "end" ? 2 : sky == "none" || !out.skylight || out.ceiling ? 1 : 0;
    out.fogColor = color(a.value("minecraft:visual/fog_color", json()));
    out.skyColor = color(a.value("minecraft:visual/sky_color", json()));
    out.ambientColor = color(a.value("minecraft:visual/ambient_light_color", json()));
    if (!out.ambientColor && name != bare(type)) out.ambientColor = {0.0f, 0.0f, 0.0f};  // (a type of the pack's own that names none: black)
    return out;
}

std::optional<std::array<float, 3>> biomeAmbientColor(const fs::path& dataDir, const std::string& biome) {
    const json b = readJson(datapacks::in(dataDir / "data" / "minecraft" / "worldgen" / "biome", bare(biome)));
    return b.is_object() ? color(b.value("attributes", json::object()).value("minecraft:visual/ambient_light_color", json())) : std::nullopt;
}

std::vector<std::string> packDimensions(const fs::path& dataDir) {
    std::vector<std::string> out;
    if (!datapacks::active()) return out;
    const fs::path folder = dataDir / "data" / "minecraft" / "dimension";
    for (const fs::path& file : datapacks::list(folder)) {
        const std::string id = datapacks::idOf(folder, file);
        if (id != "minecraft:overworld" && id != "minecraft:the_nether" && id != "minecraft:the_end") out.push_back(id);
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<std::string> worldDimensions(const fs::path& worldDir, const std::vector<std::string>& fromPacks) {
    std::vector<std::string> out = {"minecraft:overworld", "minecraft:the_nether", "minecraft:the_end"};
    const fs::path list = worldDir / "falcon_dimensions.txt";
    std::ifstream in(list);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && static_cast<int>(out.size()) < kMaxDimensions && std::find(out.begin(), out.end(), line) == out.end()) out.push_back(line);
    }
    in.close();
    bool grew = false;
    for (const std::string& id : fromPacks) {
        if (static_cast<int>(out.size()) >= kMaxDimensions || std::find(out.begin(), out.end(), id) != out.end()) continue;
        out.push_back(id);
        grew = true;
    }
    if (grew) {
        std::ofstream keep(list, std::ios::trunc);
        for (std::size_t i = 3; i < out.size(); ++i) keep << out[i] << '\n';
    }
    return out;
}

}  // namespace falcon
