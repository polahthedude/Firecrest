#include "falcon/world/block_containers.hpp"

#include "falcon/assets/snbt.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/item_stack.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/world_save.hpp"

#include <algorithm>
#include <cmath>
#include <optional>

namespace falcon {

namespace {

bool endsWith(std::string_view s, std::string_view suffix) { return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0; }

NbtTag integer(std::int64_t v) { return NbtTag::ofInteger(NbtTag::Type::Int, v); }

}  // namespace

StorageKind storageKindOf(std::string_view name) {
    if (name == "chest" || name == "trapped_chest" || endsWith(name, "copper_chest")) return StorageKind::Chest;
    if (name == "ender_chest") return StorageKind::EnderChest;
    if (name == "barrel") return StorageKind::Barrel;
    if (endsWith(name, "shulker_box")) return StorageKind::Shulker;
    if (name == "hopper") return StorageKind::Hopper;
    if (name == "dispenser" || name == "dropper" || name == "crafter") return StorageKind::Dispenser;  // (a crafter's grid: nine slots too)
    if (name == "furnace") return StorageKind::Furnace;
    if (name == "blast_furnace") return StorageKind::BlastFurnace;
    if (name == "smoker") return StorageKind::Smoker;
    if (name == "brewing_stand") return StorageKind::BrewingStand;
    return StorageKind::None;
}

StorageKind blockEntityKindOf(std::string_view name) {
    if (const StorageKind k = storageKindOf(name); k != StorageKind::None) return k;
    if (name.ends_with("_sign")) return StorageKind::Sign;
    if (name.ends_with("_banner")) return StorageKind::Banner;
    if (name == "spawner") return StorageKind::Spawner;
    if (name == "campfire" || name == "soul_campfire") return StorageKind::Campfire;
    if (name == "player_head" || name == "player_wall_head") return StorageKind::Skull;
    if (name == "vault") return StorageKind::Vault;
    if (name.ends_with("command_block")) return StorageKind::Command;
    if (name == "structure_block") return StorageKind::Structure;
    if (name == "jigsaw") return StorageKind::Jigsaw;
    return name == "decorated_pot" ? StorageKind::Pot : StorageKind::None;
}

int storageSlotCount(StorageKind kind) {
    switch (kind) {
        case StorageKind::Chest:
        case StorageKind::EnderChest:
        case StorageKind::Barrel:
        case StorageKind::Shulker: return 27;
        case StorageKind::Hopper: return 5;
        case StorageKind::Dispenser: return 9;
        case StorageKind::Furnace:
        case StorageKind::BlastFurnace:
        case StorageKind::Smoker: return 3;
        case StorageKind::BrewingStand: return 5;
        case StorageKind::Jukebox: return 1;
        case StorageKind::Bookshelf: return 6;  // (a chiseled bookshelf: a book in each of its six slots)
        case StorageKind::Lectern: return 1;  // (LecternBlockEntity: one book)
        case StorageKind::Campfire: return 4;  // (storageKindOf leaves campfires out: hoppers do not reach them)
        case StorageKind::Shelf: return 3;  // (ShelfBlockEntity: three items, one to a slot)
        case StorageKind::Pot: return 1;  // (DecoratedPotBlockEntity: one stack, beside its sherds)  // (its disc; storageKindOf leaves jukeboxes out: hoppers do not reach it)
        case StorageKind::None:
        case StorageKind::Sign:
        case StorageKind::Banner:
        case StorageKind::Brushable:
        case StorageKind::Beacon:
        case StorageKind::Conduit:
        case StorageKind::Spawner:
        case StorageKind::PotentSulfur:
        case StorageKind::Statue:
        case StorageKind::Skull:
        case StorageKind::Vault:
        case StorageKind::Command:
        case StorageKind::Structure:
        case StorageKind::Jigsaw: break;
    }
    return 0;
}

int chiseledBookshelfSlot(double u, double y) {
    // Horizon's hit_slot for 3 columns and 2 rows: the column is the third of the front it is in, the row the half it is in.
    const int column = std::clamp(static_cast<int>(std::floor(u * 3.0)), 0, 2);
    const int row = std::clamp(static_cast<int>(std::floor((1.0 - y) * 2.0)), 0, 1);
    return column + row * 3;
}

int nextPlaylistDisc(Container& items, int from) {
    const int n = items.size();
    from = std::clamp(from, -1, n);
    for (int i = 1; i <= n; ++i) {
        const int slot = (from + i) % n;
        if (!items.item(slot).isEmpty() && items.item(slot).type().name.rfind("music_disc_", 0) == 0) return slot;
    }
    return -1;
}

int chiseledBookshelfSignal(int lastSlot) { return std::clamp(lastSlot + 1, 0, 6); }

int shelfSignal(Container& items) {
    int mask = 0;
    for (int i = 0; i < 3 && i < items.size(); ++i) {
        if (!items.item(i).isEmpty()) mask |= 1 << i;
    }
    return mask;
}

int shelfSlot(double u) { return std::clamp(static_cast<int>(std::floor(u * 3.0)), 0, 2); }

// ShelfRenderer: the item's local (x, z) is ((slot - 1) * 0.3125, -0.25), turned by -toYRot of the facing (south 0, west 90, north 180, east 270).
std::array<double, 2> shelfItemOffset(int facing, int slot) {
    const double lx = (slot - 1) * 0.3125, lz = -0.25;
    switch (facing) {
        case 0: return {-lx, -lz};  // north: turned 180
        case 1: return {lz, -lx};   // east: turned 270
        case 3: return {-lz, lx};   // west: turned 90
        default: return {lx, lz};   // south: not turned
    }
}

bool isShelfBlock(std::string_view blockName) { return endsWith(blockName, "_shelf"); }

std::string_view geyserState(std::string_view current, bool waterAbove, std::string_view below, bool belowFlowing) {
    if (!waterAbove) return "dry";
    if (!belowFlowing && below == "lava") return "continuous";
    if (!belowFlowing && below == "magma_block") return current == "erupting" ? "erupting" : "dormant";
    return "wet";
}

int geyserSource(const std::function<bool(int)>& waterSource, const std::function<bool(int)>& passable) {
    for (int dy = 1; dy <= 5; ++dy) {  // (four blocks of water at most)
        if (!waterSource(dy) || !passable(dy)) return passable(dy) ? dy : 0;
    }
    return 0;
}

int conduitFrameCount(const std::function<bool(int, int, int)>& water, const std::function<bool(int, int, int)>& frame) {
    for (int dx = -1; dx <= 1; ++dx) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dz = -1; dz <= 1; ++dz) {
                if (!water(dx, dy, dz)) return 0;
            }
        }
    }
    int frames = 0;
    for (int dx = -2; dx <= 2; ++dx) {
        for (int dy = -2; dy <= 2; ++dy) {
            for (int dz = -2; dz <= 2; ++dz) {
                const int ax = std::abs(dx), ay = std::abs(dy), az = std::abs(dz);
                const bool ring = (ax > 1 || ay > 1 || az > 1) && ((dx == 0 && (ay == 2 || az == 2)) || (dy == 0 && (ax == 2 || az == 2)) || (dz == 0 && (ax == 2 || ay == 2)));
                if (ring && frame(dx, dy, dz)) ++frames;
            }
        }
    }
    return frames;
}

