// GameSession: what the advancements ask about (game/advancements.hpp). An event carries facts named after the place the game's data asks for them ("entity.entity_type",
// "damage.dealt"); here they are gathered from the player, the mobs, the shots and the blocks.
#include "falcon/game/game_session.hpp"
#include "falcon/world/loot.hpp"
#include "game_session_internal.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {

namespace {
// (as the conditions are read: without "minecraft:")
std::string bareDimension(const std::string& id) { return id.starts_with("minecraft:") ? id.substr(10) : id; }
int fl(double v) { return static_cast<int>(std::floor(v)); }

std::string plain(std::string_view id) { return std::string(id.starts_with("minecraft:") ? id.substr(10) : id); }

}  // namespace

// The entity type a shot is (ProjectileUtil's names, in Falcon one struct).
const char* session::shotType(const Projectile& p) {
    switch (p.kind) {
        case Projectile::Kind::Arrow: return !p.item.isEmpty() ? "trident" : p.spectral ? "spectral_arrow" : "arrow";
        case Projectile::Kind::SmallFireball: return "small_fireball";
        case Projectile::Kind::LargeFireball: return "fireball";
        case Projectile::Kind::WindCharge: return p.breezes ? "breeze_wind_charge" : "wind_charge";
        case Projectile::Kind::WitherSkull: return "wither_skull";
        case Projectile::Kind::Snowball: return "snowball";
        case Projectile::Kind::IceBall: return "ice_ball";
        case Projectile::Kind::Egg: return "egg";
        case Projectile::Kind::EnderPearl: return "ender_pearl";
        case Projectile::Kind::Firework: return "firework_rocket";
        case Projectile::Kind::Potion: return "splash_potion";
        case Projectile::Kind::ShulkerBullet: return "shulker_bullet";
        default: return "";
    }
}

// Whether some advancement still waits for a trigger: asked before facts are gathered for it.
bool GameSession::advancementWaits(std::string_view trigger) {
    if (!advancementTree_ || remote_) return false;
    if (awaitedAt_ != advancements_.size()) awaited_ = advancementTree_->awaited(advancements_), awaitedAt_ = advancements_.size();
    return awaited_.find(trigger) != awaited_.end();
}

// Every second: what the player holds and where they are, against the advancements that are not done.
void GameSession::checkAdvancements() {
    unlockRecipes();
    if (!advancementTree_ || remote_) return;
    AdvancementContext context;
    for (int slot = 0; slot < Inventory::kSize; ++slot) {
        const ItemStack& stack = inventory_.item(slot);
        if (!stack.isEmpty()) context.items.insert(stack.type().name);
    }
    context.dimension = bareDimension(dimensionId(dimension_));
    context.event = "location";
    if (const worldgen::OverworldGenerator* generator = activeGenerator(); generator != nullptr && ready_ && advancementWaits("location")) {
        const int x = fl(player_.x), y = fl(player_.y), z = fl(player_.z);
        context.is("player.location.biomes", std::string(biomeNameAt(x, y, z)));
        if (const WorldPipeline* pipeline = dims_[static_cast<std::size_t>(dimension_)].pipeline.get()) {
            const auto in = pipeline->structuresSoonAt(x, y, z);  // (not known yet: seen the next second)
            for (const auto& [name, inPiece] : in.value_or(std::vector<std::pair<std::string, bool>>{})) {
                if (inPiece) context.is("player.location.structures", name);
            }
        }
        context.is("player.stepping_on.blocks", registry_->type(renderer_.level().block(x, fl(player_.y - 0.2), z)).name);
    }
    playerFacts(context);
    evaluateAdvancements(context);
    if (mount_ != 0) advancementEvent("started_riding");  // (once a second, not as they get on: who rides along may come later)
}

