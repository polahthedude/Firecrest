#include "falcon/world/world_save.hpp"
#include "falcon/assets/snbt.hpp"
#include "falcon/util/replace_file.hpp"

#include "falcon/world/item_registry.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <map>
#include <system_error>

namespace falcon {

namespace {

NbtTag real(NbtTag::Type type, double value) {
    NbtTag t;
    t.type = type;
    t.real = value;
    return t;
}
NbtTag dbl(double v) { return real(NbtTag::Type::Double, v); }
NbtTag flt(double v) { return real(NbtTag::Type::Float, v); }
NbtTag integer(std::int64_t v) { return NbtTag::ofInteger(NbtTag::Type::Int, v); }

std::uint32_t pack(int x, int y, int z) {
    return static_cast<std::uint32_t>(x & 15) | (static_cast<std::uint32_t>(z & 15) << 4) | (static_cast<std::uint32_t>(y - kMinY) << 8);
}

bool readFile(const std::filesystem::path& file, std::vector<unsigned char>& bytes) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return false;
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// Block edits

void WorldEdits::set(int x, int y, int z, Block block) {
    if (y < kMinY || y >= kMaxY) return;
    std::lock_guard<std::mutex> lock(mutex_);
    chunks_[{chunkOf(x), chunkOf(z)}][pack(x, y, z)] = static_cast<std::uint16_t>(block);
    changed_ = true;
}

namespace {
std::uint16_t biomeCell(int qx, int qy, int qz) {
    return static_cast<std::uint16_t>(((qz & 3) * 4 + (qx & 3)) * BiomeGrid::kQuartsY + std::clamp(qy - BiomeGrid::kMinQuartY, 0, BiomeGrid::kQuartsY - 1));
}
}  // namespace

void WorldEdits::setBiome(int qx, int qy, int qz, std::uint8_t biome) {
    std::lock_guard<std::mutex> lock(mutex_);
    biomes_[{qx >> 2, qz >> 2}][biomeCell(qx, qy, qz)] = biome;
    changed_ = true;
}

int WorldEdits::biome(int qx, int qy, int qz) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (biomes_.empty()) return -1;
    const auto chunk = biomes_.find({qx >> 2, qz >> 2});
    if (chunk == biomes_.end()) return -1;
    const auto cell = chunk->second.find(biomeCell(qx, qy, qz));
    return cell != chunk->second.end() ? cell->second : -1;
}

void WorldEdits::applyBiomes(ChunkPos pos, Chunk& chunk) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = biomes_.find(pos);
    if (found == biomes_.end() || !chunk.biomes) return;
    auto grid = std::make_shared<BiomeGrid>(*chunk.biomes);
    for (const auto& [cell, biome] : found->second) grid->ids[cell] = biome;
    chunk.biomes = std::move(grid);
}

void WorldEdits::applyTo(ChunkPos pos, Chunk& chunk) const {
    applyBiomes(pos, chunk);
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = chunks_.find(pos);
    if (found == chunks_.end()) return;
    for (const auto& [key, state] : found->second) {
        const int x = static_cast<int>(key & 15), z = static_cast<int>((key >> 4) & 15), y = static_cast<int>(key >> 8);
        SectionPtr& section = chunk.sections[static_cast<std::size_t>(y >> 4)];
        section = sectionWithBlock(section, x, y & 15, z, static_cast<Block>(state));
    }
}

void WorldEdits::forEachNear(int x, int z, int reach, const std::function<void(int, int, int, Block)>& visit) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& [pos, cells] : chunks_) {
        if (std::abs(pos.x * 16 + 8 - x) > reach + 8 || std::abs(pos.z * 16 + 8 - z) > reach + 8) continue;
        for (const auto& [at, block] : cells) {
            const int bx = pos.x * 16 + static_cast<int>(at & 15u), bz = pos.z * 16 + static_cast<int>(at >> 4 & 15u);
            if (std::abs(bx - x) <= reach && std::abs(bz - z) <= reach) visit(bx, kMinY + static_cast<int>(at >> 8), bz, static_cast<Block>(block));
        }
    }
}