std::vector<std::string> lecternPages(const ItemStack& book) {
    std::string content = componentValue(book.components, "written_book_content");
    if (content.empty()) content = componentValue(book.components, "writable_book_content");
    const std::optional<NbtTag> parsed = parseSnbt(content);
    std::vector<std::string> out;
    const NbtTag* pages = parsed ? parsed->get("pages") : nullptr;
    if (pages == nullptr) return out;
    for (const NbtTag& page : pages->items) {
        // ponytail: formatting and click events of a component page are dropped: only its text is kept.
        if (page.type == NbtTag::Type::String) out.push_back(page.text);
        else if (page.type == NbtTag::Type::Compound) out.push_back(page.getString("raw", page.getString("text")));
        else out.emplace_back();
    }
    return out;
}

int lecternTurn(const ItemStack& book, int page, int delta) {
    const int last = std::max(0, static_cast<int>(lecternPages(book).size()) - 1);
    return std::clamp(page + delta, 0, last);
}

std::string bookSignTitle(std::string_view typed) {
    const std::vector<char32_t> cps = decodeUtf8(typed);
    const std::size_t kept = std::min<std::size_t>(cps.size(), 15);
    return javaTrim(encodeUtf8(std::u32string(cps.begin(), cps.begin() + static_cast<std::ptrdiff_t>(kept))));
}

