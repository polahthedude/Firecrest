#pragma once

#include "falcon/assets/nbt.hpp"
#include "falcon/net/protocol_data.hpp"
#include "falcon/text/styled_text.hpp"
#include "falcon/world/item_stack.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// What the play packets past movement, blocks and menus say (src/net/play_extras.cpp reads them): time and weather, effects, particles,
// explosions, block entities, the scoreboard, boss bars, the border, maps, advancements, statistics, the recipe book.
namespace falcon::net {

// The names behind the numbers of the game's registries (registries.json), without the namespace, by number.
struct RegistryNames {
    std::vector<std::string> particles, effects, attributes, blockEntities, statTypes, customStats, mapDecorations, entityTypes;
};

struct ClockUpdate {       // set_time: one world clock
    std::string clock;     // "minecraft:overworld"
    std::int64_t ticks = 0;
    float partial = 0.0f, rate = 1.0f;
};

struct ParticleSpec {
    std::string name;  // "flame"
    int number = 0;    // a block state, a delay, water blocks, by the kind
    std::uint32_t rgb = 0xFFFFFF, rgb2 = 0xFFFFFF;
    float scale = 1.0f;
    ItemStack item;
    double tx = 0, ty = 0, tz = 0;  // where a trail goes
};
[[nodiscard]] bool readParticle(Reader& r, const std::vector<std::string>& names, const ComponentIds& ids, ParticleSpec& out);

struct ParticlesPacket {
    ParticleSpec particle;
    bool overrideLimiter = false;
    double x = 0, y = 0, z = 0;
    std::array<double, 3> spread{}, speed{};
    int count = 0;
    int randomization = 0;
};

struct ExplosionPacket {
    double x = 0, y = 0, z = 0;
    float radius = 0;
    int blocks = 0;
    ParticleSpec particle;  // (no name: none)
    std::string sound;      // (empty: none)
    struct BlockParticle {
        ParticleSpec particle;
        float scaling = 1, speed = 1;
        int weight = 1;
    };
    std::vector<BlockParticle> blockParticles;
};

struct BossBarPacket {
    std::array<std::uint8_t, 16> id{};
    int op = 0;  // 0 add, 1 remove, 2 progress, 3 name, 4 colour and overlay, 5 flags
    StyledText name;
    float progress = 0;
    int color = 0, overlay = 0, flags = 0;
};

struct NumberFormat {
    int kind = -1;  // -1 none, 0 blank, 1 styled, 2 fixed
    StyledText text;  // the fixed text, or one empty run in the style
};
struct ObjectivePacket {
    std::string name;
    int method = 0;  // 0 add, 1 remove, 2 change
    StyledText title;
    bool hearts = false;
    NumberFormat format;
};
struct ScorePacket {
    std::string owner, objective;
    int score = 0;
    bool hasName = false;
    StyledText name;
    NumberFormat format;
};

struct BorderPacket {
    enum class Kind { Init, Center, Lerp, Size, WarningDelay, WarningDistance } kind = Kind::Init;
    double x = 0, z = 0, from = 0, to = 0;
    std::int64_t ticks = 0;
    int warningBlocks = 0, warningTime = 0;
};

struct MapPacket {
    int id = 0, scale = 0;
    bool locked = false;
    struct Decoration {
        std::string type;  // "player"
        int x = 0, y = 0, rotation = 0;
        std::string name;
    };
    std::optional<std::vector<Decoration>> decorations;
    int width = 0, height = 0, startX = 0, startY = 0;
    std::vector<std::uint8_t> colors;
};

struct AdvancementsPacket {
    bool reset = false, show = true;
    struct Entry {
        std::string id, parent;
        bool display = false;
        StyledText title, description;
        ItemStack icon;
        int frame = 0;  // 0 task, 1 challenge, 2 goal
        std::string background;
        bool toast = false, hidden = false;
        float x = 0, y = 0;
        std::vector<std::vector<std::string>> requirements;
    };
    std::vector<Entry> added;
    std::vector<std::string> removed;
    struct Progress {
        std::string id;
        std::vector<std::pair<std::string, bool>> criteria;  // and whether it is met
    };
    std::vector<Progress> progress;
};

struct StatUpdate {
    std::string key;  // "custom/jump", "mined/stone"
    int value = 0;
};

// A recipe as the server's recipe book tells it: what each cell takes (the item names; empty: nothing) and what comes out.
struct RecipeDisplayInfo {
    int kind = 0;  // 0 shapeless, 1 shaped, 2 furnace, 3 stonecutter, 4 smithing
    int width = 0, height = 0;
    std::vector<std::vector<std::string>> cells;  // "stick", or "#planks" for a tag
    ItemStack result;
};
struct RecipeBookEntry {
    int id = 0;
    RecipeDisplayInfo display;
    int group = 0, category = 0, flags = 0;  // flags: 1 notify (the toast), 2 highlight
};
[[nodiscard]] bool readRecipeDisplay(Reader& r, const ComponentIds& ids, RecipeDisplayInfo& out);

// update_recipes: the items the stations' slots take, by the name of the set ("smithing_base"), and the stonecutter's recipes: what goes in, what comes out.
struct StationRecipesPacket {
    std::map<std::string, std::vector<std::uint16_t>> accepts;
    std::vector<std::pair<std::vector<std::string>, ItemStack>> cuts;
};

struct CartStep {  // move_minecart_along_track
    double x = 0, y = 0, z = 0;
    float yaw = 0, pitch = 0, weight = 0;
};

}  // namespace falcon::net
