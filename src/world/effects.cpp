#include "falcon/world/effects.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {

bool StatusEffects::add(const StatusEffect& e) {
    for (StatusEffect& have : effects_) {
        if (have.id != e.id) continue;
        const bool longer = e.infinite() ? !have.infinite() : (!have.infinite() && e.duration > have.duration);
        if (e.amplifier > have.amplifier || (e.amplifier == have.amplifier && longer)) {
            have = e;
            return true;
        }
        return false;
    }
    effects_.push_back(e);
    return true;
}

bool StatusEffects::remove(const std::string& id) {
    const auto before = effects_.size();
    std::erase_if(effects_, [&](const StatusEffect& e) { return e.id == id; });
    return effects_.size() != before;
}

const StatusEffect* StatusEffects::find(const std::string& id) const {
    for (const StatusEffect& e : effects_) {
        if (e.id == id) return &e;
    }
    return nullptr;
}

std::vector<StatusEffect> StatusEffects::tick() {
    std::vector<StatusEffect> ended;
    for (StatusEffect& e : effects_) {
        if (!e.infinite() && --e.duration <= 0) ended.push_back(e);
    }
    std::erase_if(effects_, [](const StatusEffect& e) { return !e.infinite() && e.duration <= 0; });
    return ended;
}

namespace {
// Potions (the built-in potion registry: each potion's effects, durations in ticks, amplifiers).
struct PotionEffect {
    const char* potion;
    const char* effect;
    int duration, amplifier;
};
constexpr PotionEffect kPotions[] = {
    {"night_vision", "night_vision", 3600, 0}, {"long_night_vision", "night_vision", 9600, 0},
    {"invisibility", "invisibility", 3600, 0}, {"long_invisibility", "invisibility", 9600, 0},
    {"leaping", "jump_boost", 3600, 0}, {"long_leaping", "jump_boost", 9600, 0}, {"strong_leaping", "jump_boost", 1800, 1},
    {"fire_resistance", "fire_resistance", 3600, 0}, {"long_fire_resistance", "fire_resistance", 9600, 0},
    {"swiftness", "speed", 3600, 0}, {"long_swiftness", "speed", 9600, 0}, {"strong_swiftness", "speed", 1800, 1},
    {"slowness", "slowness", 1800, 0}, {"long_slowness", "slowness", 4800, 0}, {"strong_slowness", "slowness", 400, 3},
    {"turtle_master", "slowness", 400, 3}, {"turtle_master", "resistance", 400, 2},
    {"long_turtle_master", "slowness", 800, 3}, {"long_turtle_master", "resistance", 800, 2},
    {"strong_turtle_master", "slowness", 400, 5}, {"strong_turtle_master", "resistance", 400, 3},
    {"water_breathing", "water_breathing", 3600, 0}, {"long_water_breathing", "water_breathing", 9600, 0},
    {"healing", "instant_health", 1, 0}, {"strong_healing", "instant_health", 1, 1},
    {"harming", "instant_damage", 1, 0}, {"strong_harming", "instant_damage", 1, 1},
    {"poison", "poison", 900, 0}, {"long_poison", "poison", 1800, 0}, {"strong_poison", "poison", 432, 1},
    {"regeneration", "regeneration", 900, 0}, {"long_regeneration", "regeneration", 1800, 0}, {"strong_regeneration", "regeneration", 450, 1},
    {"strength", "strength", 3600, 0}, {"long_strength", "strength", 9600, 0}, {"strong_strength", "strength", 1800, 1},
    {"weakness", "weakness", 1800, 0}, {"long_weakness", "weakness", 4800, 0},
    {"luck", "luck", 6000, 0}, {"slow_falling", "slow_falling", 1800, 0}, {"long_slow_falling", "slow_falling", 4800, 0},
    {"dragon_breath", "instant_damage", 1, 1},  // (the cloud of the dragon's breath: AreaEffectCloud with instant damage II)
    {"wind_charged", "wind_charged", 3600, 0}, {"weaving", "weaving", 3600, 0}, {"oozing", "oozing", 3600, 0}, {"infested", "infested", 3600, 0},
    {"freezing", "freezing", 900, 0}, {"long_freezing", "freezing", 1800, 0},
};
}  // namespace

ConsumeEffects consumeEffects(std::string_view item) {
    if (item == "chicken") return {0.3f, {{"hunger", 0, 600}}};
    if (item == "rotten_flesh") return {0.8f, {{"hunger", 0, 600}}};
    if (item == "poisonous_potato") return {0.6f, {{"poison", 0, 100}}};
    if (item == "spider_eye") return {1.0f, {{"poison", 0, 100}}};
    if (item == "pufferfish") return {1.0f, {{"poison", 1, 1200}, {"hunger", 2, 300}, {"nausea", 0, 300}}};
    if (item == "golden_apple") return {1.0f, {{"regeneration", 1, 100}, {"absorption", 0, 2400}}};
    if (item == "enchanted_golden_apple") return {1.0f, {{"regeneration", 1, 400}, {"resistance", 0, 6000}, {"fire_resistance", 0, 6000}, {"absorption", 3, 2400}}};
    if (item == "honey_bottle") return {1.0f, {}, "poison"};
    if (item == "milk_bucket") return {1.0f, {}, {}, true};
    if (item == "chorus_fruit") return {1.0f, {}, {}, false, true};
    return {};
}