int lecternSignal(const ItemStack& book, int page) {
    const int count = std::max(1, static_cast<int>(lecternPages(book).size()));
    const int at = std::clamp(page, 0, count - 1);
    const double f = count > 1 ? static_cast<double>(at) / (count - 1) : 1.0;
    return static_cast<int>(std::floor(f * 14.0)) + 1;
}

CookingKind cookingKindOf(StorageKind kind) {
    return kind == StorageKind::BlastFurnace ? CookingKind::Blasting : kind == StorageKind::Smoker ? CookingKind::Smoking : CookingKind::Smelting;
}

// ---------------------------------------------------------------------------------------------------------------

bool crafterTakes(BlockStorage& crafter, int slot, const ItemStack& stack) {
    if (slot < 0 || slot >= crafter.items.size() || (crafter.disabledSlots >> slot & 1) != 0) return false;
    const ItemStack& there = crafter.items.item(slot);
    if (there.isEmpty()) return true;
    if (there.count >= there.maxStackSize()) return false;
    for (int i = slot + 1; i < crafter.items.size(); ++i) {
        if ((crafter.disabledSlots >> i & 1) != 0) continue;
        const ItemStack& other = crafter.items.item(i);
        if (other.isEmpty() || (other.count < there.count && other.item == stack.item && other.components == stack.components)) return false;
    }
    return true;
}

int crafterSignal(BlockStorage& crafter) {
    int signal = 0;
    for (int i = 0; i < crafter.items.size(); ++i) {
        if (!crafter.items.item(i).isEmpty() || (crafter.disabledSlots >> i & 1) != 0) ++signal;
    }
    return signal;
}

BlockStorage& BlockStorages::ensure(const Pos& pos, StorageKind kind) {
    auto it = storages_.find(pos);
    if (it == storages_.end() || it->second->kind != kind) it = storages_.insert_or_assign(pos, std::make_unique<BlockStorage>(kind)).first;
    return *it->second;
}

BlockStorage* BlockStorages::find(const Pos& pos) {
    const auto it = storages_.find(pos);
    return it == storages_.end() ? nullptr : it->second.get();
}

std::unique_ptr<BlockStorage> BlockStorages::take(const Pos& pos) {
    const auto it = storages_.find(pos);
    if (it == storages_.end()) return nullptr;
    auto out = std::move(it->second);
    storages_.erase(it);
    return out;
}

std::string containerComponent(SimpleContainer& items) {
    std::vector<NbtTag> list;
    for (int i = 0; i < items.size(); ++i) {
        if (items.item(i).isEmpty()) continue;
        NbtTag entry = NbtTag::compound();
        entry.put("slot", integer(i)).put("item", stackToNbt(items.item(i)));
        list.push_back(std::move(entry));
    }
    return list.empty() ? std::string() : toSnbt(NbtTag::ofList(std::move(list)));
}

std::vector<std::pair<int, ItemStack>> containerContents(const ItemStack& stack) {
    std::vector<std::pair<int, ItemStack>> out;
    if (stack.components.find("container") == std::string::npos) return out;
    const auto parsed = parseSnbt(componentValue(stack.components, "container"));
    if (!parsed) return out;
    for (const NbtTag& entry : parsed->items) {
        const NbtTag* item = entry.get("item");
        ItemStack s = item != nullptr ? stackFromNbt(*item) : ItemStack();
        if (!s.isEmpty()) out.emplace_back(static_cast<int>(entry.getInt("slot", 0)), std::move(s));
    }
    return out;
}

