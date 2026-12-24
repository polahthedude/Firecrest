// GameSession: the player's status effects (MobEffect and its kinds): what each does each tick or when it comes and goes, the effects a food
// carries (the item's consumable component), and the icons in the corner of the screen (Gui.renderEffects).
#include "falcon/game/game_session.hpp"
#include "falcon/world/hazards.hpp"
#include "game_session_internal.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>

namespace falcon {

// MobEffect.applyInstantenousEffect and onEffectStarted: the instant ones act once, absorption fills its hearts.
void GameSession::addEffect(const StatusEffect& e, float scale) {
    if (e.id == "instant_health") {
        vitals_.health = std::min(vitals_.maxHealth, vitals_.health + static_cast<float>(4 << std::min(e.amplifier, 20)) * scale);
        return;
    }
    if (e.id == "instant_damage") {
        hurt(static_cast<float>(6 << std::min(e.amplifier, 20)) * scale, true, true, DamageKind::Generic, "magic");
        return;
    }
    const bool fresh = effects_.level(e.id) < 0;
    if (!effects_.add(e)) return;
    if (fresh && e.id == "freezing") playWorldSound("event.mob_effect.freezing", SoundSource::Players, 1.0f, 1.0f);  // (MobEffect.withSoundOnAdded)
    if (e.id == "absorption") absorption_ = std::max(absorption_, 4.0f * static_cast<float>(e.amplifier + 1));
    if (advancementWaits("effects_changed")) {
        AdvancementContext c;
        for (const StatusEffect& has : effects_.all()) c.is("effects", has.id);
        advancementEvent("effects_changed", std::move(c));
    }
}

// LivingEntity.tickEffects and MobEffect.applyEffectTick: the effects that act every so often, then the attributes the effects change.
void GameSession::tickEffects() {
    if (remote_) return tickServerEffects();
    const std::vector<StatusEffect> now = effects_.all();  // (a hurt can change the list: a totem)
    for (const StatusEffect& e : now) {
        const int amp = e.amplifier;
        const auto every = [&](int base) {
            const int interval = base >> std::min(amp, 30);
            return interval <= 0 || (e.infinite() ? gameTime_ % interval == 0 : e.duration % interval == 0);
        };
        if (e.id == "regeneration" && every(50) && vitals_.health < vitals_.maxHealth) vitals_.health = std::min(vitals_.maxHealth, vitals_.health + 1.0f);
        else if (e.id == "poison" && every(25) && vitals_.health > 1.0f) hurt(1.0f, true, true, DamageKind::Generic, "magic");
        else if (e.id == "wither" && every(40)) hurt(1.0f, true, true, DamageKind::Generic, "wither");
        else if (e.id == "hunger") causeExhaustion(0.005f * static_cast<float>(amp + 1));
        else if (e.id == "saturation") {
            vitals_.food = std::min(20, vitals_.food + amp + 1);
            vitals_.saturation = std::min(static_cast<float>(vitals_.food), vitals_.saturation + static_cast<float>(amp + 1) * 2.0f);
        }
    }
    for (const StatusEffect& ended : effects_.tick()) {
        if (ended.id == "absorption") absorption_ = 0.0f;
    }
    // The attributes: speed and slowness on the movement speed (each a multiplied-total modifier), jump boost on the jump strength and the
    // safe fall distance, slow falling on the gravity while falling.
    PlayerAttributes base;
    PlayerAttributes& at = player_.attributes;
    const AttributeBonuses& worn = equipment();  // (and what the items worn and held add, under the effects' shares)
    double speed = std::max(0.0, worn.apply(Attribute::MovementSpeed, base.movementSpeed));
    if (const int s = effects_.level("speed"); s >= 0) speed *= 1.0 + 0.2 * (s + 1);
    if (const int s = effects_.level("slowness"); s >= 0) speed *= std::max(0.0, 1.0 - 0.15 * (s + 1));
    if (frozenTicks_ > 0 && player_.onGround) speed = std::max(0.0, speed - 0.05 * frozenTicks_ / kFrozenFully);  // (LivingEntity.tryAddFrost)
    at.movementSpeed = speed;
    player_.levitationLevel = effects_.level("levitation");
    if (player_.levitationLevel >= 0) player_.fallDistance = 0.0;
    refreshMaxHealth();
    // (MobEffects.NAUSEA: its blend comes in over 150 ticks and goes in 20)
    const StatusEffect* sick = effects_.find("nausea");
    nausea_ = sick != nullptr && (sick->infinite() || sick->duration > 20) ? std::min(150, nausea_ + 1) : std::max(0, nausea_ - 8);
    const int jump = effects_.level("jump_boost");
    player_.jumpBoostLevel = jump;
    at.jumpStrength = std::clamp(worn.apply(Attribute::JumpStrength, base.jumpStrength + (jump >= 0 ? 0.1 * (jump + 1) : 0.0)), 0.0, 32.0);
    at.safeFallDistance = worn.apply(Attribute::SafeFallDistance, base.safeFallDistance + (jump >= 0 ? jump + 1 : 0));
    const double gravity = std::clamp(worn.apply(Attribute::Gravity, base.gravity), -1.0, 1.0);
    at.gravity = effects_.level("slow_falling") >= 0 && player_.vy <= 0.0 ? std::min(0.01, gravity) : gravity;
    at.stepHeight = std::clamp(worn.apply(Attribute::StepHeight, base.stepHeight), 0.0, 10.0);
    at.fallDamageMultiplier = std::max(0.0, worn.apply(Attribute::FallDamageMultiplier, base.fallDamageMultiplier));
    at.waterMovementEfficiency = std::clamp(worn.apply(Attribute::WaterMovementEfficiency, base.waterMovementEfficiency), 0.0, 1.0);
    if (effects_.level("slow_falling") >= 0) player_.fallDistance = 0.0;
    if (effects_.level("absorption") < 0) absorption_ = 0.0f;
}


void GameSession::refreshMaxHealth() {
    const int boost = effects_.level("health_boost");
    vitals_.maxHealth = static_cast<float>(std::clamp(equipment().apply(Attribute::MaxHealth, 20.0 + (boost >= 0 ? 4.0 * (boost + 1) : 0.0)), 1.0, 1024.0));
    vitals_.health = std::min(vitals_.health, vitals_.maxHealth);
}

// The potion of a stack, from its potion_contents component ("harming"); empty when it has none.
std::string session::potionOf(const ItemStack& stack) {
    const std::string& c = stack.components;
    const std::size_t at = c.find("potion_contents");
    if (at == std::string::npos) return {};
    const std::size_t ns = c.find("minecraft:", at);
    if (ns == std::string::npos) return {};
    std::size_t end = ns + 10;
    while (end < c.size() && (std::islower(static_cast<unsigned char>(c[end])) || c[end] == '_')) ++end;
    return c.substr(ns + 10, end - ns - 10);
}

// A potion's effects when it is drunk.
void GameSession::applyPotion(const ItemStack& stack) {
    for (const StatusEffect& e : potionEffects(potionOf(stack))) addEffect(e);
}

void GameSession::splashPotion(const std::string& potion, double x, double y, double z, bool direct, bool lingering) {
    // LevelEvent 2002 / 2007: eight bits of a splash potion (the item's particle picture, its model's layer0: the potion_overlay, untinted)
    // thrown from the bottom middle of the block it broke in, and the swirl of the potion's colour bursting out.
    // ponytail: the picture is named here, not read from the item's model.
    if (services_.options.particles != ParticleStatus::Minimal) {
        const auto gaussian = [this] { return std::sqrt(-2.0 * std::log(std::max(1.0e-9, static_cast<double>(randomFloat())))) * std::cos(6.2831853 * randomFloat()); };
        for (int i = 0; i < 8; ++i) {
            const double xa = gaussian() * 0.15, ya = randomFloat() * 0.2, za = gaussian() * 0.15;
            particles_.itemBit("item/potion_overlay", std::floor(x) + 0.5, std::floor(y), std::floor(z) + 0.5, xa, ya, za);
        }
    }
    const std::uint32_t rgb = session::potionColor(potion);
    for (int i = 0; i < 40; ++i) {
        const double a = randomFloat() * 6.2831853, speed = randomFloat() * 0.2;
        particles_.effect(x, y + 0.1, z, std::cos(a) * speed, 0.01 + randomFloat() * 0.1, std::sin(a) * speed, rgb);
    }
    if (lingering || dead_ || info_.gameType == 3) return;
    const double half = 4.125 + 0.3;
    if (std::abs(player_.x - x) > half || std::abs(player_.z - z) > half || player_.y > y + 2.125 || player_.y + 1.8 < y - 2.125) return;
    const double d = (player_.x - x) * (player_.x - x) + (player_.y - y) * (player_.y - y) + (player_.z - z) * (player_.z - z);
    if (d >= 16.0) return;
    const double scale = direct ? 1.0 : 1.0 - std::sqrt(d) / 4.0;
    applyPotionScaled(potion, scale, scale, 20);
}

void GameSession::applyPotionScaled(const std::string& potion, double durationScale, double instantScale, int minTicks) {
    if (dead_ || info_.gameType == 3) return;
    for (StatusEffect e : potionEffects(potion)) {
        if (instantEffect(e.id)) {
            addEffect(e, static_cast<float>(instantScale));
            continue;
        }
        // (a splash rounds its share and drops what is left for 20 ticks or less; a cloud and an arrow scale it down, at least 1)
        e.duration = minTicks > 0 ? static_cast<int>(durationScale * e.duration + 0.5) : scaledDuration(e.duration, static_cast<float>(durationScale));
        if (e.duration > minTicks) addEffect(e);
    }
}

// MobEffect colours.
std::uint32_t session::effectColor(const std::string& effect) {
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
std::uint32_t session::potionColor(const std::string& potion) {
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

// The effects an item gives when it is eaten or drunk (its consumable component's on_consume_effects in the game's item data): apply_effects
// (with a probability), clear_all_effects (milk), remove_effects, teleport_randomly (chorus fruit).
void GameSession::applyConsumeEffects(const std::string& itemName) {
    auto it = consumeEffects_.find(itemName);
    if (it == consumeEffects_.end()) {
        nlohmann::json effects;
        std::ifstream in(dataRoot_ / "items.json");
        const nlohmann::json doc = nlohmann::json::parse(in, nullptr, false);
        const std::string key = "minecraft:" + itemName;
        if (doc.is_object() && doc.contains(key) && doc[key].contains("minecraft:consumable") && doc[key]["minecraft:consumable"].contains("on_consume_effects")) {
            effects = doc[key]["minecraft:consumable"]["on_consume_effects"];
        }
        it = consumeEffects_.emplace(itemName, effects).first;
    }
    if (!it->second.is_array()) return;
    const auto strip = [](std::string n) { return n.rfind("minecraft:", 0) == 0 ? n.substr(10) : n; };
    for (const nlohmann::json& c : it->second) {
        const std::string type = strip(c.value("type", std::string()));
        if (type == "clear_all_effects") {
            effects_.clear();
            absorption_ = 0.0f;
        } else if (type == "remove_effects" && c.contains("effects")) {
            const nlohmann::json& list = c["effects"];
            if (list.is_string()) (void)effects_.remove(strip(list.get<std::string>()));
            else if (list.is_array())
                for (const nlohmann::json& id : list) (void)effects_.remove(strip(id.get<std::string>()));
        } else if (type == "apply_effects" && c.contains("effects") && randomFloat() < c.value("probability", 1.0f)) {
            for (const nlohmann::json& e : c["effects"]) {
                StatusEffect s;
                s.id = strip(e.value("id", std::string()));
                s.amplifier = e.value("amplifier", 0);
                s.duration = e.value("duration", 0);
                s.showIcon = e.value("show_icon", true);
                addEffect(s);
            }
        } else if (type == "teleport_randomly") {  // (the diameter, 16 by default: up to half of it each way)
            const auto spot = findRandomTeleportSpot(renderer_.level(), player_.x, player_.y, player_.z, static_cast<int>(c.value("diameter", 16.0)) / 2, rng_);
            if (!spot) continue;
            player_.setPosition((*spot)[0], (*spot)[1], (*spot)[2]);
            player_.vx = player_.vy = player_.vz = 0.0;
            player_.fallDistance = 0.0;
            playWorldSound("entity.chorus_fruit.teleport", SoundSource::Players, 1.0f, 1.0f);
        }
    }
}

// Gui.renderEffects: in the top right corner, a frame and the effect's picture each, the good ones in the first row and the bad below; one
// with ten seconds or less left blinks.
void GameSession::renderEffects(GuiGraphics& g, int guiWidth) {
    int good = 0, bad = 0;
    for (const StatusEffect& e : effects_.all()) {
        if (!e.showIcon) continue;
        const bool isGood = StatusEffects::beneficial(e.id);
        const int x = guiWidth - 25 * (isGood ? ++good : ++bad);
        const int y = isGood ? 1 : 27;
        g.blitSprite("hud/effect_background", x, y, 24, 24);
        float alpha = 1.0f;
        if (!e.infinite() && e.duration <= 200) {
            const int seconds = 10 - e.duration / 20;
            alpha = std::clamp(static_cast<float>(e.duration) / 10.0f / 5.0f * 0.5f, 0.0f, 0.5f) +
                    std::cos(static_cast<float>(e.duration) * 3.1415927f / 5.0f) * std::clamp(static_cast<float>(seconds) / 10.0f * 0.25f, 0.0f, 0.25f);
            alpha = std::clamp(alpha, 0.0f, 1.0f);
        }
        const std::uint32_t color = (static_cast<std::uint32_t>(alpha * 255.0f) << 24) | 0xFFFFFFu;
        g.blit(g.textures().get("mob_effect/" + e.id + ".png"), x + 3, y + 3, 0.0f, 0.0f, 18, 18, 18, 18, color);
    }
}

}  // namespace falcon