std::vector<StatusEffect> potionEffects(const std::string& potion) {
    std::vector<StatusEffect> out;
    for (const PotionEffect& p : kPotions) {
        if (potion == p.potion) out.push_back({p.effect, p.amplifier, p.duration, true});
    }
    return out;
}

// MobEffect colours.
std::uint32_t effectColor(const std::string& effect) {
    static const std::pair<const char*, std::uint32_t> kColours[] = {
        {"speed", 0x33EBFF}, {"slowness", 0x8BAFE0}, {"haste", 0xD9C043}, {"mining_fatigue", 0x4A4217}, {"strength", 0xFFC700},
        {"instant_health", 0xF82423}, {"instant_damage", 0xA9656A}, {"jump_boost", 0xFDFF84}, {"regeneration", 0xCD5CAB},
        {"resistance", 0x9146F0}, {"fire_resistance", 0xFF9900}, {"water_breathing", 0x98DAC0}, {"invisibility", 0xF6F6F6},
        {"night_vision", 0xC2FF66}, {"weakness", 0x484D48}, {"poison", 0x87A363}, {"wither", 0x736156}, {"luck", 0x59C106},
        {"slow_falling", 0xF3CFB9}, {"wind_charged", 0xBDC9FF}, {"weaving", 0x78695A}, {"oozing", 0x99FFA3}, {"infested", 0x8C9B8C},
        {"breath_of_the_nautilus", 0x00FFEE}, {"freezing", 0x9EEEEE}};
    for (const auto& [id, rgb] : kColours) {
        if (effect == id) return rgb;
    }
    if (effect == "glowing") return 0x94A061;
    if (effect == "hunger") return 0x587653;
    return 0x385DC6;  // (water)
}

// The colour of a potion (PotionContents.getColorOptional): its effects' colours mixed, each weighted by its level (amplifier + 1); water's
// blue when it has none.
std::uint32_t potionColor(const std::string& potion) {
    if (potion == "dragon_breath") return 0xB65EE8;  // (the purple of the dragon_breath particle)
    const std::vector<StatusEffect> effects = potionEffects(potion);
    int r = 0, g = 0, b = 0, weight = 0;
    for (const StatusEffect& e : effects) {
        const std::uint32_t c = effectColor(e.id);
        const int w = e.amplifier + 1;
        r += w * static_cast<int>((c >> 16) & 0xFF), g += w * static_cast<int>((c >> 8) & 0xFF), b += w * static_cast<int>(c & 0xFF);
        weight += w;
    }
    if (weight == 0) return 0x385DC6;
    return static_cast<std::uint32_t>((r / weight) << 16 | (g / weight) << 8 | (b / weight));
}

bool StatusEffects::beneficial(const std::string& id) {
    static const char* const kGood[] = {"speed", "haste", "strength", "instant_health", "jump_boost", "regeneration", "resistance", "fire_resistance",
                                        "water_breathing", "invisibility", "night_vision", "health_boost", "absorption", "saturation", "luck",
                                        "slow_falling", "conduit_power", "dolphins_grace", "hero_of_the_village", "breath_of_the_nautilus"};
    return std::any_of(std::begin(kGood), std::end(kGood), [&](const char* g) { return id == g; });
}

NbtTag StatusEffects::toNbt() const {
    std::vector<NbtTag> list;
    for (const StatusEffect& e : effects_) {
        NbtTag t = NbtTag::compound();
        t.put("id", NbtTag::ofString(e.id)).put("amplifier", NbtTag::ofInteger(NbtTag::Type::Int, e.amplifier));
        t.put("duration", NbtTag::ofInteger(NbtTag::Type::Int, e.duration)).put("show_icon", NbtTag::ofBool(e.showIcon));
        list.push_back(std::move(t));
    }
    return NbtTag::ofList(std::move(list));
}

void StatusEffects::fromNbt(const NbtTag& list) {
    effects_.clear();
    if (list.type != NbtTag::Type::List) return;
    for (const NbtTag& t : list.items) {
        StatusEffect e;
        e.id = t.getString("id");
        e.amplifier = static_cast<int>(t.getInt("amplifier"));
        e.duration = static_cast<int>(t.getInt("duration"));
        e.showIcon = t.getBool("show_icon", true);
        if (!e.id.empty()) effects_.push_back(std::move(e));
    }
}

float nightVisionScale(int duration, float partialTick) {
    if (duration < 0 || duration > 200) return 1.0f;
    return 0.7f + std::sin((static_cast<float>(duration) - partialTick) * 3.14159265f * 0.2f) * 0.3f;
}

}  // namespace falcon