NbtTag BlockStorages::oneToNbt(const Pos& pos, BlockStorage& of) {
    BlockStorage* const storage = &of;
    std::vector<NbtTag> slots;
    for (int i = 0; i < storage->items.size(); ++i) {
        const ItemStack& stack = storage->items.item(i);
        if (stack.isEmpty()) continue;
        NbtTag s = stackToNbt(stack);
        s.put("slot", integer(i));
        slots.push_back(std::move(s));
    }
    const bool blockData = storage->kind == StorageKind::Sign || storage->kind == StorageKind::Banner || storage->kind == StorageKind::Pot || storage->kind == StorageKind::Brushable ||
                           storage->kind == StorageKind::Jukebox || storage->kind == StorageKind::Beacon || storage->kind == StorageKind::Lectern ||
                           storage->kind == StorageKind::Spawner || storage->kind == StorageKind::Bookshelf;  // (its last_interacted_slot, for the comparator)
    // (an empty one is kept too: a structure's chest the player emptied would be filled again the next time the world is opened)
    NbtTag t = NbtTag::compound();
    t.put("x", integer(pos[0])).put("y", integer(pos[1])).put("z", integer(pos[2])).put("kind", integer(static_cast<int>(storage->kind)));
    t.put("items", NbtTag::ofList(std::move(slots)));
    if (storage->disabledSlots != 0) t.put("disabled", integer(storage->disabledSlots));
    if (blockData || !storage->data.fields.empty()) t.put("data", storage->data);  // (a renamed chest's CustomName)
    if (storage->kind == StorageKind::Campfire) {
        for (int i = 0; i < 4; ++i) t.put("cook" + std::to_string(i), integer(storage->timer[static_cast<std::size_t>(i)])).put("cookTotal" + std::to_string(i), integer(storage->timerTotal[static_cast<std::size_t>(i)]));
    }
    if (isFurnaceKind(storage->kind)) {
        const FurnaceState& f = storage->furnace;
        t.put("lit", integer(f.litTimeRemaining)).put("litTotal", integer(f.litTotalTime)).put("cook", integer(f.cookingProgress)).put("cookTotal", integer(f.cookingTotalTime));
        NbtTag used = NbtTag::compound();
        for (const auto& [id, count] : f.recipesUsed) used.put(id, integer(count));
        t.put("used", std::move(used));
    }
    if (storage->kind == StorageKind::BrewingStand) {
        const BrewingState& b = storage->brewing;
        t.put("fuel", integer(b.fuel)).put("brew", integer(b.brewTime)).put("brewWith", NbtTag::ofString(b.brewTime > 0 ? itemRegistry().item(b.ingredient).name : std::string()));
    }
    if (storage->was != 0) t.put("was", NbtTag::ofInteger(NbtTag::Type::Long, storage->was));
    return t;
}

NbtTag BlockStorages::toNbt() const {
    std::vector<NbtTag> list;
    for (const auto& [pos, storage] : storages_) list.push_back(oneToNbt(pos, *storage));
    return NbtTag::ofList(std::move(list));
}

namespace {
void addTo(std::uint64_t& h, std::uint64_t v) { h = (h ^ v) * 0x100000001B3ull, h ^= h >> 29; }
void addTo(std::uint64_t& h, const std::string& s) {
    for (const char c : s) addTo(h, static_cast<std::uint64_t>(static_cast<unsigned char>(c)));
    addTo(h, s.size());
}
void addTo(std::uint64_t& h, const NbtTag& t) {
    addTo(h, static_cast<std::uint64_t>(t.isInteger() ? t.integer : std::llround(t.real * 4096.0)));
    addTo(h, t.text);
    for (const NbtTag& i : t.items) addTo(h, i);
    for (const auto& [k, v] : t.fields) addTo(h, k), addTo(h, v);
    for (const std::int64_t n : t.numbers) addTo(h, static_cast<std::uint64_t>(n));
}
}  // namespace

std::int64_t storageSum(const NbtTag& storage) {
    std::uint64_t h = 0xCBF29CE484222325ull;
    for (const auto& [k, v] : storage.fields)
        if (k != "was") addTo(h, k), addTo(h, v);
    return h != 0 ? static_cast<std::int64_t>(h) : 1;
}

void BlockStorages::markAsWas(const Pos& pos) {
    if (BlockStorage* s = find(pos)) s->was = storageSum(oneToNbt(pos, *s));
}

