#include "falcon/assets/snbt.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/game/spear.hpp"
#include "falcon/game/use_prediction.hpp"
#include "falcon/world/enchantments.hpp"
#include "game_session_internal.hpp"
#include "falcon/util/log.hpp"

#include "falcon/game/block_placement.hpp"
#include "falcon/world/rails.hpp"
#include "falcon/world/world_pipeline.hpp"
#include "falcon/world/block_outlines.hpp"
#include "falcon/game/creative_tabs.hpp"
#include "falcon/game/item_names.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/game/menu_background.hpp"
#include "falcon/platform/memory.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/recipes.hpp"
#include "falcon/world/water_fog.hpp"
#include "falcon/worldgen/underground.hpp"

#include "falcon/world/hazards.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <stdexcept>
#include <thread>

#include <GLFW/glfw3.h>

// GameSession: what the player does to blocks: digging, drops, placing, fire starters, the right click.

namespace falcon {

// A block broken in survival drops its item into the world (Block.popResource): a little above the middle of the block, thrown up a little.
// What drops is the block's loot table (data/<namespace>/loot_table/blocks), and only when the tool in the hand is the right one for the block
// (a block of stone dug by hand gives nothing; with a pickaxe it gives cobblestone).
void GameSession::collectDrop(Block broken, int x, int y, int z, const ItemStack& tool, bool correctTool) {
    if (!correctTool) return;
    std::vector<ItemStack> drops;
    if (loot_) {
        const std::array<int, 3> at = {x, y, z};
        drops = loot_->drops(broken, tool, rng_, &at);
    } else if (const Item own = itemRegistry().itemOfBlock(registry_->state(broken).block); own != Item::Air) {
        drops.emplace_back(own, 1);
    }
    const auto jitter = [this] { return static_cast<double>(randomFloat()) * 0.5 - 0.25; };
    if (brokenBanner_ && brokenBanner_->first == std::array<int, 3>{x, y, z}) {  // (a player's head: the loot table's copy_components profile)
        if (const NbtTag* profile = brokenBanner_->second.get("profile")) {
            for (ItemStack& drop : drops) {
                if (drop.type().name == "player_head") drop.components = editComponents(drop.components, {}, "profile", toSnbt(*profile));
            }
        }
    }
    if (const std::string patterns = brokenBannerPatterns(x, y, z); !patterns.empty()) {  // (the banner loot table's copy_components)
        for (ItemStack& drop : drops) {
            if (drop.type().name.ends_with("_banner") && patterns.starts_with("[{")) drop.components = editComponents(drop.components, {}, "banner_patterns", patterns);
            if (drop.type().name == "decorated_pot" && patterns.starts_with("[\"")) drop.components = editComponents(drop.components, {}, "pot_decorations", patterns);
        }
    }
    if (brokenStorage_ && brokenStorage_->at == std::array<int, 3>{x, y, z}) {  // (the container loot tables' copy_components: custom_name, a shulker box's container)
        for (ItemStack& drop : drops) {
            if (drop.type().name != registry_->type(broken).name) continue;
            drop.customName = brokenStorage_->name;
            if (!brokenStorage_->contents.empty()) drop.components = editComponents(drop.components, {}, "container", brokenStorage_->contents);
        }
        brokenStorage_.reset();
    }
    // (the hive loot tables with silk touch: copy_components minecraft:bees)
    if (const std::string& n = registry_->type(broken).name; (n == "beehive" || n == "bee_nest") && enchantmentLevel(tool, "silk_touch") > 0) {
        const int bees = mobSim_ ? mobSim_->takeBees(x, y, z) : 0;
        std::string list = "[";
        for (int i = 0; i < bees; ++i) list += std::string(i > 0 ? "," : "") + "{entity_data:{id:\"minecraft:bee\"},ticks_in_hive:0,min_ticks_in_hive:600}";
        for (ItemStack& drop : drops) {
            if (drop.type().name != n) continue;
            if (bees > 0) drop.components = editComponents(drop.components, {}, "bees", list + "]");

        }
    }
    for (const ItemStack& drop : drops) {
        itemEntities_.spawn(drop, x + 0.5 + jitter(), y + 0.5 + jitter() - 0.125, z + 0.5 + jitter(), static_cast<double>(randomFloat()) * 0.2 - 0.1, 0.2,
                            static_cast<double>(randomFloat()) * 0.2 - 0.1, 10, randomFloat() * 6.2831855f);
    }
    // DropExperienceBlock (and the redstone ore, the sculk blocks, the spawner): the points of the block, as orbs at its middle. These ranges are
    // code in the game, not data. Silk touch stops them (its block_experience effect sets 0).
    if (enchantmentLevel(tool, "silk_touch") > 0) return;
    struct XpRange { const char* block; int lo, hi; };
    static constexpr XpRange kXp[] = {{"coal_ore", 0, 2}, {"deepslate_coal_ore", 0, 2}, {"diamond_ore", 3, 7}, {"deepslate_diamond_ore", 3, 7},
                                      {"emerald_ore", 3, 7}, {"deepslate_emerald_ore", 3, 7}, {"lapis_ore", 2, 5}, {"deepslate_lapis_ore", 2, 5},
                                      {"nether_quartz_ore", 2, 5}, {"nether_gold_ore", 0, 1}, {"redstone_ore", 1, 5}, {"deepslate_redstone_ore", 1, 5},
                                      {"sculk", 1, 1}, {"sculk_catalyst", 5, 5}, {"sculk_shrieker", 5, 5}, {"sculk_sensor", 5, 5},
                                      {"calibrated_sculk_sensor", 5, 5}};
    const std::string& name = registry_->type(broken).name;
    int points = 0;
    if (name == "spawner") {
        points = 15 + std::uniform_int_distribution<int>(0, 14)(rng_);
        points += std::uniform_int_distribution<int>(0, 14)(rng_);
    }
    for (const XpRange& r : kXp) {
        if (name == r.block) points = std::uniform_int_distribution<int>(r.lo, r.hi)(rng_);
    }
    if (points > 0) orbs_.award(x + 0.5, y + 0.5, z + 0.5, points);
}

// Player.attack: the item's damage scaled by how far the attack cooldown has come (0.2 to 1), half as much again for a critical hit (falling, in the open, once the cooldown is nearly up),
// a push away that is stronger when sprinting; a weapon wears a little.
// KineticWeapon.damageEntities on held use: every mob along the view from 2 blocks out to the spear's reach (6.5 creative) is stabbed, once per
// 10 ticks each (the cooldown is set before the conditions are tested, as Horizon does).
void GameSession::spearStab() {
    if (!mobSim_ || remote_ || dead_ || info_.gameType == 3) return;
    const auto look = Look{player_.yaw, player_.pitch}.forward();
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    const std::string& item = inventory_.selectedItem().type().name;
    // Player.getKnownSpeed, per second, along the view.
    const double attackerSpeed = (player_.vx * look[0] + player_.vy * look[1] + player_.vz * look[2]) * 20.0;
    // The reach stops at the block the view meets first (a wall hides what is behind it), as the attack's reach does.
    const double reach = std::min(creative() ? 6.5 : 4.5, target_ ? target_->distance : 4.5);
    for (const int id : mobSim_->pickAll(eye, look, 2.0, reach)) {
        const Mob* m = mobSim_->find(id);
        if (m == nullptr) continue;
        const auto last = spearStabbed_.find(id);
        if (last != spearStabbed_.end() && gameTime_ - last->second < 10) continue;
        spearStabbed_[id] = gameTime_;
        const double targetSpeed = ((m->x - m->xo) * look[0] + (m->y - m->yo) * look[1] + (m->z - m->zo) * look[2]) * 20.0;  // the mob's, per second
        const SpearStabEffect stab = spearStabEffect(spearCharge_, item, attackerSpeed, std::max(0.0, attackerSpeed - targetSpeed));
        if (stab.damage > 0.0f) mobSim_->hurt(id, stab.damage, player_.x, player_.z, stab.knockback ? 0.4f : 0.0f, true);
        else if (stab.knockback) mobSim_->push(id, 0.4f, player_.x - m->x, player_.z - m->z);  // (pushed away from the player)
        AdvancementContext c;  // (SpearMobsTrigger: how many this one use has met)
        c.number("count", static_cast<double>(std::count_if(spearStabbed_.begin(), spearStabbed_.end(), [this](const auto& s) { return gameTime_ - s.second < spearCharge_; })));
        advancementEvent("spear_mobs", std::move(c));
    }
}

// Lunge (post_piercing_attack of a jab, every jab as in Horizon's jab()): a dash along the look, the exhaustion, a point of wear and the
// sound of its level. Not in a vehicle, gliding or in water, and a survival player needs 7 food.
void GameSession::spearLungeDash() {
    const ItemStack& held = inventory_.selectedItem();
    const LungeDash dash = spearLunge(held.type().name, enchantmentLevel(held, "lunge"));
    if (dash.impulse <= 0.0 || ridingEntity_ >= 0 || boat_ || player_.isFallFlying() || player_.inWater || !(creative() || player_.foodLevel >= 7)) return;
    const auto look = Look{player_.yaw, player_.pitch}.forward();
    player_.vx += look[0] * dash.impulse;
    player_.vz += look[2] * dash.impulse;
    causeExhaustion(dash.exhaustion);
    damageHeldTool(1);
    playWorldSound("item.spear.lunge_" + std::to_string(dash.sound + 1), SoundSource::Players, 1.0f, 1.0f);
}

float GameSession::attackDelay() { return 20.0f / std::max(0.01f, static_cast<float>(equipment().apply(Attribute::AttackSpeed, 4.0))); }

float GameSession::attackStrength(float partial) { return std::clamp((static_cast<float>(sinceAttack_) + partial) / attackDelay(), 0.0f, 1.0f); }

void GameSession::resetAttackStrength() {
    sinceAttack_ = 0;
    hand_.resetAttackStrength();
}

void GameSession::attackMob(int id) {
    if (const Mob* target = mobSim_ ? mobSim_->find(id) : nullptr) {  // (Player.canHarmPlayer / Team.isAlliedTo: a team-mate with friendly fire off takes no blow)
        const Team* mine = scoreboard_.teamOf(services_.playerName);
        if (mine != nullptr && !mine->friendlyFire && scoreboard_.teamOf(mobScoreHolder(*target)) == mine) return;
    }
    const ItemStack& held = inventory_.selectedItem();
    const float base = std::max(0.0f, static_cast<float>(equipment().apply(Attribute::AttackDamage, 1.0)));
    const float strength = attackStrength(0.5f);
    float effectBonus = 0.0f;
    if (const int s = effects_.level("strength"); s >= 0) effectBonus += 3.0f * static_cast<float>(s + 1);
    if (const int w = effects_.level("weakness"); w >= 0) effectBonus -= 4.0f * static_cast<float>(w + 1);
    float damage = std::max(0.0f, base + effectBonus) * (0.2f + strength * strength * 0.8f);
    // MaceItem.canSmashAttack (falling, not flying): a smash adds its height bonus before the critical hit multiplies the blow (Player.attack).
    const bool smash = held.type().name == "mace" && player_.fallDistance > 1.5 && !player_.flying;
    if (smash) damage += maceSmashDamage(player_.fallDistance, enchantmentLevel(held, "density"));
    const bool strong = strength > 0.9f;
    const bool crit = strong && player_.fallDistance > 0.0 && !player_.onGround && !player_.inWater && !player_.sprinting;
    if (crit) damage *= 1.5f;
    // The weapon's damage enchantments (Player.getEnchantedDamage), scaled by the charge but not by the critical hit: sharpness 0.5 a level
    // plus 0.5, smite against the undead and bane of arthropods against spiders and the like 2.5 a level.
    std::string victim;
    if (mobSim_) {
        if (const Mob* m = mobSim_->find(id)) victim = m->species->id;
    }
    const auto enchantBonus = [&held](const std::string& species) {
        static const char* const kUndead[] = {"zombie", "husk", "drowned", "frostbite", "zombie_villager", "zombified_piglin", "zoglin", "skeleton", "stray", "bogged",
                                              "wither_skeleton", "wither", "phantom", "skeleton_horse", "zombie_horse", "giant", "parched"};
        static const char* const kArthropods[] = {"spider", "cave_spider", "silverfish", "endermite", "bee"};
        float bonus = 0.0f;
        if (const int s = enchantmentLevel(held, "impaling"); s > 0 && sensitiveToImpaling(species)) bonus += 2.5f * static_cast<float>(s);
        if (const int s = enchantmentLevel(held, "sharpness"); s > 0) bonus += 0.5f * static_cast<float>(s) + 0.5f;
        if (const int s = enchantmentLevel(held, "smite"); s > 0 && std::find(std::begin(kUndead), std::end(kUndead), species) != std::end(kUndead)) bonus += 2.5f * static_cast<float>(s);
        if (const int b = enchantmentLevel(held, "bane_of_arthropods"); b > 0 && std::find(std::begin(kArthropods), std::end(kArthropods), species) != std::end(kArthropods)) bonus += 2.5f * static_cast<float>(b);
        return bonus;
    };
    damage += enchantBonus(victim) * strength;
    const bool sprintHit = strong && player_.sprinting;
    // Player.isSweepAttack: a charged sword hit on the ground, not critical, not sprinting, moving slower than 2.5 times the walking speed.
    const double sweepLimit = player_.attributes.movementSpeed * 2.5;
    const bool sweep = strong && !crit && !player_.sprinting && player_.onGround && player_.vx * player_.vx + player_.vz * player_.vz < sweepLimit * sweepLimit &&
                       !held.isEmpty() && held.type().name.ends_with("_sword");
    const std::string sound = sweep ? "entity.player.attack.sweep" : crit ? "entity.player.attack.crit" : strong ? (player_.sprinting ? "entity.player.attack.knockback" : "entity.player.attack.strong") : "entity.player.attack.weak";
    playWorldSound(sound, SoundSource::Players, 1.0f, 1.0f);
    causeExhaustion(0.1f);  // (Player.attack)
    if (mobSim_) {
        std::string species;
        for (const Mob& m : mobSim_->mobs()) {
            if (m.id == id) species = m.species->id;
        }
        // Two pushes, as the game does (LivingEntity.hurtServer: 0.4 away from the player; Player.attack: another 0.5 along where they look when they sprint): the second keeps only half of the first.
        const float knockback = static_cast<float>(std::clamp(equipment().apply(Attribute::AttackKnockback, enchantmentLevel(held, "knockback")), 0.0, 1024.0)) + (sprintHit ? 1.0f : 0.0f);  // (Player.getKnockback: the enchantment, and one for a sprint)
        mobSim_->playerLooting = enchantmentLevel(held, "looting");
        const int breach = enchantmentLevel(held, "breach");
        const Mob* struck = mobSim_->find(id);
        const float healthBefore = struck != nullptr ? struck->health : 0.0f;
        smashing_ = smash;
        const bool landed = mobSim_->hitStand(id, creative()) || mobSim_->hurt(id, damage, player_.x, player_.z, 0.4f, true, false, 0, breach);
        smashing_ = false;
        mobSim_->playerLooting = 0;
        if (struck = landed ? mobSim_->find(id) : nullptr; struck != nullptr && (struck->species->traits & (kMobCart | kMobBoat | kMobCushion | kMobStand)) == 0) {
            // Player.attack: stars for a critical hit, blue ones for an enchanted weapon, a dark heart for every two points it took, the sweep's arc.
            const double middle = struck->y + static_cast<double>(struck->height) * 0.5;
            if (crit) particles_.hitBurst("crit", struck->x, middle, struck->z, struck->width, struck->height);
            if (enchantBonus(species) > 0.0f) particles_.hitBurst("enchanted_hit", struck->x, middle, struck->z, struck->width, struck->height);
            const auto gauss = [this] { return static_cast<double>(randomFloat() + randomFloat() + randomFloat() - 1.5f) * 1.15; };
            for (int hearts = static_cast<int>((healthBefore - std::max(0.0f, struck->health)) * 0.5f); hearts > 0; --hearts)
                particles_.spawn("damage_indicator", struck->x + gauss() * 0.1, middle, struck->z + gauss() * 0.1, gauss() * 0.2, gauss() * 0.2, gauss() * 0.2);
            if (sweep) {
                const double yaw = static_cast<double>(player_.yaw) * 3.14159265358979 / 180.0;
                particles_.spawn("sweep_attack", player_.x - std::sin(yaw), player_.y + 0.9, player_.z + std::cos(yaw), 0.0, 0.0, 0.0);
            }
        }
        if (landed) {
            if (knockback > 0.0f) {
                const double yaw = static_cast<double>(player_.yaw) * 3.14159265358979 / 180.0;
                mobSim_->push(id, 0.5f * knockback, std::sin(yaw), -std::cos(yaw));
                player_.vx *= 0.6, player_.vz *= 0.6;  // (Player.causeExtraKnockback: the push slows whoever gives it and ends the sprint)
                player_.sprinting = false;
            }
            if (smash) {  // MaceItem.hurtEnemy: the fall stops and its landing hurts no more (ponytail: the next fall counts from here, no impulse height)
                const Mob* target = mobSim_->find(id);
                const bool ground = target != nullptr && target->onGround;
                playWorldSound(ground && player_.fallDistance > 5.0 ? "item.mace.smash_ground_heavy" : ground ? "item.mace.smash_ground" : "item.mace.smash_air", SoundSource::Players, 1.0f, 1.0f);
                player_.fallDistance = 0.0;
                // Wind Burst (post_attack, the attacker is the explosion: radius 3.5, its knock 1.2, 1.75 or 2.2 a level); ponytail: the player is only thrown up from their feet, no thrown-player fall counting
                if (const int w = std::min(enchantmentLevel(held, "wind_burst"), 3); w > 0) {
                    static constexpr float kBurst[] = {1.2f, 1.75f, 2.2f};
                    const double knock = static_cast<double>(kBurst[w - 1]);
                    playWorldSound("entity.wind_charge.wind_burst", SoundSource::Players, 1.0f, 1.0f);
                    mobSim_->windPush(player_.x, player_.y, player_.z, 3.5f, knock);
                    player_.vy += knock;
                }
            }
            if (const int f = enchantmentLevel(held, "fire_aspect"); f > 0) {  // its post_attack: the victim burns 4 seconds a level
                if (Mob* m = mobSim_->find(id)) m->burn = std::max(m->burn, 80 * f);
            }
        }
        if (landed && sweep) {  // Player.doSweepAttack: the living things round the target's box within 3 blocks take 1 + Sweeping Edge's ratio of the charged damage
            std::vector<int> around;
            if (const Mob* target = mobSim_->find(id)) {
                Aabb area = target->box();
                area.minX -= 1.0, area.maxX += 1.0, area.minY -= 0.25, area.maxY += 0.25, area.minZ -= 1.0, area.maxZ += 1.0;
                for (const Mob& m : mobSim_->mobs()) {
                    const double dx = m.x - player_.x, dy = m.y - player_.y, dz = m.z - player_.z;
                    if (m.id == id || m.dead() || (m.species->traits & (kMobCart | kMobBoat | kMobCushion)) != 0 || m.tamed || !m.box().intersects(area) ||
                        dx * dx + dy * dy + dz * dz >= 9.0)
                        continue;
                    around.push_back(m.id);
                }
            }
            const int edge = enchantmentLevel(held, "sweeping_edge");
            const float ratio = static_cast<float>(std::clamp(equipment().apply(Attribute::SweepingDamageRatio, edge > 0 ? static_cast<double>(edge) / (edge + 1) : 0.0), 0.0, 1.0));
            const float sweepBase = 1.0f + ratio * std::max(0.0f, base + effectBonus) * (0.2f + strength * strength * 0.8f);
            const double yaw = static_cast<double>(player_.yaw) * 3.14159265358979 / 180.0;
            for (const int other : around) {
                const Mob* m = mobSim_->find(other);
                if (m == nullptr) continue;
                if (mobSim_->hurt(other, (sweepBase + enchantBonus(m->species->id)) * strength, player_.x, player_.z, 0.0f, true)) mobSim_->push(other, 0.4f, std::sin(yaw), -std::cos(yaw));
            }
        }
        if (const Mob* after = landed ? mobSim_->find(id) : nullptr) addStat("custom/damage_dealt", std::lround((healthBefore - std::max(0.0f, after->health)) * 10.0f));
    }
    if (held.type().maxDamage > 0 && held.type().attackDamageBonus > 0.0f) addStat("used/" + held.type().name);  // (ItemStack.hurtEnemy)
    if (!creative()) damageHeldTool(held.type().maxDamage > 0 && held.type().attackDamageBonus > 0.0f ? 1 : 0);
}

// ArmorStandItem.useOn: on the side of a block that is not its bottom, the stand goes in the cell in front of that side (if it is
// replaceable), facing the way the player looks; one is used up (not in creative). Its box (0.5 by 1.975) must meet no solid block of
// the two cells it fills, nor a mob or the player (ArmorStandItem.useOn: isUnobstructed). ponytail: items and orbs do not block it,
// no small stand (a sneaking player makes none: Horizon has none).
bool GameSession::placeArmorStand(const BlockHit& hit) {
    if (!mobSim_ || hit.face == kDown) return false;
    const std::array<int, 3> at = hit.placePosition();
    if (!registry_->state(renderer_.level().block(at[0], at[1], at[2])).has(kStateReplaceable)) return false;
    const Aabb room = {at[0] + 0.25, static_cast<double>(at[1]), at[2] + 0.25, at[0] + 0.75, at[1] + 1.975, at[2] + 0.75};
    for (int dy = 0; dy < 2; ++dy) {
        for (const Aabb& box : collisionShapes().boxes(renderer_.level().block(at[0], at[1] + dy, at[2]))) {
            if (box.moved(at[0], at[1] + dy, at[2]).intersects(room)) return false;
        }
    }
    if (player_.boundingBox().intersects(room) || mobSim_->occupied(room)) return false;
    Mob* stand = mobSim_->spawn("armor_stand", at[0] + 0.5, at[1], at[2] + 0.5, true);
    if (stand == nullptr) return false;
    stand->yaw = stand->yawo = std::floor(player_.yaw / 45.0f + 0.5f) * 45.0f;
    const std::array<double, 3> where = {at[0] + 0.5, static_cast<double>(at[1]), at[2] + 0.5};
    playWorldSound("entity.armor_stand.place", SoundSource::Blocks, 0.75f, 0.8f, &where);
    if (!creative()) {
        ItemStack& held = inventory_.selectedItem();
        held.shrink(1);
        if (held.isEmpty()) held = ItemStack();
    }
    swingArm();
    return true;
}

void GameSession::damageHeldTool(int amount) { wearItem(inventory_.selectedItem(), amount, false); }

void GameSession::wearItem(ItemStack& stack, int amount, bool armour) {
    if (stack.isEmpty() || !stack.isDamageable() || amount <= 0) return;
    if (const int u = enchantmentLevel(stack, "unbreaking"); u > 0) {  // unbreaking's item_damage (remove_binomial)
        const float chance = (armour ? 0.4f : 1.0f) * static_cast<float>(u) / static_cast<float>(u + 1);
        int kept = 0;
        for (int i = 0; i < amount; ++i) kept += randomFloat() < chance ? 1 : 0;
        amount -= kept;
        if (amount <= 0) return;
    }
    stack.damage += amount;
    if (stack.damage >= stack.maxDamage()) {  // worn out: it breaks, with its sound
        stack = ItemStack();
        playWorldSound("entity.item.break", SoundSource::Players, 0.8f, 0.8f + 0.4f * randomFloat());
    }
}

void GameSession::breakBlockAt(int x, int y, int z, bool survival, bool byHand) {
    const Block broken = renderer_.level().block(x, y, z);
    // (DoublePlantBlock.playerWillDestroy: a tall grass drops before it goes, while its loot still finds the other half)
    if (const std::string& nest = registry_->type(broken).name; mobSim_ && !remote_ && (nest == "bee_nest" || nest == "beehive") && advancementWaits("bee_nest_destroyed")) {
        AdvancementContext c;
        c.is("blocks", nest).number("num_bees_inside", static_cast<double>(std::count_if(mobSim_->mobs().begin(), mobSim_->mobs().end(), [&](const Mob& m) { return !m.dead() && m.inHive > 0 && m.hive == std::array<int, 3>{x, y, z}; })));
        if (const int silk = enchantmentLevel(inventory_.selectedItem(), "silk_touch"); silk > 0) c.is("item.predicates.enchantments.enchantments", "silk_touch").number("item.predicates.enchantments.levels", silk);
        advancementEvent("bee_nest_destroyed", std::move(c));
    }
    const bool dropsFirst = registry_->type(broken).name == "tall_grass" || registry_->type(broken).name == "large_fern";
    if (dropsFirst && survival && !remote_ && gameRuleOn("block_drops")) collectDrop(broken, x, y, z, inventory_.selectedItem(), true);
    setBlock(x, y, z, remote_ ? Block::Air : waterLeftBy(broken));
    if (!registry_->isAir(broken) && !dampensVibrations(broken)) vibration(x + 0.5, y + 0.5, z + 0.5, 12);  // (GameEvent.BLOCK_DESTROY)
    if (byHand) swingArm();
    if (registry_->isAir(broken)) return;
    // (BeehiveBlock.playerDestroy: the bees come out angry, unless silk touch takes them along: collectDrop)
    if (const std::string& n = registry_->type(broken).name; mobSim_ && (n == "beehive" || n == "bee_nest") && !(survival && enchantmentLevel(inventory_.selectedItem(), "silk_touch") > 0))
        mobSim_->angerBees(x, y, z, true);
    if (byHand && mobSim_ && !remote_ && blockTags_ && blockTags_->contains("guarded_by_piglins", registry_->state(broken).block)) mobSim_->angerPiglins(player_.x, player_.y, player_.z);
    particles_.blockBroken(broken, x, y, z, services_.options.particles);
    if (byHand) ++stats_["mined/" + registry_->type(broken).name];
    if (physics_ && !remote_ && isBlockNamed(broken, "frosted_ice")) physics_->frostedIceGone(x, y, z);
    if (survival) causeExhaustion(0.005f);  // (Player.destroyBlock's food exhaustion)
    {  // the break sound of the block, heard where it was (a fire put out hisses instead)
        const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
        const BlockType& type = registry_->type(broken);
        if (behaviours_ && behaviours_->isFire(registry_->state(broken).block)) {
            playWorldSound("block.fire.extinguish", SoundSource::Blocks, 0.5f, 2.6f + (randomFloat() - randomFloat()) * 0.8f, &where);
        } else {
            playBlockSound(broken, "break", breakOrPlaceMix(type.soundVolume, type.soundPitch), SoundSource::Blocks, &where);
        }
    }
    // (ShulkerBoxBlock.playerWillDestroy: in creative too, one with something in it comes out as an item)
    if (!survival && !remote_ && brokenStorage_ && brokenStorage_->at == std::array<int, 3>{x, y, z} && !brokenStorage_->contents.empty()) collectDrop(broken, x, y, z, ItemStack(), true);
    if (!byHand && !remote_ && gameRuleOn("block_drops")) collectDrop(broken, x, y, z, ItemStack(), true);  // (Level.destroyBlock with its drops, by no tool)
    if (!survival || remote_ || !gameRuleOn("block_drops")) return;  // (on a server the loot is the server's)
    const ItemStack tool = inventory_.selectedItem();
    if (!dropsFirst) collectDrop(broken, x, y, z, tool, !mining_ || mining_->correctForDrops(tool, broken));
    // IceBlock.playerDestroy: over water or anything solid it leaves water, unless silk touch took it (not in the Nether; packed, blue and brittle ice leave none).
    if (const std::string& ice = registry_->type(broken).name; (ice == "ice" || ice == "frosted_ice") && !rules().waterEvaporates && enchantmentLevel(tool, "silk_touch") == 0) {
        if (const StateInfo& below = registry_->state(renderer_.level().block(x, y - 1, z)); below.has(kStateLiquid) || below.has(kStateFullCollision)) setBlock(x, y, z, registry_->find("water").value_or(Block::Air));
    }
    // InfestedBlock.spawnAfterBreak: a silverfish comes out of it, unless silk touch took the block whole (#prevents_infested_spawns). Whatever the
    // tool, as the game does.
    // ponytail: the silverfish has no spawn animation (Horizon's spawnInfestation has one). A blast and a wither spawn theirs too (infestedBreak, witherBreak).
    if (mobSim_ && registry_->type(broken).name.starts_with("infested_") && enchantmentLevel(tool, "silk_touch") == 0) mobSim_->spawn("silverfish", x + 0.5, y, z + 0.5, false);
    // Item.mineBlock: a tool wears by one use (more for some) from a block that was not instant to dig.
    if (!tool.isEmpty() && tool.type().isTool) addStat("used/" + tool.type().name);
    if (!tool.isEmpty() && tool.type().isTool && registry_->state(broken).hardness() != 0.0f) damageHeldTool(tool.type().toolDamagePerBlock);
}

// HoeItem.TILLABLES: grass, a path and dirt to farmland, coarse dirt to dirt, rooted dirt to dirt (hanging roots dropped), with air above
// (not from below). ShovelItem.FLATTENABLES: grass, dirt, podzol, coarse and rooted dirt, mycelium to a path, with air above (not from
// below); a lit campfire put out. AxeItem: strip a log, wood, stem, hyphae or bamboo block; else scrape copper a stage younger; else take the
// wax off. HoneycombItem: wax copper. Each wears the tool by 1 (the honeycomb is used up), not in creative.
std::optional<Block> GameSession::withSameProperties(Block from, const std::string& to) const {
    const auto block = registry_->find(to);
    if (!block) return std::nullopt;
    Block next = *block;
    for (const BlockProperty& prop : registry_->type(static_cast<int>(registry_->state(from).block)).properties) next = registry_->with(next, prop.name, registry_->get(from, prop.name));
    return next;
}

std::optional<Block> GameSession::waxedForm(Block b) const {
    const std::string& name = registry_->type(b).name;
    if (name.find("copper") == std::string::npos || name.starts_with("waxed_") || name.find("ore") != std::string::npos || name == "raw_copper_block") {
        return std::nullopt;
    }
    return withSameProperties(b, "waxed_" + name);
}

bool GameSession::useToolOnBlock(const std::string& item, const BlockHit& hit) {
    const Block b = renderer_.level().block(hit.x, hit.y, hit.z);
    const std::string& name = registry_->type(b).name;
    const auto copy = [&](const std::string& to) { return withSameProperties(b, to); };
    const std::array<double, 3> where = {hit.x + 0.5, hit.y + 0.5, hit.z + 0.5};
    const bool airAbove = registry_->isAir(renderer_.level().block(hit.x, hit.y + 1, hit.z)), fromBelow = hit.face == 3;  // (face 3: the bottom)
    std::optional<Block> next;
    const char* sound = nullptr;
    bool tool = true;
    // CompassItem.useOn: a compass used on a lodestone tracks it (in the dimension it is in). The tracker is written as text, the
    // way the picture reads it back (trackedLodestone); a stack of compasses gives one of them the tracker.
    if (item == "compass" && name == "lodestone") {
        const std::string tracker = std::string("{target:{dimension:\"") + dimensionId(dimension_) + "\",pos:[I;" + std::to_string(static_cast<int>(hit.x)) + "," +
                                    std::to_string(static_cast<int>(hit.y)) + "," + std::to_string(static_cast<int>(hit.z)) + "]},tracked:1b}";
        ItemStack& held = inventory_.selectedItem();
        if (held.count <= 1 || creative()) {  // ponytail: in creative every compass of a stack tracks it, not just one
            held.components = editComponents(held.components, {}, "lodestone_tracker", tracker);
        } else {
            ItemStack one = held.split(1);
            one.components = editComponents(one.components, {}, "lodestone_tracker", tracker);
            if (!inventory_.add(one)) dropFromPlayer(one, false);
        }
        playWorldSound("item.lodestone_compass.lock", SoundSource::Blocks, 1.0f, 1.0f, &where);
        swingArm();
        placeCooldown_ = kRepeatDelay;
        return true;
    }
    // BeehiveBlock.useItemOn: a full hive (honey level 5) gives 3 honeycomb to shears or a honey bottle for a glass bottle and is emptied; with
    // no campfire within 5 under it (CampfireBlock.isSmokeyPos) its bees come out angry and those near turn on the player.
    if ((item == "shears" || item == "glass_bottle") && (name == "beehive" || name == "bee_nest") && registry_->get(b, "honey_level") == "5") {
        const bool shears = item == "shears";
        if (const auto got = itemRegistry().find(shears ? "honeycomb" : "honey_bottle")) {
            ItemStack stack(*got, shears ? 3 : 1);
            if (shears) itemEntities_.spawn(std::move(stack), hit.x + 0.5, hit.y + 1.0, hit.z + 0.5, 0.0, 0.2, 0.0, 10, 0.0f);
            else {
                if (!creative()) {
                    inventory_.selectedItem().shrink(1);
                    if (inventory_.selectedItem().isEmpty()) inventory_.selectedItem() = ItemStack();
                }
                if (!inventory_.add(stack)) dropFromPlayer(stack, false);
            }
        }
        if (shears && !creative()) damageHeldTool(1);
        playWorldSound(shears ? "block.beehive.shear" : "item.bottle.fill", SoundSource::Blocks, 1.0f, 1.0f, &where);
        setBlock(hit.x, hit.y, hit.z, registry_->with(b, "honey_level", "0"));
        if (!smokeUnder(hit.x, hit.y, hit.z) && mobSim_) mobSim_->angerBees(hit.x, hit.y, hit.z, true);
        swingArm();
        placeCooldown_ = kRepeatDelay;
        return true;
    }
    if (item == "potion" && !fromBelow && (name == "dirt" || name == "coarse_dirt" || name == "rooted_dirt") && potionOf(inventory_.selectedItem()) == "water") {  // PotionItem.useOn
        const auto mud = registry_->find("mud");
        if (!mud) return false;
        setBlock(hit.x, hit.y, hit.z, *mud);
        playWorldSound("entity.generic.splash", SoundSource::Blocks, 1.0f, 1.0f, &where);
        playWorldSound("item.bottle.empty", SoundSource::Blocks, 1.0f, 1.0f, &where);
        if (const auto glass = itemRegistry().find("glass_bottle"); glass && !creative()) {
            inventory_.selectedItem().shrink(1);
            if (inventory_.selectedItem().isEmpty()) inventory_.selectedItem() = ItemStack(*glass, 1);
            else if (ItemStack empty(*glass, 1); !inventory_.add(empty)) dropFromPlayer(empty, false);
        }
        swingArm();
        placeCooldown_ = kRepeatDelay;
        return true;
    }
    if (item.ends_with("_hoe")) {
        if (fromBelow || !airAbove) return false;
        if (name == "grass_block" || name == "dirt_path" || name == "dirt") next = registry_->find("farmland");
        else if (name == "coarse_dirt") next = registry_->find("dirt");
        else if (name == "rooted_dirt") {
            next = registry_->find("dirt");
            if (const auto roots = itemRegistry().find("hanging_roots")) itemEntities_.spawn(ItemStack(*roots, 1), where[0], hit.y + 1.1, where[2], 0.0, 0.1, 0.0, 10, randomFloat() * 6.2831855f);
        }
        sound = "item.hoe.till";
    } else if (item.ends_with("_shovel")) {
        if ((name.find("campfire") != std::string::npos) && registry_->get(b, "lit") == "true") {
            next = registry_->with(b, "lit", "false");
            sound = "entity.generic.extinguish_fire";
        } else if (!fromBelow && airAbove && (name == "grass_block" || name == "dirt" || name == "podzol" || name == "coarse_dirt" || name == "mycelium" || name == "rooted_dirt")) {
            next = registry_->find("dirt_path");
            sound = "item.shovel.flatten";
        }
    } else if (item.ends_with("_axe")) {
        const bool strippable = !name.starts_with("stripped_") &&
                                (name.ends_with("_log") || name.ends_with("_wood") || name.ends_with("_stem") || name.ends_with("_hyphae") || name == "bamboo_block");
        if (strippable) {
            next = copy("stripped_" + name);
            sound = "item.axe.strip";
        } else if (name.find("copper") != std::string::npos && name.find("ore") == std::string::npos && name != "raw_copper_block") {
            if (name.starts_with("waxed_")) {
                next = copy(name.substr(6));
                sound = "item.axe.wax_off";
            } else {
                if (const std::string less = scrapedCopper(name); !less.empty()) {
                    next = copy(less);
                    sound = "item.axe.scrape";
                }
            }
        }
    } else if (item == "shears" && (name == "kelp" || name == "cave_vines" || name == "weeping_vines" || name == "twisting_vines") && registry_->get(b, "age") != "25") {
        next = registry_->with(b, "age", "25");  // (ShearsItem.useOn: the tip is cut and grows no further)
        sound = "block.growing_plant.crop";
    } else if (item == "honeycomb" && waxedForm(b)) {
        next = waxedForm(b);
        sound = "item.honeycomb.wax_on";
        tool = false;
    }
    if (!next || *next == b || sound == nullptr) return false;
    usedOnBlock(item, hit.x, hit.y, hit.z);  // (AxeItem and HoneycombItem tell it with the block as it still is; interact() tells it again afterwards)
    setBlock(hit.x, hit.y, hit.z, *next);
    playWorldSound(sound, SoundSource::Blocks, 1.0f, 1.0f, &where);
    if (!creative()) {
        if (tool) damageHeldTool(1);
        else {
            inventory_.selectedItem().shrink(1);
            if (inventory_.selectedItem().isEmpty()) inventory_.selectedItem() = ItemStack();
        }
    }
    swingArm();
    placeCooldown_ = kRepeatDelay;
    return true;
}

// FlintAndSteelItem.useOn / FireChargeItem.useOn, and TntBlock.useItemOn for TNT: the block clicked decides.
bool GameSession::useFireStarter(const std::string& item, const BlockHit& hit) {
    if (!physics_ || !behaviours_) return false;
    const bool flint = item == "flint_and_steel";
    const Block clicked = renderer_.level().block(hit.x, hit.y, hit.z);
    const int index = registry_->state(clicked).block;
    const std::array<double, 3> where = {hit.x + 0.5, hit.y + 0.5, hit.z + 0.5};
    const auto spend = [&] {
        if (creative()) return;
        if (flint) {
            damageHeldTool(1);
        } else {
            ItemStack& held = inventory_.selectedItem();
            held.shrink(1);
            if (held.isEmpty()) held = ItemStack();
        }
    };
    if (behaviours_->isTnt(index)) {  // the TNT is lit where it stands: it becomes primed TNT
        setBlock(hit.x, hit.y, hit.z, Block::Air);
        physics_->primeTnt(hit.x, hit.y, hit.z);
        swingArm();
        spend();
        return true;
    }
    const std::string& name = registry_->type(index).name;
    if ((name.find("campfire") != std::string::npos || name.find("candle") != std::string::npos) && registry_->get(clicked, "lit") == "false" &&
        registry_->get(clicked, "waterlogged") != "true") {  // CampfireBlock.canLight, CandleBlock.canLight
        setBlock(hit.x, hit.y, hit.z, registry_->with(clicked, "lit", "true"));
        playWorldSound(flint ? "item.flintandsteel.use" : "item.firecharge.use", SoundSource::Blocks, 1.0f, flint ? randomFloat() * 0.4f + 0.8f : (randomFloat() - randomFloat()) * 0.2f + 1.0f, &where);
        swingArm();
        spend();
        return true;
    }
    const std::array<int, 3> at = hit.placePosition();
    if (!physics_->canPlaceFireAt(at[0], at[1], at[2]) && !fireLightsPortal(at[0], at[1], at[2])) return false;
    const std::array<double, 3> fireAt = {at[0] + 0.5, at[1] + 0.5, at[2] + 0.5};
    playWorldSound(flint ? "item.flintandsteel.use" : "item.firecharge.use", SoundSource::Blocks, 1.0f, flint ? randomFloat() * 0.4f + 0.8f : (randomFloat() - randomFloat()) * 0.2f + 1.0f, &fireAt);
    setBlock(at[0], at[1], at[2], physics_->fireStateAt(at[0], at[1], at[2]));
    swingArm();
    spend();
    return true;
}

void GameSession::swingArm() {
    ++useActs_;
    hand_.swing(offhandPass_);
    if (remote_) remote_->sendSwing();
}

// MultiPlayerGameMode.stopDestroyBlock: a dig that is let go of before it is done is told to the server as aborted.
void GameSession::stopDigging(bool abort) {
    if (abort && digPos_ && remote_) remote_->sendDig(net::kAbortDestroy, (*digPos_)[0], (*digPos_)[1], (*digPos_)[2], digFace_);
    digPos_.reset();
    digProgress_ = 0.0f;
    digTicks_ = 0;
}

// Survival digging, as MultiPlayerGameMode does it. The click starts it (a block that is instant to dig goes at once); each game tick after that takes
// another share off the block until it is gone, then comes a pause of 5 ticks. Aiming at another block, or another item in the hand, starts over.
void GameSession::digSurvival(double dt, bool fresh) {
    ItemStack& tool = inventory_.selectedItem();
    if (!target_ || (digPos_ && (*digPos_ != std::array<int, 3>{target_->x, target_->y, target_->z} || digItem_ != tool.item))) stopDigging();
    if (!target_) return;
    const std::array<int, 3> pos = {target_->x, target_->y, target_->z};
    // Player.getDestroySpeed's effects: haste 20 % a level faster, mining fatigue 0.3 ^ level slower
    float effectSpeed = 1.0f;
    if (const int h = std::max(effects_.level("haste"), effects_.level("conduit_power")); h >= 0) effectSpeed *= 1.0f + 0.2f * static_cast<float>(h + 1);  // (a conduit's power counts as haste)
    if (const int f = effects_.level("mining_fatigue"); f >= 0) effectSpeed *= f == 0 ? 0.3f : f == 1 ? 0.09f : f == 2 ? 0.0027f : 8.1e-4f;
    // (submerged_mining_speed: a fifth; aqua affinity makes it whole)
    if (player_.isUnderWater()) effectSpeed *= static_cast<float>(std::clamp(equipment().apply(Attribute::SubmergedMiningSpeed, enchantmentLevel(inventory_.item(Inventory::kHead), "aqua_affinity") == 0 ? 0.2 : 1.0), 0.0, 20.0));
    const float breakSpeed = std::max(0.0f, static_cast<float>(equipment().apply(Attribute::BlockBreakSpeed, 1.0)));
    const float efficiency = static_cast<float>(equipment().apply(Attribute::MiningEfficiency, 0.0));
    const auto perTick = [&](Block b) { return mining_ ? mining_->progressPerTick(tool, b, player_.onGround, false, efficiency) * effectSpeed * breakSpeed : 1.0f; };
    if (fresh) digClock_ = 0.0;
    digClock_ += dt;
    int ticks = static_cast<int>(digClock_ / kTickSeconds);
    digClock_ -= ticks * kTickSeconds;
    for (; ticks > 0 && digDelay_ > 0; --ticks) --digDelay_;  // (the pause only runs while the button is held)
    if (!digPos_) {
        const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
        if (registry_->isAir(block) || pos[1] <= kMinY) return;
        if (digDelay_ > 0 && !fresh) return;
        digFace_ = target_->face;
        if (remote_) remote_->sendDig(net::kStartDestroy, pos[0], pos[1], pos[2], digFace_);  // (START_DESTROY_BLOCK, also for a block that goes at once)
        if (!remote_ && !creative() && redstone_ && redstone_->strike(pos[0], pos[1], pos[2])) addStat("custom/play_noteblock");
        if (perTick(block) >= 1.0f) {
            breakBlockAt(pos[0], pos[1], pos[2], true);
            return;
        }
        if (!creative() && teleportDragonEgg(pos[0], pos[1], pos[2])) return swingArm();
        lightOre(pos[0], pos[1], pos[2]);
        digPos_ = pos;
        digProgress_ = 0.0f;
        digTicks_ = 0;
        digItem_ = tool.item;
        swingArm();
        return;
    }
    for (; ticks > 0 && digPos_; --ticks) {
        const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
        if (registry_->isAir(block)) {
            stopDigging();
            break;
        }
        digProgress_ += perTick(block);
        if (digTicks_ % 4 == 0) {  // the hit sound, every fourth tick: quieter and lower than the break
            const std::array<double, 3> where = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
            const BlockType& type = registry_->type(block);
            playBlockSound(block, "hit", {(type.soundVolume + 1.0f) / 8.0f, type.soundPitch * 0.5f}, SoundSource::Blocks, &where);
        }
        ++digTicks_;
        swingArm();
        if (digProgress_ >= 1.0f) {
            if (remote_) remote_->sendDig(net::kStopDestroy, pos[0], pos[1], pos[2], digFace_);  // STOP_DESTROY_BLOCK: the block is done
            breakBlockAt(pos[0], pos[1], pos[2], true);
            stopDigging(false);
            digDelay_ = 5;
        }
    }
}

// Whether water or lava is met along the look before a block is (`source`: only a whole one, which a bucket takes).
bool GameSession::seesFluid(const std::array<double, 3>& eye, const std::array<double, 3>& look, bool source) const {
    const double reach = std::min(5.0, target_ ? target_->distance : 5.0);
    for (double t = 0.0; t <= reach; t += 0.05) {
        const Block b = renderer_.level().block(static_cast<int>(std::floor(eye[0] + look[0] * t)), static_cast<int>(std::floor(eye[1] + look[1] * t)), static_cast<int>(std::floor(eye[2] + look[2] * t)));
        if (registry_->isAir(b)) continue;
        const StateInfo& info = registry_->state(b);
        if (info.has(kStateLiquid) ? !source || info.fluidLevel == 0 : info.has(kStateWater)) return true;
    }
    return false;
}

// Minecraft.startUseItem's go for one hand on a server: the thing under the crosshair or the block aimed at gets the click, then the item in the hand is
// used, whatever it is and in adventure mode too (a lobby's compass opens the server's menu). The server decides what each does; what the game would do before the
// answer (predictEntityUse and the rest) says whether the arm swings and the next thing is tried. True when a block in the hand is to be put down here at once.
bool GameSession::useOnServer(const std::array<double, 3>& eye, const std::array<double, 3>& look) {
    const ItemStack& held = inventory_.selectedItem();
    const bool ready = held.isEmpty() || !gItemCooldown || gItemCooldown(held) <= 0.0f;  // (ItemCooldowns: an item still cooling down does nothing)
    UseHand hand{&held, offhandPass_, player_.sneaking, creative(), remote_->selfEntity(), remote_->selfId()};
    const auto answered = [&](UseResult result) {
        if (result == UseResult::Success) swingArm();
        return result == UseResult::Success || result == UseResult::Consume;
    };
    placeCooldown_ = kRepeatDelay;
    double distance = 0.0;
    const int entity = entityUnderCrosshair(eye, look, std::min(3.0, target_ ? target_->distance : 3.0), &distance);
    const auto found = entity >= 0 ? remote_->players().find(entity) : remote_->players().end();
    if (found != remote_->players().end()) {  // MultiPlayerGameMode.interact
        const net::RemotePlayer& thing = found->second;
        const double hx = eye[0] + look[0] * distance, hy = eye[1] + look[1] * distance, hz = eye[2] + look[2] * distance;
        const double px = thing.xo + (thing.x - thing.xo) * partialTick_, py = thing.yo + (thing.y - thing.yo) * partialTick_, pz = thing.zo + (thing.z - thing.zo) * partialTick_;
        remote_->sendInteract(entity, hx - px, hy - py, hz - pz, player_.sneaking, offhandPass_);
        const std::string* kind = remote_->isPlayerEntity(thing) ? nullptr : remote_->mobName(thing.type);
        const bool ridden = std::any_of(remote_->players().begin(), remote_->players().end(), [&](const auto& other) { return other.second.vehicle == entity; });
        if (ready && answered(predictEntityUse(kind != nullptr ? std::string_view(*kind) : std::string_view("player"), thing, ridden, hand))) {
            useAnswered_ = true;
            return false;
        }
        target_.reset();  // (the block behind it is not clicked)
    }
    if (target_) {  // MultiPlayerGameMode.useItemOn
        remote_->sendUseItemOn(target_->x, target_->y, target_->z, target_->face, eye[0] + look[0] * target_->distance - target_->x, eye[1] + look[1] * target_->distance - target_->y,
                               eye[2] + look[2] * target_->distance - target_->z, offhandPass_);
        const Block at = renderer_.level().block(target_->x, target_->y, target_->z);
        const std::string& name = registry_->type(at).name;
        const auto property = [&](const char* which) { return std::string_view(registry_->get(at, which)); };
        const bool passes = player_.sneaking && (!held.isEmpty() || !inventory_.offhand().isEmpty());  // (sneaking with something in a hand: past the block's own use)
        UseResult result = passes ? UseResult::Pass : predictBlockUse(name, property, hand, target_->face);
        if (result == UseResult::Pass && ready && !held.isEmpty() && info_.gameType != 2) {
            const auto planted = [&](const std::string& food) {  // (food that is a plant's seed too: eaten where it doesn't grow)
                if (food == "glow_berries") return target_->face == 0;
                if (target_->face != 1) return false;
                return food == "sweet_berries" ? name == "farmland" || name == "grass_block" || name == "podzol" || name == "moss_block" || name.ends_with("dirt") : name == "farmland";
            };
            if (held.type().blockIndex >= 0 && (!held.type().consumable || planted(held.type().name))) {
                useAnswered_ = true;  // (BlockItem.useOn: put down below, or not at all; either way the click ends)
                return true;
            }
            result = predictItemOnBlock(name, property, hand, target_->face, registry_->isAir(renderer_.level().block(target_->x, target_->y + 1, target_->z)));
        }
        if (heldInUse(held) && result == UseResult::Consume && held.type().name == "brush") usingRemote_ = true;
        if (answered(result) || result == UseResult::Fail) {
            useAnswered_ = true;
            return false;
        }
    }
    if (held.isEmpty()) return false;
    remote_->sendUseItem(player_.yaw, player_.pitch, offhandPass_);  // MultiPlayerGameMode.useItem
    if (!ready) return false;
    const std::string& name = held.type().name;
    ItemUse how;
    how.canEat = canConsume(held);
    how.seesFluid = seesFluid(eye, look, !name.ends_with("_boat") && !name.ends_with("_raft")) || (target_ && (name.ends_with("_boat") || name.ends_with("_raft")));
    how.onBlock = target_.has_value();
    how.gliding = player_.isFallFlying();
    for (int i = 0; i < Inventory::kMainSize && !how.hasArrow; ++i) how.hasArrow = !inventory_.item(i).isEmpty() && inventory_.item(i).type().name.ends_with("arrow");
    how.hasArrow = how.hasArrow || (!inventory_.offhand().isEmpty() && (inventory_.offhand().type().name.ends_with("arrow") || (name == "crossbow" && inventory_.offhand().type().name == "firework_rocket")));
    if (!answered(predictItemUse(hand, how))) return false;
    useAnswered_ = true;
    if (name == "writable_book") (void)openWritableBook();  // (its editor is this game's; a written one the server opens)
    if (heldInUse(held)) {  // (held, not clicked: letting go is told too)
        usingRemote_ = true;
        if (name == "spyglass") startUsingSpyglass();
        else if (held.type().consumable) startUsingItem();  // (the bites are heard and the hand brings it up while the server counts)
    }
    return false;
}

// Minecraft.startUseItem: a right click is tried with the main hand, then (when that hand did nothing with it) with the off hand: the off
// hand's stack goes into the hand slot for its go, so every use below works on it, and its swing is drawn on the off hand.
// ponytail: "did nothing" is "no swing and no use started" (a food that cannot be eaten or a bow without arrows passes the click on,
// where the game stops). On a server useOnServer says (useAnswered_).
void GameSession::interact(double dt, bool active) {
    struct Predicting {
        bool& on;
        ~Predicting() { on = false; }
    } const act{predicting_};
    predicting_ = remote_ != nullptr;
    const int acts = useActs_;
    const bool ready = placeCooldown_ - dt <= 0.0;
    const ByHand hand(byHand_);
    const bool click = active && ready && !remote_ && isDown("key.use") && advancementWaits("item_used_on_block");
    std::string used = click && !inventory_.selectedItem().isEmpty() ? inventory_.selectedItem().type().name : std::string();
    useAnswered_ = false;
    // Stats.ITEM_USED, which data packs listen to (minecraft.used:...): what was held went down by one or wore while something was done with it.
    // ponytail: what is not used up is not seen in creative, but for blocks.
    struct Hand {
        const ItemType* type = nullptr;
        int count = 0, damage = 0;
    };
    const auto hold = [&]() -> Hand {
        const ItemStack& h = inventory_.selectedItem();
        return !active || !ready || remote_ || h.isEmpty() || !isDown("key.use") ? Hand{} : Hand{&h.type(), h.count, h.damage};
    };
    const auto countUse = [&](const Hand& was) {
        const ItemStack& h = inventory_.selectedItem();
        if (was.type != nullptr && useActs_ != acts && (h.isEmpty() || &h.type() != was.type || h.count < was.count || h.damage > was.damage)) addStat("used/" + was.type->name);
    };
    Hand was = hold();
    if (was.type != nullptr && was.type->name.ends_with("_on_a_stick") && gameTime_ >= stickUsedAt_) {  // (FoodOnAStickItem.use counts whatever comes of it: how many packs know a right click)
        stickUsedAt_ = gameTime_ + 4;
        addStat("used/" + was.type->name);
        was.type = nullptr;
    }
    interactPass(dt, active);
    countUse(was);
    if (click && useActs_ != acts && target_) usedOnBlock(used, target_->x, target_->y, target_->z);
    if (useAnswered_) return;
    if (!active || !ready || usingRemote_ || !useHeld_ || useActs_ != acts || usingItem_ || bowTicks_ >= 0 || crossbowTicks_ >= 0 || tridentTicks_ >= 0 || shieldTicks_ >= 0 || usingSpyglass_ || inventory_.offhand().isEmpty()) return;
    std::swap(inventory_.selectedItem(), inventory_.offhand());
    offhandPass_ = true;
    placeCooldown_ = 0.0;
    used = inventory_.selectedItem().type().name;
    was = hold();
    interactPass(dt, active);
    countUse(was);
    if (click && useActs_ != acts && target_) usedOnBlock(used, target_->x, target_->y, target_->z);
    offhandPass_ = false;
    std::swap(inventory_.selectedItem(), inventory_.offhand());
}

void GameSession::interactPass(double dt, bool active) {
    const auto look = Look{player_.yaw, player_.pitch}.forward();
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    target_ = raycastBlocks(renderer_.level(), eye, look, equipment().apply(Attribute::BlockReach, kReach));
    if (!offhandPass_) {
        breakCooldown_ = std::max(0.0, breakCooldown_ - dt);
        placeCooldown_ = std::max(0.0, placeCooldown_ - dt);
    }
    if (!active) {  // a screen open lets go of a toggled key
        attackLatched_ = useLatched_ = attackRawO_ = useRawO_ = false;
        useHeld_ = false;
        attackStale_ = useStale_ = true;
        if (usingSpyglass_) stopUsingSpyglass();
        return;
    }
    // Spectators do nothing; adventure players cannot break or place blocks (on a server they can still hit).
    if (info_.gameType == 3) {  // (but a click on a mob looks through its eyes: Player.attack for a spectator)
        const bool click = isDown("key.attack");
        if (click && !attackRawO_ && camera_ == 0) {
            const double reach = std::min(3.0, target_ ? target_->distance : 3.0);
            if (remote_) {
                if (const int entity = entityUnderCrosshair(eye, look, reach); entity >= 0) remote_->sendSpectatorAction(entity);
            } else if (const int mob = mobSim_ ? mobSim_->pick(eye, look, reach) : -1; mob > 0) {
                camera_ = mob;
            }
        }
        attackRawO_ = click;
        return;
    }
    if (info_.gameType == 2 && !remote_) return;

    // ToggleKeyMapping: with the option on a press switches the action on or off instead of holding it.
    // A mouse button still down from the click that closed a menu is not a click in the world (KeyMapping.setAll takes up held keys, not buttons).
    const auto down = [this](const char* action, bool& stale) {
        const bool held = isDown(action);
        stale = stale && held && services_.options.keyBindings.key(keyMappingIndex(action)).type != KeyId::Type::Keyboard;
        return held && !stale;
    };
    const bool attackRaw = down("key.attack", attackStale_), useRaw = down("key.use", useStale_);
    if (attackRaw && !attackRawO_) attackLatched_ = !attackLatched_;
    if (useRaw && !useRawO_) useLatched_ = !useLatched_;
    attackRawO_ = attackRaw;
    useRawO_ = useRaw;
    bool attack = !offhandPass_ && (services_.options.toggleAttack ? attackLatched_ : attackRaw);
    const bool use = services_.options.toggleUse ? useLatched_ : useRaw;
    useHeld_ = use;
    const bool pressed = attack;
    const bool freshPress = pressed && !digHeld_;
    if (remote_ && attack) {  // a player or mob under the crosshair, nearer than what is behind it, is hit (not dug at): the server is told, the arm swings, the attack timer starts over
        const int entity = entityUnderCrosshair(eye, look, std::min(3.0, target_ ? target_->distance : 3.0));
        if (entity >= 0) {
            stopDigging();
            if (freshPress) {
                remote_->sendAttack(entity);
                swingArm();
                sinceAttack_ = 0;  // (Player.onAttack: the strength only, the hand does not dip)
            }
            attack = false;  // (nothing to dig this frame)
        }
    }
    if (!remote_ && attack && mobSim_ && info_.gameType != 3) {  // a mob under the crosshair, nearer than what is behind it, is hit (not dug at)
        const double reach = equipment().apply(Attribute::EntityReach, inventory_.selectedItem().type().name.ends_with("_spear") ? 4.5 : 3.0);  // (a spear's max_reach)
        const int mob = mobSim_->pick(eye, look, std::min(reach, target_ ? target_->distance : reach));
        if (freshPress && mobSim_->turnShot(eye, look, std::min(reach, target_ ? target_->distance : reach))) {
            stopDigging();
            playWorldSound("entity.player.attack.nodamage", SoundSource::Players, 1.0f, 1.0f);
            swingArm();
            attack = false;
        } else if (mob >= 0) {
            stopDigging();
            if (freshPress) {
                attackMob(mob);
                swingArm();
                sinceAttack_ = 0;
            }
            attack = false;
        }
    }
    if (!remote_ && freshPress && info_.gameType != 3) spearLungeDash();  // (a jab: the dash whether or not a mob was hit)
    if (!remote_ && attack && freshPress && info_.gameType != 3) {  // an item frame under the crosshair, nearer than the block behind it
        if (const int frame = pickFrame(eye, look, std::min(3.0, target_ ? target_->distance : 3.0)); frame >= 0) {
            stopDigging();
            hitFrame(frame);
            swingArm();
            attack = false;
        } else if (const int painting = pickPainting(eye, look, std::min(3.0, target_ ? target_->distance + 0.01 : 3.0)); painting >= 0) {
            stopDigging();
            breakPainting(painting);
            swingArm();
            attack = false;
        }
    }
    if (!offhandPass_) digHeld_ = pressed;
    if (!attack && !offhandPass_) {
        breakCooldown_ = 0.0;
        if (digPos_) resetAttackStrength();  // (MultiPlayerGameMode.stopDestroyBlock)
        stopDigging();
    }
    if (!use) {
        placeCooldown_ = 0.0;
        unsupportedHint_ = false;
    }
    bool toldBlock = false;
    if (remote_) {
        if (use && !usingRemote_ && !usingItem_ && !usingSpyglass_ && placeCooldown_ <= 0.0) {
            toldBlock = useOnServer(eye, look);
            if (toldBlock) placeCooldown_ = 0.0;  // (it goes on to the putting down below)
        }
        if (!use && usingRemote_) {
            remote_->sendAction(net::kReleaseUseItem);
            usingRemote_ = false;
            if (usingSpyglass_) stopUsingSpyglass();
        }
    }
    if (usingSpyglass_) {
        const ItemStack& held = inventory_.selectedItem();
        if (!use || dead_ || info_.gameType == 3 || held.isEmpty() || held.type().name != "spyglass") {
            stopUsingSpyglass();
        } else {
            return;
        }
    }
    if (usingItem_ || bowTicks_ >= 0 || crossbowTicks_ >= 0 || tridentTicks_ >= 0 || shieldTicks_ >= 0) return;  // (LocalPlayer.isHandsBusy: nothing is dug, hit or put down while something is eaten or a bow drawn)
    if (info_.gameType >= 2) {  // (only on a server: nothing is dug or put down, but the swing is told, which a lobby's item may answer to)
        if (attack && freshPress) swingArm();
        return;
    }
    if (attack && !target_ && breakCooldown_ <= 0.0) {  // a swing at the air: the attack cooldown starts over
        breakCooldown_ = kRepeatDelay;
        swingArm();
        resetAttackStrength();
    }
    if (attack && !creative()) digSurvival(dt, freshPress);
    if (use && placeCooldown_ <= 0.0 && !remote_ && info_.gameType != 3) {  // ItemFrame.interact: a frame nearer than the block behind it
        if (const int frame = pickFrame(eye, look, std::min(3.0, target_ ? target_->distance : 3.0)); frame >= 0) {
            useFrame(frame);
            placeCooldown_ = kRepeatDelay;
            return;
        }
    }
    if (use && placeCooldown_ <= 0.0 && !remote_ && !inventory_.selectedItem().isEmpty()) {  // (on a server the click goes to it)
        // MultiPlayerGameMode.useItemOn before useItem: aimed at a block and not sneaking, the block's own use comes first (a chest opens
        // rather than the armour in the hand going on, or the food being eaten).
        if (target_ && !player_.sneaking && !usingItem_) {
            if (redstone_ && redstone_->use(target_->x, target_->y, target_->z)) {
                swingArm();
                placeCooldown_ = kRepeatDelay;
                return;
            }
            if (useBlockContainer(target_->x, target_->y, target_->z)) {
                swingArm();
                placeCooldown_ = kRepeatDelay;
                return;
            }
        }
        if (!usingSpyglass_ && inventory_.selectedItem().type().name == "spyglass") {
            if (target_ && !player_.sneaking && redstone_ && redstone_->use(target_->x, target_->y, target_->z)) {
                swingArm();
                placeCooldown_ = kRepeatDelay;
                return;
            }
            if (target_ && !player_.sneaking && useBlockContainer(target_->x, target_->y, target_->z)) {
                swingArm();
                placeCooldown_ = kRepeatDelay;
                return;
            }
            startUsingSpyglass();
            return;
        }
        // Food, a potion, milk ...: using it starts (a block item, a carrot say, is put down first when there is a place for it).
        if (!usingItem_ && inventory_.selectedItem().type().consumable && (!target_ || inventory_.selectedItem().type().blockIndex < 0) && canConsume(inventory_.selectedItem())) {
            startUsingItem();
            placeCooldown_ = kRepeatDelay;
            return;
        }
        // Equippable.swapWithEquipmentSlot: armor used in the hand (aimed at a block or at the air) goes on, and what was worn there comes into the hand.
        const EquipSlot armorSlot = inventory_.selectedItem().type().armorSlot;
        if (armorSlot == EquipSlot::Head || armorSlot == EquipSlot::Chest || armorSlot == EquipSlot::Legs || armorSlot == EquipSlot::Feet) {
            const int slot = armorSlot == EquipSlot::Head ? Inventory::kHead : armorSlot == EquipSlot::Chest ? Inventory::kChest : armorSlot == EquipSlot::Legs ? Inventory::kLegs : Inventory::kFeet;
            if (!creative() && !inventory_.item(slot).isEmpty() && enchantmentLevel(inventory_.item(slot), "binding_curse") > 0) return;  // (it does not come off)
            std::swap(inventory_.selectedItem(), inventory_.item(slot));
            placeCooldown_ = kRepeatDelay * 2.0;
            playWorldSound("item.armor.equip_generic", SoundSource::Players, 1.0f, 1.0f);
            swingArm();
            return;
        }
        // FireworkRocketItem.use: a rocket used in the air while gliding goes off attached to the player and pushes the glide along for about a second (10 ticks of the flight duration
        // of 1, and up to 11 more by chance); it is used up (not in creative).
        // ThrowablePotionItem.use: a splash potion is thrown (shootFromRotation, 20 degrees up, 0.5, inaccuracy 1) with the player's own
        // movement; one is used up (not in creative). A lingering potion leaves a cloud where it breaks.
        // MinecartItem.useOn: on a rail, a minecart is put on it (a little up on a slope); one is used up (not in creative).
        // (the chest, hopper and TNT minecarts the same way)
        if (const std::string& cartItem = inventory_.selectedItem().type().name; cartItem.ends_with("minecart") && mobSpecies(cartItem) != nullptr && target_ && mobSim_ &&
                                                                                 rails::isRail(registry_->type(renderer_.level().block(target_->x, target_->y, target_->z)).name)) {
            const Block rail = renderer_.level().block(target_->x, target_->y, target_->z);
            const bool slope = std::string_view(registry_->get(rail, "shape")).rfind("ascending_", 0) == 0;
            if (Mob* cart = mobSim_->spawn(cartItem, target_->x + 0.5, target_->y + 0.0625 + (slope ? 0.5 : 0.0), target_->z + 0.5, true)) cart->yaw = player_.yaw + 90.0f;
            if (!creative()) {
                inventory_.selectedItem().shrink(1);
                if (inventory_.selectedItem().isEmpty()) inventory_.selectedItem() = ItemStack();
            }
            placeCooldown_ = kRepeatDelay;
            swingArm();
            return;
        }
        if (inventory_.selectedItem().type().name == "shield" && !usingItem_ && shieldCooldown_ <= 0) {  // ShieldItem: held up while the use key is held (not while an axe has it down)
            shieldTicks_ = 0;
            shieldOffhand_ = offhandPass_;
            ++useActs_;
            placeCooldown_ = kRepeatDelay;
            return;
        }
        // FishingRodItem.use: casts the hook, or reels it in (the rod worn by what that did); either way the arm swings.
        if (inventory_.selectedItem().type().name == "fishing_rod" && !usingItem_) {
            if (hook_) {
                const int wear = retrieveHook();
                if (wear > 0 && !creative()) wearItem(inventory_.selectedItem(), wear, false);
                playWorldSound("entity.fishing_bobber.retrieve", SoundSource::Neutral, 1.0f, 0.4f / (randomFloat() * 0.4f + 0.8f));
            } else {
                playWorldSound("entity.fishing_bobber.throw", SoundSource::Neutral, 0.5f, 0.4f / (randomFloat() * 0.4f + 0.8f));
                castHook();
            }
            placeCooldown_ = kRepeatDelay;
            swingArm();
            return;
        }
        // SpawnEggItem.useOn: the egg's mob on the face clicked (on top of the block, or in the cell in front of a side), one egg used.
        if (const std::string& egg = inventory_.selectedItem().type().name; egg.ends_with("_spawn_egg") && mobSim_ && target_ && !remote_) {
            const std::string id = egg.substr(0, egg.size() - 10);
            if (mobSpecies(id) != nullptr) {
                const std::array<int, 3> at = target_->placePosition();
                if (setSpawnerMob(target_->x, target_->y, target_->z, id)) {
                    if (!creative()) inventory_.selectedItem().shrink(1);
                    if (inventory_.selectedItem().isEmpty()) inventory_.selectedItem() = ItemStack();
                } else if (Mob* m = mobSim_->spawn(id, at[0] + 0.5, at[1], at[2] + 0.5, true)) {
                    m->yaw = m->yawo = player_.yaw + 180.0f;
                    if (!creative()) inventory_.selectedItem().shrink(1);
                    if (inventory_.selectedItem().isEmpty()) inventory_.selectedItem() = ItemStack();
                }
                placeCooldown_ = kRepeatDelay;
                swingArm();
                return;
            }
        }
        // TridentItem.use: held back to throw, unless the next wear would break it; one with riptide only in water or rain.
        if (const ItemStack& held = inventory_.selectedItem(); held.type().name == "trident" && tridentTicks_ < 0 && !usingItem_) {
            const int px = static_cast<int>(std::floor(player_.x)), pz = static_cast<int>(std::floor(player_.z));
            const bool wet = player_.inWater || isRainingAt(px, static_cast<int>(std::floor(player_.y)), pz) || isRainingAt(px, static_cast<int>(std::floor(player_.y + 1.8)), pz);
            if ((!held.isDamageable() || held.damage + 1 < held.maxDamage()) && (enchantmentLevel(held, "riptide") == 0 || wet)) {
                tridentTicks_ = 0;
                tridentOffhand_ = offhandPass_;
                ++useActs_;
            }
            placeCooldown_ = kRepeatDelay;
            return;
        }
        // CrossbowItem.use: a loaded one shoots; else charging starts when there is an arrow to load (or in creative).
        if (inventory_.selectedItem().type().name == "crossbow" && crossbowTicks_ < 0 && !usingItem_) {
            if (inventory_.selectedItem().charged) {
                fireCrossbow();
                ++useActs_;
            } else {
                bool hasArrow = creative();
                for (int i = 0; i < Inventory::kMainSize && !hasArrow; ++i) hasArrow = !inventory_.item(i).isEmpty() && inventory_.item(i).type().name.ends_with("arrow");
                if (!hasArrow && !inventory_.offhand().isEmpty() && (inventory_.offhand().type().name.ends_with("arrow") || inventory_.offhand().type().name == "firework_rocket")) hasArrow = true;  // (a rocket loads from the other hand only)
                if (hasArrow) {
                    crossbowTicks_ = 0;
                    crossbowOffhand_ = offhandPass_;
                    ++useActs_;
                }
            }
            placeCooldown_ = kRepeatDelay;
            return;
        }
        if (inventory_.selectedItem().type().name == "bow" && bowTicks_ < 0 && !usingItem_) {  // BowItem.use: drawing starts (with an arrow, or in creative)
            bool hasArrow = creative();
            for (int i = 0; i < Inventory::kMainSize && !hasArrow; ++i) hasArrow = !inventory_.item(i).isEmpty() && inventory_.item(i).type().name.ends_with("arrow");
            if (!hasArrow && !inventory_.offhand().isEmpty() && inventory_.offhand().type().name.ends_with("arrow")) hasArrow = true;  // (the other hand's, in the off-hand pass)
            if (hasArrow) {
                bowTicks_ = 0;
                bowOffhand_ = offhandPass_;
            }
            placeCooldown_ = kRepeatDelay;
            return;
        }
        // ItemSteerable: a carrot on a stick used on a saddled pig being ridden spurs it on, and wears the stick by 7.
        if ((inventory_.selectedItem().type().name == "carrot_on_a_stick" || inventory_.selectedItem().type().name == "warped_fungus_on_a_stick") && mount_ != 0 && mobSim_) {
            if (mobSim_->boost(mount_) && !creative()) {
                const std::string stick = inventory_.selectedItem().type().name;
                damageHeldTool(stick == "carrot_on_a_stick" ? 7 : 1);
                advancementEvent("item_durability_changed", stick);
            }
            placeCooldown_ = kRepeatDelay;
            swingArm();
            return;
        }
        if ((inventory_.selectedItem().type().name == "splash_potion" || inventory_.selectedItem().type().name == "lingering_potion") && mobSim_) {
            const bool lingering = inventory_.selectedItem().type().name == "lingering_potion";
            const std::string potion = potionOf(inventory_.selectedItem());
            const double yaw = static_cast<double>(player_.yaw) * 3.14159265358979 / 180.0, pitch = static_cast<double>(player_.pitch) * 3.14159265358979 / 180.0;
            const double up = (static_cast<double>(player_.pitch) - 20.0) * 3.14159265358979 / 180.0;
            double vx = -std::sin(yaw) * std::cos(pitch), vy = -std::sin(up), vz = std::cos(yaw) * std::cos(pitch);
            const double len = std::sqrt(vx * vx + vy * vy + vz * vz);
            const auto gauss = [&] { return static_cast<double>(randomFloat() + randomFloat() + randomFloat() - 1.5f) * 1.15; };
            vx = (vx / len + gauss() * 0.0075) * 0.5 + player_.vx;
            vy = (vy / len + gauss() * 0.0075) * 0.5 + (player_.onGround ? 0.0 : player_.vy);
            vz = (vz / len + gauss() * 0.0075) * 0.5 + player_.vz;
            mobSim_->throwPotion(potion, player_.x, player_.eyeY() - 0.1, player_.z, vx, vy, vz, -1, lingering);
            playWorldSound("entity.splash_potion.throw", SoundSource::Players, 0.5f, 0.4f / (randomFloat() * 0.4f + 0.8f));
            if (!creative()) {
                inventory_.selectedItem().shrink(1);
                if (inventory_.selectedItem().isEmpty()) inventory_.selectedItem() = ItemStack();
            }
            placeCooldown_ = kRepeatDelay;
            swingArm();
            return;
        }
        // InstrumentItem.use: a goat horn plays its instrument (item.goat_horn.sound.0 to 7: ponder, sing, seek, feel, admire, call, yearn, dream;
        // range 256, so volume 16) and then waits 140 ticks (the instrument's use_duration). ponytail: no held-up pose for the 7 seconds.
        if (!inventory_.selectedItem().isEmpty() && inventory_.selectedItem().type().name == "goat_horn") {
            if (hornCooldown_ <= 0) {
                static const char* const kHorns[8] = {"ponder", "sing", "seek", "feel", "admire", "call", "yearn", "dream"};
                int n = 0;
                for (int i = 0; i < 8; ++i) {
                    if (inventory_.selectedItem().components.find(std::string(kHorns[i]) + "_goat_horn") != std::string::npos) n = i;
                }
                const std::array<double, 3> at = {player_.x, player_.eyeY(), player_.z};
                playWorldSound("item.goat_horn.sound." + std::to_string(n), SoundSource::Records, 16.0f, 1.0f, &at);
                hornCooldown_ = 140;
            }
            placeCooldown_ = kRepeatDelay;
            return;
        }
        if (!inventory_.selectedItem().isEmpty() && inventory_.selectedItem().type().name.ends_with("bundle")) {  // (BundleItem.use: tickBundle)
            if (bundleTicks_ < 0) bundleTicks_ = 0;
            return;
        }
        // Snowball / EggItem / EnderpearlItem.use: thrown at 1.5 the way the player looks (shootFromRotation, inaccuracy 1) with the player's
        // own movement; one used up (not in creative); a pearl waits a second before the next (the item's cooldown; ponytail: not shown on the
        // hotbar).
        if (const std::string& thrownName = inventory_.selectedItem().type().name;
            (thrownName == "snowball" || thrownName == "ice_ball" || thrownName == "egg" || thrownName == "blue_egg" || thrownName == "brown_egg" || thrownName == "ender_pearl" || thrownName == "wind_charge" ||
             thrownName == "experience_bottle") && mobSim_ && (thrownName != "ender_pearl" || pearlCooldown_ <= 0) && (thrownName != "wind_charge" || windCooldown_ <= 0)) {
            // (WindChargeItem: from the eyes, 10 ticks to the next; ExperienceBottleItem: at 0.7, thrown 20 degrees higher)
            const bool pearl = thrownName == "ender_pearl", snow = thrownName == "snowball", ice = thrownName == "ice_ball", wind = thrownName == "wind_charge", bottle = thrownName == "experience_bottle";
            const double power = bottle ? 0.7 : 1.5;
            const double yaw = static_cast<double>(player_.yaw) * 3.14159265358979 / 180.0, pitch = static_cast<double>(player_.pitch) * 3.14159265358979 / 180.0;
            double vx = -std::sin(yaw) * std::cos(pitch), vy = -std::sin(bottle ? pitch - 20.0 * 3.14159265358979 / 180.0 : pitch), vz = std::cos(yaw) * std::cos(pitch);
            const double len = std::sqrt(vx * vx + vy * vy + vz * vz);
            const auto gauss = [&] { return static_cast<double>(randomFloat() + randomFloat() + randomFloat() - 1.5f) * 1.15; };
            const double gx = gauss(), gy = gauss(), gz = gauss();
            vx = (vx / len + gx * 0.0075) * power + player_.vx;
            vy = (vy / len + gy * 0.0075) * power + (player_.onGround ? 0.0 : player_.vy);
            vz = (vz / len + gz * 0.0075) * power + player_.vz;
            using Kind = Projectile::Kind;
            mobSim_->shoot(pearl ? Kind::EnderPearl : snow ? Kind::Snowball : ice ? Kind::IceBall : wind ? Kind::WindCharge : bottle ? Kind::XpBottle : Kind::Egg, player_.x, player_.eyeY() - (wind ? 0.0 : 0.1), player_.z, vx, vy, vz, 0.0f, -1);
            playWorldSound(pearl ? "entity.ender_pearl.throw" : snow ? "entity.snowball.throw" : ice ? "entity.ice_ball.throw" : wind ? "entity.wind_charge.throw" : bottle ? "entity.experience_bottle.throw" : "entity.egg.throw",
                           pearl || wind || bottle ? SoundSource::Neutral : SoundSource::Players, 0.5f,
                           0.4f / (randomFloat() * 0.4f + 0.8f));
            if (pearl) pearlCooldown_ = 20;
            if (wind) windCooldown_ = 10;
            if (!creative()) {
                inventory_.selectedItem().shrink(1);
                if (inventory_.selectedItem().isEmpty()) inventory_.selectedItem() = ItemStack();
            }
            placeCooldown_ = kRepeatDelay;
            swingArm();
            return;
        }
        // EnderEyeItem.use (not on a portal frame): the nearest structure of #eye_of_ender_located within 100 chunks; the eye flies there, or
        // 12 blocks that way and 8 up when it is farther, and drops again four times in five (EyeOfEnder.signalTo).
        if (inventory_.selectedItem().type().name == "ender_eye" && mobSim_ && !(target_ && isBlockNamed(renderer_.level().block(target_->x, target_->y, target_->z), "end_portal_frame"))) {
            placeCooldown_ = kRepeatDelay;
            const WorldPipeline* pipeline = dims_[static_cast<std::size_t>(dimension_)].pipeline.get();
            const std::vector<int> wanted = pipeline != nullptr ? pipeline->structures().structuresNamed("#minecraft:eye_of_ender_located") : std::vector<int>{};
            const auto asked = std::chrono::steady_clock::now();  // (the first throw of a world works out where its strongholds are)
            const auto found = wanted.empty() ? std::nullopt : pipeline->locate(wanted, static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y)), static_cast<int>(std::floor(player_.z)));
            if (found) falcon::log::line("eye of ender: a stronghold at %d %d %d (%.0f ms)\n", found->x, found->y, found->z, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - asked).count());
            else falcon::log::line("eye of ender: no stronghold found (%s)\n", pipeline == nullptr ? "no world pipeline" : wanted.empty() ? "no #eye_of_ender_located structures" : "none in range");
            if (found) {
                const double sy = player_.y + (player_.eyeY() - player_.y) / 1.62 * 0.9;
                const double dx = found->x - player_.x, dz = found->z - player_.z, d = std::sqrt(dx * dx + dz * dz);
                std::array<double, 3> to = {static_cast<double>(found->x), static_cast<double>(found->y), static_cast<double>(found->z)};
                if (d > 12.0) to = {player_.x + dx / d * 12.0, player_.y + 8.0, player_.z + dz / d * 12.0};
                mobSim_->shoot(Projectile::Kind::EyeOfEnder, player_.x, sy, player_.z, 0.0, 0.0, 0.0, 0.0f, -1);
                Projectile& eye = mobSim_->lastShot();
                eye.target = to;
                eye.crit = randomFloat() < 0.8f;
                playWorldSound("entity.ender_eye.launch", SoundSource::Neutral, 0.5f, 0.4f / (randomFloat() * 0.4f + 0.8f));
                if (!creative()) {
                    inventory_.selectedItem().shrink(1);
                    if (inventory_.selectedItem().isEmpty()) inventory_.selectedItem() = ItemStack();
                }
                swingArm();
            }
            return;
        }
        if (inventory_.selectedItem().type().name == "firework_rocket" && player_.fallFlying && mobSim_) {  // FireworkRocketItem.use: a rocket held by the glider
            player_.rocketBoostTicks = launchFirework(inventory_.selectedItem(), player_.x, player_.y, player_.z, 0.0, 0.0, 0.0, false, true);
            if (!creative()) {
                inventory_.selectedItem().shrink(1);
                if (inventory_.selectedItem().isEmpty()) inventory_.selectedItem() = ItemStack();
            }
            placeCooldown_ = kRepeatDelay * 2.0;
            swingArm();
            return;
        }
    }
    // BucketItem.use: an empty bucket scoops up a source of water or lava (or milks a cow), a full one puts its source down: aimed at the air or at a block, in range.
    if (use && placeCooldown_ <= 0.0 && !remote_ && !usingItem_ && info_.gameType < 2 && !inventory_.selectedItem().isEmpty()) {
        const std::string& bucketName = inventory_.selectedItem().type().name;
        if ((bucketName == "bucket" || bucketName == "water_bucket" || bucketName == "sulfur_cube_bucket" || bucketName == "lava_bucket" || bucketName == "powder_snow_bucket" || bucketName == "glass_bottle" || bucketName == "cod_bucket" || bucketName == "salmon_bucket" ||
             bucketName == "pufferfish_bucket" || bucketName == "tropical_fish_bucket" || bucketName == "axolotl_bucket" || bucketName == "tadpole_bucket") &&
            useBucket(eye, look)) {
            placeCooldown_ = kRepeatDelay;
            return;
        }
        if (bucketName == "painting" && placePainting()) {
            placeCooldown_ = kRepeatDelay;
            return;
        }
        if ((bucketName == "item_frame" || bucketName == "glow_item_frame") && placeFrame()) {
            placeCooldown_ = kRepeatDelay;
            return;
        }
        if (bucketName == "map" && useEmptyMap()) {
            placeCooldown_ = kRepeatDelay;
            return;
        }
        if ((bucketName.ends_with("_boat") || bucketName.ends_with("_raft")) && placeBoat(eye, look)) {
            placeCooldown_ = kRepeatDelay;
            return;
        }
    }
    if (attack && creative() && breakCooldown_ <= 0.0 && target_) {  // creative: every block goes at once, five ticks apart
        breakCooldown_ = kRepeatDelay;
        const bool kept = isMasterBlock(renderer_.level().block(target_->x, target_->y, target_->z)) && !remote_ && !canUseMasterBlocks();  // (GameMasterBlock: only a game master breaks one)
        if (target_->y > kMinY && !kept) {  // the floor of the world stays
            if (remote_) remote_->sendDig(net::kStartDestroy, target_->x, target_->y, target_->z, target_->face);
            const ItemStack& held = inventory_.selectedItem();
            if (held.isEmpty() || held.type().breaksInCreative()) breakBlockAt(target_->x, target_->y, target_->z, false);
            else swingArm();  // (ItemStack.canDestroyBlock; a server is told all the same)
            target_ = raycastBlocks(renderer_.level(), eye, look, equipment().apply(Attribute::BlockReach, kReach));
        }
    }
    if (attack && !creative()) target_ = raycastBlocks(renderer_.level(), eye, look, equipment().apply(Attribute::BlockReach, kReach));  // (a block that was dug is gone: aim past it)
    // Feeding or milking an animal under the crosshair, nearer than the block behind it (Animal.mobInteract): also with no block in reach behind it.
    if (use && placeCooldown_ <= 0.0 && !remote_ && mobSim_ && info_.gameType != 3) {
        const int mob = mobSim_->pick(eye, look, std::min(3.0, target_ ? target_->distance : 3.0));
        const std::string held = inventory_.selectedItem().isEmpty() ? std::string() : inventory_.selectedItem().type().name;
        if (Mob* stand = mob >= 0 ? mobSim_->find(mob) : nullptr; stand != nullptr && !stand->dead() && std::string_view(stand->species->id) == "armor_stand") {
            // ArmorStand.interact: a piece of armour goes into its slot and the piece there comes back into the hand; empty-handed takes the
            // first piece worn. Its hands (main, then off) take other items, but only with its arms shown (ArmorStand.isDisabled).
            ItemStack& hand = inventory_.selectedItem();
            const EquipSlot slot = hand.isEmpty() ? EquipSlot::None : hand.type().armorSlot;
            const int index = slot == EquipSlot::Head ? 0 : slot == EquipSlot::Chest ? 1 : slot == EquipSlot::Legs ? 2 : slot == EquipSlot::Feet ? 3 : -1;
            bool changed = false;
            if (index >= 0) {
                const std::size_t i = static_cast<std::size_t>(index);
                const ItemStack was = gearStack(*stand, i);
                setGear(*stand, i, hand);
                hand = was;
                changed = true;
            } else if (hand.isEmpty()) {
                for (std::size_t i = 0; i < 4 && !changed; ++i) {
                    if (stand->armor[i].empty()) continue;
                    hand = gearStack(*stand, i);
                    setGear(*stand, i, {});
                    changed = true;
                }
            }
            if (!changed && index < 0 && stand->showArms) changed = mobSim_->standHandSwap(mob, hand, creative());  // its hands (ArmorStand.swapItem)
            if (changed) {
                placeCooldown_ = kRepeatDelay;
                swingArm();
                return;
            }
        }
        if (Mob* named = mob >= 0 && held == "name_tag" ? mobSim_->find(mob) : nullptr; named != nullptr && !named->dead() && !inventory_.selectedItem().customName.empty()) {
            // NameTagItem.interactLivingEntity: the tag's name goes on the mob (which then never despawns), the tag is used up
            named->customName = inventory_.selectedItem().customName;
            named->persistent = true;
            if (!creative()) {
                inventory_.selectedItem().shrink(1);
                if (inventory_.selectedItem().isEmpty()) inventory_.selectedItem() = ItemStack();
            }
            placeCooldown_ = kRepeatDelay;
            swingArm();
            return;
        }
        const int done = mob >= 0 && mob != mount_ && mob != otherMount() ? mobSim_->interact(mob, held, player_.sneaking) : 0;
        if (done != 0) {
            placeCooldown_ = kRepeatDelay;
            swingArm();
            vibration(player_.x, player_.y, player_.z, 6);  // (GameEvent.ENTITY_INTERACT, ENTITY_MOUNT)
            if (const Mob* used = mobSim_->find(mob)) mobAdvancement("player_interacted_with_entity", *used, held, 0.0f);
            if (done == 6) {  // up on it
                if (sleepTicks_ < 0) mount_ = mob;
            } else if (done == 7) {
                openCartMenu(mob);
            } else if (done == 8) {
                openHorseMenu(mob);
            } else if (done == 4) {
                openTrades(mob);
            } else if (done == 5) {
                // (a pet sat down or stood up: nothing is used)
            } else if (done == 3) {  // the shears or flint and steel wear
                if (!creative()) damageHeldTool(1);
            } else if (done == 12) {  // (Armadillo.mobInteract: brushing it wears the brush 16)
                if (!creative()) damageHeldTool(16);
            } else if (done == 2 || done == 9 || done == 10 || done == 11 || done == 13) {  // a bucket of milk, a sulfur cube in its bucket, or the water a fed fish leaves (ItemUtils.createFilledResult)
                Mob* fed = done == 13 || done == 9 ? mobSim_->find(mob) : nullptr;  // (a mooshroom's suspicious stew, with its flower's effect; the bucket with its cube)
                const ItemStack stew = fed != nullptr ? std::exchange(fed->carried, ItemStack()) : ItemStack();
                const auto milk = itemRegistry().find(done == 13 ? "suspicious_stew" : done == 9 ? "sulfur_cube_bucket" : done == 10 ? "water_bucket" : done == 11 ? "mushroom_stew" : "milk_bucket");
                if (milk && !creative()) {
                    ItemStack& held = inventory_.selectedItem();
                    if (held.count == 1) held = stew.isEmpty() ? ItemStack(*milk, 1) : stew;
                    else {
                        held.shrink(1);
                        ItemStack bucket = stew.isEmpty() ? ItemStack(*milk, 1) : stew;
                        if (!inventory_.add(bucket)) dropFromPlayer(bucket, false);
                    }
                }
            } else {
                if (Mob* worn = mobSim_->find(mob); worn != nullptr && !worn->body.isEmpty() && worn->body.type().name == held) worn->body = inventory_.selectedItem().copyWithCount(1);  // (dyed leather keeps its colour)
                if (!creative()) inventory_.selectedItem().shrink(1);
                if (inventory_.selectedItem().isEmpty()) inventory_.selectedItem() = ItemStack();
            }
            return;
        }
    }
    if (!target_) {
        if (use && placeCooldown_ <= 0.0 && !remote_ && openWritableBook()) placeCooldown_ = kRepeatDelay;  // (WritableBookItem.use on the air)
        return;
    }
    if (use && placeCooldown_ <= 0.0 && target_) {
        placeCooldown_ = kRepeatDelay;
        if (remote_ && !toldBlock) return;  // (the click was told above; a block put down is shown at once)
        // A lever, button, door, trapdoor or fence gate answers to the right click (sneaking with something in the hand puts the item down instead).
        if (!remote_ && redstone_ && !(player_.sneaking && !inventory_.selectedItem().isEmpty()) && redstone_->use(target_->x, target_->y, target_->z)) {
            if (registry_->type(renderer_.level().block(target_->x, target_->y, target_->z)).name == "note_block") addStat("custom/tune_noteblock");
            swingArm();
            return;
        }
        // A crafting table, chest, furnace ...: its window opens (sneaking with something in the hand puts the item down instead).
        if (!remote_ && mobSim_ && registry_->type(renderer_.level().block(target_->x, target_->y, target_->z)).name.ends_with("_fence") &&
            mobSim_->tieToFence(target_->x, target_->y, target_->z, {player_.x, player_.y, player_.z}) > 0) {  // (LeadItem.useOn / FenceBlock.use)
            swingArm();
            return;
        }
        if (!remote_ && !player_.sneaking && useBed(target_->x, target_->y, target_->z)) {
            swingArm();
            placeCooldown_ = kRepeatDelay;
            return;
        }
        if (!remote_ && !(player_.sneaking && !inventory_.selectedItem().isEmpty()) && useRespawnAnchor(target_->x, target_->y, target_->z)) {
            swingArm();
            placeCooldown_ = kRepeatDelay;
            return;
        }
        if (!remote_ && !(player_.sneaking && !inventory_.selectedItem().isEmpty()) && useGolemStatue(target_->x, target_->y, target_->z)) {
            swingArm();
            placeCooldown_ = kRepeatDelay;
            return;
        }
        if (!remote_ && !(player_.sneaking && !inventory_.selectedItem().isEmpty()) && useVault(target_->x, target_->y, target_->z)) {
            swingArm();
            placeCooldown_ = kRepeatDelay;
            return;
        }
        if (!remote_ && !(player_.sneaking && !inventory_.selectedItem().isEmpty()) && harvestBlock(target_->x, target_->y, target_->z, target_->face)) {
            swingArm();
            return;
        }
        if (!remote_ && useMapOnBanner(target_->x, target_->y, target_->z)) {
            placeCooldown_ = kRepeatDelay;
            return;
        }
        if (!remote_ && !(player_.sneaking && !inventory_.selectedItem().isEmpty()) && useBlockContainer(target_->x, target_->y, target_->z)) {
            swingArm();
            return;
        }
        if (!inventory_.selectedItem().isEmpty()) {
            const std::string& heldName = inventory_.selectedItem().type().name;
            if ((heldName == "flint_and_steel" || heldName == "fire_charge") && useFireStarter(heldName, *target_)) return;
            if (!remote_ && useToolOnBlock(heldName, *target_)) return;
            if (!remote_ && heldName.ends_with("_cushion")) {
                (void)placeCushion(*target_, eye[1] + look[1] * target_->distance);
                return;
            }
            if (!remote_ && heldName == "end_crystal" && placeEndCrystal(*target_)) return;
            if (!remote_ && heldName == "armor_stand") {
                (void)placeArmorStand(*target_);
                return;
            }
            if (heldName == "firework_rocket" && !remote_ && mobSim_) {  // FireworkRocketItem.useOn: set off where the click landed, 0.15 out of the face
                static constexpr int kNormals[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
                const double d = target_->distance;
                const int* face = kNormals[target_->face];
                launchFirework(inventory_.selectedItem(), eye[0] + look[0] * d + face[0] * 0.15, eye[1] + look[1] * d + face[1] * 0.15, eye[2] + look[2] * d + face[2] * 0.15,
                               0.0, 0.0, 0.0, false, false);
                if (!creative()) {
                    inventory_.selectedItem().shrink(1);
                    if (inventory_.selectedItem().isEmpty()) inventory_.selectedItem() = ItemStack();
                }
                swingArm();
                placeCooldown_ = kRepeatDelay;
                return;
            }
            const std::array<int, 3> beside = target_->placePosition();
            if (heldName == "bone_meal" && !remote_ && (useBoneMeal(target_->x, target_->y, target_->z) ||
                                                       (support_ && support_->sturdy(renderer_.level().block(target_->x, target_->y, target_->z), target_->face) &&
                                                        growWaterPlants(beside[0], beside[1], beside[2], target_->face)))) {
                swingArm();
                if (!creative()) {
                    inventory_.selectedItem().shrink(1);
                    if (inventory_.selectedItem().isEmpty()) inventory_.selectedItem() = ItemStack();
                }
                return;
            }
            if (heldName == "ender_eye" && !remote_) {  // EndPortalFrameBlock / EnderEyeItem: an eye of ender goes into a frame, and a ring of twelve filled frames opens the portal
                const Block frame = renderer_.level().block(target_->x, target_->y, target_->z);
                if (isBlockNamed(frame, "end_portal_frame") && registry_->get(frame, "eye") == "false") {
                    setBlock(target_->x, target_->y, target_->z, registry_->with(frame, "eye", "true"));
                    const std::array<double, 3> where = {target_->x + 0.5, target_->y + 0.5, target_->z + 0.5};
                    playWorldSound("block.end_portal_frame.fill", SoundSource::Blocks, 1.0f, 1.0f, &where);
                    swingArm();
                    if (!creative()) {
                        inventory_.selectedItem().shrink(1);
                        if (inventory_.selectedItem().isEmpty()) inventory_.selectedItem() = ItemStack();
                    }
                    tryActivateEndPortal(target_->x, target_->y, target_->z);
                    return;
                }
            }
        }
        // SlabBlock.canBeReplaced: a slab put on the open side of a half slab of the same kind makes the double slab.
        if (!inventory_.selectedItem().isEmpty() && inventory_.selectedItem().type().blockIndex >= 0) {
            const Block under = renderer_.level().block(target_->x, target_->y, target_->z);
            const int heldIndex = inventory_.selectedItem().type().blockIndex;
            if (registry_->state(under).block == heldIndex && registry_->get(under, "type").size() > 0 && registry_->type(heldIndex).name.size() > 5 &&
                registry_->type(heldIndex).name.compare(registry_->type(heldIndex).name.size() - 5, 5, "_slab") == 0) {
                const std::string_view half = registry_->get(under, "type");
                if ((half == "bottom" && target_->face == kUp) || (half == "top" && target_->face == kDown)) {
                    setBlock(target_->x, target_->y, target_->z, registry_->with(under, "type", "double"));
                    const std::array<double, 3> where = {target_->x + 0.5, target_->y + 0.5, target_->z + 0.5};
                    const BlockType& slab = registry_->type(under);
                    playBlockSound(under, "place", breakOrPlaceMix(slab.soundVolume, slab.soundPitch), SoundSource::Blocks, &where);
                    swingArm();
                    if (!creative() && !remote_) {  // (on a server the new count comes from it)
                        inventory_.selectedItem().shrink(1);
                        if (inventory_.selectedItem().isEmpty()) inventory_.selectedItem() = ItemStack();
                    }
                    return;
                }
            }
        }
        // BlockPlaceContext: aiming at a block that can be replaced (grass, ferns, dead bushes, snow, water ...) puts the new block in ITS place; any other
        // block gets the new one next to the face that was hit (a flower, a torch, a slab: beside or on top of it).
        // The held stack: a block item places its block (in the state blockStateForPlacement() chooses) and, outside
        // creative, is used up one at a time.
        ItemStack& heldStack = inventory_.selectedItem();
        const int heldBlock = heldStack.isEmpty() ? -1 : heldStack.type().blockIndex;
        // (canBeReplacedBy: leaf litter, petals, candles, sea pickles, turtle eggs and snow take another of themselves into their cell)
        const bool replaceClicked = canBeReplacedBy(*registry_, renderer_.level().block(target_->x, target_->y, target_->z), heldBlock, player_.sneaking, true, target_->face);
        const auto place = replaceClicked ? std::array<int, 3>{target_->x, target_->y, target_->z} : target_->placePosition();
        const Block there = renderer_.level().block(place[0], place[1], place[2]);
        const bool inWorld = place[1] >= kMinY && place[1] < kMaxY;
        if (heldBlock >= 0 && inWorld && (replaceClicked || canBeReplacedBy(*registry_, there, heldBlock, player_.sneaking, false, target_->face))) {
            const std::array<double, 3> cursor = {eye[0] + look[0] * target_->distance - target_->x, eye[1] + look[1] * target_->distance - target_->y, eye[2] + look[2] * target_->distance - target_->z};
            Block placed = blockStateForPlacement({*registry_, heldBlock, *target_, player_.yaw, player_.pitch, player_.sneaking, cursor, place, [this](int bx, int by, int bz) { return renderer_.level().block(bx, by, bz); }});
            if (!registry_->get(placed, "waterlogged").empty() && registry_->state(there).has(kStateWater)) placed = registry_->with(placed, "waterlogged", "true");  // (a waterloggable block put into water is waterlogged)
            const std::optional<Block> added = withOneMore(*registry_, there, heldBlock);
            if (added) placed = *added;
            if (support_ && registry_->type(heldBlock).name == "bell") {  // (between two walls it hangs on both)
                const Block hung = support_->afterNeighborChange(placed, place[0], place[1], place[2], [this](int bx, int by, int bz) { return renderer_.level().block(bx, by, bz); });
                if (!registry_->isAir(hung)) placed = hung;
            }
            if (support_ && growsOnFaces(registry_->type(heldBlock))) {
                const Block next = withNextFace(*registry_, there, heldBlock, look, replaceClicked ? -1 : target_->face, [&](Block one) {
                    return support_->stands(one, place[0], place[1], place[2], [this](int bx, int by, int bz) { return renderer_.level().block(bx, by, bz); });
                });
                if (next == there) return;
                placed = registry_->get(placed, "waterlogged") == "true" ? registry_->with(next, "waterlogged", "true") : next;
            }
            if (!remote_ && isMasterBlock(placed) && !canUseMasterBlocks()) return;  // (GameMasterBlockItem)
            // Level.isUnobstructed: not into the player's own body nor a mob's, but only where the new block collides (a flower, leaf litter or a
            // carpet's sliver can go at the player's feet; a whole block cannot).
            bool blocked = false;  // (the player, a mob, a boat or cart, falling sand)
            for (const Aabb& box : collisionShapes().boxes(placed)) {
                const Aabb room = box.moved(place[0], place[1], place[2]);
                blocked = blocked || inPlayers(room) || (mobSim_ && mobSim_->occupied(room)) || (physics_ && physics_->occupied(room));
            }
            if (blocked || (added && *added == there)) return;  // (blocked, or already full)
            // BlockItem.canPlace: a plant needs its soil, and a tall one (DoubleHighBlockItem) the cell above free as well.
            const BlockSupport::Reader at = [this](int bx, int by, int bz) { return renderer_.level().block(bx, by, bz); };
            // A wall torch with nothing sturdy to hang on (a click on the side of a flower, say) falls back to the standing torch, as StandingAndWallBlockItem does.
            if (support_ && !support_->stands(placed, place[0], place[1], place[2], at)) {
                if (const std::string_view tip = registry_->get(placed, "vertical_direction"); !tip.empty()) placed = registry_->with(placed, "vertical_direction", tip == "up" ? "down" : "up");
                else if (registry_->defaultState(heldBlock) != placed) placed = registry_->defaultState(heldBlock);
            }
            if (const std::string_view tip = registry_->get(placed, "vertical_direction"); !tip.empty() && !registry_->get(placed, "attached").empty())  // (IcicleBlock: the piece on the rock itself, not on another)
                placed = registry_->with(placed, "attached", registry_->state(at(place[0], place[1] + (tip == "down" ? 1 : -1), place[2])).block == heldBlock ? "false" : "true");
            const bool tall = support_ && support_->isLowerHalf(placed);
            const bool roomAbove = !tall || (place[1] + 1 < kMaxY && registry_->state(at(place[0], place[1] + 1, place[2])).has(kStateReplaceable));
            // BedBlock: the head half goes in the cell the player looks toward, which must be free (else no bed at all)
            std::optional<std::array<int, 3>> bedHeadAt;
            if (registry_->get(placed, "part") == "foot") {
                const std::string_view f = registry_->get(placed, "facing");
                bedHeadAt = std::array<int, 3>{place[0] + (f == "east" ? 1 : f == "west" ? -1 : 0), place[1], place[2] + (f == "south" ? 1 : f == "north" ? -1 : 0)};
                const Block headThere = at((*bedHeadAt)[0], (*bedHeadAt)[1], (*bedHeadAt)[2]);
                if (!registry_->state(headThere).has(kStateReplaceable)) return;
                for (const Aabb& box : collisionShapes().boxes(placed)) {
                    if (inPlayers(box.moved((*bedHeadAt)[0], (*bedHeadAt)[1], (*bedHeadAt)[2]))) return;
                }
            }
            const bool stands = !support_ || support_->stands(placed, place[0], place[1], place[2], at);
            if (!registry_->isAir(placed) && roomAbove && stands) {
                if (tall) {  // a tall plant or a door is two blocks: the upper half first, so the lower one finds its other half
                    predictBlock(place[0], place[1] + 1, place[2]);
                    renderer_.setBlock(place[0], place[1] + 1, place[2], support_->upperHalf(placed));
                }
                if (bedHeadAt) predictBlock((*bedHeadAt)[0], (*bedHeadAt)[1], (*bedHeadAt)[2]);
                if (bedHeadAt) renderer_.setBlock((*bedHeadAt)[0], (*bedHeadAt)[1], (*bedHeadAt)[2], registry_->with(placed, "part", "head"));  // (BedBlock.setPlacedBy)
                setBlock(place[0], place[1], place[2], placed);
                if (!dampensVibrations(renderer_.level().block(place[0], place[1], place[2]))) vibration(place[0] + 0.5, place[1] + 0.5, place[2] + 0.5, 13);  // (GameEvent.BLOCK_PLACE)
                if (registry_->type(placed).name.starts_with("wither_skeleton")) checkWitherBuilt(place[0], place[1], place[2]);
                if (registry_->type(placed).name == "carved_pumpkin" || registry_->type(placed).name == "jack_o_lantern") checkGolemBuilt(place[0], place[1], place[2]);
                if (!remote_) connectChest(place[0], place[1], place[2]);  // a chest next to a single chest makes a double one
                if (!remote_) blockEntityPlaced(place, placed, heldStack);  // a sign's editor, a banner's patterns
                swingArm();
                {  // the place sound of the new block
                    const std::array<double, 3> where = {place[0] + 0.5, place[1] + 0.5, place[2] + 0.5};
                    const BlockType& type = registry_->type(placed);
                    playBlockSound(placed, "place", breakOrPlaceMix(type.soundVolume, type.soundPitch), SoundSource::Blocks, &where);
                    if (advancementWaits("placed_block")) {
                        AdvancementContext c;
                        placeFacts(c, place[0], place[1], place[2]);
                        advancementEvent("placed_block", std::move(c));
                    }
                }
                if (creative()) addStat("used/" + heldStack.type().name);  // (interact() sees the others go)
                if (!creative() && !remote_) {
                    heldStack.shrink(1);
                    if (heldStack.isEmpty()) heldStack = ItemStack();
                }
            }
        }
    }
}