// The player's own part of an event.
void GameSession::playerFacts(AdvancementContext& c) {
    c.is("player.location.dimension", bareDimension(dimensionId(dimension_))).number("player.location.position.y", player_.y);
    static constexpr std::pair<int, const char*> kWorn[] = {{Inventory::kHead, "head"}, {Inventory::kChest, "chest"}, {Inventory::kLegs, "legs"}, {Inventory::kFeet, "feet"}};
    for (const auto& [slot, name] : kWorn) {
        if (const ItemStack& worn = inventory_.item(slot); !worn.isEmpty()) c.is(std::string("player.equipment.") + name + ".items", worn.type().name);
    }
    if (const Mob* ridden = mount_ != 0 && mobSim_ ? mobSim_->find(mount_) : nullptr) {
        c.is("player.vehicle.entity_type", ridden->species->id);
        if (const Mob* other = ridden->passenger != 0 ? mobSim_->find(ridden->passenger) : nullptr) c.is("player.vehicle.passenger.entity_type", other->species->id);
    }
}

// The place of an event: its block and the ones beside it, its biome, a campfire's smoke.
void GameSession::placeFacts(AdvancementContext& c, int x, int y, int z) const {
    c.block = [this, x, y, z](int dx, int dy, int dz, const std::string& property) {
        const Block b = renderer_.level().block(x + dx, y + dy, z + dz);
        return property.empty() ? registry_->type(b).name : std::string(registry_->get(b, property));
    };
    if (const worldgen::OverworldGenerator* generator = activeGenerator()) c.is("location.biomes", std::string(biomeNameAt(x, y, z)));
    c.is("location.smokey", smokeUnder(x, y, z));
}

// CampfireBlock.isSmokeyPos. ponytail: a full block between them is not looked for.
bool GameSession::smokeUnder(int x, int y, int z) const {
    for (int dy = 1; dy <= 5; ++dy) {
        const Block below = renderer_.level().block(x, y - dy, z);
        if (registry_->type(below).name.ends_with("campfire") && registry_->get(below, "lit") == "true") return true;
    }
    return false;
}

void GameSession::mobFacts(AdvancementContext& c, const Mob& m) const {
    const std::string id = m.species->id;
    c.is("entity.entity_type", id).is("entity.flags.is_baby", m.growth < 0).is("entity.location.dimension", bareDimension(dimensionId(dimension_)));
    if (!m.variant.empty()) c.is("entity.components." + id + "/variant", m.variant);
    if (!m.armor[0].empty()) c.is("entity.equipment.head.items", m.armor[0]);
    if (isOminousBanner(gearStack(m, 0))) c.is("entity.equipment.head.items", "white_banner").is("entity.equipment.head.components.banner_patterns", "ominous");
    if (!m.body.isEmpty()) c.is("entity.equipment.body.items", m.body.type().name).number("entity.equipment.body.components.damage", m.body.damage);
    const double flat = std::hypot(m.x - player_.x, m.z - player_.z);
    c.number("entity.distance.horizontal", flat).number("entity.distance.absolute", std::hypot(flat, m.y - player_.y));
}

// The blow of the moment, under `path` ("killing_blow", "damage.type"): the shot whose hit is being worked out, or the player's own hand.
void GameSession::blowFacts(AdvancementContext& c, const std::string& path) {
    if (const Projectile* shot = mobSim_ ? mobSim_->shot() : nullptr) {
        c.is(path + ".direct_entity.entity_type", shotType(*shot)).is(path + ".tags", "is_projectile");
        return;
    }
    c.is(path + ".direct_entity.entity_type", "player");
    if (const ItemStack& held = inventory_.selectedItem(); !held.isEmpty()) c.is(path + ".direct_entity.equipment.mainhand.items", held.type().name);
    if (smashing_) c.is(path + ".tags", "mace_smash");
}

