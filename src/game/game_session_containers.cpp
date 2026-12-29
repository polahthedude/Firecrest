#include "falcon/assets/data_packs.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/platform/control_schemes.hpp"
#include "falcon/util/log.hpp"
#include "command_runner.hpp"
#include "game_session_internal.hpp"

#include "falcon/world/block_containers.hpp"
#include "falcon/world/block_render.hpp"
#include "falcon/world/recipes.hpp"
#include "falcon/assets/snbt.hpp"
#include "falcon/world/rails.hpp"
#include "falcon/world/brewing.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/render/block_entity_quads.hpp"
#include "falcon/render/particles.hpp"
#include "falcon/game/creative_tabs.hpp"
#include "falcon/game/item_names.hpp"

#include <sstream>
#include <nlohmann/json.hpp>
#include <fstream>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <string>

// GameSession: the blocks of a world played here that hold items or open a window: a crafting table, chests (single and double), barrels, shulker boxes, hoppers, dispensers and droppers,
// the player's ender chest, and furnaces, blast furnaces and smokers that burn fuel and cook.

namespace falcon {

using namespace session;

namespace {

// The four horizontal directions in the order the game turns them clockwise (Direction.getClockWise): north, east, south, west.
constexpr int kStepX[4] = {0, 1, 0, -1};
constexpr int kStepZ[4] = {-1, 0, 1, 0};
constexpr const char* kDirectionName[4] = {"north", "east", "south", "west"};

int directionOf(std::string_view name) {
    for (int i = 0; i < 4; ++i) {
        if (name == kDirectionName[i]) return i;
    }
    return -1;
}
int clockwise(int d) { return (d + 1) % 4; }
int counterClockwise(int d) { return (d + 3) % 4; }
int opposite(int d) { return (d + 2) % 4; }
// The horizontal direction of a block face (-1 for up and down).
int directionOfFace(int face) {
    switch (face) {
        case kEast: return 1;
        case kWest: return 3;
        case kSouth: return 2;
        case kNorth: return 0;
        default: return -1;
    }
}

}  // namespace

// ChestBlock.getConnectedDirection: where the other half of a double chest is.
static int connectedDirection(int facing, std::string_view type) { return type == "left" ? clockwise(facing) : counterClockwise(facing); }

// A chest that was just put down joins a single chest of the same facing next to it (ChestBlock.getStateForPlacement), and that chest becomes the other half
// (ChestBlock.updateShape). Sneaking joins only the chest that was clicked on the side.
void GameSession::connectChest(int x, int y, int z) {
    const Block placed = renderer_.level().block(x, y, z);
    if (storageKindOf(registry_->type(placed).name) != StorageKind::Chest || registry_->get(placed, "type").empty()) return;
    const int block = registry_->state(placed).block;
    const auto candidate = [&](int dir) -> int {  // ChestBlock.candidatePartnerFacing: the facing of a single chest of this block on that side, or -1
        const Block there = renderer_.level().block(x + kStepX[dir], y, z + kStepZ[dir]);
        if (registry_->state(there).block != block || registry_->get(there, "type") != "single") return -1;
        return directionOf(registry_->get(there, "facing"));
    };
    int facing = directionOf(registry_->get(placed, "facing"));
    if (facing < 0) return;
    std::string type = "single";
    const bool secondary = player_.sneaking;
    const int clicked = target_ ? directionOfFace(target_->face) : -1;
    if (clicked >= 0 && secondary) {
        const int connected = candidate(opposite(clicked));
        if (connected >= 0 && (connected % 2) != (clicked % 2)) {
            facing = connected;
            type = counterClockwise(connected) == opposite(clicked) ? "right" : "left";
        }
    }
    if (type == "single" && !secondary) {
        if (facing == candidate(clockwise(facing))) type = "left";
        else if (facing == candidate(counterClockwise(facing))) type = "right";
    }
    if (type == "single") return;
    Block now = registry_->with(placed, "facing", kDirectionName[facing]);
    now = registry_->with(now, "type", type);
    setBlock(x, y, z, now);
    const int side = connectedDirection(facing, type);
    const int px = x + kStepX[side], pz = z + kStepZ[side];
    const Block partner = renderer_.level().block(px, y, pz);
    setBlock(px, y, pz, registry_->with(partner, "type", type == "left" ? "right" : "left"));
}

// A block that held items was taken away or turned into another block: what it held falls out (Containers.dropContents), and the other half of a double chest is a single chest again.
void GameSession::storageBlockReplaced(Block old, Block now, int x, int y, int z) {
    if (registry_->type(now).name == "trial_spawner" && registry_->type(old).name != "trial_spawner") trialSpawners_.try_emplace({x, y, z});  // (a placed one: no config, it only shows its flames)
    else if (registry_->type(old).name == "trial_spawner" && registry_->type(now).name != "trial_spawner") trialSpawners_.erase({x, y, z});
    if (registry_->type(old).name == "vault" && registry_->type(now).name != "vault") vaultsUsed_.erase({x, y, z}), (void)storages_.take({x, y, z});  // (one put there later is a new one)
    if (const std::string& n = registry_->type(old).name; (n == "suspicious_sand" || n == "suspicious_gravel") && registry_->type(now).name != n) {
        (void)storages_.take({x, y, z});  // (its loot table goes with it: broken or brushed)
        return;
    }
    if (registry_->type(old).name == "spawner" && registry_->type(now).name != "spawner") {
        (void)storages_.take({x, y, z});
        return;
    }
    if (const std::string& n = registry_->type(old).name; (n == "campfire" || n == "soul_campfire") && registry_->type(now).name != n) {  // (the food on it falls off)
        if (auto storage = storages_.take({x, y, z})) {
            for (int i = 0; i < storage->items.size(); ++i) {
                if (!storage->items.item(i).isEmpty()) itemEntities_.spawn(storage->items.item(i), x + 0.5, y + 0.5, z + 0.5, (randomFloat() - 0.5) * 0.1, 0.2, (randomFloat() - 0.5) * 0.1, 10, randomFloat() * 6.2831855f);
            }
        }
        return;
    }
    if (registry_->type(old).name == "decorated_pot" && registry_->type(now).name != "decorated_pot") {  // (what it held falls out; its sherds stay for the pot's own drop)
        if (BlockStorage* s = storages_.find({x, y, z}); s != nullptr && s->items.size() > 0 && !s->items.item(0).isEmpty()) {
            itemEntities_.spawn(s->items.item(0), x + 0.5, y + 0.5, z + 0.5, (randomFloat() - 0.5) * 0.1, 0.2, (randomFloat() - 0.5) * 0.1, 10, randomFloat() * 6.2831855f);
            s->items.item(0) = ItemStack();
        }
    }
    if (const std::string& oldName = registry_->type(old).name; (oldName == "chiseled_bookshelf" || isShelfBlock(oldName)) && registry_->type(now).name != oldName) {  // (its books or items fall out)
        if (auto storage = storages_.take({x, y, z})) {
            for (int i = 0; i < storage->items.size(); ++i) {
                if (storage->items.item(i).isEmpty()) continue;
                const auto vx = (randomFloat() - 0.5) * 0.1;
                const auto vz = (randomFloat() - 0.5) * 0.1;
                const auto yaw = randomFloat() * 6.2831855f;
                itemEntities_.spawn(storage->items.item(i), x + 0.5, y + 0.5, z + 0.5, vx, 0.2, vz, 10, yaw);
            }
        }
        return;
    }
    if (registry_->type(old).name == "jukebox" && registry_->type(now).name != "jukebox") {  // (JukeboxBlock.onRemove: the disc pops out, the song stops)
        stopJukebox({x, y, z});
        if (auto storage = storages_.take({x, y, z}); storage && !storage->items.item(0).isEmpty()) {
            itemEntities_.spawn(storage->items.item(0), x + 0.5, y + 1.01, z + 0.5, (randomFloat() - 0.5) * 0.1, 0.1, (randomFloat() - 0.5) * 0.1, 10, randomFloat() * 6.2831855f);
        }
        return;
    }
    if (registry_->type(old).name == "lectern" && registry_->type(now).name != "lectern") {  // (LecternBlock.onRemove: the book falls out)
        if (auto storage = storages_.take({x, y, z}); storage && !storage->items.item(0).isEmpty()) {
            itemEntities_.spawn(storage->items.item(0), x + 0.5, y + 1.01, z + 0.5, (randomFloat() - 0.5) * 0.1, 0.1, (randomFloat() - 0.5) * 0.1, 10, randomFloat() * 6.2831855f);
        }
        return;
    }
    if (!registry_->state(old).has(kStateBlockEntity) || registry_->state(old).block == registry_->state(now).block) return;
    const StorageKind kind = storageKindOf(registry_->type(old).name);
    if (kind == StorageKind::None) return;
    if (kind == StorageKind::Chest) {
        const std::string_view type = registry_->get(old, "type");
        const int facing = directionOf(registry_->get(old, "facing"));
        if ((type == "left" || type == "right") && facing >= 0) {
            const int side = connectedDirection(facing, type);
            const int px = x + kStepX[side], pz = z + kStepZ[side];
            const Block partner = renderer_.level().block(px, y, pz);
            if (registry_->state(partner).block == registry_->state(old).block && registry_->get(partner, "type") != "single") setBlock(px, y, pz, registry_->with(partner, "type", "single"));
        }
    }
    const auto storage = storages_.take({x, y, z});
    if (openStoragePos_ && *openStoragePos_ == std::array<int, 3>{x, y, z}) containerCloseRequested_ = true;
    if (!storage) return;
    brokenStorage_ = BrokenStorage{{x, y, z}, storage->data.getString("CustomName"), kind == StorageKind::Shulker ? containerComponent(storage->items) : std::string()};
    if (kind == StorageKind::Shulker) return;  // (a shulker box keeps its items: collectDrop)
    for (int i = 0; i < storage->items.size(); ++i) {
        ItemStack stack = storage->items.item(i);
        while (!stack.isEmpty()) {  // Containers.dropItemStack: in pieces of 10 to 30, spread over the cell
            const double px = x + 0.125 + randomFloat() * 0.75, py = y + randomFloat() * 0.75, pz = z + 0.125 + randomFloat() * 0.75;
            const ItemStack piece = stack.split(10 + static_cast<int>(randomFloat() * 21.0f));
            itemEntities_.spawn(piece, px, py, pz, (randomFloat() - randomFloat()) * 0.115, 0.2 + (randomFloat() - randomFloat()) * 0.115, (randomFloat() - randomFloat()) * 0.115, 10,
                                randomFloat() * 6.2831855f);
        }
    }
}

std::optional<std::array<int, 3>> GameSession::chestPartner(int x, int y, int z) const {
    const Block block = renderer_.level().block(x, y, z);
    if (storageKindOf(registry_->type(block).name) != StorageKind::Chest) return std::nullopt;
    const std::string_view type = registry_->get(block, "type");
    const int facing = directionOf(registry_->get(block, "facing"));
    if ((type != "left" && type != "right") || facing < 0) return std::nullopt;
    const int side = connectedDirection(facing, type);
    const std::array<int, 3> other = {x + kStepX[side], y, z + kStepZ[side]};
    const Block there = renderer_.level().block(other[0], other[1], other[2]);
    if (registry_->state(there).block != registry_->state(block).block || registry_->get(there, "type") == "single") return std::nullopt;
    return other;
}

// A block entity starts moving: its cell leaves the chunk mesh (blockExtras) and is drawn each frame until it is still again.
GameSession::BlockAnim& GameSession::blockAnim(const std::array<int, 3>& pos, std::uint8_t kind) {
    const auto [it, fresh] = blockAnims_.try_emplace(pos);
    if (fresh) {
        it->second.kind = kind;
        renderer_.remeshBlock(pos[0], pos[1], pos[2]);
    }
    return it->second;
}

// ContainerOpenersCounter.onOpen / onClose of the one player here: a chest's lid (both halves of a double chest), an ender chest's, a shulker
// box's start to open or close; a barrel's `open` follows (BarrelBlockEntity.updateBlockState).
void GameSession::containerOpened(const std::array<int, 3>& pos, StorageKind kind, bool open) {
    if (BlockStorage* s = open ? storages_.find(pos) : nullptr) openedLoot(*s);
    if (open && mobSim_ && (kind == StorageKind::Chest || kind == StorageKind::EnderChest || kind == StorageKind::Shulker || kind == StorageKind::Barrel)) mobSim_->angerPiglins(player_.x, player_.y, player_.z);
    if (kind == StorageKind::Chest || kind == StorageKind::EnderChest || kind == StorageKind::Shulker) {
        if (storageKindOf(registry_->type(renderer_.level().block(pos[0], pos[1], pos[2])).name) != kind) return;
        if (open || blockAnims_.count(pos) != 0) blockAnim(pos, 0).lid.open = open;
        if (const auto other = chestPartner(pos[0], pos[1], pos[2]); other && (open || blockAnims_.count(*other) != 0)) blockAnim(*other, 0).lid.open = open;
        if (redstone_ && registry_->type(renderer_.level().block(pos[0], pos[1], pos[2])).name == "trapped_chest") {  // TrappedChestBlockEntity.signalOpenCount
            redstone_->blockChanged(pos[0], pos[1], pos[2]);
            if (const auto other = chestPartner(pos[0], pos[1], pos[2])) redstone_->blockChanged((*other)[0], (*other)[1], (*other)[2]);
        }
    } else if (kind == StorageKind::Barrel) {
        const Block b = renderer_.level().block(pos[0], pos[1], pos[2]);
        if (registry_->type(b).name == "barrel") setBlock(pos[0], pos[1], pos[2], registry_->with(b, "open", open ? "true" : "false"));
    }
}

// BellBlock.attemptToRing: block event 1 toward `direction` (0 north, 1 east, 2 south, 3 west) and the ring.
void GameSession::ringBell(int x, int y, int z, int direction) {
    blockAnim({x, y, z}, 1).bell.ring(direction);
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    playWorldSound("block.bell.use", SoundSource::Blocks, 2.0f, 1.0f, &where);
}

// BellBlock.useWithoutItem / isProperHit: a side face below the top 3/16, on a side the bell swings toward (a floor bell along its facing, a wall bell
// across it, a ceiling bell any side).
bool GameSession::useBell(int x, int y, int z) {
    const Block b = renderer_.level().block(x, y, z);
    if (registry_->type(b).name != "bell" || !target_) return false;
    const int dir = directionOfFace(target_->face);
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    const double hitY = eye[1] + Look{player_.yaw, player_.pitch}.forward()[1] * target_->distance - y;
    if (dir < 0 || hitY > 0.8124f) return false;
    const int facing = directionOf(registry_->get(b, "facing"));
    const std::string_view attach = registry_->get(b, "attachment");
    const bool sameAxis = facing >= 0 && facing % 2 == dir % 2;
    if (!(attach == "ceiling" || (attach == "floor" && sameAxis) || ((attach == "single_wall" || attach == "double_wall") && !sameAxis))) return false;
    ringBell(x, y, z, dir);
    addStat("custom/bell_ring");
    swingArm();
    return true;
}

// CakeBlock and CandleCakeBlock.useItemOn / useWithoutItem, and CandleBlock's: an empty hand puts lit candles out (a cake's when it is the candle that is
// clicked), a candle goes on a whole cake, and a hungry player eats a slice (2 food, 0.4 saturation; a candle cake loses its candle).
bool GameSession::useCake(int x, int y, int z) {
    const Block b = renderer_.level().block(x, y, z);
    const std::string& name = registry_->type(b).name;
    const bool candleCake = name.ends_with("candle_cake"), candle = !candleCake && (name == "candle" || name.ends_with("_candle"));
    if (name != "cake" && !candleCake && !candle) return false;
    ItemStack& held = inventory_.selectedItem();
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    const double hitY = target_ ? player_.eyePosition(partialTick_)[1] + Look{player_.yaw, player_.pitch}.forward()[1] * target_->distance - y : 0.0;
    if (held.isEmpty() && registry_->get(b, "lit") == "true" && (candle || hitY > 0.5)) {
        setBlock(x, y, z, registry_->with(b, "lit", "false"));
        playWorldSound("block.candle.extinguish", SoundSource::Blocks, 1.0f, 1.0f, &where);
        particles_.spawn("smoke", where[0], y + (candle ? 0.5 : 1.0), where[2], 0.0, 0.1, 0.0);
        swingArm();
        return true;
    }
    if (candle) return false;
    if (!held.isEmpty() && (held.type().name == "flint_and_steel" || held.type().name == "fire_charge")) return false;  // (it lights the candle)
    if (name == "cake" && !held.isEmpty() && (held.type().name == "candle" || held.type().name.ends_with("_candle")) && registry_->get(b, "bites") == "0") {
        const auto topped = registry_->find(held.type().name + "_cake");
        if (!topped) return false;
        if (creative()) addStat("used/" + held.type().name);  // (creative: what goes down is counted by interact())
        if (!creative()) {
            held.shrink(1);
            if (held.isEmpty()) held = ItemStack();
        }
        setBlock(x, y, z, *topped);
        playWorldSound("block.cake.add_candle", SoundSource::Blocks, 1.0f, 1.0f, &where);
        swingArm();
        return true;
    }
    if (!creative() && vitals_.food >= 20) return false;
    addStat("custom/eat_cake_slice");
    vitals_.food = std::min(20, vitals_.food + 2);
    vitals_.saturation = std::clamp(vitals_.saturation + 0.4f, 0.0f, static_cast<float>(vitals_.food));
    vibration(where[0], where[1], where[2], 8);  // (GameEvent.EAT)
    const int bites = candleCake ? 0 : std::atoi(std::string(registry_->get(b, "bites")).c_str());
    const auto cake = registry_->find("cake");
    setBlock(x, y, z, bites < 6 && cake ? registry_->with(*cake, "bites", std::to_string(bites + 1)) : Block::Air);
    if (candleCake) {
        if (const auto dropped = itemRegistry().find(name.substr(0, name.size() - 5))) itemEntities_.spawn(ItemStack(*dropped, 1), where[0], where[1], where[2], 0.0, 0.2, 0.0, 10, randomFloat() * 6.2831855f);
    }
    swingArm();
    return true;
}

bool GameSession::usePot(int x, int y, int z) {
    const std::string& potName = registry_->type(renderer_.level().block(x, y, z)).name;
    if (potName == "flower_pot" || potName.starts_with("potted_")) {
        // FlowerPotBlock: an empty pot takes a plant that can be potted (used up, not in creative); a potted plant comes out whatever the hand holds (into the
        // hand when it is empty, else the inventory or the ground), and the pot is left empty.
        ItemStack& held = inventory_.selectedItem();
        if (potName == "flower_pot") {
            const auto potted = held.isEmpty() ? std::nullopt : registry_->find(pottedBlockName(held.type().name));
            if (!potted) return false;
            setBlock(x, y, z, *potted);
            addStat("custom/pot_flower");
            if (!creative()) {
                held.shrink(1);
                if (held.isEmpty()) held = ItemStack();
            }
        } else {
            const auto plant = itemRegistry().find(pottedPlantItem(potName));
            const auto pot = registry_->find("flower_pot");
            if (!plant || !pot) return false;
            setBlock(x, y, z, *pot);
            ItemStack out(*plant, 1);
            if (held.isEmpty()) held = out;
            else if (!inventory_.add(out)) dropFromPlayer(out);
        }
        swingArm();
        return true;
    }
    if (potName != "decorated_pot") return false;
    // DecoratedPotBlock.useItemOn: one of the held item goes in when the pot is empty or holds the same and has room (a happy wobble and the
    // insert sound, the pitch rising as it fills); else, or with an empty hand, the sad wobble and the fail sound.
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    ItemStack& held = inventory_.selectedItem();
    BlockStorage& pot = storages_.ensure({x, y, z}, StorageKind::Pot);
    ItemStack& inside = pot.items.item(0);
    if (!held.isEmpty() && (inside.isEmpty() || (inside.item == held.item && inside.components == held.components && inside.count < inside.maxStackSize()))) {
        if (inside.isEmpty()) inside = held.copyWithCount(1);
        else ++inside.count;
        if (!creative()) {
            held.shrink(1);
            if (held.isEmpty()) held = ItemStack();
        }
        blockAnim({x, y, z}, 2).pot = PotWobble{true, gameTime_};
        playWorldSound("block.decorated_pot.insert", SoundSource::Blocks, 1.0f, 0.7f + 0.5f * static_cast<float>(inside.count) / static_cast<float>(std::max(1, inside.maxStackSize())), &where);
    } else {
        blockAnim({x, y, z}, 2).pot = PotWobble{false, gameTime_};
        playWorldSound("block.decorated_pot.insert_fail", SoundSource::Blocks, 1.0f, 1.0f, &where);
    }
    swingArm();
    return true;
}

// LayeredCauldronBlock.useItemOn: what the held item does to a cauldron (cauldronAction). A water cauldron's level is 1 to 3; a bucket takes or gives
// all of it, a bottle one level.
bool GameSession::useCauldron(int x, int y, int z) {
    const Block block = renderer_.level().block(x, y, z);
    const std::string& name = registry_->type(block).name;
    const auto water = registry_->find("water_cauldron");
    const auto empty = registry_->find("cauldron");
    ItemStack& held = inventory_.selectedItem();
    const std::string_view action = cauldronAction(name, held.isEmpty() ? std::string_view() : std::string_view(held.type().name));
    if (!water || !empty || action.empty() || (action == "put" && session::potionOf(held) != "water")) return false;
    const int level = name == "lava_cauldron" ? 3 : name == "water_cauldron" || name == "powder_snow_cauldron" ? std::atoi(std::string(registry_->get(block, "level")).c_str()) : 0;
    if (action == "empty" && level != 3) return false;  // (only a full one gives its water or snow back)
    if (action == "put" && level >= 3) return false;
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    const auto gives = [&](ItemStack made) {  // the held item is used up and what it became comes into the hand (or the inventory); creative keeps the hand
        if (creative()) return;
        ItemStack& h = inventory_.selectedItem();
        if (h.count <= 1) h = made;
        else {
            h.shrink(1);
            if (!inventory_.add(made)) dropFromPlayer(made);
        }
    };
    if (action == "wash") {  // CauldronInteraction: dyed leather loses its dye, a banner its top pattern, a shulker box its colour, for one level of water
        const std::string& item = held.type().name;
        if (item.ends_with("_banner")) {
            auto layers = bannerPatterns(held);
            if (layers.empty()) return false;
            layers.pop_back();
            ItemStack washed = held.copyWithCount(1);
            setBannerPatterns(washed, layers);
            gives(washed);
            addStat("custom/clean_banner");
        } else if (item.ends_with("_shulker_box")) {
            const auto plain = itemRegistry().find("shulker_box");
            if (!plain) return false;
            ItemStack washed = held.copyWithCount(1);
            washed.item = *plain;
            gives(washed);
            addStat("custom/clean_shulker_box");
        } else {
            if (componentValue(held.components, "dyed_color").empty()) return false;
            held.components = editComponents(held.components, {"dyed_color"});
            held.tintColor = -1;
            addStat("custom/clean_armor");
        }
        setBlock(x, y, z, level > 1 ? registry_->with(block, "level", std::to_string(level - 1)) : *empty);
        swingArm();
        return true;
    }
    const std::string bucket = held.isEmpty() ? std::string() : held.type().name;
    const std::string_view content = name == "lava_cauldron" ? "lava" : name == "powder_snow_cauldron" ? "snow" : "water";
    const auto lava = registry_->find("lava_cauldron"), snow = registry_->find("powder_snow_cauldron");
    if (!lava || !snow) return false;
    if (action == "fill" && bucket != "water_bucket" && registry_->state(renderer_.level().block(x, y + 1, z)).has(kStateWater)) return true;  // (CauldronInteractions.isUnderWater: nothing happens)
    addStat(action == "fill" ? "custom/fill_cauldron" : "custom/use_cauldron");
    if (action == "fill") {
        setBlock(x, y, z, bucket == "lava_bucket" ? *lava : registry_->with(bucket == "powder_snow_bucket" ? *snow : *water, "level", "3"));
        gives(ItemStack(itemRegistry().find("bucket").value(), 1));
        playWorldSound(bucket == "lava_bucket" ? "item.bucket.empty_lava" : bucket == "powder_snow_bucket" ? "item.bucket.empty_powder_snow" : "item.bucket.empty", SoundSource::Blocks, 1.0f, 1.0f, &where);
    } else if (action == "empty") {
        setBlock(x, y, z, *empty);
        gives(ItemStack(itemRegistry().find(content == "lava" ? "lava_bucket" : content == "snow" ? "powder_snow_bucket" : "water_bucket").value(), 1));
        playWorldSound(content == "lava" ? "item.bucket.fill_lava" : content == "snow" ? "item.bucket.fill_powder_snow" : "item.bucket.fill", SoundSource::Blocks, 1.0f, 1.0f, &where);
    } else if (action == "take") {
        setBlock(x, y, z, level > 1 ? registry_->with(block, "level", std::to_string(level - 1)) : *empty);
        ItemStack potion = makePotionStack("potion", "water");
        session::dressPotion(potion);
        gives(potion);
        playWorldSound("item.bottle.fill", SoundSource::Blocks, 1.0f, 1.0f, &where);
    } else {  // put: a potion of water puts one level in (an empty cauldron starts at 1), and the glass bottle comes back
        setBlock(x, y, z, name == "cauldron" ? registry_->with(*water, "level", "1") : registry_->with(block, "level", std::to_string(level + 1)));
        gives(ItemStack(itemRegistry().find("glass_bottle").value(), 1));
        playWorldSound("item.bottle.empty", SoundSource::Blocks, 1.0f, 1.0f, &where);
    }
    swingArm();
    return true;
}

// The block entities' ticks (lidAnimateTick, ShulkerBoxBlockEntity.tick, BellBlockEntity.tick); what is still again goes back into the mesh.
void GameSession::tickBlockAnims() {
    for (auto it = blockAnims_.begin(); it != blockAnims_.end();) {
        const auto& pos = it->first;
        BlockAnim& a = it->second;
        const std::string& name = registry_->type(renderer_.level().block(pos[0], pos[1], pos[2])).name;
        bool keep = false;
        if (a.kind == 0) {
            const StorageKind k = storageKindOf(name);
            a.lid.tick();
            keep = (k == StorageKind::Chest || k == StorageKind::EnderChest || k == StorageKind::Shulker) && !a.lid.still();
        } else if (a.kind == 1) {
            const auto raidersNear = [&] {  // (#raiders within 32 blocks of the middle)
                if (!mobSim_) return false;
                for (const Mob& m : mobSim_->mobs()) {
                    static const char* const kRaiders[] = {"pillager", "vindicator", "evoker", "illusioner", "ravager", "witch"};
                    const double dx = m.x - (pos[0] + 0.5), dy = m.y - (pos[1] + 0.5), dz = m.z - (pos[2] + 0.5);
                    if (m.dead() || dx * dx + dy * dy + dz * dz >= 32.0 * 32.0) continue;
                    for (const char* r : kRaiders) {
                        if (std::string_view(m.species->id) == r) return true;
                    }
                }
                return false;
            };
            const BellSwing::Event e = a.bell.tick(raidersNear);
            if (e == BellSwing::Event::Resonate) {
                const std::array<double, 3> where = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
                playWorldSound("block.bell.resonate", SoundSource::Blocks, 1.0f, 1.0f, &where);
            }  // ponytail: Event::Glow does nothing (mobs have no glowing effect or outline here)
            keep = name == "bell" && !a.bell.still();
        } else if (a.kind == 3) {
            const auto c = conduits_.find(pos);
            keep = name == "conduit" && c != conduits_.end() && c->second.frames >= 16;
        } else {
            keep = name == "decorated_pot" && !a.pot.done(gameTime_);
        }
        if (keep) {
            ++it;
            continue;
        }
        const std::array<int, 3> at = pos;
        it = blockAnims_.erase(it);
        renderer_.remeshBlock(at[0], at[1], at[2]);
    }
}

// What moves, drawn in its pose of this moment (ChestRenderer, ShulkerBoxRenderer, BellRenderer, DecoratedPotRenderer).
void GameSession::renderBlockAnims(const std::array<double, 3>& cam) {
    if (blockAnims_.empty()) return;
    const float pt = static_cast<float>(partialTick_);
    std::vector<std::pair<Block, std::array<double, 3>>> blocks;
    std::vector<std::vector<ModelQuad>> quads;
    for (const auto& [pos, a] : blockAnims_) {
        const Block b = renderer_.level().block(pos[0], pos[1], pos[2]);
        BlockModels::BlockEntityPose pose;
        if (a.kind == 0) {
            pose.lid = storageKindOf(registry_->type(b).name) == StorageKind::Shulker ? a.lid.at(pt) : chestLidXRot(a.lid.at(pt));
        } else if (a.kind == 1) {
            a.bell.bodyRotation(pt, pose.bellX, pose.bellZ);
        } else if (a.kind == 3) {
            const auto c = conduits_.find(pos);
            pose.conduitTime = static_cast<float>(gameTime_ % 100000) + pt;
            pose.conduitHunts = c != conduits_.end() && c->second.frames >= 42;
            pose.eyeYaw = player_.yaw * 3.14159265358979 / 180.0;
            pose.eyePitch = player_.pitch * 3.14159265358979 / 180.0;
        } else {
            pose.wobble = a.pot.turns(gameTime_, pt);
            if (BlockStorage* s = storages_.find(pos); s != nullptr && s->kind == StorageKind::Pot) {
                if (const NbtTag* list = s->data.get("sherds"); list != nullptr) {
                    for (std::size_t i = 0; i < list->items.size() && i < 4; ++i) {
                        std::string id = list->items[i].text;
                        if (id.starts_with("minecraft:")) id.erase(0, 10);
                        if (id.ends_with("_pottery_sherd")) pose.sherds[i] = "entity/decorated_pot/" + id.substr(0, id.size() - 14) + "_pottery_pattern";
                    }
                }
            }
        }
        blocks.push_back({b, {static_cast<double>(pos[0]), static_cast<double>(pos[1]), static_cast<double>(pos[2])}});
        quads.push_back(models_.posedQuads(b, pose));
    }
    hand_.renderMovingBlocks(renderer_, renderer_.viewProjection(), blocks, cam, &quads);
}

// Player.giveExperiencePoints: the bar fills and the level rises.
void GameSession::addExperience(int points) {
    if (points <= 0) return;
    const auto needed = [](int level) { return level >= 30 ? 112 + (level - 30) * 9 : level >= 15 ? 37 + (level - 15) * 5 : 7 + level * 2; };
    vitals_.progress += static_cast<float>(points) / static_cast<float>(needed(vitals_.level));
    while (vitals_.progress >= 1.0f) {
        vitals_.progress = (vitals_.progress - 1.0f) * static_cast<float>(needed(vitals_.level));
        ++vitals_.level;
        vitals_.progress /= static_cast<float>(needed(vitals_.level));
        if (vitals_.level % 5 == 0 && playerAgeTicks_ - levelUpAt_ > 100.0) {  // Player.giveExperienceLevels: every fifth level, at most once in five seconds
            levelUpAt_ = playerAgeTicks_;
            playWorldSound("entity.player.levelup", SoundSource::Players, 0.75f * std::min(1.0f, static_cast<float>(vitals_.level) / 30.0f), 1.0f);
        }
    }
    vitals_.progress = std::clamp(vitals_.progress, 0.0f, 0.999f);
    playWorldSound("entity.experience_orb.pickup", SoundSource::Players, 0.1f, 0.5f * ((randomFloat() - randomFloat()) * 0.7f + 1.8f));
}

// The experience a furnace owes for what it made is paid, as orbs where the player stands, when something is taken out of its output.
void GameSession::awardFurnaceExperience(BlockStorage& storage) {
    const auto recipes = currentRecipeManager();
    orbs_.award(player_.x, player_.y, player_.z, collectFurnaceExperience(storage.furnace, recipes.get(), randomFloat()));
}

void GameSession::countDropped(const ItemStack& stack) {
    if (stack.isEmpty()) return;
    addStat("custom/drop");
    addStat("dropped/" + stack.type().name, stack.count);
}

// The statistics the blocks count as their windows open (Stats.INTERACT_WITH_*, OPEN_*, INSPECT_*).
void GameSession::countOpened(RemoteMenuKind kind, StorageKind storage, const std::array<int, 3>* at) {
    const char* key = nullptr;
    switch (kind) {
        case RemoteMenuKind::Crafting: key = "interact_with_crafting_table"; break;
        case RemoteMenuKind::Cartography: key = "interact_with_cartography_table"; break;
        case RemoteMenuKind::Loom: key = "interact_with_loom"; break;
        case RemoteMenuKind::Stonecutter: key = "interact_with_stonecutter"; break;
        case RemoteMenuKind::Anvil: key = "interact_with_anvil"; break;
        case RemoteMenuKind::Grindstone: key = "interact_with_grindstone"; break;
        case RemoteMenuKind::Smithing: key = "interact_with_smithing_table"; break;
        case RemoteMenuKind::Beacon: key = "interact_with_beacon"; break;
        case RemoteMenuKind::Furnace: key = "interact_with_furnace"; break;
        case RemoteMenuKind::BlastFurnace: key = "interact_with_blast_furnace"; break;
        case RemoteMenuKind::Smoker: key = "interact_with_smoker"; break;
        case RemoteMenuKind::BrewingStand: key = "interact_with_brewingstand"; break;
        case RemoteMenuKind::Shulker: key = "open_shulker_box"; break;
        case RemoteMenuKind::Hopper: key = storage == StorageKind::Hopper ? "inspect_hopper" : nullptr; break;  // (not a minecart's)
        case RemoteMenuKind::Dispenser:
            if (at != nullptr) key = registry_->type(renderer_.level().block((*at)[0], (*at)[1], (*at)[2])).name == "dropper" ? "inspect_dropper" : "inspect_dispenser";
            break;
        case RemoteMenuKind::Chest:
            if (storage == StorageKind::EnderChest) key = "open_enderchest";
            else if (storage == StorageKind::Barrel) key = "open_barrel";
            else if (storage == StorageKind::Chest && at != nullptr) {
                key = registry_->type(renderer_.level().block((*at)[0], (*at)[1], (*at)[2])).name == "trapped_chest" ? "trigger_trapped_chest" : "open_chest";
            }
            break;
        default: break;
    }
    if (key != nullptr) addStat(std::string("custom/") + key);
}

void GameSession::openLocalMenu(RemoteMenuKind kind, int rows, Container* storage, bool local, const std::string& title, StorageKind storageKind, const std::array<int, 3>* at) {
    countOpened(kind, storageKind, at);
    remoteMenu_.reset();
    remoteMenu_ = std::make_unique<RemoteMenu>(inventoryMenu_->player(), kind, rows, 1, storage, local);
    const std::string soundBase = storageKind == StorageKind::Chest      ? "block.chest"
                                  : storageKind == StorageKind::EnderChest ? "block.ender_chest"
                                  : storageKind == StorageKind::Barrel    ? "block.barrel"
                                  : storageKind == StorageKind::Shulker   ? "block.shulker_box"
                                                                          : std::string();
    std::array<double, 3> where = {0.0, 0.0, 0.0};
    if (at != nullptr) where = {(*at)[0] + 0.5, (*at)[1] + 0.5, (*at)[2] + 0.5};
    if (at != nullptr && storageKind == StorageKind::Chest) {  // ChestBlockEntity.playSound: a double chest sounds from between its halves
        if (const auto other = chestPartner((*at)[0], (*at)[1], (*at)[2])) where = {((*at)[0] + (*other)[0]) / 2.0 + 0.5, where[1], ((*at)[2] + (*other)[2]) / 2.0 + 0.5};
    }
    const std::optional<std::array<int, 3>> openedAt = at != nullptr ? std::optional<std::array<int, 3>>(*at) : std::nullopt;
    if (openedAt) containerOpened(*openedAt, storageKind, true);
    remoteMenu_->onRemoved = [this, soundBase, where, openedAt, storageKind] {
        remoteMenuOpen_ = false;
        openStoragePos_.reset();
        if (openedAt) containerOpened(*openedAt, storageKind, false);
        if (!soundBase.empty()) playWorldSound(soundBase + ".close", SoundSource::Blocks, 0.5f, randomFloat() * 0.1f + 0.9f, &where);
    };
    remoteMenu_->experienceLevel = [this] { return vitals_.level; };
    if (isFurnaceKind(storageKind) && at != nullptr) {
        const std::array<int, 3> pos = *at;
        remoteMenu_->isFuel = [storageKind](const ItemStack& s) { return fuelBurnTicks(s, storageKind) > 0; };
        remoteMenu_->canSmelt = [storageKind](const ItemStack& s) {
            const auto recipes = currentRecipeManager();
            return recipes && recipes->findCooking(cookingKindOf(storageKind), s) != nullptr;
        };
        remoteMenu_->onOutputTaken = [this, pos] {
            if (BlockStorage* s = storages_.find(pos)) awardFurnaceExperience(*s);
        };
    }
    remoteMenuTitle_ = title;
    if (at != nullptr) {  // (a renamed container's own name; of a double chest's halves whichever has one)
        for (const auto& pos : {std::optional<std::array<int, 3>>(*at), chestPartner((*at)[0], (*at)[1], (*at)[2])}) {
            const BlockStorage* s = pos ? storages_.find(*pos) : nullptr;
            if (const std::string own = s != nullptr ? s->data.getString("CustomName") : std::string(); !own.empty()) {
                remoteMenuTitle_ = own;
                break;
            }
        }
    }
    remoteMenuOpen_ = true;
    containerOpenRequested_ = true;
    if (at != nullptr) openStoragePos_ = *at;
    if (!soundBase.empty()) playWorldSound(soundBase + ".open", SoundSource::Blocks, 0.5f, randomFloat() * 0.1f + 0.9f, &where);
}

// The right click on a block that opens a window: true if it was one (the click is used up, nothing is put down).
int GameSession::compost(int x, int y, int z, const char* item) {
    const Block b = renderer_.level().block(x, y, z);
    if (registry_->type(b).name != "composter") return -1;
    const int level = std::atoi(std::string(registry_->get(b, "level")).c_str());
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    if (item == nullptr) {  // ComposterBlock.extractProduce
        if (level != 8) return level;
        if (const auto bone = itemRegistry().find("bone_meal")) {
            itemEntities_.spawn(ItemStack(*bone, 1), x + 0.5 + (randomFloat() - 0.5f) * 0.7, y + 1.01, z + 0.5 + (randomFloat() - 0.5f) * 0.7, 0.0, 0.0, 0.0, 10, randomFloat() * 6.2831855f);
        }
        setBlock(x, y, z, registry_->with(b, "level", "0"));
        playWorldSound("block.composter.empty", SoundSource::Blocks, 1.0f, 1.0f, &where);
        return 0;
    }
    const auto type = itemRegistry().find(item);
    const float chance = type ? itemRegistry().item(*type).compostChance : 0.0f;
    if (chance <= 0.0f || level >= 7) return -1;
    const bool added = level == 0 || randomFloat() < chance;  // (addLayer: any item fills an empty one)
    if (added) setBlock(x, y, z, registry_->with(b, "level", std::to_string(level + 1)));
    playWorldSound(added ? "block.composter.fill_success" : "block.composter.fill", SoundSource::Blocks, 1.0f, 1.0f, &where);
    for (int i = 0; i < 10; ++i) particles_.spawn("composter", x + 0.13 + randomFloat() * 0.74, y + 0.5 + randomFloat() * 0.5, z + 0.13 + randomFloat() * 0.74, 0.0, 0.0, 0.0);
    if (added && level + 1 == 7) targetResets_.push_back({x, y, z, gameTime_ + 20});  // (the scheduled tick that makes it ready)
    return added ? level + 1 : level;
}

void GameSession::tickBrushing() {
    for (auto it = brushing_.begin(); it != brushing_.end();) {  // (BrushableBlockEntity.checkReset: left alone 40 ticks, the dust settles)
        if (gameTime_ - it->second.last <= 40) {
            ++it;
            continue;
        }
        const auto& p = it->first;
        const Block b = renderer_.level().block(p[0], p[1], p[2]);
        if (!registry_->get(b, "dusted").empty() && registry_->get(b, "dusted") != "0") setBlock(p[0], p[1], p[2], registry_->with(b, "dusted", "0"));
        it = brushing_.erase(it);
    }
    ItemStack& held = inventory_.selectedItem();
    if (!useHeld_ || remote_ || dead_ || info_.gameType == 3 || held.isEmpty() || held.type().name != "brush" || !target_) {
        brushTicks_ = 0;
        return;
    }
    const std::array<int, 3> pos = {target_->x, target_->y, target_->z};
    const Block b = renderer_.level().block(pos[0], pos[1], pos[2]);
    const std::string& name = registry_->type(b).name;
    if (++brushTicks_ % 10 != 5) return;
    const ByHand hand(byHand_);
    swingArm();
    const bool sand = name == "suspicious_sand";
    const std::array<double, 3> where = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
    if (name != "suspicious_sand" && name != "suspicious_gravel") {
        playWorldSound(name.find("gravel") != std::string::npos ? "item.brush.brushing.gravel" : name.find("sand") != std::string::npos ? "item.brush.brushing.sand" : "item.brush.brushing.generic",
                       SoundSource::Blocks, 1.0f, 1.0f, &where);
        particles_.blockBroken(b, pos[0], pos[1], pos[2], services_.options.particles);
        return;
    }
    Brushing& st = brushing_[pos];
    st.last = gameTime_;
    ++st.strokes;
    playWorldSound(sand ? "item.brush.brushing.sand" : "item.brush.brushing.gravel", SoundSource::Blocks, 1.0f, 1.0f, &where);
    particles_.blockBroken(b, pos[0], pos[1], pos[2], services_.options.particles);
    if (st.strokes < 10) {
        const int dusted = st.strokes < 3 ? 1 : st.strokes < 6 ? 2 : 3;  // (getCompletionState)
        if (registry_->get(b, "dusted") != std::to_string(dusted)) setBlock(pos[0], pos[1], pos[2], registry_->with(b, "dusted", std::to_string(dusted)));
        return;
    }
    // brushingCompleted: the loot (rolled now) pops out of the face brushed, the block becomes plain sand or gravel
    std::string table;
    if (BlockStorage* s = storages_.find(pos); s != nullptr && s->kind == StorageKind::Brushable) table = s->data.getString("LootTable");
    (void)storages_.take(pos);
    brushing_.erase(pos);
    if (!table.empty() && loot_) {
        static constexpr int kFace[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
        const int f = std::clamp(target_->face, 0, 5);
        generatedLoot(table);
        for (const ItemStack& item : loot_->rollTable(table, rng_, false, 0, &pos)) {
            itemEntities_.spawn(item, pos[0] + 0.5 + kFace[f][0] * 0.65, pos[1] + 0.5 + kFace[f][1] * 0.65, pos[2] + 0.5 + kFace[f][2] * 0.65, 0.0, 0.0, 0.0, 10, randomFloat() * 6.2831855f);
        }
    }
    if (const auto plain = registry_->find(sand ? "sand" : "gravel")) setBlock(pos[0], pos[1], pos[2], *plain);
    playWorldSound(sand ? "item.brush.brushing.sand.complete" : "item.brush.brushing.gravel.complete", SoundSource::Players, 1.0f, 1.0f, &where);
    if (!creative()) wearItem(held, 1, false);
}

bool GameSession::useJukebox(int x, int y, int z) {
    const Block b = renderer_.level().block(x, y, z);
    if (registry_->type(b).name != "jukebox") return false;
    const std::array<int, 3> pos = {x, y, z};
    if (BlockStorage* s = storages_.find(pos); s != nullptr && !s->items.item(0).isEmpty()) {  // (JukeboxBlockEntity.popOutTheItem)
        popDisc(pos);
        swingArm();
        return true;
    }
    ItemStack& held = inventory_.selectedItem();
    if (held.isEmpty() || held.type().name.rfind("music_disc_", 0) != 0) return false;
    playDisc(pos, held);
    addStat("custom/play_record");
    if (!creative()) {
        held.shrink(1);
        if (held.isEmpty()) held = ItemStack();
    }
    swingArm();
    return true;
}

// ChiseledBookShelfBlock.useItemOn / useWithoutItem and ShelfBlock.useItemOn: the slot the crosshair is on (its front face only, as Horizon takes it).
// A chiseled bookshelf: an occupied slot gives its book back; an empty one takes a book from the hand; any other click is used up. A shelf: the held
// stack and the slot's stack trade places.
// ponytail: no stats, no powered chain swap for shelves, no stack limit on shelves.
bool GameSession::useSlotBlock(int x, int y, int z) {
    const Block b = renderer_.level().block(x, y, z);
    const std::string& name = registry_->type(b).name;
    const bool chiseled = name == "chiseled_bookshelf";
    if ((!chiseled && !isShelfBlock(name)) || !target_) return false;
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    const auto look = Look{player_.yaw, player_.pitch}.forward();
    const double hx = eye[0] + look[0] * target_->distance - x, hy = eye[1] + look[1] * target_->distance - y, hz = eye[2] + look[2] * target_->distance - z;
    const auto place = target_->placePosition();
    const int nx = place[0] - x, nz = place[2] - z;  // the face's direction: which side it is on
    const int side = nz == -1 ? 0 : nx == 1 ? 1 : nz == 1 ? 2 : nx == -1 ? 3 : -1;
    if (side < 0 || side != directionOf(registry_->get(b, "facing"))) return false;
    // (the front is seen from outside: north looks at 1 - x, south at x, west at z, east at 1 - z)
    const double u = side == 0 ? 1.0 - hx : side == 2 ? hx : side == 3 ? hz : 1.0 - hz;
    const std::array<int, 3> pos = {x, y, z};
    if (!chiseled) {
        ItemStack& inside = storages_.ensure(pos, StorageKind::Shelf).items.item(shelfSlot(u));
        const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
        const bool puts = !inventory_.selectedItem().isEmpty(), takes = !inside.isEmpty();
        if (puts || takes) playWorldSound(puts && takes ? "block.shelf.single_swap" : puts ? "block.shelf.place_item" : "block.shelf.take_item", SoundSource::Blocks, 1.0f, 1.0f, &at);
        std::swap(inside, inventory_.selectedItem());
        if (redstone_) redstone_->blockChanged(x, y, z);  // (ShelfBlockEntity.setChanged: comparators read it again)
        swingArm();
        return true;
    }
    const int slot = chiseledBookshelfSlot(u, hy);
    BlockStorage& s = storages_.ensure(pos, StorageKind::Bookshelf);
    ItemStack& inside = s.items.item(slot);
    const auto sound = [&](const char* what, const ItemStack& book) {
        const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
        playWorldSound(std::string("block.chiseled_bookshelf.") + what + (book.type().name == "enchanted_book" ? ".enchanted" : ""), SoundSource::Blocks, 1.0f, 1.0f, &at);
    };
    if (!inside.isEmpty()) {  // (ChiseledBookShelfBlockEntity.removeBook: into the hand's inventory, or dropped)
        ItemStack book = std::move(inside);
        inside = ItemStack();
        sound("pickup", book);
        if (!inventory_.add(book)) dropFromPlayer(book, false);
        setBookshelfSlot(x, y, z, slot, false);
        swingArm();
        return true;
    }
    ItemStack& held = inventory_.selectedItem();
    if (!isBookshelfBook(held)) {
        swingArm();
        return true;
    }
    inside = held.copyWithCount(1);  // (ChiseledBookShelfBlockEntity.setItem: one book)
    sound("insert", inside);
    if (!creative()) {
        held.shrink(1);
        if (held.isEmpty()) held = ItemStack();
    }
    setBookshelfSlot(x, y, z, slot, true);
    swingArm();
    return true;
}

// The books a bookshelf takes: the bookshelf_books tag (read once).
bool GameSession::isBookshelfBook(const ItemStack& stack) {
    static std::optional<ItemTags> tags;
    if (!tags) {
        std::string error;
        tags = ItemTags::load(dataRoot_, itemRegistry(), error);
    }
    const auto& books = tags->items("minecraft:bookshelf_books");
    return !stack.isEmpty() && std::binary_search(books.begin(), books.end(), itemId(stack.item));
}

// The slot_N_occupied state of a chiseled bookshelf, which its model shows: set when its slot is filled or emptied. It also records the slot as
// lastInteractedSlot (ChiseledBookShelfBlockEntity.updateState), before the block changes so the comparators read the new slot.
void GameSession::setBookshelfSlot(int x, int y, int z, int slot, bool occupied) {
    if (BlockStorage* s = storages_.find({x, y, z})) s->data.put("last_interacted_slot", NbtTag::ofInteger(NbtTag::Type::Int, slot));
    setBlock(x, y, z, registry_->with(renderer_.level().block(x, y, z), "slot_" + std::to_string(slot) + "_occupied", occupied ? "true" : "false"));
}

// JukeboxBlockEntity.setTheItem: the disc goes in and its song starts (from the player's hand or a hopper).
// A jukebox_song's length in seconds (180 when unknown) and comparator_output.
std::pair<double, int> GameSession::jukeboxSong(const std::string& song) const {
    std::pair<double, int> out{180.0, 0};
    if (song.find_first_of("/\\.") != std::string::npos) return out;
    if (std::istringstream in = datapacks::open(dataRoot_ / "data" / "minecraft" / "jukebox_song" / (song + ".json")); in) {
        const nlohmann::json j = nlohmann::json::parse(in, nullptr, false);
        if (j.is_object()) out = {j.value("length_in_seconds", 180.0), j.value("comparator_output", 0)};
    }
    return out;
}

void GameSession::playDisc(const std::array<int, 3>& pos, const ItemStack& disc) {
    const Block b = renderer_.level().block(pos[0], pos[1], pos[2]);
    const std::string song = disc.type().name.substr(11);
    const double seconds = jukeboxSong(song).first;
    BlockStorage& s = storages_.ensure(pos, StorageKind::Jukebox);
    s.items.item(0) = disc.copyWithCount(1);
    s.data.put("ends", NbtTag::ofInteger(NbtTag::Type::Long, gameTime_ + static_cast<long long>(seconds * 20.0)));  // (JukeboxSongPlayer's ticks_since_song_started: saved)
    if (redstone_) redstone_->blockChanged(pos[0], pos[1], pos[2]);
    if (!registry_->get(b, "has_record").empty()) setBlock(pos[0], pos[1], pos[2], registry_->with(b, "has_record", "true"));
    playSong(pos, song);
}

void GameSession::emptyJukebox(const std::array<int, 3>& pos) {
    stopJukebox(pos);
    if (BlockStorage* s = storages_.find(pos)) {
        s->items.item(0) = ItemStack();
        s->data.put("ends", NbtTag::ofInteger(NbtTag::Type::Long, 0));
    }
    if (redstone_) redstone_->blockChanged(pos[0], pos[1], pos[2]);
    const Block b = renderer_.level().block(pos[0], pos[1], pos[2]);
    if (registry_->get(b, "has_record") == "true") setBlock(pos[0], pos[1], pos[2], registry_->with(b, "has_record", "false"));
}

void GameSession::popDisc(const std::array<int, 3>& pos) {
    BlockStorage* s = storages_.find(pos);
    if (s == nullptr || s->items.item(0).isEmpty()) return;
    const bool playlist = registry_->get(renderer_.level().block(pos[0], pos[1], pos[2]), "playlist_mode") == "true";
    itemEntities_.spawn(s->items.item(0), pos[0] + 0.5, pos[1] + (playlist ? 2.2 : 1.01), pos[2] + 0.5, (randomFloat() - 0.5) * 0.1, 0.1, (randomFloat() - 0.5) * 0.1, 10,
                        randomFloat() * 6.2831855f);
    emptyJukebox(pos);
}

// JukeboxBlock.withUpdatedPlaylistMode: the block at (x, y, z), if it is a jukebox, looks at what stands on it.
void GameSession::updateJukeboxPlaylist(int x, int y, int z) {
    const Block b = renderer_.level().block(x, y, z);
    if (registry_->type(b).name != "jukebox" || !blockTags_) return;
    const Block above = renderer_.level().block(x, y + 1, z);
    const bool playlist = blockTags_->contains("jukebox_containers", registry_->state(above).block) && registry_->get(above, "type") == "single";
    if ((registry_->get(b, "playlist_mode") == "true") != playlist) setBlock(x, y, z, registry_->with(b, "playlist_mode", playlist ? "true" : "false"));
    if (!playlist) return;
    (void)storages_.ensure({x, y, z}, StorageKind::Jukebox);  // (kept with the world, so that it is found again)
    playlists_.insert({x, y, z});
}

// JukeboxBlockEntity.tryToAdvancePlaylist: when no song plays, the chest's next disc and the one that was in trade places; with no other, the same song again.
void GameSession::tickPlaylists() {
    if (gameTime_ % 20 == 0) {
        for (auto& [pos, s] : storages_.all()) {
            if (s->kind == StorageKind::Jukebox && renderer_.level().isLoaded(pos[0], pos[2]) &&
                registry_->get(renderer_.level().block(pos[0], pos[1], pos[2]), "playlist_mode") == "true") playlists_.insert(pos);
        }
    }
    for (auto it = playlists_.begin(); it != playlists_.end();) {
        const std::array<int, 3> pos = *it;
        if (!renderer_.level().isLoaded(pos[0], pos[2]) || registry_->get(renderer_.level().block(pos[0], pos[1], pos[2]), "playlist_mode") != "true") {
            it = playlists_.erase(it);
            continue;
        }
        ++it;
        BlockStorage& s = storages_.ensure(pos, StorageKind::Jukebox);
        if (!s.items.item(0).isEmpty() && s.data.getInt("ends") > gameTime_) continue;
        const std::array<int, 3> above = {pos[0], pos[1] + 1, pos[2]};
        BlockStorage* chest = storages_.find(above);
        const int next = chest != nullptr && chest->kind == StorageKind::Chest ? nextPlaylistDisc(chest->items, static_cast<int>(s.data.getInt("playlist_position", -1))) : -1;
        s.data.put("playlist_position", NbtTag::ofInteger(NbtTag::Type::Int, next));
        if (next >= 0) {
            const ItemStack disc = chest->items.item(next);
            chest->items.setItem(next, s.items.item(0));
            playDisc(pos, disc);
            if (redstone_) redstone_->blockChanged(above[0], above[1], above[2]);
        } else if (!s.items.item(0).isEmpty()) {
            playDisc(pos, ItemStack(s.items.item(0)));
        }
    }
}

void GameSession::playSong(const std::array<int, 3>& pos, const std::string& song) {
    stopJukebox(pos);
    if (const double dx = pos[0] + 0.5 - player_.x, dz = pos[2] + 0.5 - player_.z; dx * dx + dz * dz > 64.0 * 64.0) return;  // (out of hearing: tickJukeboxes starts it when the player comes near)
    const double seconds = jukeboxSong(song).first;
    PlayingJukebox& p = jukeboxes_[pos];
    p.voice = services_.sounds.play("music_disc." + song, SoundSource::Records, 1.0f);
    p.ends = gameTime_ + static_cast<long long>(seconds * 20.0);
    std::string playing = services_.language.get("record.nowPlaying");  // ("Now Playing: %s")
    const std::string title = services_.language.get("jukebox_song.minecraft." + song);
    if (const std::size_t at = playing.find("%s"); at != std::string::npos) playing.replace(at, 2, title);
    else playing = title;
    setActionBar(playing);
}

void GameSession::stopJukebox(const std::array<int, 3>& pos) {
    if (auto it = jukeboxes_.find(pos); it != jukeboxes_.end()) {
        if (it->second.voice != 0) services_.sounds.stop(it->second.voice);
        jukeboxes_.erase(it);
    }
}

void GameSession::tickJukeboxes() {
    if (!remote_) tickPlaylists();
    if (gameTime_ % 20 == 0) {  // (a song still running in a saved jukebox, near: it starts again once its chunk is back)
        for (auto& [pos, s] : storages_.all()) {
            if (s->kind != StorageKind::Jukebox || s->items.item(0).isEmpty() || jukeboxes_.count(pos) != 0) continue;
            const long long ends = s->data.getInt("ends");
            if (ends <= gameTime_ && ends > gameTime_ - 20 && redstone_) redstone_->blockChanged(pos[0], pos[1], pos[2]);  // (its song ended: the signal goes)
            const double dx = pos[0] + 0.5 - player_.x, dz = pos[2] + 0.5 - player_.z;
            if (ends <= gameTime_ || dx * dx + dz * dz > 64.0 * 64.0 || !renderer_.level().isLoaded(pos[0], pos[2])) continue;
            PlayingJukebox& p = jukeboxes_[pos];
            p.voice = services_.sounds.play("music_disc." + s->items.item(0).type().name.substr(11), SoundSource::Records, 0.0f);
            p.ends = ends;
        }
    }
    for (auto it = jukeboxes_.begin(); it != jukeboxes_.end();) {
        const auto& [pos, p] = *it;
        if (gameTime_ >= p.ends || registry_->type(renderer_.level().block(pos[0], pos[1], pos[2])).name != "jukebox") {
            if (p.voice != 0) services_.sounds.stop(p.voice);
            it = jukeboxes_.erase(it);
            continue;
        }
        if (!remote_ && (p.ends - gameTime_) % 20 == 0) {  // (JukeboxSongPlayer.spawnMusicParticles: a note each second, above the chest in playlist mode)
            net::ParticleSpec note;
            note.name = "note";
            serverParticle(note, pos[0] + 0.5, pos[1] + (playlists_.count(pos) != 0 ? 2.2 : 1.2), pos[2] + 0.5, static_cast<double>(rng_() % 4u) / 24.0, 0.0, 0.0);
        }
        const double dx = pos[0] + 0.5 - player_.x, dy = pos[1] + 0.5 - player_.y, dz = pos[2] + 0.5 - player_.z;
        const double d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (p.voice != 0) services_.sounds.setVolume(p.voice, static_cast<float>(std::max(0.0, 1.0 - d / 64.0)), SoundSource::Records);
        ++it;
    }
}

bool GameSession::useNoteBlock(int x, int y, int z) {
    const Block b = renderer_.level().block(x, y, z);
    if (registry_->type(b).name != "note_block" || (!inventory_.selectedItem().isEmpty() && inventory_.selectedItem().type().name.ends_with("_head"))) return false;
    const int note = (std::atoi(std::string(registry_->get(b, "note")).c_str()) + 1) % 25;
    const Block tuned = registry_->with(b, "note", std::to_string(note));
    setBlock(x, y, z, tuned);
    if (registry_->isAir(renderer_.level().block(x, y + 1, z))) {
        const std::string instrument(registry_->get(tuned, "instrument"));
        const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
        playWorldSound("block.note_block." + (instrument.empty() ? std::string("harp") : instrument), SoundSource::Records, 3.0f, static_cast<float>(std::pow(2.0, (note - 12) / 12.0)), &at);
        if (mobSim_) mobSim_->heardNoteBlock(x, y, z);
    }
    addStat("custom/tune_noteblock");
    swingArm();
    return true;
}

bool GameSession::useComposter(int x, int y, int z) {
    const Block b = renderer_.level().block(x, y, z);
    if (registry_->type(b).name != "composter") return false;
    const int level = std::atoi(std::string(registry_->get(b, "level")).c_str());
    if (level == 8) return compost(x, y, z, nullptr) >= 0;
    ItemStack& held = inventory_.selectedItem();
    if (held.isEmpty() || held.type().compostChance <= 0.0f || level >= 7) return false;
    compost(x, y, z, held.type().name.c_str());
    if (!creative()) {
        held.shrink(1);
        if (held.isEmpty()) held = ItemStack();
    }
    return true;
}

bool GameSession::useLectern(int x, int y, int z) {
    const Block b = renderer_.level().block(x, y, z);
    if (registry_->type(b).name != "lectern") return false;
    const std::array<int, 3> pos = {x, y, z};
    BlockStorage* s = storages_.find(pos);
    if (registry_->get(b, "has_book") == "true") {  // (LecternBlock.useWithoutItem: the reader opens; Take Book takes the book off)
        if (s == nullptr || s->items.size() == 0 || s->items.item(0).isEmpty()) return false;
        lectern_ = LecternRequest{pos};
        addStat("custom/interact_with_lectern");
        return true;
    }
    ItemStack& held = inventory_.selectedItem();
    // ItemTags.LECTERN_BOOKS: a written book or a writable one (the page is 0 on a new lectern).
    if (held.isEmpty() || (held.type().name != "written_book" && held.type().name != "writable_book")) return false;
    BlockStorage& placed = storages_.ensure(pos, StorageKind::Lectern);
    placed.items.item(0) = held;
    placed.items.item(0).count = 1;
    if (!creative()) {
        held.shrink(1);
        if (held.isEmpty()) held = ItemStack();
    }
    // (LecternBlock.resetBookState: a book going on or off turns the page's power off; the comparator reads the book: setBlock tells the redstone)
    setBlock(x, y, z, registry_->with(registry_->with(b, "has_book", "true"), "powered", "false"));
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    playWorldSound("item.book.put", SoundSource::Blocks, 1.0f, 1.0f, &where);
    swingArm();
    return true;
}

// The pages of the book on a lectern, and the page it is on (LecternBlockEntity.page: kept in the block's data, 0 on a new lectern).
std::vector<std::string> GameSession::lecternText(const std::array<int, 3>& pos) {
    if (serverLectern_) return lecternPages(serverLectern_->book);
    BlockStorage* s = storages_.find(pos);
    if (s == nullptr || s->items.size() == 0) return {};
    return lecternPages(s->items.item(0));
}

int GameSession::lecternPage(const std::array<int, 3>& pos) {
    if (serverLectern_) return serverLectern_->page;
    BlockStorage* s = storages_.find(pos);
    return s == nullptr ? 0 : static_cast<int>(s->data.getInt("page"));
}

// LecternBlock.signalPageChange: a page that changes powers the lectern for 2 ticks; the arrows stop at the ends, so an end does nothing.
int GameSession::turnLecternPage(const std::array<int, 3>& pos, int delta) {
    if (remote_) {  // LecternMenu's buttons: 1 the page before, 2 the next; the server answers with the page (data 0)
        if (!serverLectern_) return 0;
        if (delta != 0) remote_->sendContainerButton(serverLectern_->container, delta < 0 ? 1 : 2);
        return serverLectern_->page;
    }
    BlockStorage* s = storages_.find(pos);
    if (s == nullptr || s->items.size() == 0 || s->items.item(0).isEmpty()) return 0;
    const int was = static_cast<int>(s->data.getInt("page"));
    const int page = lecternTurn(s->items.item(0), was, delta);
    if (page == was) return page;
    s->data.put("page", NbtTag::ofInteger(NbtTag::Type::Int, page));
    if (redstone_) redstone_->pulseLectern(pos[0], pos[1], pos[2]);
    // LecternBlock.signalPageChange: levelEvent 1043, the page turn at the lectern.
    const std::array<double, 3> where = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
    playWorldSound("item.book.page_turn", SoundSource::Blocks, 1.0f, 1.0f, &where);
    return page;
}

// LecternBlock Take Book (LecternMenu.takeBook): the book goes into the hand's inventory, or to the feet when that is full; the lectern is empty.
void GameSession::takeLecternBook(const std::array<int, 3>& pos) {
    if (remote_) {
        if (serverLectern_) remote_->sendContainerButton(serverLectern_->container, 3);
        return closeLectern();
    }
    const Block b = renderer_.level().block(pos[0], pos[1], pos[2]);
    BlockStorage* s = storages_.find(pos);
    if (registry_->type(b).name != "lectern" || s == nullptr || s->items.size() == 0 || s->items.item(0).isEmpty()) return;
    ItemStack book = std::move(s->items.item(0));
    s->items.item(0) = ItemStack();
    s->data.put("page", NbtTag::ofInteger(NbtTag::Type::Int, 0));
    // (LecternBlock.resetBookState, as on a put: the power goes off with the book)
    setBlock(pos[0], pos[1], pos[2], registry_->with(registry_->with(b, "has_book", "false"), "powered", "false"));
    if (!inventory_.add(book)) dropFromPlayer(book, false);
}

void GameSession::closeLectern() {
    if (serverLectern_ && remote_) remote_->sendContainerClose(serverLectern_->container);
    serverLectern_.reset();
}

// WritableBookItem.use: a writable book in the hand, used on the air, opens its editor with the pages it has; WrittenBookItem.use: a written one is read.
bool GameSession::openWritableBook() {
    const ItemStack& held = inventory_.selectedItem();
    if (!held.isEmpty() && held.type().name == "written_book") {
        bookRead_ = lecternPages(held);
        addStat("used/written_book");
        return true;
    }
    if (held.isEmpty() || held.type().name != "writable_book") return false;
    bookOffHand_ = offhandPass_;
    BookEditRequest request;
    if (const auto content = parseSnbt(componentValue(held.components, "writable_book_content"))) {
        if (const NbtTag* pages = content->get("pages")) {
            for (const NbtTag& page : pages->items) request.pages.push_back(page.text);
        }
    }
    bookEdit_ = std::move(request);
    return true;
}

// BookEditScreen's Done: the pages go into the book in hand (the blank pages at the end go, one is kept: BookEditScreen.saveChanges). A title is
// Sign and Close: the book becomes a written book by the player, as ServerGamePacketListenerImpl.signBook makes it, with its pages as literals (WrittenBookContent
// with resolved true) and generation 0 (original).
void GameSession::finishBook(std::vector<std::string> pages, const std::optional<std::string>& title) {
    ItemStack& held = bookOffHand_ ? inventory_.offhand() : inventory_.selectedItem();
    while (pages.size() > 1 && pages.back().empty()) pages.pop_back();
    if (held.isEmpty() || held.type().name != "writable_book" || pages.empty()) return;
    if (remote_) {  // ServerboundEditBookPacket: a signed book comes back as the server's
        if (title && title->empty()) return;
        remote_->sendEditBook(bookOffHand_ ? Inventory::kOffhand : inventory_.selected, pages, title ? &*title : nullptr);
        if (title) return;
    }
    std::vector<NbtTag> list;
    for (const std::string& page : pages) list.push_back(NbtTag::ofString(page));
    NbtTag content = NbtTag::compound();
    content.put("pages", NbtTag::ofList(std::move(list)));
    if (!title) {
        held.components = editComponents(held.components, {"writable_book_content"}, "writable_book_content", toSnbt(content));
        return;
    }
    if (title->empty()) return;  // (the screen never sends a blank title: its Sign and Close is off)
    const auto written = itemRegistry().find("written_book");
    if (!written) return;
    content.put("title", NbtTag::ofString(*title));
    content.put("author", NbtTag::ofString(seatName()));
    content.put("generation", NbtTag::ofInteger(NbtTag::Type::Int, 0));
    content.put("resolved", NbtTag::ofBool(true));
    held.item = *written;
    held.components = editComponents(held.components, {"writable_book_content"}, "written_book_content", toSnbt(content));
}

bool GameSession::useBlockContainer(int x, int y, int z) {
    if (remote_) return false;
    // FALCON_TEST_COMMANDS: each right-click on a block is logged with what it is and what the hand holds.
    static const bool testLog = std::getenv("FALCON_TEST_COMMANDS") != nullptr;
    if (testLog) {
        const ItemStack& hand = inventory_.selectedItem();
        log::line("[use] block %s at %d %d %d, hand %s", registry_->type(renderer_.level().block(x, y, z)).name.c_str(), x, y, z,
                  hand.isEmpty() ? "empty" : hand.type().name.c_str());
    }
    if (useMasterBlock(x, y, z) || useSign(x, y, z) || useBell(x, y, z) || useCake(x, y, z) || usePot(x, y, z) || useCauldron(x, y, z) || useComposter(x, y, z) || useJukebox(x, y, z) || useSlotBlock(x, y, z) || useCampfire(x, y, z) || useLectern(x, y, z) || useNoteBlock(x, y, z)) return true;
    if (teleportDragonEgg(x, y, z)) {
        swingArm();
        return true;
    }
    if (lightOre(x, y, z)) {  // (RedStoneOreBlock.useItemOn: a block in the hand is still put down)
        if (!inventory_.selectedItem().isEmpty() && inventory_.selectedItem().type().isBlockItem()) return false;
        swingArm();
        return true;
    }
    const Block block = renderer_.level().block(x, y, z);
    const std::string& name = registry_->type(block).name;
    const auto text = [this](const std::string& key) { return services_.language.get(key); };
    if (name == "crafting_table") {
        openLocalMenu(RemoteMenuKind::Crafting, 0, nullptr, true, text("container.crafting"), StorageKind::None, nullptr);
        return true;
    }
    if (name == "cartography_table") {  // CartographyTableMenu, played here
        openLocalMenu(RemoteMenuKind::Cartography, 0, nullptr, true, text("container.cartography_table"), StorageKind::None, nullptr);
        const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
        remoteMenu_->cartographyResult = [this](const ItemStack& map, const ItemStack& extra) { return cartographyResult(map, extra); };
        remoteMenu_->onOutputTaken = [this, where] {
            if (pendingMap_) {
                maps_[pendingMap_->first] = std::move(pendingMap_->second);
                nextMapId_ = std::max(nextMapId_, pendingMap_->first + 1);
                pendingMap_.reset();
            }
            playWorldSound("ui.cartography_table.take_result", SoundSource::Blocks, 1.0f, 1.0f, &where);
        };
        return true;
    }
    if (name == "loom") {  // LoomMenu, played here: the buttons are a banner_pattern tag's (no_item_required, or the pattern item's pattern_item/<x>)
        openLocalMenu(RemoteMenuKind::Loom, 0, nullptr, true, text("container.loom"), StorageKind::None, nullptr);
        const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
        remoteMenu_->loomPatternsFor = [this](const ItemStack& item) { return bannerPatternTag(loomTagOf(item)); };
        remoteMenu_->onButton = [this](int) { playWorldSound("ui.loom.select_pattern", SoundSource::Ui, 1.0f, 1.0f); };
        remoteMenu_->onOutputTaken = [this, where, last = -1LL]() mutable {
            if (last == gameTime_) return;
            last = gameTime_;
            playWorldSound("ui.loom.take_result", SoundSource::Blocks, 1.0f, 1.0f, &where);
        };
        return true;
    }
    if (name == "stonecutter") {  // StonecutterMenu, played here
        openLocalMenu(RemoteMenuKind::Stonecutter, 0, nullptr, true, text("container.stonecutter"), StorageKind::None, nullptr);
        const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
        remoteMenu_->onButton = [this](int) { playWorldSound("ui.stonecutter.select_recipe", SoundSource::Ui, 1.0f, 1.0f); };
        remoteMenu_->onOutputTaken = [this, where, last = -1LL]() mutable {  // (once a tick at most, as the menu's lastSoundTime)
            if (last == gameTime_) return;
            last = gameTime_;
            playWorldSound("ui.stonecutter.take_result", SoundSource::Blocks, 1.0f, 1.0f, &where);
        };
        return true;
    }
    if (name == "enchanting_table") {  // EnchantmentMenu, played here
        if (!currentEnchantments()) {
            std::string error;
            installEnchantments(Enchantments::load(dataRoot_, error));
            if (!currentEnchantments()) falcon::log::line("enchantments: %s\n", error.c_str());
        }
        openLocalMenu(RemoteMenuKind::Enchanting, 0, nullptr, true, text("container.enchant"), StorageKind::None, nullptr);
        const std::array<int, 3> pos = {x, y, z};
        remoteMenu_->bookshelves = [this, pos] {  // EnchantingTableBlock.isValidBookShelf over BOOKSHELF_OFFSETS: two out, two high, the middle open
            int n = 0;
            const auto is = [&](const char* tag, int bx, int by, int bz) {
                return blockTags_ && blockTags_->contains(tag, static_cast<std::size_t>(registry_->state(renderer_.level().block(bx, by, bz)).block));
            };
            for (int dy = 0; dy <= 1; ++dy) {
                for (int dz = -2; dz <= 2; ++dz) {
                    for (int dx = -2; dx <= 2; ++dx) {
                        if (std::abs(dx) != 2 && std::abs(dz) != 2) continue;
                        if (is("#minecraft:enchantment_power_provider", pos[0] + dx, pos[1] + dy, pos[2] + dz) &&
                            is("#minecraft:enchantment_power_transmitter", pos[0] + dx / 2, pos[1] + dy, pos[2] + dz / 2)) {
                            ++n;
                        }
                    }
                }
            }
            return n;
        };
        if (enchantmentSeed_ == 0) enchantmentSeed_ = static_cast<std::int32_t>(rng_());
        remoteMenu_->enchantmentSeed = [this] { return enchantmentSeed_; };
        remoteMenu_->onButton = [this, pos](int id) {  // EnchantmentMenu.clickMenuButton
            RemoteMenu* menu = remoteMenu_.get();
            const auto enchantments = currentEnchantments();
            if (menu == nullptr || !enchantments || id < 0 || id > 2) return;
            ItemStack& item = menu->slot(0).getItem();
            ItemStack& lapis = menu->slot(1).getItem();
            const int need = id + 1, cost = menu->data(id);
            if ((lapis.isEmpty() || lapis.count < need) && !creative()) return;
            if (cost <= 0 || item.isEmpty() || ((vitals_.level < need || vitals_.level < cost) && !creative())) return;
            const auto list = enchantments->tableList(enchantmentSeed_, item, id, cost);
            if (list.empty()) return;
            if (!creative()) {  // Player.onEnchantmentPerformed
                vitals_.level -= need;
                if (vitals_.level < 0) vitals_.level = 0, vitals_.progress = 0.0f;
            }
            enchantmentSeed_ = static_cast<std::int32_t>(rng_());
            std::vector<std::pair<std::string, int>> picks;
            for (const auto& [def, level] : list) picks.emplace_back(def->id, level);
            ItemStack result = item;
            const bool book = item.type().name == "book";
            if (book) {
                if (const auto enchanted = itemRegistry().find("enchanted_book")) result.item = *enchanted;
            }
            setEnchantments(result, picks, book);
            menu->slot(0).set(result);
            if (!creative()) {
                lapis.shrink(need);
                if (lapis.count <= 0) menu->slot(1).set(ItemStack());
            }
            menu->refreshEnchanting();
            const std::array<double, 3> where = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
            addStat("custom/enchant_item");
            advancementEvent("enchanted_item");
            playWorldSound("block.enchantment_table.use", SoundSource::Blocks, 1.0f, randomFloat() * 0.1f + 0.9f, &where);
        };
        remoteMenu_->refreshEnchanting();
        return true;
    }
    if (name == "anvil" || name == "chipped_anvil" || name == "damaged_anvil") {  // AnvilMenu, played here
        openLocalMenu(RemoteMenuKind::Anvil, 0, nullptr, true, text("container.repair"), StorageKind::None, nullptr);
        remoteMenu_->onRename = [this](const std::string& value) { remoteMenu_->setAnvilName(value); };
        remoteMenu_->hoverName = [this](const ItemStack& s) { return itemDisplayName(s, services_.language); };
        remoteMenu_->isRepairItem = [this](const ItemStack& item, const ItemStack& material) {  // Item.isValidRepairItem: its repairable component
            static std::optional<ItemTags> tags;
            const std::string& list = item.type().repairable;
            std::size_t start = 0;
            while (start < list.size()) {
                std::size_t end = list.find(' ', start);
                if (end == std::string::npos) end = list.size();
                const std::string entry = list.substr(start, end - start);
                start = end + 1;
                if (entry.empty()) continue;
                if (entry[0] != '#') {
                    if (material.type().name == entry) return true;
                    continue;
                }
                if (!tags) {
                    std::string error;
                    tags = ItemTags::load(dataRoot_, itemRegistry(), error);
                }
                const auto& ids = tags->items(entry.substr(1));
                if (std::binary_search(ids.begin(), ids.end(), itemId(material.item))) return true;
            }
            return false;
        };
        const std::array<int, 3> pos = {x, y, z};
        remoteMenu_->onOutputTaken = [this, pos] {  // AnvilMenu.onTake: the levels are paid; one time in eight-ish (12 %) the anvil wears a stage or breaks
            const std::array<double, 3> where = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
            if (creative()) {
                playWorldSound("block.anvil.use", SoundSource::Blocks, 1.0f, randomFloat() * 0.1f + 0.9f, &where);
                return;
            }
            vitals_.level -= remoteMenu_ ? remoteMenu_->data(0) : 0;
            if (vitals_.level < 0) vitals_.level = 0, vitals_.progress = 0.0f;
            const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
            const std::string& kind = registry_->type(block).name;
            if (randomFloat() < 0.12f) {
                if (kind == "damaged_anvil") {
                    setBlock(pos[0], pos[1], pos[2], Block::Air);
                    playWorldSound("block.anvil.destroy", SoundSource::Blocks, 1.0f, randomFloat() * 0.1f + 0.9f, &where);
                    containerCloseRequested_ = true;
                    return;
                }
                if (const auto next = registry_->parse(std::string(kind == "anvil" ? "chipped_anvil" : "damaged_anvil") + "[facing=" + std::string(registry_->get(block, "facing")) + "]")) {
                    setBlock(pos[0], pos[1], pos[2], *next);
                }
            }
            playWorldSound("block.anvil.use", SoundSource::Blocks, 1.0f, randomFloat() * 0.1f + 0.9f, &where);
        };
        return true;
    }
    if (name == "grindstone" || name == "smithing_table") {  // GrindstoneMenu, SmithingMenu, played here
        const bool grind = name == "grindstone";
        openLocalMenu(grind ? RemoteMenuKind::Grindstone : RemoteMenuKind::Smithing, 0, nullptr, true, text(grind ? "container.grindstone_title" : "container.upgrade"), StorageKind::None, nullptr);
        const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
        remoteMenu_->onOutputTaken = [this, where, grind] {
            if (const int worth = remoteMenu_ && grind ? (remoteMenu_->groundOff() + 1) / 2 : 0; worth > 0) orbs_.award(where[0], where[1], where[2], worth + static_cast<int>(rng_() % static_cast<unsigned>(worth)));
            playWorldSound(grind ? "block.grindstone.use" : "block.smithing_table.use", SoundSource::Blocks, 1.0f, 1.0f, &where);
        };
        return true;
    }
    if (name == "beacon") {  // BeaconBlock.useWithoutItem: its window, with the pyramid's levels and the powers chosen before
        const std::array<int, 3> pos = {x, y, z};
        openLocalMenu(RemoteMenuKind::Beacon, 0, nullptr, true, text("container.beacon"), StorageKind::None, nullptr);
        const NbtTag& data = storages_.ensure(pos, StorageKind::Beacon).data;
        remoteMenu_->setData(0, beaconLevels(x, y, z));
        remoteMenu_->setData(1, static_cast<int>(data.getInt("primary", 0)));
        remoteMenu_->setData(2, static_cast<int>(data.getInt("secondary", 0)));
        remoteMenu_->onBeacon = [this, pos](int primary, int secondary) {  // BeaconMenu.updateEffects: the payment is used up
            remoteMenu_->slot(0).set(ItemStack());
            storages_.ensure(pos, StorageKind::Beacon).data.put("primary", NbtTag::ofInteger(NbtTag::Type::Int, primary)).put("secondary", NbtTag::ofInteger(NbtTag::Type::Int, secondary));
            const std::array<double, 3> at = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
            playWorldSound("block.beacon.power_select", SoundSource::Blocks, 1.0f, 1.0f, &at);
        };
        return true;
    }
    const StorageKind kind = storageKindOf(name);
    if (kind == StorageKind::None) {
        static const char* const kNotYet[] = {"loom",
                                              "cartography_table"};
        for (const char* part : kNotYet) {
            if (name != part) continue;
            if (!unsupportedHint_) addChatMessage("\xC2\xA7" "7Firecrest cannot show this window yet.");
            unsupportedHint_ = true;
            return true;
        }
        return false;
    }
    const std::array<int, 3> pos = {x, y, z};
    finishLoot();
    const auto blockedAbove = [this](int bx, int by, int bz) { return registry_->state(renderer_.level().block(bx, by + 1, bz)).has(kStateOpaqueCube); };
    switch (kind) {
        case StorageKind::EnderChest:
            if (blockedAbove(x, y, z)) return true;
            openLocalMenu(RemoteMenuKind::Chest, 3, &enderChest_, false, text("container.enderchest"), kind, &pos);
            return true;
        case StorageKind::Chest: {
            if (blockedAbove(x, y, z)) return true;  // ChestBlock.isChestBlockedAt: a solid block on top keeps it shut
            BlockStorage& self = storages_.ensure(pos, kind);
            const std::string_view type = registry_->get(block, "type");
            const int facing = directionOf(registry_->get(block, "facing"));
            if ((type == "left" || type == "right") && facing >= 0) {
                const int side = connectedDirection(facing, type);
                const int px = x + kStepX[side], pz = z + kStepZ[side];
                const Block other = renderer_.level().block(px, y, pz);
                if (registry_->state(other).block == registry_->state(block).block && registry_->get(other, "type") != "single") {
                    if (blockedAbove(px, y, pz)) return true;
                    BlockStorage& partner = storages_.ensure({px, y, pz}, kind);
                    // The right half is the first of the two (DoubleBlockCombiner: the "first" block of a double chest is the right one).
                    openCompound_ = type == "right" ? std::make_unique<CompoundContainer>(self.items, partner.items) : std::make_unique<CompoundContainer>(partner.items, self.items);
                    openLocalMenu(RemoteMenuKind::Chest, 6, openCompound_.get(), false, text("container.chestDouble"), kind, &pos);
                    return true;
                }
            }
            openLocalMenu(RemoteMenuKind::Chest, 3, &self.items, false, text("container.chest"), kind, &pos);
            remoteMenu_->jukebox = registry_->type(renderer_.level().block(x, y - 1, z)).name == "jukebox";  // (ChestBlockEntity.createMenu; its number follows each tick)
            return true;
        }
        case StorageKind::Barrel:
            openLocalMenu(RemoteMenuKind::Chest, 3, &storages_.ensure(pos, kind).items, false, text("container.barrel"), kind, &pos);
            return true;
        case StorageKind::Shulker:
            openLocalMenu(RemoteMenuKind::Shulker, 3, &storages_.ensure(pos, kind).items, false, text("container.shulkerBox"), kind, &pos);
            return true;
        case StorageKind::Hopper:
            openLocalMenu(RemoteMenuKind::Hopper, 0, &storages_.ensure(pos, kind).items, false, text("container.hopper"), kind, &pos);
            return true;
        case StorageKind::Dispenser:
            if (name == "crafter") {
                BlockStorage& crafter = storages_.ensure(pos, kind);
                openLocalMenu(RemoteMenuKind::Crafter, 0, &crafter.items, false, text("container.crafter"), kind, &pos);
                for (int i = 0; i < 9; ++i) remoteMenu_->setData(i, crafter.disabledSlots >> i & 1);
                remoteMenu_->setData(9, registry_->get(block, "triggered") == "true" ? 1 : 0);
                remoteMenu_->onSlotSwitched = [this, pos](int slot, bool off) {
                    BlockStorage* s = storages_.find(pos);
                    if (s == nullptr) return;
                    s->disabledSlots = static_cast<std::uint16_t>(off ? s->disabledSlots | (1 << slot) : s->disabledSlots & ~(1 << slot));
                    if (redstone_) redstone_->blockChanged(pos[0], pos[1], pos[2]);  // (comparators count the slots that are off)
                };
                return true;
            }
            openLocalMenu(RemoteMenuKind::Dispenser, 0, &storages_.ensure(pos, kind).items, false,
                          text(name == "dropper" ? "container.dropper" : "container.dispenser"), kind, &pos);
            return true;
        case StorageKind::BrewingStand:
            openLocalMenu(RemoteMenuKind::BrewingStand, 0, &storages_.ensure(pos, kind).items, false, text("container.brewing"), kind, &pos);
            return true;
        case StorageKind::Furnace:
        case StorageKind::BlastFurnace:
        case StorageKind::Smoker: {
            const RemoteMenuKind menuKind = kind == StorageKind::Furnace ? RemoteMenuKind::Furnace : kind == StorageKind::BlastFurnace ? RemoteMenuKind::BlastFurnace : RemoteMenuKind::Smoker;
            openLocalMenu(menuKind, 0, &storages_.ensure(pos, kind).items, false, text(kind == StorageKind::Furnace ? "container.furnace" : kind == StorageKind::BlastFurnace ? "container.blast_furnace" : "container.smoker"),
                          kind, &pos);
            return true;
        }
        case StorageKind::None:
        case StorageKind::Bookshelf:
        case StorageKind::Campfire:
        case StorageKind::Spawner:
        case StorageKind::PotentSulfur:
        case StorageKind::Skull:
        case StorageKind::Statue:
        case StorageKind::Vault:
        case StorageKind::Command:
        case StorageKind::Structure:
        case StorageKind::Jigsaw:
        case StorageKind::Shelf: break;  // (a chiseled bookshelf and a shelf are used by useSlotBlock)
    }
    return false;
}

// A potion made here gets the name and colour a creative tab's potion of that kind shows (the game works both out from the component).
void session::dressPotion(ItemStack& stack) {
    const std::string potion = potionNameOf(stack);
    if (potion.empty()) return;
    if (const auto tabs = currentCreativeTabs()) stack.variantName = tabs->variantNameOf(stack.item, stack.components);
    stack.tintColor = static_cast<int>(potionColor(potion));
}

// One game tick of every furnace whose chunk is loaded: fuel burns, food and ore cook, the block's flame follows; and the numbers a furnace window shows are brought up to date.
// BeaconBlockEntity.updateBase: each layer under it a square of beacon_base_blocks one wider on each side, up to four; and its beam must reach
// the sky (a block that stops light, bedrock aside, ends it).
int GameSession::beaconLevels(int x, int y, int z) const {
    const auto& level = renderer_.level();
    for (int by = y + 1; by < kMaxY; ++by) {
        const auto state = level.block(x, by, z);
        if (registry_->state(state).has(kStateOpaqueCube) && registry_->type(state).name != "bedrock") return 0;
    }
    int levels = 0;
    for (int i = 1; i <= 4 && y - i >= kMinY; ++i) {
        for (int dx = -i; dx <= i; ++dx) {
            for (int dz = -i; dz <= i; ++dz) {
                const std::string& n = registry_->type(level.block(x + dx, y - i, z + dz)).name;
                if (n != "iron_block" && n != "gold_block" && n != "emerald_block" && n != "diamond_block" && n != "netherite_block") return levels;
            }
        }
        levels = i;
    }
    return levels;
}

// BeaconBlockEntity.applyEffects, every 80 ticks: the powers to the player within levels * 10 + 10 of it (and anywhere above).
// ponytail: the first look after a load counts every lit beacon as newly lit (so each plays its activate sound once).
void GameSession::tickBeacons() {
    const auto previous = beaconBeams_;
    beaconBeams_.clear();
    // The beacons: on a server, the ones the chunks and block updates showed (one whose block has gone is dropped); here, those with a window or a block placed.
    std::vector<std::array<int, 3>> spots;
    if (remote_) {
        for (auto it = remoteBeacons_.begin(); it != remoteBeacons_.end();) {
            const auto& p = *it;
            const std::string& name = registry_->type(renderer_.level().block(p[0], p[1], p[2])).name;
            if (renderer_.level().isLoaded(p[0], p[2]) && name != "beacon" && name != "conduit") {
                it = remoteBeacons_.erase(it);
                continue;
            }
            if (name != "conduit") spots.push_back(p);
            ++it;
        }
    } else {
        for (const auto& [pos, storage] : storages_.all()) {
            if (storage->kind == StorageKind::Beacon) spots.push_back(pos);
        }
    }
    for (const auto& pos : spots) {
        if (!renderer_.level().isLoaded(pos[0], pos[2]) || registry_->type(renderer_.level().block(pos[0], pos[1], pos[2])).name != "beacon") continue;
        const int levels = beaconLevels(pos[0], pos[1], pos[2]);
        if (levels == 0) continue;
        // BeaconBlockEntity.tick: the beacon's own block (white), then each block above it: stained glass and panes have their dye's colour, others none
        std::vector<std::optional<std::uint32_t>> column{dyeDiffuseColor("white")};
        column.reserve(static_cast<std::size_t>(kMaxY - pos[1]));
        for (int by = pos[1] + 1; by < kMaxY; ++by) {
            const std::string& n = registry_->type(renderer_.level().block(pos[0], by, pos[2])).name;
            std::string_view dye;
            if (n.ends_with("_stained_glass_pane")) dye = std::string_view(n).substr(0, n.size() - 19);
            else if (n.ends_with("_stained_glass")) dye = std::string_view(n).substr(0, n.size() - 14);
            if (!dye.empty() && isDyeName(dye)) column.push_back(dyeDiffuseColor(dye));
            else column.push_back(std::nullopt);
        }
        beaconBeams_.push_back({pos, Particles::beaconBeamSegments(column)});
        if (!remote_ && std::abs(player_.x - pos[0]) <= 11.0 && std::abs(player_.z - pos[2]) <= 11.0 && player_.y <= pos[1] + 5.0 && player_.y >= pos[1] - 9.0) {  // (ConstructBeaconTrigger: those near it)
            AdvancementContext c;
            c.number("level", levels);
            advancementEvent("construct_beacon", std::move(c));
        }
        const std::array<double, 3> at{pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
        if (!remote_) {  // (a server plays its own beacons' sounds)
            playWorldSound("block.beacon.ambient", SoundSource::Blocks, 1.0f, 1.0f, &at);
            if (std::none_of(previous.begin(), previous.end(), [&](const BeaconSpot& s) { return s.pos == pos; })) playWorldSound("block.beacon.activate", SoundSource::Blocks, 1.0f, 1.0f, &at);
        }
        if (remote_) continue;  // (the powers are the server's: it gives them, not this machine)
        BlockStorage* storage = storages_.find(pos);
        if (storage == nullptr) continue;
        const int primary = static_cast<int>(storage->data.getInt("primary", 0)), secondary = static_cast<int>(storage->data.getInt("secondary", 0));
        const char* first = beaconPowerName(primary);
        if (first == nullptr) continue;
        const double range = levels * 10 + 10;
        if (player_.x < pos[0] - range || player_.x > pos[0] + 1 + range || player_.z < pos[2] - range || player_.z > pos[2] + 1 + range || player_.y < pos[1] - range) continue;
        const int ticks = (9 + levels * 2) * 20;
        addEffect({first, levels >= 4 && primary == secondary ? 1 : 0, ticks});
        if (levels >= 4 && primary != secondary) {
            if (const char* second = beaconPowerName(secondary)) addEffect({second, 0, ticks});
        }
    }
    for (const BeaconSpot& old : previous) {  // a beacon whose beam went off plays its deactivate sound (unless it was broken)
        const auto& q = old.pos;
        const bool lit = std::any_of(beaconBeams_.begin(), beaconBeams_.end(), [&](const BeaconSpot& s) { return s.pos == q; });
        if (lit || !renderer_.level().isLoaded(q[0], q[2]) || registry_->type(renderer_.level().block(q[0], q[1], q[2])).name != "beacon") continue;
        const std::array<double, 3> at{q[0] + 0.5, q[1] + 0.5, q[2] + 0.5};
        if (!remote_) playWorldSound("block.beacon.deactivate", SoundSource::Blocks, 1.0f, 1.0f, &at);
    }
}

// ConduitBlockEntity.serverTick, every 40 ticks: a conduit in water with 16 frame blocks (prismarine, sea lantern) round it is active. It gives the
// player conduit power for 13 seconds while in water or rain within frames / 7 * 16 blocks, and from 42 frames it hits one hostile mob in water or
// rain within 8 blocks for 4 magic damage.
// ponytail: the mob is picked again each time, not kept until it dies or leaves; the mob box is taken as its feet.
void GameSession::tickConduits() {
    std::vector<std::array<int, 3>> spots;  // (on a server: the ones it showed; only their looks are worked out here)
    if (remote_) spots.assign(remoteBeacons_.begin(), remoteBeacons_.end());
    else
        for (const auto& [pos, storage] : storages_.all())
            if (storage->kind == StorageKind::Conduit) spots.push_back(pos);
    std::erase_if(conduits_, [&](const auto& c) { return remote_ ? remoteBeacons_.count(c.first) == 0 : storages_.find(c.first) == nullptr; });
    for (const auto& pos : spots) {
        const Level& level = renderer_.level();
        if (!level.isLoaded(pos[0], pos[2])) continue;
        if (registry_->type(level.block(pos[0], pos[1], pos[2])).name != "conduit") continue;
        const auto water = [&](int dx, int dy, int dz) { return registry_->state(level.block(pos[0] + dx, pos[1] + dy, pos[2] + dz)).has(kStateWater); };
        const auto frame = [&](int dx, int dy, int dz) {
            const std::string& n = registry_->type(level.block(pos[0] + dx, pos[1] + dy, pos[2] + dz)).name;
            return n == "prismarine" || n == "prismarine_bricks" || n == "dark_prismarine" || n == "sea_lantern";  // (the game's conduit frame blocks)
        };
        const int frames = conduitFrameCount(water, frame);
        const std::array<double, 3> middle = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
        int& was = conduits_[pos].frames;
        if (!remote_ && (frames >= 16) != (was >= 16)) playWorldSound(frames >= 16 ? "block.conduit.activate" : "block.conduit.deactivate", SoundSource::Blocks, 1.0f, 1.0f, &middle);
        was = frames;
        if (frames < 16) continue;
        if (blockAnims_.count(pos) == 0) (void)blockAnim(pos, 3);
        const int range = frames / 7 * 16;
        const int px = static_cast<int>(std::floor(player_.x)), py = static_cast<int>(std::floor(player_.y)), pz = static_cast<int>(std::floor(player_.z));
        const int dx = px - pos[0], dy = py - pos[1], dz = pz - pos[2];
        const bool wet = player_.inWater || isRainingAt(px, py, pz) || isRainingAt(px, static_cast<int>(std::floor(player_.y + 1.8)), pz);
        if (!remote_ && !dead_ && info_.gameType != 3 && wet && dx * dx + dy * dy + dz * dz < range * range) addEffect({"conduit_power", 0, 260});
        if (remote_ || frames < 42 || !mobSim_) continue;
        std::vector<const Mob*> near;
        for (const Mob& m : mobSim_->mobs()) {
            const bool inBox = m.x >= pos[0] - 8 && m.x <= pos[0] + 9 && m.y >= pos[1] - 8 && m.y <= pos[1] + 9 && m.z >= pos[2] - 8 && m.z <= pos[2] + 9;
            const bool wetMob = m.inWater || isRainingAt(static_cast<int>(std::floor(m.x)), static_cast<int>(std::floor(m.y + m.height)), static_cast<int>(std::floor(m.z)));
            if (m.species->kind == MobKind::Hostile && !m.dead() && inBox && wetMob) near.push_back(&m);
        }
        if (near.empty()) continue;
        const Mob* target = near[std::min(near.size() - 1, static_cast<std::size_t>(randomFloat() * static_cast<float>(near.size())))];
        const std::array<double, 3> at = {target->x, target->y, target->z};
        playWorldSound("block.conduit.attack.target", SoundSource::Blocks, 1.0f, 1.0f, &at);
        mobSim_->hurt(target->id, 4.0f, target->x, target->z, 0.0f, false, true);
    }
}

// ConduitBlockEntity.serverTick and animationTick: an active one hums every 80 ticks and has a short sound every 60 to 99, and motes fly from its
// frame blocks to just over it (one from each about every 50 ticks).
void GameSession::conduitAmbience() {
    for (auto& [pos, life] : conduits_) {
        if (life.frames < 16) continue;
        const std::array<double, 3> at = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
        if (!remote_ && gameTime_ % 80 == 0) playWorldSound("block.conduit.ambient", SoundSource::Blocks, 1.0f, 1.0f, &at);
        if (!remote_ && static_cast<long long>(gameTime_) > life.nextShort) {
            life.nextShort = static_cast<long long>(gameTime_) + 60 + static_cast<long long>(rng_() % 40u);
            playWorldSound("block.conduit.ambient.short", SoundSource::Blocks, 1.0f, 1.0f, &at);
        }
        if (randomFloat() * 50.0f >= static_cast<float>(life.frames)) continue;
        for (int tries = 0; tries < 24; ++tries) {  // (a frame block picked at random; most cells of the shell are not on a ring)
            const int d[3] = {static_cast<int>(rng_() % 5u) - 2, static_cast<int>(rng_() % 5u) - 2, static_cast<int>(rng_() % 5u) - 2};
            if (std::abs(d[0]) < 2 && std::abs(d[1]) < 2 && std::abs(d[2]) < 2) continue;
            const std::string& n = registry_->type(renderer_.level().block(pos[0] + d[0], pos[1] + d[1], pos[2] + d[2])).name;
            if (n != "prismarine" && n != "prismarine_bricks" && n != "dark_prismarine" && n != "sea_lantern") continue;
            const double wave = std::sin((static_cast<double>(gameTime_) + 35.0) * 0.1) / 2.0 + 0.5, up = (wave * wave + wave) * 0.3;
            const double mx = d[0] - 0.5 + randomFloat(), my = d[1] - 2.0 + randomFloat(), mz = d[2] - 0.5 + randomFloat();
            (void)particles_.spawn("nautilus", at[0], pos[1] + 1.5 + up, at[2], mx, my, mz);
            break;
        }
    }
}

void GameSession::tickContainers() {
    if (remote_) {  // (a server's containers are the server's: only the beams are worked out here, on the ticks counted here: the game time is the server's)
        if (++remoteTicks_ % 80 == 0) tickBeacons();
        if (remoteTicks_ % 40 == 0) tickConduits();
        if (!conduits_.empty()) conduitAmbience();
        return;
    }
    if (storages_.size() == 0) return;
    if (gameTime_ % 80 == 0) tickBeacons();
    if (gameTime_ % 40 == 0) tickConduits();
    if (!conduits_.empty()) conduitAmbience();
    const auto recipes = currentRecipeManager();
    std::vector<std::pair<std::array<int, 3>, bool>> flips;
    std::vector<std::pair<std::array<int, 3>, std::array<bool, 3>>> brewFlips;
    for (auto& [pos, storage] : storages_.all()) {
        const bool brewing = storage->kind == StorageKind::BrewingStand;
        if ((!isFurnaceKind(storage->kind) && !brewing) || !renderer_.level().isLoaded(pos[0], pos[2])) continue;
        if (storageKindOf(registry_->type(renderer_.level().block(pos[0], pos[1], pos[2])).name) != storage->kind) continue;
        if (brewing) {  // BrewingStandBlockEntity.serverTick
            const BrewingTickResult b = tickBrewingStand(*storage);
            const std::array<double, 3> at = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
            if (b.brewed) {
                for (int i = 0; i < 3; ++i) session::dressPotion(storage->items.item(i));
                advancementEvent("brewed_potion");  // ponytail: as it is brewed (the game: as the bottle is taken out)
                playWorldSound("block.brewing_stand.brew", SoundSource::Blocks, 1.0f, randomFloat() * 0.1f + 0.9f, &at);
                if (redstone_) redstone_->blockChanged(pos[0], pos[1], pos[2]);
            }
            if (!b.remainder.isEmpty()) itemEntities_.spawn(b.remainder, at[0], at[1], at[2], 0.0, 0.1, 0.0, 10, randomFloat() * 6.2831855f);
            if (b.bottlesChanged) brewFlips.push_back({pos, {b.bottles[0], b.bottles[1], b.bottles[2]}});
            continue;
        }
        const FurnaceTickResult r = tickFurnace(*storage, recipes.get());
        if (r.litChanged) flips.emplace_back(pos, r.lit);
    }
    for (const auto& [pos, lit] : flips) {
        const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
        setBlock(pos[0], pos[1], pos[2], registry_->with(block, "lit", lit ? "true" : "false"));
    }
    for (const auto& [pos, bottles] : brewFlips) {  // has_bottle_0..2
        Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
        for (int i = 0; i < 3; ++i) block = registry_->with(block, "has_bottle_" + std::to_string(i), bottles[static_cast<std::size_t>(i)] ? "true" : "false");
        setBlock(pos[0], pos[1], pos[2], block);
    }
    if (remoteMenuOpen_ && openStoragePos_ && remoteMenu_ != nullptr) {
        if (const BlockStorage* s = storages_.find(*openStoragePos_); s != nullptr && isFurnaceKind(s->kind)) {
            remoteMenu_->setData(0, s->furnace.litTimeRemaining);
            remoteMenu_->setData(1, s->furnace.litTotalTime);
            remoteMenu_->setData(2, s->furnace.cookingProgress);
            remoteMenu_->setData(3, s->furnace.cookingTotalTime);
        } else if (s != nullptr && s->kind == StorageKind::BrewingStand) {
            remoteMenu_->setData(0, s->brewing.brewTime);
            remoteMenu_->setData(1, s->brewing.fuel);
        } else if (remoteMenu_->jukebox) {
            const BlockStorage* below = storages_.find({(*openStoragePos_)[0], (*openStoragePos_)[1] - 1, (*openStoragePos_)[2]});
            remoteMenu_->setData(0, below != nullptr ? static_cast<int>(below->data.getInt("playlist_position", -1)) : -1);
        } else if (remoteMenu_->kind() == RemoteMenuKind::Crafter) {  // (hoppers and pulses change it while it is open)
            const Block b = renderer_.level().block((*openStoragePos_)[0], (*openStoragePos_)[1], (*openStoragePos_)[2]);
            remoteMenu_->setData(9, registry_->get(b, "triggered") == "true" ? 1 : 0);
            remoteMenu_->refreshCrafter();
        }
    }
}

std::function<std::shared_ptr<Chunk>(int, int, worldgen::ChunkExtras&)> GameSession::withLoot(int dimension, std::function<std::shared_ptr<Chunk>(int, int, worldgen::ChunkExtras&)> make) {
    dims_[static_cast<std::size_t>(dimension)].bareChunk = make;
    return [inbox = lootInbox_, exits = gatewayExits_, dimension, game = dims_[static_cast<std::size_t>(dimension)].game, make = std::move(make)](int x, int z, worldgen::ChunkExtras& extras) {
        std::shared_ptr<Chunk> chunk;
        LootInbox::Taken taken{dimension, {x, z}, {}, {}};
        GameEntityContext who;
        if (game) {
            const std::lock_guard<std::mutex> lock(inbox->mutex);
            who = inbox->who;
        }
        if (std::vector<NbtTag> held; game && (chunk = game->read(x, z, held, [&] { return make(x, z, extras); }))) {
            std::erase_if(extras.loot, [](const auto& l) { return l.y >= 0; });  // (made for what is under an old chunk alone)
            taken.blocksToo = true;
            const bool theirs = !game->entitiesTaken({x, z});
            for (const NbtTag& e : held) {
                (void)takeOverBlockEntity(e, taken.blocks, extras);
                if (theirs) takeOverBees(e, who, taken.entities);
            }
            taken.loot = std::move(extras.loot), extras.loot.clear();
        } else {
            chunk = make(x, z, extras);
        }
        if (game) {
            takeOverEntities(game->entities(x, z), who, taken.entities);
            if (taken.blocksToo || !taken.entities.empty()) {
                const std::lock_guard<std::mutex> lock(inbox->mutex);
                inbox->taken.push_back(std::move(taken));
            }
        }
        if (!extras.loot.empty()) {
            const std::lock_guard<std::mutex> lock(inbox->mutex);
            for (const auto& l : extras.loot) inbox->items.emplace_back(dimension, l);
        }
        if (!extras.gateways.empty()) {  // (the chunk's end_gateways' saved exits, for when the player finds one)
            const std::lock_guard<std::mutex> lock(exits->mutex);
            for (const auto& g : extras.gateways) {
                exits->byPos[{g.x, g.y, g.z}] = {{g.exit[0], g.exit[1], g.exit[2]}, g.exact};
            }
        }
        return chunk;
    };
}

std::shared_ptr<GameChunks> GameSession::gameChunksOf(int dimension, const worldgen::BiomeRegistry* biomes) const {
    if (!info_.fromGame) return nullptr;
    const std::string id = dimensionId(dimension);
    const std::size_t colon = id.find(':');
    const std::filesystem::path dir = savePath_.parent_path() / "dimensions" / (colon == std::string::npos ? "minecraft" : id.substr(0, colon)) / id.substr(colon == std::string::npos ? 0 : colon + 1);
    auto chunks = std::make_shared<GameChunks>(dir, *registry_, biomes != nullptr ? worldgen::biomeNamesOf(*biomes) : std::vector<std::string>());
    chunks->setSupport(support_);
    return chunks;
}

// The chests, signs and the rest of chunks just read from the game's files become ours. What was built over in the meantime, or is known already, stays.
void GameSession::takeOverGameBlocks() {
    if (!info_.fromGame) return;
    std::deque<LootInbox::Taken> all;
    {
        const std::lock_guard<std::mutex> lock(lootInbox_->mutex);
        all.swap(lootInbox_->taken);
        lootInbox_->who.gameTime = gameTime_;
    }
    const auto& game = dims_[static_cast<std::size_t>(dimension_)].game;
    for (LootInbox::Taken& t : all) {
        if (t.dimension != dimension_ || !game) continue;  // (of a dimension left behind: read again there)
        takeOverGameEntities(t.chunk, std::move(t.entities));
        if (!t.blocksToo) continue;
        if (mobSim_) mobSim_->markPopulated(t.chunk.x, t.chunk.z);
        if (t.blocks.all().empty() && t.loot.empty()) continue;
        std::set<std::array<int, 3>> built;
        edits_->forEachNear(t.chunk.x * 16 + 8, t.chunk.z * 16 + 8, 8, [&](int x, int y, int z, Block) { built.insert({x, y, z}); });
        bool ours = false;
        for (const auto& [pos, storage] : t.blocks.all()) {
            if (built.contains(pos) || storages_.find(pos) != nullptr) continue;
            storages_.ensure(pos, storage->kind) = std::move(*storage);
            storages_.markAsWas(pos);
            ours = true;
            if (renderer_.level().chunk(t.chunk) != nullptr) renderer_.remeshBlock(pos[0], pos[1], pos[2]);
        }
        for (auto& l : t.loot)
            if (!built.contains({l.x, l.y, l.z})) pendingLoot_.emplace_back(std::move(l), 0), ours = true;
        if (ours) wantHeadSkins(), nearBlocksAt_ = 0;
        game->take(t.chunk);
    }
}

GameEntityContext GameSession::entityContext() const {
    return {gameTime_, uuidInts(info_.fromGame ? gamePlayer(savePath_.parent_path(), info_, services_.playerUuid) : std::string())};
}

// What stands, lies and hangs in a chunk of the game's own is ours from here on.
void GameSession::takeOverGameEntities(ChunkPos chunk, GameEntities&& entities) {
    const auto& game = dims_[static_cast<std::size_t>(dimension_)].game;
    if (!game || entities.empty() || game->entitiesTaken(chunk)) return;
    if (mobSim_) (void)mobSim_->loadList(entities.mobs);
    for (ItemEntity& e : entities.items) placeKept(std::move(e));
    if (!entities.orbs.items.empty()) orbs_.fromNbt(entities.orbs);
    for (NbtTag* list : {&entities.frames, &entities.paintings})
        for (NbtTag& t : list->items) t.put("dimension", NbtTag::ofInteger(NbtTag::Type::Int, dimension_));
    for (NbtTag& t : entities.paintings.items) {  // (its size is the variant's)
        const std::string id = t.getString("asset", "kebab");
        const auto v = paintingVariant(id);
        if (v) t.put("width", NbtTag::ofInteger(NbtTag::Type::Int, v->width)).put("height", NbtTag::ofInteger(NbtTag::Type::Int, v->height)).put("asset", NbtTag::ofString(v->asset));
        if (!v || v->asset != id) t.put("variant", NbtTag::ofString(id));
    }
    framesFromNbt(entities.frames), paintingsFromNbt(entities.paintings);
    for (auto& l : entities.loot) pendingLoot_.emplace_back(std::move(l), 0);
    game->takeEntities(chunk);
}

void GameSession::fillGeneratedLoot(bool mayWait) {
    {
        const std::lock_guard<std::mutex> lock(lootInbox_->mutex);
        for (auto& [dimension, loot] : lootInbox_->items) {
            if (dimension == dimension_) pendingLoot_.emplace_back(std::move(loot), 0);  // (one of a dimension left behind: dropped)
        }
        lootInbox_->items.clear();
    }
    if (pendingLoot_.empty()) return lootWaits_.clear();
    const Level& level = renderer_.level();
    std::erase_if(pendingLoot_, [&](std::pair<worldgen::ChunkExtras::Loot, int>& p) {
        const auto& l = p.first;
        if (level.chunk(ChunkPos{chunkOf(l.x), chunkOf(l.z)}) == nullptr) {  // (not in yet; a minute and it is given up)
            if (++p.second <= 1200) return false;
            if (const auto& game = dims_[static_cast<std::size_t>(dimension_)].game) game->giveBack({chunkOf(l.x), chunkOf(l.z)});
            return true;
        }
        const struct AsWas {  // (what it gets here came with the world)
            BlockStorages& in;
            std::array<int, 3> at;
            bool there;
            ~AsWas() {
                if (!there) in.markAsWas(at);
            }
        } asWas{storages_, {l.x, l.y, l.z}, storages_.find({l.x, l.y, l.z}) != nullptr};
        if (l.entity) {
            spawnStructureEntity(*l.entity, l.x, l.y, l.z);
            return true;
        }
        if (l.table.rfind("archaeology:", 0) == 0) {  // (BrushableBlockEntity's loot table, rolled when it is brushed)
            const std::string& n = registry_->type(level.block(l.x, l.y, l.z)).name;
            if ((n == "suspicious_sand" || n == "suspicious_gravel") && storages_.find({l.x, l.y, l.z}) == nullptr)
                storages_.ensure({l.x, l.y, l.z}, StorageKind::Brushable).data.put("LootTable", NbtTag::ofString(l.table.substr(12)));
            return true;
        }
        if (l.table.rfind("spawner:", 0) == 0) {  // (a dungeon's, a fortress's, a mineshaft's: its mob)
            if (registry_->type(level.block(l.x, l.y, l.z)).name == "spawner" && storages_.find({l.x, l.y, l.z}) == nullptr && setSpawnerMob(l.x, l.y, l.z, l.table.substr(8)))
                log::line("spawner: %s at %d %d %d\n", l.table.c_str() + 8, l.x, l.y, l.z);
            return true;
        }
        if (l.table == "geyser:") {  // (a sulfur pool's potent sulfur: it ticks from now on)
            if (registry_->type(level.block(l.x, l.y, l.z)).name == "potent_sulfur") (void)storages_.ensure({l.x, l.y, l.z}, StorageKind::PotentSulfur), nearBlocksAt_ = 0;
            return true;
        }
        if (l.table.rfind("vault:", 0) == 0) {
            if (auto config = parseSnbt(l.table.substr(6)); config && registry_->type(level.block(l.x, l.y, l.z)).name == "vault" && storages_.find({l.x, l.y, l.z}) == nullptr)
                storages_.ensure({l.x, l.y, l.z}, StorageKind::Vault).data.put("config", std::move(*config));
            return true;
        }
        if (l.table.rfind("data:", 0) == 0) {  // (a structure's sign, banner, pot or chest with things of its own)
            if (const auto data = parseSnbt(l.table.substr(5)); data && blockEntityKindOf(registry_->type(level.block(l.x, l.y, l.z)).name) != StorageKind::None && storages_.find({l.x, l.y, l.z}) == nullptr) {
                CommandRunner writer{*this, {}, {}, {}};
                (void)writer.writeData({'b', 0, {l.x, l.y, l.z}, {}, {}}, *data);
            }
            return true;
        }
        if (l.table.rfind("trial_spawner:", 0) == 0) {
            addTrialSpawner(l.x, l.y, l.z, l.table.substr(14));
            return true;
        }
        const StorageKind kind = storageKindOf(registry_->type(level.block(l.x, l.y, l.z)).name);
        if (kind == StorageKind::None || storages_.find({l.x, l.y, l.z}) != nullptr || !loot_) return true;
        exploreOrigin_ = {l.x, l.y, l.z};  // (a treasure map is of the nearest buried treasure from the chest)
        // (rolled before the chest is made: out of memory here, the Wii, and it is tried again next tick instead of staying empty)
        // (a treasure map in it may have to be looked for first: then all the roll did is undone, and it is rolled again from the same numbers)
        const std::array<int, 3> at = exploreOrigin_;
        const auto waited = lootWaits_.find(at);
        std::mt19937 numbers = waited != lootWaits_.end() ? waited->second : rng_;
        const std::mt19937 before = numbers;
        const int firstMap = nextMapId_;
        const auto targets = mapTargets_;
        const std::size_t previews = mapPreviews_.size();
        mapsMayWait_ = mayWait, mapWaits_ = false, mapsAsked_ = 0;
        const std::vector<ItemStack> items = loot_->containerLoot(l.table, storageSlotCount(kind), numbers, &exploreOrigin_);
        mapsMayWait_ = false;
        if (mapWaits_) {
            maps_.erase(maps_.lower_bound(firstMap), maps_.end());
            nextMapId_ = firstMap, mapTargets_ = targets;
            mapPreviews_.erase(mapPreviews_.begin() + static_cast<std::ptrdiff_t>(previews), mapPreviews_.end());
            if (waited == lootWaits_.end()) lootWaits_.emplace(at, before), rng_.discard(1);  // (the next chest is not this one again)
            return false;
        }
        if (waited != lootWaits_.end()) lootWaits_.erase(waited);
        else rng_ = numbers;
        BlockStorage& storage = storages_.ensure({l.x, l.y, l.z}, kind);
        for (int i = 0; i < static_cast<int>(items.size()); ++i) storage.items.setItem(i, items[static_cast<std::size_t>(i)]);
        if (advancementWaits("player_generates_container_loot")) storage.data.put("OpenedLoot", NbtTag::ofString(l.table));  // (told as the player opens it: openedLoot)
        return true;
    });
    if (lootWaits_.empty() && !mapSearch_) mapsFound_.clear();
}

void GameSession::finishLoot() {
    if (!lootWaits_.empty()) fillGeneratedLoot(false);
}

namespace {
constexpr int kFaceStep[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};  // down, up, north, south, west, east
int faceIndex(std::string_view name) {
    static constexpr const char* kNames[6] = {"down", "up", "north", "south", "west", "east"};
    for (int i = 0; i < 6; ++i) {
        if (name == kNames[i]) return i;
    }
    return 0;
}
// HopperBlockEntity.addItem / tryMoveInItem: onto a like stack with room, else into an empty slot.
bool addOne(SimpleContainer& c, int from, int to, ItemStack& one) {
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = from; i < to; ++i) {
            ItemStack& s = c.item(i);
            if (pass == 0 && !s.isEmpty() && isSameItemSameComponents(s, one) && s.count < s.maxStackSize()) {
                s.grow(1);
                one = ItemStack();
                return true;
            }
            if (pass == 1 && s.isEmpty()) {
                s = one;
                one = ItemStack();
                return true;
            }
        }
    }
    return false;
}
}  // namespace

// An item into the container at `to` through its face `fromFace` (the side the item comes in by). Furnaces: from above into what cooks,
// from the sides into the fuel. ponytail: a double chest's halves are separate containers here; any item goes in as fuel.
bool GameSession::hopperInsert(const std::array<int, 3>& to, int fromFace, ItemStack& one) {
    if (registry_->type(renderer_.level().block(to[0], to[1], to[2])).name == "composter") {  // (ComposterBlock.InputContainer: from above, while it is not full)
        return fromFace == faceIndex("up") && one.type().compostChance > 0.0f && compost(to[0], to[1], to[2], one.type().name.c_str()) >= 0;
    }
    if (const std::string& n = registry_->type(renderer_.level().block(to[0], to[1], to[2])).name; n == "decorated_pot") {  // (DecoratedPotBlockEntity: one kind, up to a stack)
        ItemStack& inside = storages_.ensure(to, StorageKind::Pot).items.item(0);
        if (!inside.isEmpty() && !(inside.item == one.item && inside.components == one.components && inside.count < inside.maxStackSize())) return false;
        if (inside.isEmpty()) inside = one.copyWithCount(1);
        else ++inside.count;
        one = ItemStack();
        return true;
    } else if (n == "jukebox") {  // (JukeboxBlockEntity.canPlaceItem: a disc, into an empty jukebox)
        if (one.type().name.rfind("music_disc_", 0) != 0) return false;
        if (BlockStorage* s = storages_.find(to); s != nullptr && !s->items.item(0).isEmpty()) return false;
        playDisc(to, one);
        one = ItemStack();
        return true;
    } else if (n == "chiseled_bookshelf") {  // (ChiseledBookShelfBlockEntity.canPlaceItem: a book, into an empty slot)
        if (!isBookshelfBook(one)) return false;
        BlockStorage& books = storages_.ensure(to, StorageKind::Bookshelf);
        for (int i = 0; i < books.items.size(); ++i) {
            if (!books.items.item(i).isEmpty()) continue;
            books.items.item(i) = one.copyWithCount(1);
            one = ItemStack();
            setBookshelfSlot(to[0], to[1], to[2], i, true);
            return true;
        }
        return false;
    }
    const StorageKind kind = storageKindOf(registry_->type(renderer_.level().block(to[0], to[1], to[2])).name);
    if (kind == StorageKind::None) {  // (HopperBlockEntity.getContainerAt: no container block there, a chest or hopper minecart in the cell)
        if (!mobSim_) return false;
        const Aabb cell{static_cast<double>(to[0]), static_cast<double>(to[1]), static_cast<double>(to[2]), to[0] + 1.0, to[1] + 1.0, to[2] + 1.0};
        for (Mob& cart : mobSim_->mobs()) {
            if (cart.cartItems && !cart.dead() && cart.box().intersects(cell)) return addOne(*cart.cartItems, 0, cart.cartItems->size(), one);
        }
        return false;
    }
    BlockStorage& target = storages_.ensure(to, kind);
    if (registry_->type(renderer_.level().block(to[0], to[1], to[2])).name == "crafter") {  // (the first slot that takes one; the items spread)
        for (int i = 0; i < target.items.size(); ++i) {
            if (crafterTakes(target, i, one) && addOne(target.items, i, i + 1, one)) return true;
        }
        return false;
    }
    const bool furnace = kind == StorageKind::Furnace || kind == StorageKind::BlastFurnace || kind == StorageKind::Smoker;
    const bool wasEmpty = [&] {
        for (int i = 0; i < target.items.size(); ++i) {
            if (!target.items.item(i).isEmpty()) return false;
        }
        return true;
    }();
    bool ok;
    if (kind == StorageKind::BrewingStand) {  // BrewingStandBlockEntity: from above the ingredient; from the sides the fuel, or a bottle into an empty bottle slot
        if (fromFace == 1) ok = isBrewingIngredient(one) && addOne(target.items, 3, 4, one);
        else if (fromFace == 0) ok = false;
        else if (isBrewingFuel(one)) ok = addOne(target.items, 4, 5, one);
        else {
            ok = false;
            for (int i = 0; i < 3 && !ok && isBrewingContainer(one); ++i) {
                if (target.items.item(i).isEmpty()) {
                    target.items.item(i) = one;
                    one = ItemStack();
                    ok = true;
                }
            }
        }
    } else if (furnace) ok = fromFace == 1 ? addOne(target.items, 0, 1, one) : fromFace == 0 ? false : furnaceTakesFuel(target.items.item(1), one) && addOne(target.items, 1, 2, one);
    else if (kind == StorageKind::Chest && chestPartner(to[0], to[1], to[2])) {  // (a double chest is one container: the right half's slots first)
        const auto other = *chestPartner(to[0], to[1], to[2]);
        const bool right = registry_->get(renderer_.level().block(to[0], to[1], to[2]), "type") == "right";
        BlockStorage& first = right ? target : storages_.ensure(other, kind);
        BlockStorage& second = right ? storages_.ensure(other, kind) : target;
        ok = addOne(first.items, 0, first.items.size(), one) || addOne(second.items, 0, second.items.size(), one);
    } else ok = addOne(target.items, 0, target.items.size(), one);
    if (ok && kind == StorageKind::Hopper && wasEmpty) hopperCooldown_[to] = 8;  // (a hopper that was empty waits before passing it on)
    if (ok && redstone_) redstone_->blockChanged(to[0], to[1], to[2]);  // (comparators read it again)
    return ok;
}

bool GameSession::hopperSuck(const std::array<int, 3>* above, const Aabb& catchBox, SimpleContainer& into) {
    if (above != nullptr) {  // (ComposterBlock.OutputContainer: a ready composter's bone meal, taken from below, empties it)
        const Block b = renderer_.level().block((*above)[0], (*above)[1], (*above)[2]);
        if (registry_->type(b).name == "composter") {
            if (registry_->get(b, "level") != "8") return false;
            const auto bone = itemRegistry().find("bone_meal");
            ItemStack one = bone ? ItemStack(*bone, 1) : ItemStack();
            if (one.isEmpty() || !addOne(into, 0, into.size(), one)) return false;
            setBlock((*above)[0], (*above)[1], (*above)[2], registry_->with(b, "level", "0"));
            return true;
        }
    }
    if (above != nullptr && registry_->type(renderer_.level().block((*above)[0], (*above)[1], (*above)[2])).name == "chiseled_bookshelf") {  // (ChiseledBookShelfBlockEntity: the first book)
        BlockStorage* source = storages_.find(*above);
        if (source == nullptr) return false;
        for (int i = 0; i < source->items.size(); ++i) {
            ItemStack& s = source->items.item(i);
            if (s.isEmpty()) continue;
            ItemStack one = s.copyWithCount(1);
            if (!addOne(into, 0, into.size(), one)) return false;
            s = ItemStack();
            setBookshelfSlot((*above)[0], (*above)[1], (*above)[2], i, false);
            return true;
        }
        return false;
    }
    if (above != nullptr) {  // (a jukebox's disc, which stops its song, and a decorated pot's stack: one item at a time)
        const std::string& n = registry_->type(renderer_.level().block((*above)[0], (*above)[1], (*above)[2])).name;
        if (n == "jukebox" || n == "decorated_pot") {
            BlockStorage* source = storages_.find(*above);
            if (source == nullptr || source->items.size() == 0 || source->items.item(0).isEmpty()) return false;
            ItemStack& s = source->items.item(0);
            ItemStack one = s.copyWithCount(1);
            if (!addOne(into, 0, into.size(), one)) return false;
            s.shrink(1);
            if (s.isEmpty()) s = ItemStack();
            if (n == "jukebox") emptyJukebox(*above);
            else if (redstone_) redstone_->blockChanged((*above)[0], (*above)[1], (*above)[2]);
            return true;
        }
    }
    const StorageKind aboveKind = above != nullptr ? storageKindOf(registry_->type(renderer_.level().block((*above)[0], (*above)[1], (*above)[2])).name) : StorageKind::None;
    if (aboveKind == StorageKind::Chest && chestPartner((*above)[0], (*above)[1], (*above)[2])) {  // (a double chest: both halves, the right one's slots first)
        const auto other = *chestPartner((*above)[0], (*above)[1], (*above)[2]);
        const bool right = registry_->get(renderer_.level().block((*above)[0], (*above)[1], (*above)[2]), "type") == "right";
        const std::array<std::array<int, 3>, 2> order = {right ? *above : other, right ? other : *above};
        for (const auto& at : order) {
            BlockStorage& source = storages_.ensure(at, aboveKind);
            for (int i = 0; i < source.items.size(); ++i) {
                ItemStack& s = source.items.item(i);
                if (s.isEmpty()) continue;
                ItemStack one = s;
                one.count = 1;
                if (!addOne(into, 0, into.size(), one)) continue;
                s.shrink(1);
                if (s.isEmpty()) s = ItemStack();
                if (redstone_) redstone_->blockChanged(at[0], at[1], at[2]);
                return true;
            }
        }
        return false;
    }
    if (aboveKind != StorageKind::None) {
        BlockStorage& source = storages_.ensure(*above, aboveKind);
        const bool furnace = aboveKind == StorageKind::Furnace || aboveKind == StorageKind::BlastFurnace || aboveKind == StorageKind::Smoker;
        const bool stand = aboveKind == StorageKind::BrewingStand;  // (from below: the bottles, and the ingredient slot only when it holds a glass bottle)
        const int from = furnace ? 2 : 0, to = furnace ? 3 : stand ? 4 : source.items.size();
        for (int i = from; i < to; ++i) {
            ItemStack& s = source.items.item(i);
            if (s.isEmpty() || (stand && i == 3 && s.type().name != "glass_bottle")) continue;
            ItemStack one = s;
            one.count = 1;
            if (addOne(into, 0, into.size(), one)) {
                s.shrink(1);
                if (s.isEmpty()) s = ItemStack();
                if (redstone_) redstone_->blockChanged((*above)[0], (*above)[1], (*above)[2]);
                return true;
            }
        }
        return false;
    }
    if (above != nullptr && mobSim_) {  // (HopperBlockEntity.getEntityContainer: a chest or hopper minecart in the cell above)
        const Aabb cell{static_cast<double>((*above)[0]), static_cast<double>((*above)[1]), static_cast<double>((*above)[2]), (*above)[0] + 1.0, (*above)[1] + 1.0, (*above)[2] + 1.0};
        for (Mob& cart : mobSim_->mobs()) {
            if (!cart.cartItems || cart.dead() || cart.cartItems.get() == &into || !cart.box().intersects(cell)) continue;
            for (int i = 0; i < cart.cartItems->size(); ++i) {
                ItemStack& s = cart.cartItems->item(i);
                if (s.isEmpty()) continue;
                ItemStack one = s;
                one.count = 1;
                if (!addOne(into, 0, into.size(), one)) continue;
                s.shrink(1);
                if (s.isEmpty()) s = ItemStack();
                return true;
            }
            return false;
        }
    }
    bool took = false;
    for (ItemEntity& e : itemEntities_.items()) {
        if (e.stack.isEmpty() || !e.box().intersects(catchBox)) continue;
        while (!e.stack.isEmpty()) {
            ItemStack one = e.stack;
            one.count = 1;
            if (!addOne(into, 0, into.size(), one)) break;
            e.stack.shrink(1);
            took = true;
        }
        if (e.stack.count <= 0) e.stack = ItemStack();
        if (took) break;
    }
    return took;
}

// AbstractMinecartContainer.interact: a chest minecart's 27 slots in a chest's window, a hopper minecart's 5 in a hopper's (no sound).
void GameSession::openCartMenu(int mobId) {
    const Mob* cart = mobSim_ ? mobSim_->find(mobId) : nullptr;
    if (cart == nullptr || !cart->cartItems) return;
    std::shared_ptr<SimpleContainer> items = cart->cartItems;  // (the window keeps them, whatever happens to the cart)
    const bool chest = items->size() == 27;
    openLocalMenu(chest ? RemoteMenuKind::Chest : RemoteMenuKind::Hopper, chest ? 3 : 0, items.get(), false, services_.language.get(std::string("entity.minecraft.") + std::string(cart->species->id)), StorageKind::None,
                  nullptr);
    openCartId_ = mobId;
    remoteMenu_->onRemoved = [this, items, base = std::move(remoteMenu_->onRemoved)] {
        openCartId_ = 0;
        if (base) base();
    };
}

// AbstractHorse.openCustomInventoryScreen / HorseInventoryMenu: the saddle (not a llama's), the body (a horse's armour, a llama's carpet)
// and the chest's 3 rows of horseColumns. The window works on a copy (slot 0 the saddle, 1 the body, then the chest), written back to the
// mob by its id on every change: the mobs move in memory.
void GameSession::openHorseMenu(int mobId) {
    const Mob* m = mobSim_ ? mobSim_->find(mobId) : nullptr;
    const std::string kind = m != nullptr ? m->species->id : "";
    const bool nautilus = kind.ends_with("nautilus");  // (NautilusInventoryMenu: a saddle and its armour)
    if (m == nullptr || m->dead() || !(nautilus ? m->tamed : m->horseTamed) || m->growth < 0) return;
    auto items = std::make_shared<SimpleContainer>(17);
    if (m->saddled) {
        if (const auto saddle = itemRegistry().find("saddle")) items->item(0) = ItemStack(*saddle, 1);
    }
    items->item(1) = m->body;
    for (int i = 0; m->cartItems && i < std::min(15, m->cartItems->size()); ++i) items->item(2 + i) = m->cartItems->item(i);
    const int flags = horseColumns(*m) | (!isLlama(kind) ? 8 : 0) | (kind == "horse" ? 16 : 0) | (isLlama(kind) ? 32 : 0) | (nautilus ? 64 : 0);
    openLocalMenu(RemoteMenuKind::Horse, flags, items.get(), false, !m->customName.empty() ? m->customName : services_.language.get("entity.minecraft." + kind), StorageKind::None, nullptr);
    const auto writeBack = [this, mobId, items] {
        Mob* h = mobSim_ ? mobSim_->find(mobId) : nullptr;
        if (h == nullptr) return;
        h->saddled = !items->item(0).isEmpty();
        h->body = items->item(1);
        for (int i = 0; h->cartItems && i < std::min(15, h->cartItems->size()); ++i) h->cartItems->item(i) = items->item(2 + i);
    };
    items->onChanged = writeBack;
    openCartId_ = mobId;  // (closed when it goes away, as a cart's is)
    remoteMenu_->onRemoved = [this, items, writeBack, base = std::move(remoteMenu_->onRemoved)] {
        writeBack();
        items->onChanged = nullptr;
        openCartId_ = 0;
        if (base) base();
    };
}

bool GameSession::openMountInventory() {
    if (remote_) {  // LocalPlayer.sendOpenInventory: on a HasCustomInventoryScreen the server opens its window
        const auto on = remote_->players().find(remote_->vehicle());
        const std::string* type = on != remote_->players().end() ? remote_->mobName(on->second.type) : nullptr;
        if (type == nullptr || !(horseFamily(*type) || type->find("nautilus") != std::string::npos || type->ends_with("chest_boat") || type->ends_with("chest_raft"))) return false;
        remote_->sendOpenMountInventory();
        return true;
    }
    const Mob* m = mount_ != 0 && mobSim_ ? mobSim_->find(mount_) : nullptr;
    if (m == nullptr || !(horseFamily(m->species->id) || std::string_view(m->species->id).ends_with("nautilus"))) return false;
    openHorseMenu(mount_);
    return true;  // (an untamed one opens nothing, and neither does the player's own inventory)
}

// HopperBlockEntity.pushItemsTick: every hopper not locked by power, when its cooldown is over, passes one item on to what it faces and takes
// one from what is above it (a container, else an item lying on it); either way it waits eight ticks.
void GameSession::tickHoppers() {
    if (remote_) return;
    if (mobSim_) {
        // MinecartHopper.tick: an enabled hopper minecart takes one item a tick from the container above it (the block at its y + 1.5) or the
        // items over it, else the items its box (0.25 wider) touches (and hoppers put items into carts: hopperInsert).
        for (Mob& m : mobSim_->mobs()) {
            if (m.dead() || m.hopperLocked || !m.cartItems || m.cartItems->size() != 5) continue;
            const std::array<int, 3> above{static_cast<int>(std::floor(m.x)), static_cast<int>(std::floor(m.y + 1.5)), static_cast<int>(std::floor(m.z))};
            const Aabb own = m.box();
            if (!hopperSuck(&above, Aabb{m.x - 0.5, m.y + 0.6875, m.z - 0.5, m.x + 0.5, m.y + 2.0, m.z + 0.5}, *m.cartItems))
                (void)hopperSuck(nullptr, Aabb{own.minX - 0.25, own.minY, own.minZ - 0.25, own.maxX + 0.25, own.maxY, own.maxZ + 0.25}, *m.cartItems);
        }
        if (openCartId_ != 0) {  // (ContainerEntity.isChestVehicleStillValid: the cart is there and within 8 blocks)
            const Mob* cart = mobSim_->find(openCartId_);
            const Player& by = joined_ && secondPad.menu ? *otherPlayer() : player_;  // (whose window it is)
            const double dx = cart != nullptr ? cart->x - by.x : 0.0, dy = cart != nullptr ? cart->y - by.y : 0.0, dz = cart != nullptr ? cart->z - by.z : 0.0;
            if (cart == nullptr || cart->dead() || dx * dx + dy * dy + dz * dz > 64.0) containerCloseRequested_ = true;
        }
    }
    std::vector<std::array<int, 3>> hoppers;
    for (const auto& [pos, storage] : storages_.all()) {
        if (storage->kind == StorageKind::Hopper) hoppers.push_back(pos);
    }
    for (const auto& pos : hoppers) {
        const Block b = renderer_.level().block(pos[0], pos[1], pos[2]);
        if (registry_->type(b).name != "hopper" || !renderer_.level().isLoaded(pos[0], pos[2])) continue;
        int& cooldown = hopperCooldown_[pos];
        if (--cooldown > 0) continue;
        cooldown = 0;
        if (registry_->get(b, "enabled") == "false") continue;
        BlockStorage* self = storages_.find(pos);
        if (self == nullptr) continue;
        bool moved = false;
        // ejectItems: the first item that the container in front takes
        const int facing = faceIndex(registry_->get(b, "facing"));
        const std::array<int, 3> front{pos[0] + kFaceStep[facing][0], pos[1] + kFaceStep[facing][1], pos[2] + kFaceStep[facing][2]};
        for (int i = 0; i < self->items.size() && !moved; ++i) {
            ItemStack& s = self->items.item(i);
            if (s.isEmpty()) continue;
            ItemStack one = s;
            one.count = 1;
            if (hopperInsert(front, facing ^ 1, one)) {
                s.shrink(1);
                if (s.isEmpty()) s = ItemStack();
                moved = true;
            }
        }
        // suckInItems: from the container above (its output, for a furnace), else an item lying in the space above
        const std::array<int, 3> above{pos[0], pos[1] + 1, pos[2]};
        const bool took = hopperSuck(&above, Aabb{static_cast<double>(pos[0]), pos[1] + 0.6875, static_cast<double>(pos[2]), pos[0] + 1.0, pos[1] + 2.0, pos[2] + 1.0}, self->items);
        moved = moved || took;
        if (moved) {
            cooldown = 8;
            if (redstone_) redstone_->blockChanged(pos[0], pos[1], pos[2]);
        }
    }
}

// DispenserBlock.dispenseFrom (and DropperBlock): a random filled slot gives one item: a dropper puts it in the container it faces or throws
// it out; a dispenser throws it out, unless the item has a behaviour of its own (dispenseSpecial).
void GameSession::dispenseFrom(int x, int y, int z) {
    const Block b = renderer_.level().block(x, y, z);
    const std::string& name = registry_->type(b).name;
    BlockStorage* storage = storages_.find({x, y, z});
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    std::vector<int> filled;
    if (storage != nullptr) {
        for (int i = 0; i < storage->items.size(); ++i) {
            if (!storage->items.item(i).isEmpty()) filled.push_back(i);
        }
    }
    if (filled.empty()) {
        playWorldSound("block.dispenser.fail", SoundSource::Blocks, 1.0f, 1.2f, &where);
        return;
    }
    if (name == "crafter") {  // CrafterBlock.dispenseFrom: the grid's recipe, one of each item used, the result out of the front
        std::vector<ItemStack> grid;
        for (int i = 0; i < 9; ++i) grid.push_back(storage->items.item(i));
        const auto recipes = currentRecipeManager();
        const auto match = recipes ? recipes->find(CraftingInput::fromGrid(3, 3, grid)) : std::nullopt;
        if (!match || match->result.isEmpty()) {
            playWorldSound("block.crafter.fail", SoundSource::Blocks, 1.0f, 1.0f, &where);
            return;
        }
        const CraftingInput used = CraftingInput::fromGrid(3, 3, grid);
        for (int i = 0; i < 9; ++i) {  // (what a recipe leaves, a bucket after milk, stays in its cell when that is empty, else is thrown out)
            ItemStack& s = storage->items.item(i);
            if (s.isEmpty()) continue;
            s.shrink(1);
            if (s.isEmpty()) s = ItemStack();
            const int col = i % 3 - used.left, row = i / 3 - used.top;
            const std::size_t at = static_cast<std::size_t>(col + row * used.width);
            if (col < 0 || row < 0 || col >= used.width || row >= used.height || at >= match->remainders.size() || match->remainders[at].isEmpty()) continue;
            if (s.isEmpty()) s = match->remainders[at];
            else itemEntities_.spawn(match->remainders[at], x + 0.5, y + 1.1, z + 0.5, 0.0, 0.1, 0.0, 10, randomFloat() * 6.2831855f);
        }
        const std::string orientation(registry_->get(b, "orientation"));
        const int facing = faceIndex(orientation.substr(0, orientation.find('_')));
        ItemStack out = match->result;
        const std::array<int, 3> front{x + kFaceStep[facing][0], y + kFaceStep[facing][1], z + kFaceStep[facing][2]};
        if (storageKindOf(registry_->type(renderer_.level().block(front[0], front[1], front[2])).name) != StorageKind::None) {
            while (!out.isEmpty()) {  // (one at a time into the container; what does not fit is thrown out)
                ItemStack one = out;
                one.count = 1;
                if (!hopperInsert(front, facing ^ 1, one)) break;
                out.shrink(1);
            }
        }
        if (!out.isEmpty()) {
            const double px = where[0] + kFaceStep[facing][0] * 0.7, py = where[1] + kFaceStep[facing][1] * 0.7 - 0.15625, pz = where[2] + kFaceStep[facing][2] * 0.7;
            itemEntities_.spawn(out, px, py, pz, kFaceStep[facing][0] * 0.1, 0.1, kFaceStep[facing][2] * 0.1, 10, randomFloat() * 6.2831855f);
        }
        playWorldSound("block.crafter.craft", SoundSource::Blocks, 1.0f, 1.0f, &where);
        if (std::abs(player_.x - where[0]) <= 8.8 && std::abs(player_.y - where[1]) <= 8.5 && std::abs(player_.z - where[2]) <= 8.8)
            advancementEvent("crafter_recipe_crafted", match->recipeId.empty() ? match->result.type().name : match->recipeId);
        if (redstone_) redstone_->blockChanged(x, y, z);
        return;
    }
    const int slot = filled[rng_() % filled.size()];
    ItemStack& s = storage->items.item(slot);
    const int facing = faceIndex(registry_->get(b, "facing"));
    ItemStack one = s;
    one.count = 1;
    const std::array<int, 3> front{x + kFaceStep[facing][0], y + kFaceStep[facing][1], z + kFaceStep[facing][2]};
    const std::string& frontName = registry_->type(renderer_.level().block(front[0], front[1], front[2])).name;
    if (name == "dropper" && (storageKindOf(frontName) != StorageKind::None || frontName == "chiseled_bookshelf")) {
        if (hopperInsert(front, facing ^ 1, one)) {
            s.shrink(1);
            if (s.isEmpty()) s = ItemStack();
        }
        return;
    }
    if (name == "dispenser") {
        if (const int special = dispenseSpecial(x, y, z, facing, s); special != 0) {
            if (special == 2) playWorldSound("block.dispenser.fail", SoundSource::Blocks, 1.0f, 1.2f, &where);
            if (redstone_) redstone_->blockChanged(x, y, z);
            return;
        }
    }
    // DefaultDispenseItemBehavior.spawnItem: out of the front face at about 0.1 to 0.11 a tick, a little spread
    const double px = where[0] + kFaceStep[facing][0] * 0.7, py = where[1] + kFaceStep[facing][1] * 0.7 - (kFaceStep[facing][1] == 0 ? 0.15625 : 0.125), pz = where[2] + kFaceStep[facing][2] * 0.7;
    const double speed = randomFloat() * 0.1 + 0.2;
    const auto jitter = [this] { return (static_cast<double>(randomFloat()) * 2.0 - 1.0) * 0.0172275 * 6.0; };
    itemEntities_.spawn(one, px, py, pz, kFaceStep[facing][0] * speed + jitter(), 0.2 + jitter(), kFaceStep[facing][2] * speed + jitter(), 10, randomFloat() * 6.2831855f);
    s.shrink(1);
    if (s.isEmpty()) s = ItemStack();
    playWorldSound("block.dispenser.dispense", SoundSource::Blocks, 1.0f, 1.0f, &where);
    if (redstone_) redstone_->blockChanged(x, y, z);
}

// The dispenser behaviours of DispenseItemBehavior.bootStrap that matter in play: arrows, eggs, snowballs and thrown potions shot out
// (ProjectileDispenseBehavior: 1.1 blocks a tick, inaccuracy 6; potions 1.375 and 3), a fire charge flung as a small fireball, buckets
// poured and filled, bone meal, TNT lit in front, flint and steel lighting fire (or TNT, a campfire, a candle), shears on a sheep or a
// snow golem in front; armour, elytra, pumpkins and heads put on the player standing in front (or a pumpkin, a head placed, building a
// golem or the wither), blocks fed to a sulfur cube, armour stands set down, full beehives emptied, shulker boxes placed with what they hold, boats and minecarts set down, glass bottles filled at water, spawn eggs
// hatched, firework rockets shot out (0.5 a tick, straight on), honeycomb waxing the copper in front; armour, saddles and carpets go on the
// player or a mob in front that can wear them.
int GameSession::dispenseSpecial(int x, int y, int z, int facing, ItemStack& slot) {
    const std::string& item = slot.type().name;
    const int fx = kFaceStep[facing][0], fy = kFaceStep[facing][1], fz = kFaceStep[facing][2];
    const std::array<int, 3> front{x + fx, y + fy, z + fz};
    const double px = x + 0.5 + fx * 0.7, py = y + 0.5 + fy * 0.7, pz = z + 0.5 + fz * 0.7;  // (getDispensePosition)
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    const auto useOne = [&] {
        slot.shrink(1);
        if (slot.isEmpty()) slot = ItemStack();
    };
    // Projectile.shoot's scatter (triangle: the two draws in turn), times 0.0075 of the inaccuracy.
    const auto gauss = [this] {
        const float first = randomFloat();
        return static_cast<double>(first - randomFloat()) * 2.297;
    };
    // ShootProjectileDispenseBehavior: straight the way it faces (from 0.1 higher for what is thrown), a little scatter, at `power`.
    const auto launch = [&](double power, double inaccuracy, double& vx, double& vy, double& vz) {
        vx = (fx + gauss() * 0.0075 * inaccuracy) * power;
        vy = (fy + gauss() * 0.0075 * inaccuracy) * power;
        vz = (fz + gauss() * 0.0075 * inaccuracy) * power;
    };
    const bool arrow = item == "arrow" || item == "tipped_arrow" || item == "spectral_arrow";
    if ((arrow || item == "egg" || item == "blue_egg" || item == "brown_egg" || item == "snowball" || item == "ice_ball") && mobSim_) {
        double vx, vy, vz;
        launch(1.1, 6.0, vx, vy, vz);
        const Projectile::Kind kind = arrow ? Projectile::Kind::Arrow : item == "snowball" ? Projectile::Kind::Snowball : item == "ice_ball" ? Projectile::Kind::IceBall : Projectile::Kind::Egg;
        mobSim_->shoot(kind, px, py + 0.1, pz, vx, vy, vz, arrow ? 2.0f : 0.0f, 0);
        Projectile& p = mobSim_->lastShot();
        p.pickup = arrow;
        if (arrow) p.ammo = slot, p.ammo.count = 1;
        if (item == "tipped_arrow") p.potion = session::potionOf(slot);
        if (item == "spectral_arrow") p.spectral = true, p.effect = {"glowing", 0, 200, true};
        useOne();
        playWorldSound("block.dispenser.launch", SoundSource::Blocks, 1.0f, 1.2f, &where);
        return 1;
    }
    if ((item == "splash_potion" || item == "lingering_potion") && mobSim_) {
        double vx, vy, vz;
        launch(1.375, 3.0, vx, vy, vz);
        mobSim_->throwPotion(session::potionOf(slot), px, py + 0.1, pz, vx, vy, vz, 0, item == "lingering_potion");
        useOne();
        playWorldSound("block.dispenser.launch", SoundSource::Blocks, 1.0f, 1.2f, &where);
        return 1;
    }
    if (item == "experience_bottle" && mobSim_) {  // (ExperienceBottleItem.createDispenseConfig: uncertainty 3, power 1.375)
        double vx, vy, vz;
        launch(1.375, 3.0, vx, vy, vz);
        mobSim_->shoot(Projectile::Kind::XpBottle, px, py + 0.1, pz, vx, vy, vz, 0.0f, 0);
        useOne();
        playWorldSound("block.dispenser.launch", SoundSource::Blocks, 1.0f, 1.2f, &where);
        return 1;
    }
    if (item == "wind_charge" && mobSim_) {  // (WindChargeItem.createDispenseConfig: uncertainty 6.67, power 1)
        const double vx = fx + gauss() * 0.05, vy = fy + gauss() * 0.05, vz = fz + gauss() * 0.05;
        mobSim_->shoot(Projectile::Kind::WindCharge, x + 0.5 + fx, y + 0.5 + fy, z + 0.5 + fz, vx, vy, vz, 0.0f, 0);
        useOne();
        playWorldSound("entity.wind_charge.throw", SoundSource::Blocks, 0.5f, 0.4f / (randomFloat() * 0.4f + 0.8f), &where);
        return 1;
    }
    if (item == "firework_rocket" && mobSim_) {  // (DispenseItemBehavior: shot the way it faces, 0.5 a tick, inaccuracy 1; LevelEvent 1004)
        const double vx = (fx + gauss() * 0.0075) * 0.5, vy = (fy + gauss() * 0.0075) * 0.5, vz = (fz + gauss() * 0.0075) * 0.5;
        launchFirework(slot, x + 0.5 + fx * 0.5, y + 0.5 + fy * 0.5, z + 0.5 + fz * 0.5, vx, vy, vz, true, false, 0);
        useOne();
        playWorldSound("entity.firework_rocket.shoot", SoundSource::Blocks, 1.0f, 1.2f, &where);
        return 1;
    }
    if (item == "fire_charge" && mobSim_) {  // (fire_charge.json: from 1.0 out at a block a tick, uncertainty 6.67; then it speeds up as any small fireball does)
        const double fireX = x + 0.5 + fx, fireY = y + 0.5 + fy, fireZ = z + 0.5 + fz;
        double vx, vy, vz;
        launch(1.0, 6.6666665, vx, vy, vz);
        mobSim_->shoot(Projectile::Kind::SmallFireball, fireX, fireY, fireZ, vx, vy, vz, 5.0f, 0);
        useOne();
        playWorldSound("entity.blaze.shoot", SoundSource::Blocks, 2.0f, (randomFloat() - randomFloat()) * 0.2f + 1.0f, &where);
        return 1;
    }
    const Block ahead = renderer_.level().block(front[0], front[1], front[2]);
    const std::string& aheadName = registry_->type(ahead).name;
    const std::array<double, 3> frontAt = {front[0] + 0.5, front[1] + 0.5, front[2] + 0.5};
    // The slot's item turned into another (a bucket filled or emptied): in its place when it was the last, else into the dispenser or out.
    const auto becomesStack = [&](const ItemStack& out) {
        if (slot.count <= 1) {
            slot = out;
            return;
        }
        slot.shrink(1);
        bool kept = false;  // (into an empty slot of the dispenser)
        if (BlockStorage* storage = storages_.find({x, y, z})) {
            for (int i = 0; i < storage->items.size() && !kept; ++i) {
                if (storage->items.item(i).isEmpty()) storage->items.item(i) = out, kept = true;
            }
        }
        if (!kept) {
            itemEntities_.spawn(out, px, py - 0.15625, pz, fx * 0.2, 0.2, fz * 0.2, 10, randomFloat() * 6.2831855f);
        }
    };
    const auto becomes = [&](const char* other) {
        if (const auto next = itemRegistry().find(other)) becomesStack(ItemStack(*next, 1));
    };
    const Aabb cell{static_cast<double>(front[0]), static_cast<double>(front[1]), static_cast<double>(front[2]), front[0] + 1.0, front[1] + 1.0, front[2] + 1.0};
    const auto feedCube = [&] {  // EquipSulfurCubeDispenseBehavior: an empty sulfur cube in front swallows it (Mobs::interact knows what it takes)
        if (!mobSim_) return false;
        for (const Mob& m : mobSim_->mobs()) {
            if (m.dead() || std::string_view(m.species->id) != "sulfur_cube" || !m.body.isEmpty() || !m.box().intersects(cell) || mobSim_->interact(m.id, item) != 1) continue;
            useOne();
            return true;
        }
        return false;
    };
    const bool fullHive = (aheadName == "beehive" || aheadName == "bee_nest") && registry_->get(ahead, "honey_level") == "5";
    const auto emptyHive = [&] {  // (its bees come out, angry at nobody)
        setBlock(front[0], front[1], front[2], registry_->with(ahead, "honey_level", "0"));
        if (mobSim_) mobSim_->angerBees(front[0], front[1], front[2], true, false);
    };
    if (item == "armor_stand" && mobSim_) {  // PlaceArmorStandDispenseBehavior: in front whatever is there, facing out
        Mob* stand = mobSim_->spawn("armor_stand", front[0] + 0.5, front[1], front[2] + 0.5, true);
        if (stand == nullptr) return 2;
        static constexpr float kYaw[6] = {270.0f, 90.0f, 270.0f, 270.0f, 0.0f, 180.0f};
        stand->yaw = stand->yawo = kYaw[facing];
        playWorldSound("entity.armor_stand.place", SoundSource::Blocks, 0.75f, 0.8f, &frontAt);
        useOne();
        return 1;
    }
    if (item == "powder_snow_bucket" || item == "sulfur_cube_bucket") {  // (the same, but no fluid: into an empty cell in front)
        const bool snow = item == "powder_snow_bucket";
        const auto block = registry_->find("powder_snow");
        if (!registry_->isAir(ahead) || (snow && !block)) return 0;  // (thrown out, as every bucket that cannot be emptied)
        if (snow) setBlock(front[0], front[1], front[2], *block);
        else if (!pourCube(slot, front[0] + 0.5, front[1], front[2] + 0.5)) return 2;
        playWorldSound(snow ? "item.bucket.empty_powder_snow" : "item.bucket.empty_sulfur_cube", SoundSource::Blocks, 1.0f, 1.0f, &frontAt);
        becomes("bucket");
        return 1;
    }
    if (item == "water_bucket" || item == "lava_bucket" || isMobBucket(item)) {  // DispensibleContainerItem.emptyContents: into an empty or replaceable cell in front
        const bool lava = item == "lava_bucket";
        if (!registry_->state(ahead).has(kStateAir) && !registry_->state(ahead).has(kStateReplaceable)) return 0;
        if (!lava && rules().waterEvaporates) return 0;  // (ultrawarm: the water would boil off)
        setBlock(front[0], front[1], front[2], registry_->with(lava ? commonBlocks().lava : commonBlocks().water, "level", "0"));
        releaseFromBucket(slot, front);
        playWorldSound(lava ? "item.bucket.empty_lava" : "item.bucket.empty", SoundSource::Blocks, 1.0f, 1.0f, &frontAt);
        becomes("bucket");
        return 1;
    }
    if (item == "potion" && session::potionOf(slot) == "water" && (aheadName == "dirt" || aheadName == "coarse_dirt" || aheadName == "rooted_dirt")) {  // (#convertable_to_mud)
        const auto mud = registry_->find("mud");
        if (!mud) return 0;
        setBlock(front[0], front[1], front[2], *mud);
        playWorldSound("item.bottle.empty", SoundSource::Blocks, 1.0f, 1.0f, &frontAt);
        becomes("glass_bottle");
        return 1;
    }
    if ((item == "brush" || item == "chest") && mobSim_) {  // (an armadillo in front gives a scute; a tamed donkey, mule or llama takes the chest)
        for (const Mob& m : mobSim_->mobs()) {
            if (m.dead() || m.growth < 0 || std::floor(m.x) != front[0] || std::floor(m.z) != front[2] || m.y > front[1] + 1.0 || m.y + static_cast<double>(m.height) < front[1]) continue;
            const std::string_view id = m.species->id;
            if (item == "brush") {
                if (id != "armadillo" || mobSim_->interact(m.id, "brush", false) != 12) continue;
                wearItem(slot, 16, false);
                return 1;
            }
            if (!m.horseTamed || m.chested || (id != "donkey" && id != "mule" && id != "llama" && id != "trader_llama")) continue;
            if (mobSim_->interact(m.id, "chest", false) != 1) continue;
            useOne();
            return 1;
        }
        return item == "brush" ? 2 : 0;
    }
    if (item == "bucket") {  // BucketPickup: a source in front is taken up
        if (aheadName == "powder_snow") {
            setBlock(front[0], front[1], front[2], Block::Air);
            playWorldSound("item.bucket.fill_powder_snow", SoundSource::Blocks, 1.0f, 1.0f, &frontAt);
            becomes("powder_snow_bucket");
            return 1;
        }
        if ((aheadName == "water" || aheadName == "lava") && registry_->get(ahead, "level") == "0") {
            setBlock(front[0], front[1], front[2], Block::Air);
            playWorldSound(aheadName == "lava" ? "item.bucket.fill_lava" : "item.bucket.fill", SoundSource::Blocks, 1.0f, 1.0f, &frontAt);
            becomes(aheadName == "lava" ? "lava_bucket" : "water_bucket");
            return 1;
        }
        // (SimpleWaterloggedBlock and BubbleColumnBlock.pickupBlock; a barrier gives its water to a creative player only)
        const bool column = aheadName == "bubble_column";
        if (column || (registry_->get(ahead, "waterlogged") == "true" && aheadName != "barrier")) {
            setBlock(front[0], front[1], front[2], column ? Block::Air : registry_->with(ahead, "waterlogged", "false"));
            playWorldSound("item.bucket.fill", SoundSource::Blocks, 1.0f, 1.0f, &frontAt);
            becomes("water_bucket");
            return 1;
        }
        return 0;  // (thrown out as an item)
    }
    if (item == "glowstone" && aheadName == "respawn_anchor") {  // (DispenseItemBehavior for glowstone: it charges; a full one keeps the block in)
        const int charges = std::atoi(std::string(registry_->get(ahead, "charges")).c_str());
        if (charges >= 4) return 2;
        setBlock(front[0], front[1], front[2], registry_->with(ahead, "charges", std::to_string(charges + 1)));
        playWorldSound("block.respawn_anchor.charge", SoundSource::Blocks, 1.0f, 1.0f, &frontAt);
        useOne();
        return 1;
    }
    if ((item == "glowstone" || item == "tnt" || (item == "carved_pumpkin" && !(registry_->isAir(ahead) && checkGolemBuilt(front[0], front[1], front[2], true)))) && feedCube()) return 1;
    if (item == "bone_meal") {
        if (!useBoneMeal(front[0], front[1], front[2]) && !growWaterPlants(front[0], front[1], front[2], 2)) return 2;
        useOne();
        return 1;
    }
    if (item == "tnt" && physics_) {  // a primed TNT in front
        physics_->primeTnt(front[0], front[1], front[2]);
        useOne();
        return 1;
    }
    if (item == "flint_and_steel" && physics_ && behaviours_) {
        bool lit = false;
        if (mobSim_) {  // (tryIgniteExplosiveEntities: a sulfur cube with an explosive block in it)
            for (const Mob& m : mobSim_->mobs()) {
                if (m.dead() || std::string_view(m.species->id) != "sulfur_cube" || m.body.isEmpty() || !m.box().intersects(cell)) continue;
                lit = mobSim_->interact(m.id, "flint_and_steel") == 3;
                break;
            }
        }
        if (lit) {
        } else if (behaviours_->isTnt(registry_->state(ahead).block)) {
            setBlock(front[0], front[1], front[2], Block::Air);
            physics_->primeTnt(front[0], front[1], front[2]);
            lit = true;
        } else if ((aheadName.find("campfire") != std::string::npos || aheadName.find("candle") != std::string::npos) && registry_->get(ahead, "lit") == "false" &&
                   registry_->get(ahead, "waterlogged") != "true") {
            setBlock(front[0], front[1], front[2], registry_->with(ahead, "lit", "true"));
            lit = true;
        } else if (registry_->state(ahead).has(kStateAir) && (physics_->canPlaceFireAt(front[0], front[1], front[2]) || fireLightsPortal(front[0], front[1], front[2]))) {
            setBlock(front[0], front[1], front[2], physics_->fireStateAt(front[0], front[1], front[2]));
            lit = true;
        }
        if (!lit) return 2;
        playWorldSound("item.flintandsteel.use", SoundSource::Blocks, 1.0f, randomFloat() * 0.4f + 0.8f, &frontAt);
        wearItem(slot, 1, false);
        return 1;
    }
    if (item == "honeycomb") {  // HoneycombItem's dispense behaviour: the copper in front waxed (LevelEvent 3003), else thrown out
        const auto waxed = waxedForm(ahead);
        if (!waxed) return 0;
        setBlock(front[0], front[1], front[2], *waxed);
        playWorldSound("item.honeycomb.wax_on", SoundSource::Blocks, 1.0f, 1.0f, &frontAt);
        useOne();
        return 1;
    }
    if (item.ends_with("_spawn_egg") && mobSim_) {  // (the egg's mob in front, facing out)
        const std::string id = item.substr(0, item.size() - 10);
        if (mobSpecies(id) == nullptr) return 0;
        if (mobSim_->spawn(id, front[0] + 0.5, front[1], front[2] + 0.5, true) == nullptr) return 2;
        useOne();
        playWorldSound("block.dispenser.dispense", SoundSource::Blocks, 1.0f, 1.0f, &where);
        return 1;
    }
    // EquipmentDispenseItemBehavior: a piece the player standing in front has an empty slot for goes on
    const EquipSlot wear = slot.type().equipSlot;
    const auto putOn = [&]() {
        const int to = wear == EquipSlot::Head ? Inventory::kHead : wear == EquipSlot::Chest ? Inventory::kChest : wear == EquipSlot::Legs ? Inventory::kLegs
                     : wear == EquipSlot::Feet ? Inventory::kFeet : wear == EquipSlot::OffHand ? Inventory::kOffhand : -1;
        // (a mob in front that can wear it first: a tamed horse its armour or saddle, a tamed llama a carpet, a pig a saddle, and the mobs that
        // wear armour (and armour stands) a piece for an empty slot)
        if (mobSim_) {
            static const char* const kWearers[] = {"zombie", "husk", "drowned", "frostbite", "zombie_villager", "skeleton", "stray", "bogged", "wither_skeleton", "piglin",
                                                   "piglin_brute", "zombified_piglin", "armor_stand", "vindicator", "pillager", "evoker", "illusioner"};
            for (Mob& m : mobSim_->mobs()) {
                if (m.dead() || !m.box().intersects(cell)) continue;
                const std::string sid = m.species->id;
                if (wear == EquipSlot::Body || wear == EquipSlot::Saddle) {
                    const bool takes = m.growth >= 0 && (m.horseTamed || (item == "saddle" && (sid == "pig" || sid == "strider")) || (sid == "happy_ghast" && item.ends_with("_harness")) ||
                                                         (m.tamed && ((sid == "wolf" && item == "wolf_armor") || (sid.ends_with("nautilus") && (item == "saddle" || item.ends_with("_nautilus_armor"))))));
                    if (!takes) continue;
                    if (mobSim_->interact(m.id, item) == 1) {
                        useOne();
                        return true;
                    }
                    continue;
                }
                const int piece = wear == EquipSlot::Head ? 0 : wear == EquipSlot::Chest ? 1 : wear == EquipSlot::Legs ? 2 : wear == EquipSlot::Feet ? 3 : -1;
                if (piece < 0 || std::none_of(std::begin(kWearers), std::end(kWearers), [&](const char* w) { return sid == w; })) continue;
                if (!m.armor[static_cast<std::size_t>(piece)].empty() || (!m.canPickUpLoot && sid != "armor_stand")) continue;  // (Mob.canDispenserEquipIntoSlot)
                setGear(m, static_cast<std::size_t>(piece), slot);
                m.keepsGear[static_cast<std::size_t>(piece)] = true;
                m.persistent = true;
                useOne();
                playWorldSound("item.armor.equip_generic", SoundSource::Hostile, 1.0f, 1.0f, &where);
                return true;
            }
        }
        if (to < 0 || info_.gameType == 3 || dead_) return false;
        if (!cell.intersects(player_.boundingBox()) || !inventory_.item(to).isEmpty()) return false;
        inventory_.item(to) = slot.copyWithCount(1);
        useOne();
        playWorldSound("item.armor.equip_generic", SoundSource::Players, 1.0f, 1.0f);
        return true;
    };
    const bool pumpkin = item == "carved_pumpkin", skull = item == "wither_skeleton_skull";
    if ((pumpkin || skull) && registry_->isAir(ahead) &&
        (pumpkin ? checkGolemBuilt(front[0], front[1], front[2], true) : checkWitherBuilt(front[0], front[1], front[2], true))) {  // (put down only where it completes a golem or the wither)
        if (const auto block = registry_->find(item)) {
            static const char* const kRot[6] = {"12", "4", "0", "0", "0", "8"};
            useOne();
            setBlock(front[0], front[1], front[2], pumpkin ? *block : registry_->with(*block, "rotation", kRot[facing]));
            pumpkin ? checkGolemBuilt(front[0], front[1], front[2]) : checkWitherBuilt(front[0], front[1], front[2]);
            return 1;
        }
    }
    if (wear != EquipSlot::None && wear != EquipSlot::MainHand && putOn()) return 1;
    if (pumpkin || skull) return 2;
    if (item.ends_with("shulker_box")) {  // ShulkerBoxDispenseBehavior: placed in front, facing out, with what it holds
        if (!registry_->state(ahead).has(kStateReplaceable)) return 2;
        const auto block = registry_->find(item);
        if (!block) return 0;
        static const char* const kDirs[6] = {"east", "west", "up", "down", "south", "north"};
        const Block placed = registry_->with(*block, "facing", kDirs[facing]);
        setBlock(front[0], front[1], front[2], placed);
        blockEntityPlaced(front, placed, slot);
        useOne();
        return 1;
    }
    if ((item.ends_with("_boat") || item.ends_with("_raft")) && mobSim_) {  // BoatDispenseItemBehavior: on the water in front (or on it a block down)
        double y = 0.0;
        if (registry_->state(ahead).has(kStateWater)) y = front[1] + 1.0;
        else if (registry_->isAir(ahead) && registry_->state(renderer_.level().block(front[0], front[1] - 1, front[2])).has(kStateWater)) y = front[1];
        else return 0;  // (thrown out)
        if (Mob* boat = mobSim_->spawn(item, front[0] + 0.5, y, front[2] + 0.5, true)) boat->yaw = static_cast<float>(facing == 0 ? 270 : facing == 1 ? 90 : facing == 4 ? 0 : 180);
        useOne();
        return 1;
    }
    if (item.ends_with("minecart") && mobSpecies(item) != nullptr && mobSim_) {  // MinecartDispenseItemBehavior: on a rail in front (or one a block down)
        int y = front[1];
        if (!rails::isRail(aheadName)) {
            if (!registry_->isAir(ahead) || !rails::isRail(registry_->type(renderer_.level().block(front[0], front[1] - 1, front[2])).name)) return 0;
            --y;
        }
        mobSim_->spawn(item, front[0] + 0.5, y + 0.0625, front[2] + 0.5, true);
        useOne();
        return 1;
    }
    if (item == "glass_bottle") {  // FillBottleDispenseBehavior: a full hive or any water in front fills it
        if (!fullHive && !registry_->state(ahead).has(kStateWater)) return 0;
        playWorldSound("item.bottle.fill", SoundSource::Blocks, 1.0f, 1.0f, &frontAt);
        if (fullHive) emptyHive(), becomes("honey_bottle");
        else becomesStack(makePotionStack("potion", "water"));
        return 1;
    }
    if (item == "shears" && fullHive) {  // (ShearDispenseBehavior.tryShearBeehive: three honeycomb)
        if (const auto comb = itemRegistry().find("honeycomb")) itemEntities_.spawn(ItemStack(*comb, 3), frontAt[0], front[1] + 1.0, frontAt[2], 0.0, 0.2, 0.0, 10, 0.0f);
        playWorldSound("block.beehive.shear", SoundSource::Blocks, 1.0f, 1.0f, &frontAt);
        emptyHive();
        wearItem(slot, 1, false);
        return 1;
    }
    if (item == "shears" && mobSim_) {  // ... then the first sheep, mooshroom, bogged, snow golem or filled sulfur cube in the cell in front
        for (const Mob& m : mobSim_->mobs()) {
            if (m.dead() || !m.box().intersects(cell)) continue;
            const std::string_view id = m.species->id;
            if (((id != "sulfur_cube" || m.body.isEmpty()) && id != "sheep" && id != "snow_golem" && id != "mooshroom" && id != "bogged") || m.sheared) continue;
            if (mobSim_->interact(m.id, "shears", false) > 0) {
                wearItem(slot, 1, false);
                return 1;
            }
        }
        return 2;
    }
    return feedCube() ? 1 : 0;  // (dispense_behavior/default.json)
}

}  // namespace falcon
