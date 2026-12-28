// GameSession: buckets (BucketItem.use: an empty one scoops up a source of water or lava, a full one puts a source down; milk from a cow) and what water and lava do to each other when they
// touch (LiquidBlock.shouldSpreadLiquid: lava next to water turns to obsidian if it is a source and to cobblestone if it flows; lava that runs down onto water makes stone).
#include "falcon/game/game_session.hpp"
#include "falcon/world/brewing.hpp"
#include "game_session_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string_view>

namespace falcon {
namespace {

int fl(double v) { return static_cast<int>(std::floor(v)); }

// Bucketable: the mobs a bucket of water takes, and the sound they make going in or out (item.bucket.fill_<kind> / empty_<kind>).
bool bucketable(std::string_view id) { return id == "cod" || id == "salmon" || id == "pufferfish" || id == "tropical_fish" || id == "axolotl" || id == "tadpole"; }
const char* bucketSound(std::string_view id) { return id == "axolotl" ? "axolotl" : id == "tadpole" ? "tadpole" : "fish"; }
constexpr const char* kAxolotls[] = {"lucy", "wild", "gold", "cyan", "blue"};  // (Axolotl.Variant ids)

}  // namespace

// The sound a fluid makes when it fizzes (LiquidBlock.fizz): lava hitting water, water hitting the Nether's heat.
void GameSession::fizzAt(int x, int y, int z) {
    const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
    playWorldSound("block.lava.extinguish", SoundSource::Blocks, 0.5f, 2.6f + (randomFloat() - randomFloat()) * 0.8f, &at);
}

// What a change of a liquid block sets off: water in the Nether turns to steam at once; lava next to water becomes obsidian or cobblestone; water placed next to lava does the same to the lava.
void GameSession::fluidReact(int x, int y, int z) {
    if (remote_) return;
    const Level& level = renderer_.level();
    const Block here = level.block(x, y, z);
    const StateInfo& info = registry_->state(here);
    if (!info.has(kStateLiquid)) return;
    const bool lava = info.has(kStateLava), water = info.has(kStateWater);
    const auto obsidian = registry_->find("obsidian"), cobblestone = registry_->find("cobblestone");
    if (!obsidian || !cobblestone) return;
    if (water && rules().waterEvaporates) {  // (gameplay/water_evaporates)
        setBlock(x, y, z, Block::Air);
        fizzAt(x, y, z);
        return;
    }
    static constexpr int kSides[5][3] = {{0, 1, 0}, {1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}};  // (not from below)
    const auto isWater = [&](int px, int py, int pz) {
        const StateInfo& s = registry_->state(level.block(px, py, pz));
        return s.has(kStateWater) && s.has(kStateLiquid);
    };
    if (lava) {
        for (const auto& d : kSides) {
            if (isWater(x + d[0], y + d[1], z + d[2])) {
                setBlock(x, y, z, info.fluidLevel == 0 ? *obsidian : *cobblestone);
                fizzAt(x, y, z);
                return;
            }
            if (isBlockNamed(level.block(x + d[0], y + d[1], z + d[2]), "blue_ice") && isBlockNamed(level.block(x, y - 1, z), "soul_soil")) {
                setBlock(x, y, z, registry_->find("basalt").value_or(*cobblestone));
                fizzAt(x, y, z);
                return;
            }
        }
    } else if (water) {
        for (const auto& d : kSides) {  // the lava round the water that has this water above it or beside it
            const int lx = x - d[0], ly = y - d[1], lz = z - d[2];
            const StateInfo& s = registry_->state(level.block(lx, ly, lz));
            if (s.has(kStateLava) && s.has(kStateLiquid)) {
                setBlock(lx, ly, lz, s.fluidLevel == 0 ? *obsidian : *cobblestone);
                fizzAt(lx, ly, lz);
            }
        }
    }
}

// CushionItem.useOn: on the top of what was clicked, at the height of the click, where no other cushion is in the way; `hitY` that height.
// In a cauldron, hopper or composter it lies on the floor inside: the aim follows their hollow outlines, so `hitY` is already that
// floor (what the game gets by clipping again against #cushion_uses_collision_shape blocks' collision shapes).
bool GameSession::placeCushion(const BlockHit& hit, double hitY) {
    if (!mobSim_ || hit.face != kUp || !cushionFits(renderer_.level(), hit.x, hitY, hit.z, true)) return false;
    const double x = hit.x + 0.5, z = hit.z + 0.5;
    const Aabb box{x - 0.5, hitY, z - 0.5, x + 0.5, hitY + 0.25, z + 0.5};
    for (const Mob& m : mobSim_->mobs()) {
        if ((m.species->traits & kMobCushion) != 0 && !m.dead() && m.box().intersects(box)) return false;
    }
    ItemStack& held = inventory_.selectedItem();
    Mob* cushion = mobSim_->spawn(held.type().name, x, hitY, z, true);
    if (cushion == nullptr) return false;
    cushion->yaw = cushion->yawo = std::floor(player_.yaw / 90.0f + 0.5f) * 90.0f;
    cushion->customName = held.customName;
    const std::array<double, 3> at = {x, hitY, z};
    playWorldSound("entity.cushion.place", SoundSource::Blocks, 0.75f, 0.8f, &at);
    if (!creative()) {
        held.shrink(1);
        if (held.isEmpty()) held = ItemStack();
    }
    swingArm();
    return true;
}

// BoatItem.use: a boat of the item's kind where the eyes' ray meets water or a block's top (on the water's surface), facing the way the
// player looks; one is used up (not in creative). ponytail: placed at the hit cell's middle, not the exact point; no room check.
bool GameSession::placeBoat(const std::array<double, 3>& eye, const std::array<double, 3>& look) {
    if (!mobSim_ || mobSim_->pick(eye, look, 5.0) >= 0) return false;  // (an entity under the crosshair is used first: the boat to get in)
    const std::string kind = inventory_.selectedItem().type().name;
    const Level& level = renderer_.level();
    std::array<int, 3> previous{static_cast<int>(std::floor(eye[0])), static_cast<int>(std::floor(eye[1])), static_cast<int>(std::floor(eye[2]))};
    for (double t = 0.0; t <= 5.0; t += 0.02) {
        const std::array<int, 3> cell{static_cast<int>(std::floor(eye[0] + look[0] * t)), static_cast<int>(std::floor(eye[1] + look[1] * t)), static_cast<int>(std::floor(eye[2] + look[2] * t))};
        if (cell == previous) continue;
        const Block b = level.block(cell[0], cell[1], cell[2]);
        const StateInfo& info = registry_->state(b);
        const bool water = info.has(kStateWater);
        if (registry_->isAir(b) || (!water && !info.has(kStateOpaqueCube) && !info.has(kStateLiquid))) {
            previous = cell;
            continue;
        }
        if (info.has(kStateLava)) return false;
        double y = cell[1] + 1.0;
        if (water) y = cell[1] + 0.9;
        else if (previous[1] != cell[1] + 1) return false;  // (only on a top face)
        Mob* boat = mobSim_->spawn(kind, cell[0] + 0.5, y, cell[2] + 0.5, true);
        if (boat == nullptr) return false;  // (no species for this wood: the item is kept)
        boat->yaw = player_.yaw;
        if (!creative()) {
            inventory_.selectedItem().shrink(1);
            if (inventory_.selectedItem().isEmpty()) inventory_.selectedItem() = ItemStack();
        }
        swingArm();
        return true;
    }
    return false;
}

bool GameSession::isMobBucket(const std::string& item) { return item.ends_with("_bucket") && bucketable(item.substr(0, item.size() - 7)); }

// MobBucketItem.checkExtraContent: the mob in the bucket comes out where its water went, kept for good (fromBucket); nothing for another bucket.
void GameSession::releaseFromBucket(const ItemStack& bucket, const std::array<int, 3>& put) {
    if (bucket.isEmpty() || !mobSim_ || !isMobBucket(bucket.type().name)) return;
    const std::string fish = bucket.type().name.substr(0, bucket.type().name.size() - 7);
    if (Mob* m = mobSim_->spawn(fish, put[0] + 0.5, put[1], put[2] + 0.5, true)) {
        const std::string data = componentValue(bucket.components, "bucket_entity_data");
        const auto field = [&](const char* key) -> std::optional<double> {
            const std::size_t i = data.find(std::string(key) + ":");
            if (i == std::string::npos) return std::nullopt;
            return std::atof(data.c_str() + i + std::strlen(key) + 1);
        };
        if (const auto h = field("Health"); h && *h > 0.0) m->health = static_cast<float>(*h);
        if (const auto v = field("Variant"); v && fish == "axolotl" && *v >= 0.0 && *v < 5.0) m->variant = kAxolotls[static_cast<int>(*v)];
        if (const auto a = field("Age"); a && fish == "tadpole") m->growth = std::max(1, 24000 - static_cast<int>(*a));
        if (const auto v = field("BucketVariantTag"); v && fish == "tropical_fish") m->variant = std::to_string(static_cast<long long>(*v));
    }
    const std::array<double, 3> at = {put[0] + 0.5, put[1] + 0.5, put[2] + 0.5};
    playWorldSound(std::string("item.bucket.empty_") + bucketSound(fish), SoundSource::Neutral, 1.0f, 1.0f, &at);
}

// SulfurCube.loadFromBucketTag: the cube that went into the bucket comes out, with its health, block and name.
bool GameSession::pourCube(const ItemStack& bucket, double x, double y, double z) {
    Mob* cube = mobSim_ ? mobSim_->spawn("sulfur_cube", x, y, z, true) : nullptr;
    if (cube == nullptr) return false;
    const auto after = [](const std::string& text, const std::string& key) {  // (what follows it, or nothing)
        const std::size_t i = text.find(key);
        return i == std::string::npos ? std::string() : text.substr(i + key.size());
    };
    const std::string data = componentValue(bucket.components, "bucket_entity_data"), content = after(componentValue(bucket.components, "sulfur_cube_content"), "id:\"");
    if (const double health = std::atof(after(data, "Health:").c_str()); health > 0.0) cube->health = std::min(cube->topHealth(), static_cast<float>(health));
    cube->ageLocked = after(data, "age_locked:").starts_with('1');
    cube->noAi = after(data, "NoAI:").starts_with('1');
    cube->customName = bucket.customName;
    const std::string block = content.substr(0, content.find('"'));
    if (const auto held = itemRegistry().find(block.starts_with("minecraft:") ? block.substr(10) : block); held && !content.empty()) cube->body = ItemStack(*held, 1);
    return true;
}

// A bucket in use: what the ray from the eyes meets. An empty bucket stops at a source of fluid (and at any block); a full one passes through fluid and stops at a block.
bool GameSession::useBucket(const std::array<double, 3>& eye, const std::array<double, 3>& look) {
    const std::string name = inventory_.selectedItem().type().name;
    const bool bottle = name == "glass_bottle";  // BottleItem.use: the same ray, water only, and the water stays
    if (bottle && mobSim_ && mobSim_->takeBreath(player_.boundingBox())) {  // BottleItem.use: first, the dragon's breath about the player goes into it
        playWorldSound("item.bottle.fill_dragonbreath", SoundSource::Neutral, 1.0f, 1.0f);
        if (const auto breath = itemRegistry().find("dragon_breath")) {
            ItemStack filled(*breath, 1);
            ItemStack& held = inventory_.selectedItem();
            if (!creative()) held.shrink(1);
            if (held.isEmpty()) held = filled;
            else if (!inventory_.add(filled)) dropFromPlayer(filled);
        }
        swingArm();
        return true;
    }
    const bool empty = name == "bucket" || bottle;
    const bool lavaBucket = name == "lava_bucket";
    const std::string fish = name.ends_with("_bucket") && bucketable(name.substr(0, name.size() - 7)) ? name.substr(0, name.size() - 7) : std::string();
    if (name == "water_bucket" && mobSim_) {  // Bucketable.bucketMobPickup: a fish, axolotl or tadpole goes into the bucket, with its health and kind
        const int id = mobSim_->pick(eye, look, 3.0);
        if (Mob* m = id >= 0 ? mobSim_->find(id) : nullptr; m != nullptr && !m->dead() && bucketable(m->species->id)) {
            const std::string kind = m->species->id;
            if (const auto item = itemRegistry().find(kind + "_bucket")) {
                ItemStack filled(*item, 1);
                char data[96];
                std::snprintf(data, sizeof data, "{Health:%gf", static_cast<double>(m->health));
                std::string entity = data;
                if (kind == "axolotl") {
                    const auto v = std::find(std::begin(kAxolotls), std::end(kAxolotls), m->variant);
                    entity += ",Variant:" + std::to_string(v == std::end(kAxolotls) ? 0 : static_cast<int>(v - std::begin(kAxolotls)));
                }
                if (kind == "tadpole") entity += ",Age:" + std::to_string(24000 - m->growth);
                if (kind == "tropical_fish" && !m->variant.empty()) entity += ",BucketVariantTag:" + m->variant;
                filled.components = editComponents("", {}, "bucket_entity_data", entity + "}");
                advancementEvent("filled_bucket", filled.type().name);
                const std::array<double, 3> at = {m->x, m->y, m->z};
                m->health = 0.0f;
                m->deathTime = 100;  // (gone at once, nothing dropped)
                playWorldSound(std::string("item.bucket.fill_") + bucketSound(kind), SoundSource::Neutral, 1.0f, 1.0f, &at);
                ItemStack& held = inventory_.selectedItem();  // (ItemUtils.createFilledResult: in creative the full one is added and the water stays)
                if (creative()) (void)inventory_.add(filled);
                else if (held.count <= 1) held = filled;
                else {
                    held.shrink(1);
                    if (!inventory_.add(filled)) dropFromPlayer(filled);
                }
                swingArm();
                return true;
            }
        }
    }
    const Level& level = renderer_.level();
    // March along the look until something is hit: the cell and the one before it (which says which face).
    constexpr double kReach = 5.0;
    std::array<int, 3> hit{0, 0, 0}, before{fl(eye[0]), fl(eye[1]), fl(eye[2])};
    bool found = false;
    bool fluidHit = false;
    std::array<int, 3> previous = before;
    for (double t = 0.0; t <= kReach && !found; t += 0.02) {
        const std::array<int, 3> cell{fl(eye[0] + look[0] * t), fl(eye[1] + look[1] * t), fl(eye[2] + look[2] * t)};
        if (cell == previous) continue;
        const Block b = level.block(cell[0], cell[1], cell[2]);
        if (cell[1] < kMinY || cell[1] >= kMaxY) break;
        const StateInfo& info = registry_->state(b);
        if (registry_->isAir(b)) {
            previous = cell;
            continue;
        }
        if (info.has(kStateLiquid)) {
            if (empty && info.fluidLevel == 0 && (info.has(kStateWater) || info.has(kStateLava))) {  // a source: the bucket takes it
                hit = cell;
                before = previous;
                found = fluidHit = true;
                break;
            }
            previous = cell;  // (flowing fluid is no obstacle to the ray)
            continue;
        }
        hit = cell;
        before = previous;
        found = true;
    }
    if (!found) return false;
    if (name == "sulfur_cube_bucket") {  // SulfurCubeBucket.use: the cube comes out in the air in front of the block, and the bucket is empty again.
        if (!mobSim_ || !registry_->isAir(level.block(before[0], before[1], before[2]))) return false;
        const std::array<double, 3> at = {before[0] + 0.5, before[1] + 0.5, before[2] + 0.5};
        if (!pourCube(inventory_.selectedItem(), at[0], at[1] - 0.5, at[2])) return false;
        playWorldSound("item.bucket.empty_sulfur_cube", SoundSource::Neutral, 1.0f, 1.0f, &at);
        if (const auto empty = itemRegistry().find("bucket")) {
            ItemStack& held = inventory_.selectedItem();
            if (held.count <= 1) held = ItemStack(*empty, 1);
            else {
                held.shrink(1);
                ItemStack bucket(*empty, 1);
                if (!inventory_.add(bucket)) dropFromPlayer(bucket);
            }
        }
        swingArm();
        return true;
    }
    const Block target = level.block(hit[0], hit[1], hit[2]);
    const StateInfo& targetInfo = registry_->state(target);
    const auto fullItem = [&](bool lava) { return itemRegistry().find(lava ? "lava_bucket" : "water_bucket"); };
    const auto giveBack = [&](Item item) {  // the bucket is used up and what it turned into comes into the hand (or, if more were held, into the inventory)
        if (creative()) return;
        ItemStack& held = inventory_.selectedItem();
        if (held.count <= 1) {
            held = ItemStack(item, 1);
        } else {
            held.shrink(1);
            ItemStack made(item, 1);
            if (!inventory_.add(made)) dropFromPlayer(made);
        }
    };
    const std::array<double, 3> where = {hit[0] + 0.5, hit[1] + 0.5, hit[2] + 0.5};
    if (bottle) {
        if (!(fluidHit && targetInfo.has(kStateWater)) && registry_->get(target, "waterlogged") != "true") return false;
        ItemStack water = makePotionStack("potion", "water");
        session::dressPotion(water);
        if (!creative()) {
            ItemStack& held = inventory_.selectedItem();
            if (held.count <= 1) {
                held = water;
            } else {
                held.shrink(1);
                if (!inventory_.add(water)) dropFromPlayer(water);
            }
        }
        playWorldSound("item.bottle.fill", SoundSource::Neutral, 1.0f, 1.0f, &where);
        swingArm();
        return true;
    }
    if (empty) {
        if (fluidHit) {  // BucketPickup.pickupBlock: the source is gone and the bucket is full
            const bool lava = targetInfo.has(kStateLava);
            const auto filled = fullItem(lava);
            if (!filled) return false;
            setBlock(hit[0], hit[1], hit[2], Block::Air);
            giveBack(*filled);
            playWorldSound(lava ? "item.bucket.fill_lava" : "item.bucket.fill", SoundSource::Blocks, 1.0f, 1.0f, &where);
            swingArm();
            return true;
        }
        if (registry_->get(target, "waterlogged") == "true") {  // a waterlogged block gives up its water
            setBlock(hit[0], hit[1], hit[2], registry_->with(target, "waterlogged", "false"));
            if (const auto filled = fullItem(false)) giveBack(*filled);
            playWorldSound("item.bucket.fill", SoundSource::Blocks, 1.0f, 1.0f, &where);
            swingArm();
            return true;
        }
        if (isBlockNamed(target, "powder_snow")) {  // PowderSnowBlock.pickupBlock
            const auto filled = itemRegistry().find("powder_snow_bucket");
            if (!filled) return false;
            particles_.blockBroken(target, hit[0], hit[1], hit[2], services_.options.particles);
            setBlock(hit[0], hit[1], hit[2], Block::Air);
            giveBack(*filled);
            playWorldSound("item.bucket.fill_powder_snow", SoundSource::Blocks, 1.0f, 1.0f, &where);
            swingArm();
            return true;
        }
        // a cow gives milk to an empty bucket (Cow.mobInteract)
        if (mobSim_) {
            const int mob = mobSim_->pick(eye, look, 3.0);
            if (const Mob* cow = mob >= 0 ? mobSim_->find(mob) : nullptr; cow != nullptr && std::string(cow->species->id) == "cow") {
                if (const auto milk = itemRegistry().find("milk_bucket")) {
                    giveBack(*milk);
                    playWorldSound("entity.cow.milk", SoundSource::Neutral, 1.0f, 1.0f, &where);
                    swingArm();
                    return true;
                }
            }
        }
        return false;
    }
    if (name == "powder_snow_bucket") {  // SolidBucketItem: put down like any block, in place of what gives way or against the face that was hit
        const std::array<int, 3> cell = targetInfo.has(kStateReplaceable) ? hit : before;
        const Block there = level.block(cell[0], cell[1], cell[2]);
        const auto snow = registry_->find("powder_snow");
        const auto emptied = itemRegistry().find("bucket");
        if (!snow || !emptied || cell[1] < kMinY || cell[1] >= kMaxY || (!registry_->isAir(there) && !registry_->state(there).has(kStateReplaceable))) return false;
        setBlock(cell[0], cell[1], cell[2], *snow);
        giveBack(*emptied);
        const std::array<double, 3> at = {cell[0] + 0.5, cell[1] + 0.5, cell[2] + 0.5};
        vibration(at[0], at[1], at[2], 13);
        playWorldSound("item.bucket.empty_powder_snow", SoundSource::Blocks, 1.0f, 1.0f, &at);
        swingArm();
        return true;
    }
    // A full bucket: a source goes where the clicked block says (inside it if it can hold the fluid or is washed away, else beside it, on the face that was hit).
    const bool replaceable = targetInfo.has(kStateReplaceable) && !targetInfo.has(kStateLiquid);
    const bool waterloggable = !lavaBucket && registry_->get(target, "waterlogged") == "false";
    std::array<int, 3> put = replaceable ? hit : before;
    if (waterloggable) put = hit;
    const Block atPut = level.block(put[0], put[1], put[2]);
    const StateInfo& putInfo = registry_->state(atPut);
    if (put[1] < kMinY || put[1] >= kMaxY) return false;
    if (!waterloggable && !registry_->isAir(atPut) && !putInfo.has(kStateReplaceable) && !putInfo.has(kStateLiquid)) return false;  // (a fluid is replaced by the other one: a source of water by lava, and the two set)
    if (putInfo.has(kStateLiquid) && putInfo.fluidLevel == 0 && ((lavaBucket && putInfo.has(kStateLava)) || (!lavaBucket && putInfo.has(kStateWater)))) return false;  // (it is full there already)
    const auto bucket = itemRegistry().find("bucket");
    if (!bucket) return false;
    const std::array<double, 3> at = {put[0] + 0.5, put[1] + 0.5, put[2] + 0.5};
    const auto release = [&] { releaseFromBucket(inventory_.selectedItem(), put); };
    if (!lavaBucket && rules().waterEvaporates) {  // the heat of the Nether: the water boils away, and the bucket is empty
        release();
        giveBack(*bucket);
        playWorldSound("block.fire.extinguish", SoundSource::Blocks, 0.5f, 2.6f + (randomFloat() - randomFloat()) * 0.8f, &at);
        swingArm();
        return true;
    }
    if (replaceable && !registry_->isAir(atPut)) breakBlockAt(put[0], put[1], put[2], !creative());  // (a plant washed away drops what it gives)
    if (waterloggable) {
        setBlock(put[0], put[1], put[2], registry_->with(atPut, "waterlogged", "true"));
    } else {
        const Block fluid = registry_->with(lavaBucket ? commonBlocks().lava : commonBlocks().water, "level", "0");
        setBlock(put[0], put[1], put[2], fluid);
    }
    release();
    giveBack(*bucket);
    if (fish.empty()) playWorldSound(lavaBucket ? "item.bucket.empty_lava" : "item.bucket.empty", SoundSource::Blocks, 1.0f, 1.0f, &at);
    swingArm();
    return true;
}

}  // namespace falcon