// What the mobs tell: a kill, a birth, a taming ... `subject` is the item or the kind it was about.
void GameSession::mobAdvancement(const char* event, const Mob& m, const std::string& subject, float amount) {
    const std::string_view what = event;
    if (what == "bred_animals") addStat("custom/animals_bred");
    if (what == "player_killed_entity" && (m.species->traits & (kMobCart | kMobBoat | kMobCushion | kMobStand)) == 0) {  // (Player.awardKillScore: shots count as well)
        addStat("custom/mob_kills");
        addStat("killed/" + std::string(m.species->id));
    }
    if (what == "player_killed_entity" && advancementWaits("kill_mob_near_sculk_catalyst")) {  // (SculkCatalystBlockEntity's listener: 8 blocks)
        bool near = false;
        for (int dx = -8; dx <= 8 && !near; ++dx) {
            for (int dy = -8; dy <= 8 && !near; ++dy) {
                for (int dz = -8; dz <= 8 && !near; ++dz) near = dx * dx + dy * dy + dz * dz <= 64 && isBlockNamed(renderer_.level().block(fl(m.x) + dx, fl(m.y) + dy, fl(m.z) + dz), "sculk_catalyst");
            }
        }
        if (near) advancementEvent("kill_mob_near_sculk_catalyst");
    }
    if (!advancementWaits(what)) return;
    AdvancementContext c;
    mobFacts(c, m);
    if (what == "bred_animals") c.is("child.entity_type", subject).is("parent.entity_type", m.species->id).is("partner.entity_type", m.species->id);  // (frogs lay spawn: no child)
    else if (what == "player_killed_entity") blowFacts(c, "killing_blow");
    else if (what == "player_hurt_entity") {
        blowFacts(c, "damage.type");
        c.number("damage.dealt", amount);
    } else if (what == "killed_by_arrow") {
        const Projectile* shot = mobSim_->shot();
        if (shot == nullptr) return;
        if (shot->crossbow) c.is("fired_from_weapon.items", "crossbow");
        for (const std::string& victim : shot->killed) c.is("victims.entity_type", victim);
        c.number("unique_entity_types", static_cast<double>(std::set<std::string>(shot->killed.begin(), shot->killed.end()).size()));
    } else if (what == "thrown_item_picked_up_by_entity") {
        if (takenThrower_ != -1) return;  // (only what the player threw)
        c.is("item.items", subject);
    } else if (what == "allay_drop_item_on_block") {
        placeFacts(c, m.note[0], m.note[1], m.note[2]);
        c.is("item.items", subject);
    } else {
        c.is("item.items", subject);
    }
    advancementEvent(event, std::move(c));
}

// Something happened to a thing that one name tells: it goes where the data asks for the subject of that trigger.
void GameSession::advancementEvent(const char* event, const std::string& subject) {
    if (!advancementWaits(event)) return;
    const std::string_view what = event;
    AdvancementContext c;
    if (what == "enter_block" || what == "slide_down_block") c.is("blocks", subject);
    else if (what == "summoned_entity" || what == "player_killed_entity") c.is("entity.entity_type", subject);
    else if (what == "crafter_recipe_crafted") c.is("recipes", subject);
    else c.is("item.items", subject);
    advancementEvent(event, std::move(c));
}

void GameSession::advancementEvent(const char* event, AdvancementContext context) {
    if (seat_ != 0) return;  // (the advancements are the first player's)
    if (!advancementWaits(event)) return;
    context.dimension.clear();
    context.event = event;
    playerFacts(context);
    evaluateAdvancements(context);
}

// An item used on a block: the block and the item, as they are when it is told (ItemUsedOnLocationTrigger).
void GameSession::usedOnBlock(const std::string& item, int x, int y, int z) {
    if (item.empty() || !advancementWaits("item_used_on_block")) return;
    AdvancementContext c;
    placeFacts(c, x, y, z);
    c.is("item.items", item);
    if (item.starts_with("music_disc_")) c.is("item.predicates.jukebox_playable", true);
    advancementEvent("item_used_on_block", std::move(c));
}

void GameSession::evaluateAdvancements(const AdvancementContext& context) {
    advancementTree_->evaluate(advancements_, context, [this](const AdvancementDef& d) {
        advancements_.erase(d.id);  // (grantAdvancement adds it again and tells the chat)
        grantAdvancement(d.id);
    });
}