std::size_t WorldEdits::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t n = 0;
    for (const auto& [pos, blocks] : chunks_) n += blocks.size();
    return n;
}

std::size_t WorldEdits::chunkCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return chunks_.size();
}

void WorldEdits::forEachIn(ChunkPos pos, const std::function<void(int, int, int, Block)>& visit) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = chunks_.find(pos);
    if (it == chunks_.end()) return;
    for (const auto& [at, block] : it->second) visit(pos.x * 16 + static_cast<int>(at & 15u), kMinY + static_cast<int>(at >> 8), pos.z * 16 + static_cast<int>(at >> 4 & 15u), static_cast<Block>(block));
}

std::vector<ChunkPos> WorldEdits::chunksChanged() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<ChunkPos> out;
    for (const auto& c : chunks_) out.push_back(c.first);
    for (const auto& c : biomes_)
        if (!chunks_.contains(c.first)) out.push_back(c.first);
    return out;
}

bool WorldEdits::biomesChanged(ChunkPos pos) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return biomes_.contains(pos);
}

void WorldEdits::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    chunks_.clear(), biomes_.clear();
}

bool WorldEdits::changed() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return changed_;
}

NbtTag WorldEdits::toNbt(const BlockRegistry& registry) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::map<std::uint16_t, int> paletteIndex;  // state -> index, in the order first met (stable for one save)
    std::vector<NbtTag> palette;
    std::vector<NbtTag> chunkTags;
    // In a fixed order, so saving twice without changes writes the same bytes.
    std::vector<ChunkPos> order;
    for (const auto& [pos, blocks] : chunks_) order.push_back(pos);
    std::sort(order.begin(), order.end(), [](const ChunkPos& a, const ChunkPos& b) { return a.x != b.x ? a.x < b.x : a.z < b.z; });
    for (const ChunkPos& pos : order) {
        const auto& blocks = chunks_.at(pos);
        std::vector<std::pair<std::uint32_t, std::uint16_t>> sorted(blocks.begin(), blocks.end());
        std::sort(sorted.begin(), sorted.end());
        NbtTag data;
        data.type = NbtTag::Type::IntArray;
        data.numbers.reserve(sorted.size() * 2);
        for (const auto& [key, state] : sorted) {
            auto it = paletteIndex.find(state);
            if (it == paletteIndex.end()) {
                it = paletteIndex.emplace(state, static_cast<int>(palette.size())).first;
                palette.push_back(NbtTag::ofString(registry.describe(static_cast<Block>(state))));
            }
            data.numbers.push_back(static_cast<std::int64_t>(key));
            data.numbers.push_back(it->second);
        }
        NbtTag chunkTag = NbtTag::compound();
        chunkTag.put("x", integer(pos.x)).put("z", integer(pos.z)).put("blocks", std::move(data));
        chunkTags.push_back(std::move(chunkTag));
    }
    NbtTag out = NbtTag::compound();
    out.put("palette", NbtTag::ofList(std::move(palette)));
    out.put("chunks", NbtTag::ofList(std::move(chunkTags)));
    std::vector<NbtTag> biomeTags;
    for (const auto& [pos, cells] : std::map<std::pair<int, int>, std::map<std::uint16_t, std::uint8_t>>([this] {
             std::map<std::pair<int, int>, std::map<std::uint16_t, std::uint8_t>> all;
             for (const auto& [at, held] : biomes_) all[{at.x, at.z}] = held;
             return all;
         }())) {
        NbtTag data;
        data.type = NbtTag::Type::IntArray;
        for (const auto& [cell, biome] : cells) data.numbers.push_back(static_cast<std::int64_t>(cell) << 8 | biome);
        biomeTags.push_back(NbtTag::compound().put("x", integer(pos.first)).put("z", integer(pos.second)).put("cells", std::move(data)));
    }
    if (!biomeTags.empty()) {
        out.put("biomes", NbtTag::ofList(std::move(biomeTags)));
        std::vector<NbtTag> names;
        for (const std::string& name : biomeNames_) names.push_back(NbtTag::ofString(name));
        if (!names.empty()) out.put("biomeNames", NbtTag::ofList(std::move(names)));
    }
    changed_ = false;
    return out;
}