// BonusChestFeature.place: the columns of the spawn chunk in a shuffled order (x outer, z inner); the first whose top (the highest block that stops
// movement, leaves not counted) has room above it gets the chest, filled from chests/spawn_bonus_chest, and a torch on each side that can hold one.
void GameSession::placeBonusChest() {
    const int cx = chunkOf(static_cast<int>(std::floor(worldSpawn()[0]))), cz = chunkOf(static_cast<int>(std::floor(worldSpawn()[2])));
    if (!renderer_.isChunkRendered(cx, cz)) return;  // (not in yet: next tick)
    bonusChestPending_ = false;
    const Level& level = renderer_.level();
    const auto blocksMotion = [&](Block b) {  // Heightmap.Types.MOTION_BLOCKING_NO_LEAVES
        const std::string& name = registry_->type(b).name;
        if (name.size() > 7 && name.compare(name.size() - 7, 7, "_leaves") == 0) return false;
        return registry_->state(b).has(kStateLiquid) || !collisionShapes().boxes(b).empty();
    };
    std::array<int, 16> xs{}, zs{};
    for (int i = 0; i < 16; ++i) xs[static_cast<std::size_t>(i)] = cx * 16 + i, zs[static_cast<std::size_t>(i)] = cz * 16 + i;
    std::mt19937 random(static_cast<std::uint32_t>(info_.seed));  // (the game uses the level's random; the world's seed makes it repeatable)
    std::shuffle(xs.begin(), xs.end(), random);
    std::shuffle(zs.begin(), zs.end(), random);
    const auto chest = registry_->find("chest");
    const auto torch = registry_->find("torch");
    if (!chest) return;
    for (const int x : xs) {
        for (const int z : zs) {
            int y = kMaxY - 1;
            while (y >= kMinY && !blocksMotion(level.block(x, y, z))) --y;
            ++y;
            if (y < kMinY || y >= kMaxY || !collisionShapes().boxes(level.block(x, y, z)).empty()) continue;
            setBlock(x, y, z, *chest);
            if (loot_) {
                BlockStorage& storage = storages_.ensure({x, y, z}, StorageKind::Chest);
                const std::vector<ItemStack> loot = loot_->containerLoot("chests/spawn_bonus_chest", storage.items.size(), random);
                for (int i = 0; i < static_cast<int>(loot.size()); ++i) storage.items.setItem(i, loot[static_cast<std::size_t>(i)]);
            }
            static constexpr int kSides[4][2] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};  // north, south, west, east
            for (const auto& d : kSides) {
                const int tx = x + d[0], tz = z + d[1];
                const BlockSupport::Reader at = [&](int bx, int by, int bz) { return level.block(bx, by, bz); };
                if (torch && support_ && support_->canSurvive(*torch, tx, y, tz, at)) setBlock(tx, y, tz, *torch);
            }
            int stacks = 0;
            if (BlockStorage* kept = storages_.find({x, y, z}))
                for (int i = 0; i < kept->items.size(); ++i) stacks += kept->items.item(i).isEmpty() ? 0 : 1;
            falcon::log::line("bonus chest at %d %d %d, %d stacks in it\n", x, y, z, stacks);
            return;
        }
    }
}

}  // namespace falcon