void BlockStorages::fromNbt(const NbtTag& list) {
    storages_.clear();
    if (list.type != NbtTag::Type::List) return;
    for (const NbtTag& t : list.items) {
        const int kindNumber = static_cast<int>(t.getInt("kind", 0));
        if (kindNumber <= 0 || kindNumber > static_cast<int>(StorageKind::Jigsaw)) continue;
        const auto kind = static_cast<StorageKind>(kindNumber);
        const Pos pos = {static_cast<int>(t.getInt("x")), static_cast<int>(t.getInt("y")), static_cast<int>(t.getInt("z"))};
        BlockStorage& storage = ensure(pos, kind);
        storage.disabledSlots = static_cast<std::uint16_t>(t.getInt("disabled")), storage.was = t.getInt("was");
        if (const NbtTag* slots = t.get("items"); slots != nullptr) {
            for (const NbtTag& s : slots->items) {
                ItemStack stack = stackFromNbt(s);
                const int slot = static_cast<int>(s.getInt("slot", -1));
                if (!stack.isEmpty() && slot >= 0 && slot < storage.items.size()) storage.items.item(slot) = std::move(stack);
            }
        }
        if (kind == StorageKind::Campfire) {
            for (int i = 0; i < 4; ++i) {
                storage.timer[static_cast<std::size_t>(i)] = static_cast<int>(t.getInt("cook" + std::to_string(i)));
                storage.timerTotal[static_cast<std::size_t>(i)] = static_cast<int>(t.getInt("cookTotal" + std::to_string(i)));
            }
        }
        if (isFurnaceKind(kind)) {
            FurnaceState& f = storage.furnace;
            f.litTimeRemaining = static_cast<int>(t.getInt("lit"));
            f.litTotalTime = static_cast<int>(t.getInt("litTotal"));
            f.cookingProgress = static_cast<int>(t.getInt("cook"));
            f.cookingTotalTime = static_cast<int>(t.getInt("cookTotal"));
            if (const NbtTag* used = t.get("used"); used != nullptr) {
                for (const auto& [id, count] : used->fields) f.recipesUsed[id] = static_cast<int>(count.integer);
            }
        }
        if (const NbtTag* data = t.get("data"); data != nullptr && data->type == NbtTag::Type::Compound) storage.data = *data;
        if (kind == StorageKind::BrewingStand) {
            BrewingState& b = storage.brewing;
            b.fuel = static_cast<int>(t.getInt("fuel"));
            b.brewTime = static_cast<int>(t.getInt("brew"));
            b.ingredient = itemRegistry().find(t.getString("brewWith")).value_or(Item::Air);
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Furnaces

int fuelBurnTicks(const ItemStack& stack, StorageKind kind) {
    if (stack.isEmpty()) return 0;
    const int ticks = stack.type().fuelBurnTicks;
    return kind == StorageKind::Furnace ? ticks : ticks / 2;
}

bool furnaceTakesFuel(const ItemStack& there, const ItemStack& fuel) {
    return fuelBurnTicks(fuel, StorageKind::Furnace) > 0 || (!fuel.isEmpty() && fuel.type().name == "bucket" && (there.isEmpty() || there.type().name != "bucket"));
}

namespace {

// AbstractFurnaceBlockEntity.canBurn: there is something to cook and the output has room for what it makes.
bool canBurn(const CookingRecipe* recipe, SimpleContainer& items) {
    if (recipe == nullptr || items.item(0).isEmpty() || recipe->result.isEmpty()) return false;
    const ItemStack& out = items.item(2);
    if (out.isEmpty()) return true;
    if (!isSameItemSameComponents(out, recipe->result)) return false;
    return out.count + recipe->result.count <= out.maxStackSize();
}

// AbstractFurnaceBlockEntity.burn: one of the input becomes the result.
void burn(const CookingRecipe& recipe, SimpleContainer& items) {
    ItemStack& input = items.item(0);
    ItemStack& out = items.item(2);
    if (out.isEmpty()) {
        out = recipe.result;
    } else {
        out.grow(recipe.result.count);
    }
    input.shrink(1);
    if (input.isEmpty()) input = ItemStack();
}

}  // namespace

FurnaceTickResult tickFurnace(BlockStorage& storage, const RecipeManager* recipes) {
    FurnaceState& f = storage.furnace;
    SimpleContainer& items = storage.items;
    FurnaceTickResult result;
    const bool wasLit = f.litTimeRemaining > 0;
    // Another kind of thing in the input slot starts the cooking over (AbstractFurnaceBlockEntity.setItem).
    const int inputNow = items.item(0).isEmpty() ? 0 : static_cast<int>(itemId(items.item(0).item));
    if (f.lastInput != -1 && f.lastInput != inputNow && f.cookingProgress != 0) f.cookingProgress = 0;
    f.lastInput = inputNow;

    if (f.litTimeRemaining > 0) --f.litTimeRemaining;
    const ItemStack& fuel = items.item(1);
    const bool hasInput = !items.item(0).isEmpty();
    const bool hasFuel = !fuel.isEmpty();
    const CookingRecipe* recipe = hasInput && recipes != nullptr ? recipes->findCooking(cookingKindOf(storage.kind), items.item(0)) : nullptr;
    const int step = storage.kind == StorageKind::Furnace ? 1 : 2;  // the speed multiplier of a "fast cooking" block
    if (f.litTimeRemaining > 0 || (hasFuel && hasInput)) {
        if (recipe != nullptr) f.cookingTotalTime = recipe->cookingTime;
        if (f.litTimeRemaining <= 0 && canBurn(recipe, items)) {  // light the next piece of fuel
            const int duration = fuelBurnTicks(fuel, storage.kind);
            f.litTimeRemaining = duration;
            f.litTotalTime = duration;
            if (duration > 0) {
                ItemStack& stack = items.item(1);
                const std::string& remainder = stack.type().useRemainder;
                if (!remainder.empty() && stack.count == 1) {  // a lava bucket leaves its bucket
                    const auto item = itemRegistry().find(remainder);
                    stack = item ? ItemStack(*item, 1) : ItemStack();
                } else {
                    stack.shrink(1);
                    if (stack.isEmpty()) stack = ItemStack();
                }
            }
        }
        if (f.litTimeRemaining > 0 && canBurn(recipe, items)) {
            f.cookingProgress += step;
            if (f.cookingProgress >= f.cookingTotalTime) {
                f.cookingProgress = 0;
                f.cookingTotalTime = recipe->cookingTime;
                burn(*recipe, items);
                ++f.recipesUsed[recipe->id];
            }
        } else {
            f.cookingProgress = 0;
        }
    } else if (f.cookingProgress > 0) {  // the fire is out: the progress runs back at twice the speed
        f.cookingProgress = std::clamp(f.cookingProgress - 2, 0, std::max(f.cookingTotalTime, 0));
    }
    const bool lit = f.litTimeRemaining > 0;
    result.lit = lit;
    result.litChanged = lit != wasLit;
    return result;
}

int collectFurnaceExperience(FurnaceState& state, const RecipeManager* recipes, float random) {
    int points = 0;
    for (const auto& [id, count] : state.recipesUsed) {
        float xp = 0.0f;
        if (recipes != nullptr) {
            for (const CookingRecipe& r : recipes->cooking()) {
                if (r.id == id) {
                    xp = r.experience;
                    break;
                }
            }
        }
        const float total = static_cast<float>(count) * xp;
        int whole = static_cast<int>(std::floor(total));
        const float fraction = total - static_cast<float>(whole);
        if (fraction != 0.0f && random < fraction) ++whole;
        points += whole;
    }
    state.recipesUsed.clear();
    return points;
}

std::string pottedBlockName(std::string_view item) {
    if (item == "azalea") return "potted_azalea_bush";
    if (item == "flowering_azalea") return "potted_flowering_azalea_bush";
    return "potted_" + std::string(item);
}

std::string pottedPlantItem(std::string_view potted) {
    if (!potted.starts_with("potted_")) return "";
    if (potted == "potted_azalea_bush") return "azalea";
    if (potted == "potted_flowering_azalea_bush") return "flowering_azalea";
    return std::string(potted.substr(7));
}

std::string_view cauldronAction(std::string_view block, std::string_view item) {
    const bool empty = block == "cauldron", water = block == "water_cauldron";
    const bool lava = block == "lava_cauldron", snow = block == "powder_snow_cauldron";
    if ((empty || water || lava || snow) && (item == "water_bucket" || item == "lava_bucket" || item == "powder_snow_bucket")) return "fill";
    if ((water || lava || snow) && item == "bucket") return "empty";
    if (water && item == "glass_bottle") return "take";
    if ((empty || water) && item == "potion") return "put";
    if (water && (item.ends_with("_banner") || item.ends_with("_shulker_box") || item == "leather_helmet" || item == "leather_chestplate" || item == "leather_leggings" || item == "leather_boots" ||
                  item == "leather_horse_armor" || item == "wolf_armor"))
        return "wash";
    return "";
}

std::string spawnerMob(const NbtTag& data) {
    const NbtTag* spawn = data.get("SpawnData");
    const NbtTag* entity = spawn != nullptr ? spawn->get("entity") : nullptr;
    std::string id = entity != nullptr ? entity->getString("id") : spawn != nullptr ? spawn->getString("id") : std::string();  // (before 1.18: SpawnData itself)
    if (id.rfind("minecraft:", 0) == 0) id.erase(0, 10);
    return id;
}

SpawnerRules spawnerRules(const NbtTag& data) {
    SpawnerRules r;
    r.minDelay = static_cast<int>(data.getInt("MinSpawnDelay", r.minDelay));
    r.maxDelay = static_cast<int>(data.getInt("MaxSpawnDelay", r.maxDelay));
    r.count = static_cast<int>(data.getInt("SpawnCount", r.count));
    r.maxNearby = static_cast<int>(data.getInt("MaxNearbyEntities", r.maxNearby));
    r.playerRange = static_cast<int>(data.getInt("RequiredPlayerRange", r.playerRange));
    r.range = static_cast<int>(data.getInt("SpawnRange", r.range));
    return r;
}

void nextSpawnerMob(NbtTag& data, float roll) {
    const NbtTag* list = data.get("SpawnPotentials");
    if (list == nullptr || list->items.empty()) return;
    std::int64_t total = 0;
    for (const NbtTag& e : list->items) total += std::max<std::int64_t>(0, e.getInt("weight", 1));
    auto at = static_cast<std::int64_t>(static_cast<double>(roll) * static_cast<double>(total));
    for (const NbtTag& e : list->items) {
        if ((at -= std::max<std::int64_t>(0, e.getInt("weight", 1))) >= 0) continue;
        if (const NbtTag* next = e.get("data"); next != nullptr) {
            NbtTag copy = *next;  // (put may move the list it stands in)
            data.put("SpawnData", std::move(copy));
        }
        return;
    }
}

std::optional<bool> spawnerLightAllows(const NbtTag& data, int sky, int block) {
    const NbtTag* spawn = data.get("SpawnData");
    const NbtTag* rules = spawn != nullptr ? spawn->get("custom_spawn_rules") : nullptr;
    if (rules == nullptr) return std::nullopt;
    const auto within = [&](const char* key, int light) {  // an InclusiveRange: a number, [from, to] or {min_inclusive, max_inclusive}
        const NbtTag* r = rules->get(key);
        if (r == nullptr) return true;
        if (r->isInteger()) return light == r->integer;
        const NbtNumbers& n = r->numbers;
        if (n.size() == 2) return light >= n[0] && light <= n[1];
        if (r->items.size() == 2) return light >= r->items[0].integer && light <= r->items[1].integer;
        return light >= r->getInt("min_inclusive", 0) && light <= r->getInt("max_inclusive", 15);
    };
    return within("block_light_limit", block) && within("sky_light_limit", sky);
}

void setSpawnerMob(NbtTag& data, const std::string& id) {
    NbtTag entity = NbtTag::compound(), spawn = NbtTag::compound();
    entity.put("id", NbtTag::ofString("minecraft:" + id));
    spawn.put("entity", std::move(entity));
    data.put("SpawnData", std::move(spawn));
}

}  // namespace falcon