bool WorldEdits::fromNbt(const NbtTag& tag, const BlockRegistry& registry) {
    const NbtTag* palette = tag.get("palette");
    const NbtTag* chunks = tag.get("chunks");
    if (palette == nullptr || chunks == nullptr || palette->type != NbtTag::Type::List || chunks->type != NbtTag::Type::List) return false;
    std::vector<std::optional<std::uint16_t>> states;
    for (const NbtTag& name : palette->items) {
        const auto block = registry.parse(name.text);
        states.push_back(block ? std::optional<std::uint16_t>(static_cast<std::uint16_t>(*block)) : std::nullopt);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    chunks_.clear();
    for (const NbtTag& c : chunks->items) {
        const NbtTag* data = c.get("blocks");
        if (data == nullptr || data->type != NbtTag::Type::IntArray) continue;
        auto& blocks = chunks_[{static_cast<int>(c.getInt("x")), static_cast<int>(c.getInt("z"))}];
        for (std::size_t i = 0; i + 1 < data->numbers.size(); i += 2) {
            const auto index = static_cast<std::size_t>(data->numbers[i + 1]);
            if (index < states.size() && states[index]) blocks[static_cast<std::uint32_t>(data->numbers[i])] = *states[index];
        }
        if (blocks.empty()) chunks_.erase({static_cast<int>(c.getInt("x")), static_cast<int>(c.getInt("z"))});
    }
    biomes_.clear();
    if (const NbtTag* biomes = tag.get("biomes")) {
        // The save's numbers -> ours. A save without the names is 26.3's, which had every biome of 26.4.1 but the Ice Caves.
        std::vector<int> ours;
        const auto numberOf = [&](const std::string& name) {
            const auto it = std::find(biomeNames_.begin(), biomeNames_.end(), name);
            return it == biomeNames_.end() ? -1 : static_cast<int>(it - biomeNames_.begin());
        };
        if (const NbtTag* names = tag.get("biomeNames")) {
            for (const NbtTag& name : names->items) ours.push_back(numberOf(name.text));
        } else {
            for (std::size_t i = 0; i < biomeNames_.size(); ++i) {
                if (!biomeNames_[i].ends_with("ice_caves")) ours.push_back(static_cast<int>(i));
            }
        }
        for (const NbtTag& c : biomes->items) {
            const NbtTag* cells = c.get("cells");
            if (cells == nullptr) continue;
            auto& held = biomes_[{static_cast<int>(c.getInt("x")), static_cast<int>(c.getInt("z"))}];
            for (const std::int64_t n : cells->numbers) {
                const auto theirs = static_cast<std::size_t>(n & 255);
                const int biome = biomeNames_.empty() ? static_cast<int>(theirs) : theirs < ours.size() ? ours[theirs] : -1;
                if (biome >= 0 && (n >> 8) < 16 * BiomeGrid::kQuartsY) held[static_cast<std::uint16_t>(n >> 8)] = static_cast<std::uint8_t>(biome);
            }
        }
    }
    changed_ = false;
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Items

NbtTag stackToNbt(const ItemStack& stack) {
    NbtTag t = NbtTag::compound();
    t.put("id", NbtTag::ofString(stack.type().name)).put("count", integer(stack.count)).put("damage", integer(stack.damage));
    if (!stack.customName.empty()) t.put("name", NbtTag::ofString(stack.customName));
    if (!stack.components.empty()) t.put("components", NbtTag::ofString(stack.components));
    if (!stack.variantName.empty()) t.put("variant", NbtTag::ofString(stack.variantName));
    return t;
}

ItemStack stackFromNbt(const NbtTag& tag) {
    const auto item = itemRegistry().find(tag.getString("id"));
    if (!item || *item == Item::Air) return ItemStack();
    ItemStack stack(*item, static_cast<int>(tag.getInt("count", 1)));
    stack.damage = static_cast<int>(tag.getInt("damage", 0));
    stack.customName = tag.getString("name");
    stack.components = tag.getString("components");
    if (const NbtTag* c = tag.get("components"); c != nullptr && c->type == NbtTag::Type::Compound && !c->fields.empty()) stack.components = toSnbt(*c);  // (as the game writes them: /give, a server)
    stack.variantName = tag.getString("variant");
    stack.charged = stack.components.find("charged_projectiles") != std::string::npos;  // (a loaded crossbow)
    return stack;
}

// ---------------------------------------------------------------------------------------------------------------
// The file

std::string writeWorldSave(const std::filesystem::path& file, const WorldSave& save, WorldEdits& edits, const BlockRegistry& registry) {
    NbtTag root = NbtTag::compound();
    root.put("version", integer(WorldSave::kVersion));
    if (save.hasPlayer) {
        const SavedPlayer& p = save.player;
        NbtTag player = NbtTag::compound();
        player.put("x", dbl(p.x)).put("y", dbl(p.y)).put("z", dbl(p.z));
        player.put("yaw", flt(static_cast<double>(p.yaw))).put("pitch", flt(static_cast<double>(p.pitch)));
        player.put("flying", NbtTag::ofBool(p.flying));
        player.put("health", flt(static_cast<double>(p.health))).put("food", integer(p.food)).put("saturation", flt(static_cast<double>(p.saturation)));
        player.put("level", integer(p.level)).put("progress", flt(static_cast<double>(p.progress)));
        player.put("selected", integer(p.selectedSlot)).put("gameType", integer(p.gameType));
        if (!p.tags.empty()) {
            std::vector<NbtTag> tags;
            for (const std::string& tag : p.tags) tags.push_back(NbtTag::ofString(tag));
            player.put("Tags", NbtTag::ofList(std::move(tags)));
        }
        if (!p.recipes.empty()) {
            std::vector<NbtTag> recipes;
            for (const std::string& id : p.recipes) recipes.push_back(NbtTag::ofString(id));
            player.put("Recipes", NbtTag::ofList(std::move(recipes)));
        }
        if (p.recipeBook != 0) player.put("RecipeBook", integer(p.recipeBook));
        std::vector<NbtTag> slots;
        for (const auto& [slot, stack] : p.inventory) {
            NbtTag s = stackToNbt(stack);
            s.put("slot", integer(slot));
            slots.push_back(std::move(s));
        }
        player.put("inventory", NbtTag::ofList(std::move(slots)));
        root.put("player", std::move(player));
    }
    std::vector<NbtTag> items;
    for (const ItemEntity& e : save.items) {
        NbtTag t = e.marker ? NbtTag::compound() : stackToNbt(e.stack);
        if (e.marker) t.put("marker", *e.marker).put("markerId", integer(e.id)).put("yaw", flt(static_cast<double>(e.yaw))).put("pitch", flt(static_cast<double>(e.pitch)));
        if (!e.tags.empty()) {
            std::vector<NbtTag> tags;
            for (const std::string& tag : e.tags) tags.push_back(NbtTag::ofString(tag));
            t.put("tags", NbtTag::ofList(std::move(tags)));
        }
        t.put("x", dbl(e.x)).put("y", dbl(e.y)).put("z", dbl(e.z)).put("vx", dbl(e.vx)).put("vy", dbl(e.vy)).put("vz", dbl(e.vz));
        t.put("age", integer(e.age)).put("pickupDelay", integer(e.pickupDelay)).put("bob", flt(static_cast<double>(e.bobOffset)));
        items.push_back(std::move(t));
    }
    root.put("items", NbtTag::ofList(std::move(items)));
    {
        std::vector<NbtTag> ender;
        for (const auto& [slot, stack] : save.enderChest) {
            NbtTag s = stackToNbt(stack);
            s.put("slot", integer(slot));
            ender.push_back(std::move(s));
        }
        root.put("enderChest", NbtTag::ofList(std::move(ender)));
    }
    {
        NbtTag rules = NbtTag::compound();
        for (const auto& [name, value] : save.gameRules) rules.put(name, NbtTag::ofString(value));
        root.put("gameRules", std::move(rules));
        root.put("difficulty", integer(save.difficulty));
        NbtTag stats = NbtTag::compound();
        for (const auto& [name, value] : save.stats) stats.put(name, NbtTag::ofInteger(NbtTag::Type::Long, value));
        root.put("stats", std::move(stats));
        NbtTag done = NbtTag::compound();
        for (const std::string& id : save.advancements) done.put(id, integer(1));
        root.put("advancements", std::move(done));
            root.put("dayTime", NbtTag::ofInteger(NbtTag::Type::Long, save.dayTime));
        root.put("dimension", integer(save.dimension));
        root.put("dragonState", integer(save.dragonState));
    root.put("seenCredits", integer(save.seenCredits ? 1 : 0));
        root.put("dragonGateways", integer(save.dragonGateways));
        root.put("dragonPillars", integer(save.dragonPillars));
        NbtTag exits;
        exits.type = NbtTag::Type::IntArray;
        for (const auto& g : save.gatewayExits) exits.numbers.append(g.begin(), g.end());
        if (!exits.numbers.empty()) root.put("gatewayExits", std::move(exits));
        root.put("gameTime", NbtTag::ofInteger(NbtTag::Type::Long, save.gameTime));
    }
    root.put("edits", edits.toNbt(registry));

    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    const std::filesystem::path temp = file.parent_path() / (file.filename().string() + ".tmp");
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return "cannot write " + temp.string();
        // (written from where they are: a copy of the mobs and chests was as much again, at every save)
        std::vector<std::pair<std::string_view, const NbtTag*>> more;
        const auto also = [&](std::string_view name, const NbtTag& tag, NbtTag::Type type) {
            if (tag.type == type) more.emplace_back(name, &tag);
        };
        also("containers", save.containers, NbtTag::Type::List);
        also("maps", save.maps, NbtTag::Type::Compound);
        also("frames", save.frames, NbtTag::Type::List);
        also("paintings", save.paintings, NbtTag::Type::List);
        also("weather", save.weather, NbtTag::Type::Compound);
        also("border", save.border, NbtTag::Type::Compound);
        also("raid", save.raid, NbtTag::Type::Compound);
        also("inhabited", save.inhabited, NbtTag::Type::IntArray);
        also("taken", save.taken, NbtTag::Type::IntArray);
        also("takenMobs", save.takenMobs, NbtTag::Type::IntArray);
        also("storage", save.storage, NbtTag::Type::Compound);
        also("effects", save.effects, NbtTag::Type::List);
        also("mobs", save.mobs, NbtTag::Type::Compound);
        writeNbtGzip(out, root, more);
        out.flush();
        if (!out) return "cannot write " + temp.string();
    }
    // The previous save becomes the spare, then the new one takes its place: a whole one is on the card at every moment, and readWorldSave takes
    // the spare when that is the only one. (Moved, not copied: fs::copy_file leaves an empty file on the 3DS, 2026-12-28.)
    const std::filesystem::path spare = file.parent_path() / (file.filename().string() + "_old");
    const bool had = std::filesystem::exists(file, ec);
    if (had) replaceFile(file, spare, ec);
    replaceFile(temp, file, ec);
    if (ec) {
        std::error_code ignored;
        if (had && !std::filesystem::exists(file, ignored)) replaceFile(spare, file, ignored);
        return "cannot replace " + file.string() + ": " + ec.message();
    }
    return {};
}

bool readWorldSave(const std::filesystem::path& file, WorldSave& save, WorldEdits& edits, const BlockRegistry& registry, std::string& error) {
    error.clear();
    const auto tryFile = [&](const std::filesystem::path& path, bool& existed) -> bool {
        std::vector<unsigned char> bytes;
        existed = readFile(path, bytes);
        if (!existed) return false;
        auto root = parseNbt(bytes);
        std::vector<unsigned char>().swap(bytes);
        const auto own = [&](const NbtTag* tag) { return std::move(*const_cast<NbtTag*>(tag)); };  // (out of `root`, which is ours and ends here)
        if (!root || root->type != NbtTag::Type::Compound) return false;
        if (root->getInt("version", 0) > WorldSave::kVersion) return false;  // made by a newer Falcon
        WorldSave loaded;
        if (const NbtTag* p = root->get("player"); p != nullptr && p->type == NbtTag::Type::Compound) {
            loaded.hasPlayer = true;
            SavedPlayer& s = loaded.player;
            s.x = p->getDouble("x");
            s.y = p->getDouble("y");
            s.z = p->getDouble("z");
            s.yaw = static_cast<float>(p->getDouble("yaw"));
            s.pitch = static_cast<float>(p->getDouble("pitch"));
            s.flying = p->getBool("flying");
            s.health = static_cast<float>(p->getDouble("health", 20.0));
            s.food = static_cast<int>(p->getInt("food", 20));
            s.saturation = static_cast<float>(p->getDouble("saturation", 5.0));
            s.level = static_cast<int>(p->getInt("level", 0));
            s.progress = static_cast<float>(p->getDouble("progress", 0.0));
            s.selectedSlot = static_cast<int>(p->getInt("selected", 0));
            s.gameType = static_cast<int>(p->getInt("gameType", -1));
            if (const NbtTag* tags = p->get("Tags")) {
                for (const NbtTag& tag : tags->items) s.tags.push_back(tag.text);
            }
            if (const NbtTag* recipes = p->get("Recipes")) {
                for (const NbtTag& id : recipes->items) s.recipes.push_back(id.text);
            }
            s.recipeBook = static_cast<int>(p->getInt("RecipeBook", p->getBool("FilteringCraftable") ? 16 : 0));  // (FilteringCraftable: before the four books)
            if (const NbtTag* inv = p->get("inventory"); inv != nullptr) {
                for (const NbtTag& slot : inv->items) {
                    ItemStack stack = stackFromNbt(slot);
                    if (!stack.isEmpty()) s.inventory.emplace_back(static_cast<int>(slot.getInt("slot", 0)), std::move(stack));
                }
            }
        }
        if (const NbtTag* rules = root->get("gameRules"); rules != nullptr && rules->type == NbtTag::Type::Compound) {
            for (const auto& [name, value] : rules->fields) loaded.gameRules[name] = value.text;
        }
        loaded.difficulty = static_cast<int>(root->getInt("difficulty", -1));
        if (const NbtTag* stats = root->get("stats"); stats != nullptr && stats->type == NbtTag::Type::Compound) {
            for (const auto& [name, value] : stats->fields) loaded.stats[name] = value.integer;
        }
        if (const NbtTag* done = root->get("advancements"); done != nullptr && done->type == NbtTag::Type::Compound) {
            for (const auto& field : done->fields) loaded.advancements.push_back(field.first);
        }
        loaded.dayTime = root->getInt("dayTime", -1);
        loaded.dimension = static_cast<int>(root->getInt("dimension", 0));
        loaded.dragonState = static_cast<int>(root->getInt("dragonState", 0));
        loaded.seenCredits = root->getInt("seenCredits", 0) != 0;
        loaded.dragonGateways = static_cast<int>(root->getInt("dragonGateways", 0));
        loaded.dragonPillars = static_cast<int>(root->getInt("dragonPillars", 0));
        if (const NbtTag* exits = root->get("gatewayExits"); exits != nullptr && exits->type == NbtTag::Type::IntArray) {
            for (std::size_t i = 0; i + 6 <= exits->numbers.size(); i += 6) {
                std::array<int, 6> g{};
                for (std::size_t k = 0; k < 6; ++k) g[k] = static_cast<int>(exits->numbers[i + k]);
                loaded.gatewayExits.push_back(g);
            }
        }
        if (const NbtTag* mobs = root->get("mobs"); mobs != nullptr) loaded.mobs = own(mobs);
        loaded.gameTime = root->getInt("gameTime", 0);
        if (const NbtTag* items = root->get("items"); items != nullptr) {
            for (const NbtTag& t : items->items) {
                ItemEntity e;
                if (const NbtTag* marker = t.get("marker")) {
                    e.marker = std::make_shared<NbtTag>(*marker), e.id = static_cast<int>(t.getInt("markerId"));
                    e.yaw = static_cast<float>(t.getDouble("yaw")), e.pitch = static_cast<float>(t.getDouble("pitch"));
                } else {
                    e.stack = stackFromNbt(t);
                }
                if (e.gone()) continue;
                if (const NbtTag* tags = t.get("tags")) {
                    for (const NbtTag& tag : tags->items) e.tags.push_back(tag.text);
                }
                e.x = e.xo = t.getDouble("x");
                e.y = e.yo = t.getDouble("y");
                e.z = e.zo = t.getDouble("z");
                e.vx = t.getDouble("vx");
                e.vy = t.getDouble("vy");
                e.vz = t.getDouble("vz");
                e.age = static_cast<int>(t.getInt("age", 0));
                e.pickupDelay = static_cast<int>(t.getInt("pickupDelay", 0));
                e.bobOffset = static_cast<float>(t.getDouble("bob"));
                loaded.items.push_back(std::move(e));
            }
        }
        if (const NbtTag* c = root->get("containers"); c != nullptr && c->type == NbtTag::Type::List) loaded.containers = own(c);
        if (const NbtTag* m = root->get("maps"); m != nullptr && m->type == NbtTag::Type::Compound) loaded.maps = own(m);
        if (const NbtTag* f = root->get("frames"); f != nullptr && f->type == NbtTag::Type::List) loaded.frames = own(f);
        if (const NbtTag* f = root->get("paintings"); f != nullptr && f->type == NbtTag::Type::List) loaded.paintings = own(f);
        if (const NbtTag* w = root->get("weather"); w != nullptr && w->type == NbtTag::Type::Compound) loaded.weather = own(w);
        if (const NbtTag* w = root->get("border"); w != nullptr && w->type == NbtTag::Type::Compound) loaded.border = own(w);
        if (const NbtTag* r = root->get("raid"); r != nullptr && r->type == NbtTag::Type::Compound) loaded.raid = own(r);
        if (const NbtTag* r = root->get("inhabited"); r != nullptr && r->type == NbtTag::Type::IntArray) loaded.inhabited = own(r);
        if (const NbtTag* r = root->get("taken"); r != nullptr && r->type == NbtTag::Type::IntArray) loaded.taken = own(r);
        if (const NbtTag* r = root->get("takenMobs"); r != nullptr && r->type == NbtTag::Type::IntArray) loaded.takenMobs = own(r);
        if (const NbtTag* st = root->get("storage"); st != nullptr && st->type == NbtTag::Type::Compound) loaded.storage = own(st);
        if (const NbtTag* w = root->get("effects"); w != nullptr && w->type == NbtTag::Type::List) loaded.effects = own(w);
        if (const NbtTag* ender = root->get("enderChest"); ender != nullptr) {
            for (const NbtTag& slot : ender->items) {
                ItemStack stack = stackFromNbt(slot);
                if (!stack.isEmpty()) loaded.enderChest.emplace_back(static_cast<int>(slot.getInt("slot", 0)), std::move(stack));
            }
        }
        if (const NbtTag* e = root->get("edits"); e != nullptr) {
            if (!edits.fromNbt(*e, registry)) return false;
        }
        save = std::move(loaded);
        return true;
    };
    bool existed = false, spareExisted = false;
    if (tryFile(file, existed)) return true;
    if (tryFile(file.parent_path() / (file.filename().string() + "_old"), spareExisted)) return true;  // (also what a crash between the two renames leaves)
    if (!existed && !spareExisted) return false;  // no save yet
    error = "the save " + file.string() + " is damaged";
    return false;
}

}  // namespace falcon