// Each tick: the ones that measure how far the player has come since something began (ServerPlayer's start positions): a fall, levitation, a wind charge's throw, a ride in lava.
void GameSession::tickAdvancements() {
    if (!advancementTree_ || remote_) return;
    const std::array<double, 3> here = {player_.x, player_.y, player_.z};
    const auto since = [&](const char* event, const std::array<double, 3>& from, AdvancementContext c = {}) {
        if (!advancementWaits(event)) return;
        c.number("distance.y", std::abs(here[1] - from[1])).number("distance.horizontal", std::hypot(here[0] - from[0], here[2] - from[2])).number("start_position.position.y", from[1]);
        advancementEvent(event, std::move(c));
    };
    if (player_.fallDistance > 0.0 && !player_.onGround) {
        if (!fallFrom_) fallFrom_ = here;
    } else if (fallFrom_) {
        const std::array<double, 3> from = *std::exchange(fallFrom_, std::nullopt);
        if (!dead_ && player_.onGround) since("fall_from_height", from);
    }
    if (effects_.level("levitation") >= 0) {
        if (!levitateFrom_) levitateFrom_ = here;
        since("levitation", *levitateFrom_);
    } else levitateFrom_.reset();
    if (player_.windJumpY) {
        AdvancementContext c;
        c.is("cause.entity_type", "wind_charge");
        since("fall_after_explosion", {here[0], *player_.windJumpY, here[2]}, std::move(c));
    }
    const Mob* ridden = mount_ != 0 && mobSim_ ? mobSim_->find(mount_) : nullptr;
    if (ridden != nullptr && registry_->state(renderer_.level().block(fl(ridden->x), fl(ridden->y - 0.1), fl(ridden->z))).has(kStateLava)) {
        if (!lavaRideFrom_) lavaRideFrom_ = here;
        since("ride_entity_in_lava", *lavaRideFrom_);
    } else lavaRideFrom_.reset();
    if (player_.honeySliding) advancementEvent("slide_down_block", "honey_block");
    if (usingSpyglass_ && gameTime_ % 5 == 0 && mobSim_ && advancementWaits("using_item")) {  // (EntityPredicate looking_at: within 100, nothing in the way)
        const std::array<double, 3> eye = player_.eyePosition(1.0f);
        const auto look = Look{player_.yaw, player_.pitch}.forward();
        double distance = 0.0;
        const int seen = mobSim_->pick(eye, look, 100.0, &distance);
        if (const Mob* m = seen >= 0 && !raycastBlocks(renderer_.level(), eye, look, distance) ? mobSim_->find(seen) : nullptr) {
            AdvancementContext c;
            c.is("item.items", "spyglass").is("player.looking_at.entity_type", m->species->id);
            advancementEvent("using_item", std::move(c));
        }
    }
}

// VibrationSystem: a sneaking step beside something that would have heard it.
void GameSession::sneakPast() {
    if (!advancementWaits("avoid_vibration")) return;
    const auto near = [&](double x, double y, double z, double range) { return (x - player_.x) * (x - player_.x) + (y - player_.y) * (y - player_.y) + (z - player_.z) * (z - player_.z) <= range * range; };
    bool heard = std::any_of(sculkSensors_.begin(), sculkSensors_.end(), [&](const auto& s) { return near(s[0] + 0.5, s[1] + 0.5, s[2] + 0.5, 8.0); }) ||
                 std::any_of(shriekers_.begin(), shriekers_.end(), [&](const auto& s) { return near(s[0] + 0.5, s[1] + 0.5, s[2] + 0.5, 8.0); });
    if (mobSim_ && !heard) heard = std::any_of(mobSim_->mobs().begin(), mobSim_->mobs().end(), [&](const Mob& m) { return !m.dead() && std::string_view(m.species->id) == "warden" && near(m.x, m.y, m.z, 16.0); });
    if (heard) advancementEvent("avoid_vibration");
}

// RandomizableContainer.unpackLootTable: the chest of a structure opened for the first time (its loot was rolled as its chunk came in).
void GameSession::openedLoot(BlockStorage& storage) {
    const std::string table = storage.data.getString("OpenedLoot");
    if (table.empty()) return;
    std::erase_if(storage.data.fields, [](const auto& f) { return f.first == "OpenedLoot"; });
    generatedLoot(table);
}

void GameSession::generatedLoot(const std::string& table) {
    AdvancementContext c;
    c.is("loot_tables", plain(table));
    advancementEvent("player_generates_container_loot", std::move(c));
}

}  // namespace falcon
