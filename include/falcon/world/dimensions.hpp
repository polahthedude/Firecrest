#pragma once

// The dimensions of a world: the game's three and those a data pack adds, and what each one's dimension type says of it.

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace falcon {

// What a dimension type says, as far as anything here asks. The defaults are the Overworld's.
struct DimensionRules {
    bool skylight = true, ceiling = false;
    bool waterEvaporates = false, fastLava = false, piglinsZombify = true, snowGolemMelts = false;
    bool anchorWorks = false, bedExplodes = false, canSleep = true;
    double scale = 1.0;       // coordinate_scale
    float ambient = 0.0f;     // ambient_light
    int minY = -64, height = 384, logicalHeight = 384;
    // monster_spawn_block_light_limit and monster_spawn_light_level (a number, or one of min..max).
    int monsterBlockLight = 0, monsterLightMin = 0, monsterLightMax = 7;
    int sky = 0;              // as what it is drawn: 0 the Overworld's sky, 1 the Nether's (none), 2 the End's
    std::optional<std::array<float, 3>> fogColor, skyColor;  // (a pack's type's own)
    std::optional<std::array<float, 3>> ambientColor;        // ambient_light_color: what a block with no light at all shows
};

// The rules of `id`'s ("minecraft:the_nether", "ns:path") dimension: the type its dimension file names (a pack's), else the game's
// of the same name. `dataDir` holds data/minecraft.
[[nodiscard]] DimensionRules dimensionRules(const std::filesystem::path& dataDir, const std::string& id);

// A biome's own ambient_light_color, which goes before its dimension type's.
[[nodiscard]] std::optional<std::array<float, 3>> biomeAmbientColor(const std::filesystem::path& dataDir, const std::string& biome);

// The dimensions the data packs in use add (not the game's three), by id, in order.
[[nodiscard]] std::vector<std::string> packDimensions(const std::filesystem::path& dataDir);

// A world's dimensions by number: the game's three, then every pack dimension it has ever had, in the order it first had them
// (kept in <worldDir>/falcon_dimensions.txt, so that a number in the save means the same dimension when the packs change).
// ponytail: thirteen pack dimensions at most; more are left out.
inline constexpr int kMaxDimensions = 16;
[[nodiscard]] std::vector<std::string> worldDimensions(const std::filesystem::path& worldDir, const std::vector<std::string>& fromPacks);

}  // namespace falcon
