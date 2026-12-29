#include "falcon/world/game_entities.hpp"

#include "falcon/assets/snbt.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/game_world.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/mob.hpp"

#include <cstdlib>
#include <chrono>
#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <optional>
#include <unordered_set>

namespace falcon {
using Type = NbtTag::Type;

// The words of a text component. (ponytail: a translated one gives its key, a scoreboard's or selector's nothing.)
std::string wordsOf(const NbtTag& t) {
    if (t.type == Type::String) return t.text;
    std::string out = t.getString("text", t.getString("translate"));
    if (const NbtTag* more = t.get("extra"))
        for (const NbtTag& e : more->items) out += wordsOf(e);
    for (const NbtTag& e : t.items) out += wordsOf(e);
    return out;
}

namespace {

std::string plain(const std::string& id) { return id.rfind("minecraft:", 0) == 0 ? id.substr(10) : id; }
std::string full(const std::string& id) { return id.find(':') == std::string::npos ? "minecraft:" + id : id; }
NbtTag num(Type type, std::int64_t v) { return NbtTag::ofInteger(type, v); }
NbtTag i32(std::int64_t v) { return num(Type::Int, v); }
NbtTag str(std::string s) { return NbtTag::ofString(std::move(s)); }
NbtTag real(Type type, double v) {
    NbtTag t;
    t.type = type, t.real = v;
    return t;
}
NbtTag ints(std::initializer_list<std::int64_t> v) {
    NbtTag t;
    t.type = Type::IntArray, t.numbers = v;
    return t;
}
NbtTag doubles(double x, double y, double z) { return NbtTag::ofList({real(Type::Double, x), real(Type::Double, y), real(Type::Double, z)}); }
double number(const NbtTag& t) { return t.isInteger() ? static_cast<double>(t.integer) : t.real; }

// A field out of a compound: what is left at the end is what Firecrest does not keep.
std::optional<NbtTag> take(NbtTag& t, std::string_view key) {
    for (auto it = t.fields.begin(); it != t.fields.end(); ++it) {
        if (it->first != key) continue;
        NbtTag out = std::move(it->second);
        t.fields.erase(it);
        return out;
    }
    return std::nullopt;
}
void drop(NbtTag& t, std::initializer_list<const char*> keys) {
    for (const char* k : keys) (void)take(t, k);
}
void dropIf(NbtTag& t, const char* key, std::int64_t usual) {
    if (const NbtTag* v = t.get(key); v != nullptr && v->isNumber() && number(*v) == static_cast<double>(usual)) (void)take(t, key);
}
std::optional<std::array<int, 3>> cellOf(const NbtTag* t) {
    if (t == nullptr || t->numbers.size() != 3) return std::nullopt;
    return std::array<int, 3>{static_cast<int>(t->numbers[0]), static_cast<int>(t->numbers[1]), static_cast<int>(t->numbers[2])};
}
NbtTag cell(const std::array<int, 3>& c) { return ints({c[0], c[1], c[2]}); }
std::array<double, 3> placeOf(const NbtTag& e) {
    const NbtTag* p = e.get("Pos");
    if (p == nullptr || p->items.size() != 3) return {};
    return {number(p->items[0]), number(p->items[1]), number(p->items[2])};
}
ChunkPos chunkAt(double x, double z) { return {static_cast<int>(std::floor(x)) >> 4, static_cast<int>(std::floor(z)) >> 4}; }


// ---- names of ours and theirs

std::string speciesOf(const NbtTag& e) {
    const std::string id = e.getString("id");
    if (id.find(':') != std::string::npos && id.rfind("minecraft:", 0) != 0) return id;
    const std::string kind = plain(id);
    return kind == "cushion" ? plain(e.getString("color", "white")) + "_cushion" : kind;
}
bool cushion(std::string_view species) { return species.ends_with("_cushion"); }

// A mob whose youth is a flag, not an age.
bool flaggedBaby(std::string_view k) { return k == "zombie" || k == "husk" || k == "drowned" || k == "zombie_villager" || k == "zombified_piglin" || k == "piglin" || k == "zoglin"; }
bool horseKind(std::string_view k) {
    return k == "horse" || k == "donkey" || k == "mule" || k == "llama" || k == "trader_llama" || k == "skeleton_horse" || k == "zombie_horse" || k == "camel" || k == "camel_husk";
}
// How the game names a kind's looks; `ids`: it writes a number.
struct Looks {
    const char *species, *key;
    std::vector<const char*> ids;
};
const Looks* looksOf(std::string_view species) {
    static const Looks kAll[] = {{"pig", "variant", {}}, {"cow", "variant", {}}, {"chicken", "variant", {}}, {"wolf", "variant", {}}, {"cat", "variant", {}}, {"frog", "variant", {}},
                                 {"mooshroom", "Type", {}}, {"fox", "Type", {}}, {"panda", "MainGene", {}}, {"tropical_fish", "Variant", {}},
                                 {"parrot", "Variant", {"red_blue", "blue", "green", "yellow_blue", "gray"}}, {"axolotl", "Variant", {"lucy", "wild", "gold", "cyan", "blue"}}};
    for (const Looks& l : kAll)
        if (species == l.species) return &l;
    return nullptr;
}
constexpr const char* kWeathered[] = {"unaffected", "exposed", "weathered", "oxidized"};
constexpr const char* kGear[] = {"head", "chest", "legs", "feet", "mainhand", "offhand"};  // Mob::armor, mainHand, offHand
constexpr const char* kGossip[] = {"major_negative", "minor_negative", "minor_positive", "major_positive", "trading"};  // GossipKind
constexpr const char* kFood[] = {"bread", "carrot", "potato", "beetroot"};                                                 // Mob::food
constexpr const char* kFarm[] = {"wheat_seeds", "beetroot_seeds", "wheat", "bone_meal", "torchflower_seeds", "pitcher_pod"};  // Mob::farmItems
constexpr const char* kSites[][2] = {{"home", "minecraft:home"}, {"jobSite", "minecraft:job_site"}, {"meetingPoint", "minecraft:meeting_point"}};

// ---- UUIDs: Firecrest's mobs have 64 bits. Ours are written so that they are told again; the game's are kept whole in the origin.

constexpr std::int32_t kOurs = static_cast<std::int32_t>(0x80000000u);
NbtTag uuidOf(std::uint64_t id) {
    return ints({static_cast<std::int32_t>(id >> 32), static_cast<std::int32_t>(id & 0xFFFFFFFF), kOurs, static_cast<std::int32_t>(id & 0xFFFF)});
}
bool isOurs(const NbtTag& t) { return t.numbers.size() == 4 && static_cast<std::int32_t>(t.numbers[2]) == kOurs && t.numbers[3] == (t.numbers[1] & 0xFFFF); }
std::uint64_t shortId(const NbtTag& t) {
    if (t.numbers.size() != 4) return 0;
    const auto n = [&](std::size_t i) { return static_cast<std::uint64_t>(static_cast<std::uint32_t>(t.numbers[i])); };
    if (isOurs(t)) return n(0) << 32 | n(1);
    const std::uint64_t mixed = ((n(0) << 32 | n(1)) ^ (n(2) << 32 | n(3)) * 0x9E3779B97F4A7C15ull) & 0x7FFFFFFFFFFFFFFFull;
    return mixed != 0 ? mixed : 1;
}
bool isPlayer(const NbtTag& t, const GameEntityContext& c) {
    return t.numbers.size() == 4 && c.player != std::array<std::int32_t, 4>{} && std::equal(c.player.begin(), c.player.end(), t.numbers.begin(), [](std::int32_t a, std::int64_t b) { return a == static_cast<std::int32_t>(b); });
}
NbtTag playerTag(const GameEntityContext& c) { return ints({c.player[0], c.player[1], c.player[2], c.player[3]}); }

// ---- the origin: packed, as a mob keeps it (a tree of tags takes twenty times the memory)

NbtTag packedOrigin(const NbtTag& left) {
    const std::vector<unsigned char> bytes = serializeNbt(left);
    NbtTag t;
    t.type = Type::ByteArray;
    for (const unsigned char b : bytes) t.numbers.push_back(static_cast<signed char>(b));
    return t;
}
NbtTag originOf(const NbtTag& ours) {
    const NbtTag* t = ours.get("origin");
    if (t == nullptr || t->numbers.empty()) return NbtTag::compound();
    std::vector<unsigned char> bytes;
    for (const std::int64_t b : t->numbers) bytes.push_back(static_cast<unsigned char>(b));
    auto root = parseNbt(bytes);
    return root ? std::move(*root) : NbtTag::compound();
}

const NbtTag* attribute(const NbtTag* list, const std::string& id) {
    for (std::size_t i = 0; list != nullptr && i < list->items.size(); ++i)
        if (full(list->items[i].getString("id")) == id) return &list->items[i];
    return nullptr;
}
void setAttribute(NbtTag& e, const std::string& id, double base) {
    NbtTag list = take(e, "attributes").value_or(NbtTag::ofList({}));
    for (NbtTag& a : list.items)
        if (full(a.getString("id")) == id) return a.put("base", real(Type::Double, base)), (void)e.put("attributes", std::move(list));
    list.items.push_back(NbtTag::compound().put("id", str(id)).put("base", real(Type::Double, base)));
    e.put("attributes", std::move(list));
}

NbtTag ourSlots(const NbtTag* list) {
    std::vector<NbtTag> out;
    for (const auto& [slot, stack] : slotsFromGame(list)) {
        NbtTag t = stackToNbt(stack);
        out.push_back(std::move(t.put("Slot", i32(slot))));
    }
    return NbtTag::ofList(std::move(out));
}
NbtTag gameSlots(const NbtTag* list) {
    std::vector<NbtTag> out;
    for (std::size_t i = 0; list != nullptr && i < list->items.size(); ++i) {
        const ItemStack stack = stackFromNbt(list->items[i]);
        if (stack.isEmpty()) continue;
        NbtTag t = gameItem(stack);
        out.push_back(std::move(t.put("Slot", num(Type::Byte, list->items[i].getInt("Slot")))));
    }
    return NbtTag::ofList(std::move(out));
}

// ---- one mob, in

NbtTag mobFromGame(NbtTag e, const GameEntityContext& c) {
    const std::string k = speciesOf(e);
    const MobSpecies& species = *mobSpecies(k);
    const std::array<double, 3> at = placeOf(e);
    NbtTag m = NbtTag::compound();
    m.put("id", str(k)).put("x", real(Type::Double, at[0])).put("y", real(Type::Double, at[1])).put("z", real(Type::Double, at[2]));
    if (const NbtTag* r = e.get("Rotation"); r != nullptr && !r->items.empty()) m.put("yaw", real(Type::Float, number(r->items[0])));
    const auto number32 = [&](const char* theirs, const char* ours, std::int64_t usual = 0) {
        if (const auto v = take(e, theirs); v && v->isNumber() && static_cast<std::int64_t>(number(*v)) != usual) m.put(ours, i32(static_cast<std::int64_t>(number(*v))));
    };
    const auto flag = [&](const char* theirs, const char* ours) {
        if (const auto v = take(e, theirs); v && v->isNumber() && number(*v) != 0.0) m.put(ours, NbtTag::ofBool(true));
    };
    if (const auto v = take(e, "Health")) m.put("health", real(Type::Float, number(*v)));
    if (const NbtTag* uuid = e.get("UUID")) {
        m.put("uuid", num(Type::Long, static_cast<std::int64_t>(shortId(*uuid))));
        if (isOurs(*uuid)) (void)take(e, "UUID");
    }
    if (const NbtTag* name = e.get("CustomName")) {
        m.put("name", str(wordsOf(*name))).put("nameVisible", NbtTag::ofBool(e.getBool("CustomNameVisible")));
        if (name->type == Type::String) (void)take(e, "CustomName");
        (void)take(e, "CustomNameVisible");
    }
    flag("NoAI", "noAi");
    if (auto v = take(e, "Tags")) m.put("Tags", std::move(*v));
    // What despawns in the game despawns here, and an animal never does there: ours stay as long as they are "persistent" (or tame, named ...).
    m.put("persistent", NbtTag::ofBool(take(e, "PersistenceRequired").value_or(NbtTag::ofBool(false)).integer != 0 || species.kind == MobKind::Passive || (species.traits & kMobThings) != 0));
    if (const auto v = take(e, "Fire"); v && number(*v) > 0) m.put("burn", i32(static_cast<std::int64_t>(number(*v))));
    number32("PortalCooldown", "PortalCooldown");
    if (auto fx = take(e, "active_effects")) {
        for (NbtTag& one : fx->items) one.put("id", str(plain(one.getString("id"))));
        m.put("active_effects", std::move(*fx));
    }
    flag("CanPickUpLoot", "canPickUpLoot");

    if (flaggedBaby(k)) {
        if (const auto baby = take(e, "IsBaby"); baby && baby->integer != 0) m.put("growth", i32(-2000000000));
    } else {
        number32("Age", "growth");
    }
    flag("AgeLocked", "AgeLocked");

    if (const NbtTag* worn = e.get("equipment")) {
        std::vector<NbtTag> gear, parts, wear;
        std::string offHand;
        for (int i = 0; i < 6; ++i) {
            const NbtTag* item = worn->get(kGear[i]);
            ItemStack stack = item != nullptr ? stackFromGame(*item) : ItemStack();
            if (k == "copper_golem" && i == 4 && !stack.isEmpty()) m.put("carried", stackToNbt(stack)), stack = ItemStack();
            const std::string name = stack.isEmpty() ? std::string() : stack.type().name;
            if (i < 5) gear.push_back(str(name));
            else offHand = name;
            parts.push_back(str(stack.isEmpty() ? std::string() : stack.components)), wear.push_back(i32(stack.isEmpty() ? 0 : stack.damage));
        }
        m.put("gear", NbtTag::ofList(std::move(gear))).put("gearComponents", NbtTag::ofList(std::move(parts))).put("gearWear", NbtTag::ofList(std::move(wear)));
        if (!offHand.empty()) m.put("offHand", str(offHand));
        if (const NbtTag* body = worn->get("body"))
            if (const ItemStack stack = stackFromGame(*body); !stack.isEmpty()) m.put("body", stackToNbt(stack));
        if (const NbtTag* saddle = worn->get("saddle")) m.put(k == "copper_golem" ? "poppy" : "saddled", NbtTag::ofBool(!plain(saddle->getString("id")).empty()));
        int kept = 0;
        if (const NbtTag* chances = e.get("drop_chances"))
            for (int i = 0; i < 6; ++i) kept |= chances->getDouble(kGear[i]) >= 1.0 ? (i < 5 ? 1 << i : 64) : 0;
        if (kept != 0) m.put("keepsGear", i32(kept));
    } else {
        m.put("gear", NbtTag::ofList({str(""), str(""), str(""), str(""), str("")}));
    }

    // Tame: the player's own, or another player's (who is not here: it is the player's as far as Firecrest knows, and its owner stays in the origin).
    if (e.get("Owner") != nullptr) m.put("tamed", NbtTag::ofBool(true)).put("sitting", NbtTag::ofBool(e.getBool("Sitting")));
    if (const NbtTag* owner = e.get("Owner"); owner != nullptr && isPlayer(*owner, c)) (void)take(e, "Owner");
    (void)take(e, "Sitting");
    if (const auto held = take(e, "leash")) {
        if (const auto knot = cellOf(&*held)) m.put("leash", i32(2)).put("knotX", i32((*knot)[0])).put("knotY", i32((*knot)[1])).put("knotZ", i32((*knot)[2]));
        else if (const NbtTag* by = held->get("UUID")) {
            if (isPlayer(*by, c)) m.put("leash", i32(1));
            else m.put("leash", i32(3)).put("holder", num(Type::Long, static_cast<std::int64_t>(shortId(*by))));  // (its place in the list once all are there)
        }
    }

    const NbtTag* attributes = e.get("attributes");
    if (const NbtTag* a = attribute(attributes, "minecraft:max_health")) m.put("maxHealth", real(Type::Float, a->getDouble("base")));
    else if (horseKind(k)) m.put("maxHealth", real(Type::Float, std::max(1.0, e.getDouble("Health", m.getDouble("health", 15.0)))));  // (one made by command has no strength of its own: Mobs would roll it)
    if (horseKind(k)) {
        flag("Tame", "horseTamed"), number32("Temper", "temper"), flag("ChestedHorse", "ChestedHorse");
        m.put("Variant", i32(e.getInt("Variant"))).put("Strength", i32(e.getInt("Strength")));
        drop(e, {"Variant", "Strength"});
        const NbtTag *speed = attribute(attributes, "minecraft:movement_speed"), *jump = attribute(attributes, "minecraft:jump_strength");
        if (speed != nullptr && k != "camel" && k != "camel_husk") m.put("rideSpeed", real(Type::Float, speed->getDouble("base"))).put("rideJump", real(Type::Float, jump != nullptr ? jump->getDouble("base") : 0.42));
        if (e.getInt("LastPoseTick") < 0) m.put("camelSits", NbtTag::ofBool(true));
        flag("SkeletonTrap", "trap"), number32("SkeletonTrapTime", "trapTime");
    }
    if (const auto items = take(e, "Items")) m.put("Items", ourSlots(&*items));
    if (const Looks* looks = looksOf(k)) {
        if (const auto v = take(e, looks->key)) {
            std::string name = v->type == Type::String ? plain(v->text) : std::to_string(static_cast<std::int64_t>(number(*v)));
            if (!looks->ids.empty() && v->isNumber()) name = looks->ids[static_cast<std::size_t>(std::clamp<std::int64_t>(static_cast<std::int64_t>(number(*v)), 0, static_cast<std::int64_t>(looks->ids.size()) - 1))];
            m.put("variant", str(name));
        }
    }
    if (auto v = take(e, "sound_variant")) m.put("sound_variant", std::move(*v));
    if (auto v = take(e, "HiddenGene")) m.put("hiddenGene", str(plain(v->text)));
    if (k == "wolf" || k == "cat") number32("CollarColor", "collar", 14);
    if (k == "sheep") number32("Color", "Color"), flag("Sheared", "sheared");
    if (k == "bogged") flag("sheared", "sheared");
    if (k == "snow_golem") {
        if (const auto v = take(e, "Pumpkin"); v && v->integer == 0) m.put("sheared", NbtTag::ofBool(true));
    }
    if (k == "goat") {
        const int horns = (take(e, "HasLeftHorn").value_or(NbtTag::ofBool(true)).integer != 0 ? 1 : 0) | (take(e, "HasRightHorn").value_or(NbtTag::ofBool(true)).integer != 0 ? 2 : 0);
        if (horns != 3) m.put("horns", i32(horns));
        flag("IsScreamingGoat", "screaming");
    }
    if (k == "turtle") {
        flag("has_egg", "hasEgg");
        if (auto v = take(e, "home_pos")) m.put("homePos", std::move(*v));
    }
    if (k == "bee") {
        for (const char* key : {"hive_pos", "flower_pos", "HasNectar", "HasStung"})
            if (auto v = take(e, key)) m.put(key, std::move(*v));
    }
    if (k == "creeper") flag("powered", "powered"), flag("ignited", "ignited");
    if (k == "shulker") number32("AttachFace", "AttachFace");
    if (k == "phantom") number32("size", "phantomSize");
    if (k == "slime" || k == "magma_cube" || k == "sulfur_cube") {
        if (const auto v = take(e, "Size")) m.put("size", i32(v->integer + 1));
    }
    if (k == "enderman") {
        if (const auto v = take(e, "carriedBlockState"))
            if (const auto item = itemRegistry().find(plain(v->type == Type::String ? v->text : v->getString("id", v->getString("Name"))))) m.put("carried", stackToNbt(ItemStack(*item, 1)));
    }
    if (k == "copper_golem") {
        if (const auto v = take(e, "weather_state"))
            for (int i = 1; i < 4; ++i)
                if (plain(v->text) == kWeathered[i]) m.put("weather", i32(i));
        if (const auto v = take(e, "next_weather_age"); v && v->integer != -1) m.put("weatherTicks", i32(v->integer == -2 ? -2 : std::max<long long>(1, v->integer - c.gameTime))).put("weatherSeen", num(Type::Long, c.gameTime));
    }
    if (k == "armor_stand") flag("ShowArms", "ShowArms");
    flag("PatrolLeader", "captain");
    if (const auto to = cellOf(e.get("patrol_target"))) m.put("patrolX", i32((*to)[0])).put("patrolZ", i32((*to)[2])), (void)take(e, "patrol_target");
    drop(e, {"Patrolling", "RaidId", "Wave", "CanJoinRaid"});  // (a raid is not carried over: its raiders are raiders without one)
    number32("DespawnDelay", "despawnDelay");
    if (flaggedBaby(k)) flag("CanBreakDoors", "canBreakDoors");
    if ((species.traits & kMobCart) != 0) {
        if (k == "tnt_minecart") number32("fuse", "fuse", -1);
        if (const auto fuel = take(e, "Fuel"); fuel && number(*fuel) > 0)
            m.put("fuel", i32(static_cast<std::int64_t>(number(*fuel)))).put("pushX", real(Type::Double, e.getDouble("PushX"))).put("pushZ", real(Type::Double, e.getDouble("PushZ")));
        drop(e, {"PushX", "PushZ"});
        if (const auto on = take(e, "Enabled"); on && on->integer == 0) m.put("hopperLocked", NbtTag::ofBool(true));
    }

    if (const auto v = take(e, "Offers")) {
        std::vector<NbtTag> offers;
        if (const NbtTag* recipes = v->get("Recipes")) {
            for (const NbtTag& r : recipes->items) {
                NbtTag o = NbtTag::compound();
                for (const char* side : {"buy", "buyB", "sell"}) {
                    const ItemStack stack = r.get(side) != nullptr ? stackFromGame(*r.get(side)) : ItemStack();
                    o.put(side, stack.isEmpty() ? NbtTag::compound() : stackToNbt(stack));
                }
                for (const char* key : {"uses", "maxUses", "xp", "demand"}) o.put(key, i32(r.getInt(key, std::string_view(key) == "maxUses" ? 4 : 0)));
                offers.push_back(std::move(o.put("priceMultiplier", real(Type::Float, r.getDouble("priceMultiplier")))));
            }
        }
        m.put("offers", NbtTag::ofList(std::move(offers)));
    }
    if (const auto v = take(e, "VillagerData")) {
        const std::string job = plain(v->getString("profession"));
        m.put("profession", str(job == "none" ? "" : job)).put("variant", str(plain(v->getString("type", "plains")))).put("level", i32(v->getInt("level", 1)));
    }
    if (k == "villager" || k == "zombie_villager") {
        number32("Xp", "xp");
        std::array<std::int64_t, 5> gossip{};
        if (NbtTag list = take(e, "Gossips").value_or(NbtTag::ofList({})); !list.items.empty()) {
            std::erase_if(list.items, [&](const NbtTag& g) {
                const NbtTag* target = g.get("Target");
                if (target == nullptr || !isPlayer(*target, c)) return false;
                for (std::size_t i = 0; i < 5; ++i)
                    if (plain(g.getString("Type")) == kGossip[i]) gossip[i] = g.getInt("Value");
                return true;
            });
            if (!list.items.empty()) e.put("Gossips", std::move(list));
        }
        m.put("gossip", ints({gossip[0], gossip[1], gossip[2], gossip[3], gossip[4]}));
        std::array<std::int64_t, 11> food{};
        food[4] = take(e, "FoodLevel").value_or(i32(0)).integer;
        if (NbtTag list = take(e, "Inventory").value_or(NbtTag::ofList({})); !list.items.empty()) {
            std::erase_if(list.items, [&](const NbtTag& i) {
                const std::string id = plain(i.getString("id"));
                for (std::size_t f = 0; f < 4; ++f)
                    if (id == kFood[f]) return food[f] += i.getInt("count", 1), true;
                for (std::size_t f = 0; f < 6; ++f)
                    if (id == kFarm[f]) return food[5 + f] += i.getInt("count", 1), true;
                return false;
            });
            if (!list.items.empty()) e.put("Inventory", std::move(list));
        }
        NbtTag f = ints({});
        f.numbers.assign(food.begin(), food.end());
        m.put("food", std::move(f));
        if (const auto v = take(e, "LastRestock"); v && v->integer > 0) m.put("LastRestock", num(Type::Long, v->integer)).put("RestocksToday", i32(e.getInt("RestocksToday")));
        (void)take(e, "RestocksToday");
        if (const auto v = take(e, "ConversionTime"); v && v->integer > 0) m.put("conversion", i32(v->integer));
        const NbtTag* brain = e.get("Brain");
        const NbtTag* memories = brain != nullptr ? brain->get("memories") : nullptr;
        for (const auto& [ours, theirs] : kSites) {
            const NbtTag* memory = memories != nullptr ? memories->get(theirs) : nullptr;
            const NbtTag* value = memory != nullptr ? memory->get("value") : nullptr;
            if (const auto pos = cellOf(value != nullptr ? value->get("pos") : nullptr)) m.put(ours, cell(*pos));
        }
        if (e.get("sleeping_pos") != nullptr) m.put("sleeping", NbtTag::ofBool(true));
    }

    // What says nothing any more by the time it is read again, or is the usual.
    drop(e, {"id", "Pos", "Motion", "Rotation", "fall_distance", "OnGround", "HurtTime", "DeathTime", "HurtByTimestamp", "invulnerable_time", "last_hurt_by_player", "last_hurt_by_player_memory_time",
             "last_hurt_by_mob", "ticks_since_last_hurt_by_mob", "sleeping_pos", "Passengers", "color", "block_pos", "wasOnGround", "FlippedRotation", "HasTicked"});
    for (const char* key : {"Invulnerable", "AbsorptionAmount", "FallFlying", "InLove", "ForcedAge", "LeftHanded", "Glowing", "Silent"}) dropIf(e, key, 0);
    dropIf(e, "Air", 300);
    if (k != "villager")
        if (const NbtTag* brain = e.get("Brain"); brain != nullptr && (brain->get("memories") == nullptr || brain->get("memories")->fields.empty())) (void)take(e, "Brain");
    if (const NbtTag* worn = e.get("equipment"); worn != nullptr && worn->fields.empty()) (void)take(e, "equipment");
    if (!e.fields.empty()) m.put("origin", packedOrigin(e));
    return m;
}

// ---- one mob, out

NbtTag mobToGame(const NbtTag& m, const GameEntityContext& c) {
    const std::string k = m.getString("id");
    const MobSpecies* species = mobSpecies(k);
    const NbtTag origin = originOf(m);
    NbtTag e = origin;
    const bool thing = species != nullptr && (species->traits & kMobThings) != 0;
    e.put("id", str(cushion(k) ? "minecraft:cushion" : full(k)));
    if (cushion(k)) {
        e.put("color", str(k.substr(0, k.size() - 8)));
        e.put("block_pos", ints({static_cast<int>(std::floor(m.getDouble("x"))), static_cast<int>(std::floor(m.getDouble("y"))), static_cast<int>(std::floor(m.getDouble("z")))}));
    }
    e.put("Pos", doubles(m.getDouble("x"), m.getDouble("y"), m.getDouble("z"))).put("Motion", doubles(0, 0, 0));
    e.put("Rotation", NbtTag::ofList({real(Type::Float, m.getDouble("yaw")), real(Type::Float, 0)}));
    if (e.get("UUID") == nullptr) e.put("UUID", uuidOf(static_cast<std::uint64_t>(m.getInt("uuid", 1))));
    const auto byte = [&](const char* ours, const char* theirs) { e.put(theirs, NbtTag::ofBool(m.getBool(ours))); };
    const auto int32 = [&](const char* ours, const char* theirs, std::int64_t usual = 0) { e.put(theirs, i32(m.getInt(ours, usual))); };
    const auto flag = [&](const char* ours, const char* theirs) {  // (not there: not so)
        (void)take(e, theirs);
        if (m.getBool(ours)) e.put(theirs, NbtTag::ofBool(true));
    };
    if (const std::string name = m.getString("name"); name.empty()) {
        drop(e, {"CustomName", "CustomNameVisible"});
    } else {
        if (const NbtTag* was = e.get("CustomName"); was == nullptr || wordsOf(*was) != name) e.put("CustomName", str(name));
        flag("nameVisible", "CustomNameVisible");
    }
    (void)take(e, "Tags");
    if (const NbtTag* tags = m.get("Tags")) e.put("Tags", *tags);
    if (m.getInt("burn") > 0) e.put("Fire", num(Type::Short, std::min<std::int64_t>(m.getInt("burn"), 32767)));
    if (m.getInt("PortalCooldown") > 0) int32("PortalCooldown", "PortalCooldown");
    if (!thing) {
        e.put("Health", real(Type::Float, m.getDouble("health", species != nullptr ? species->health : 20.0)));
        flag("noAi", "NoAI"), flag("canPickUpLoot", "CanPickUpLoot");
        // (a passive mob is kept by us as it is by the game, where only a flag of its own stays in the file)
        if (m.getBool("persistent") && species != nullptr && species->kind != MobKind::Passive) e.put("PersistenceRequired", NbtTag::ofBool(true));
        if (const NbtTag* fx = m.get("active_effects")) {
            NbtTag list = *fx;
            for (NbtTag& one : list.items) one.put("id", str(full(one.getString("id"))));
            e.put("active_effects", std::move(list));
        }
        if (flaggedBaby(k)) e.put("IsBaby", NbtTag::ofBool(m.getInt("growth") < 0));
        else if (species != nullptr && (species->kind == MobKind::Passive || m.getInt("growth") != 0)) int32("growth", "Age");
        flag("AgeLocked", "AgeLocked");
    }

    // What it wears, each piece as the file had it if it is still that one.
    if (const NbtTag* gear = m.get("gear"); gear != nullptr && gear->items.size() == 5) {
        const NbtTag *parts = m.get("gearComponents"), *wear = m.get("gearWear"), *had = origin.get("equipment");
        NbtTag worn = NbtTag::compound();
        const auto put = [&](const char* slot, const ItemStack& stack) {
            if (stack.isEmpty()) return;
            const NbtTag* was = had != nullptr ? had->get(slot) : nullptr;
            if (was != nullptr) {
                const ItemStack old = stackFromGame(*was);
                if (!old.isEmpty() && old.item == stack.item && old.components == stack.components && old.damage == stack.damage && old.count == stack.count) return (void)worn.put(slot, *was);
            }
            worn.put(slot, gameItem(stack));
        };
        for (std::size_t i = 0; i < 6; ++i) {
            const std::string name = i < 5 ? gear->items[i].text : m.getString("offHand");
            const auto item = name.empty() ? std::nullopt : itemRegistry().find(name);
            if (!item) continue;
            ItemStack stack(*item, 1);
            if (parts != nullptr && i < parts->items.size()) stack.components = parts->items[i].text;
            if (wear != nullptr && i < wear->items.size()) stack.damage = static_cast<int>(wear->items[i].integer);
            put(kGear[i], stack);
        }
        if (const NbtTag* body = m.get("body")) put("body", stackFromNbt(*body));
        if (k == "copper_golem") {
            if (const NbtTag* carried = m.get("carried")) put("mainhand", stackFromNbt(*carried));
            if (const auto poppy = itemRegistry().find("poppy"); poppy && m.getBool("poppy")) put("saddle", ItemStack(*poppy, 1));
        } else if (const auto saddle = itemRegistry().find("saddle"); saddle && m.getBool("saddled")) {
            const NbtTag* was = had != nullptr ? had->get("saddle") : nullptr;
            worn.put("saddle", was != nullptr ? *was : gameItem(ItemStack(*saddle, 1)));
        }
        (void)take(e, "equipment");
        if (!worn.fields.empty()) e.put("equipment", std::move(worn));
        if (const std::int64_t kept = m.getInt("keepsGear"); kept != 0) {
            NbtTag chances = take(e, "drop_chances").value_or(NbtTag::compound());
            for (int i = 0; i < 6; ++i)
                if ((kept & (i < 5 ? 1 << i : 64)) != 0 && chances.getDouble(kGear[i]) < 1.0) chances.put(kGear[i], real(Type::Float, 2.0));
            e.put("drop_chances", std::move(chances));
        }
    }

    if (m.getBool("tamed")) {
        if (e.get("Owner") == nullptr && c.player != std::array<std::int32_t, 4>{}) e.put("Owner", playerTag(c));
        byte("sitting", "Sitting");
    } else {
        (void)take(e, "Owner");
    }
    if (const std::int64_t leash = m.getInt("leash"); leash == 2) e.put("leash", ints({m.getInt("knotX"), m.getInt("knotY"), m.getInt("knotZ")}));
    else if (leash == 1 && c.player != std::array<std::int32_t, 4>{}) e.put("leash", NbtTag::compound().put("UUID", playerTag(c)));

    if (m.get("maxHealth") != nullptr) setAttribute(e, "minecraft:max_health", m.getDouble("maxHealth"));
    if (horseKind(k)) {
        byte("horseTamed", "Tame"), int32("temper", "Temper");
        if (k == "horse" || k.ends_with("llama")) int32("Variant", "Variant");
        if (k.ends_with("llama")) int32("Strength", "Strength");
        if (k == "donkey" || k == "mule" || k.ends_with("llama")) byte("ChestedHorse", "ChestedHorse");
        if (m.get("rideSpeed") != nullptr && k != "camel" && k != "camel_husk") setAttribute(e, "minecraft:movement_speed", m.getDouble("rideSpeed")), setAttribute(e, "minecraft:jump_strength", m.getDouble("rideJump"));
        if (k.starts_with("camel") && (e.getInt("LastPoseTick") < 0) != m.getBool("camelSits")) e.put("LastPoseTick", num(Type::Long, m.getBool("camelSits") ? -c.gameTime : c.gameTime));
        if (k == "skeleton_horse") byte("trap", "SkeletonTrap"), int32("trapTime", "SkeletonTrapTime");
    }
    if (m.get("Items") != nullptr || k == "chest_minecart" || k == "hopper_minecart") e.put("Items", gameSlots(m.get("Items")));
    if (const Looks* looks = looksOf(k); looks != nullptr && !m.getString("variant").empty()) {
        const std::string v = m.getString("variant");
        const auto id = std::find_if(looks->ids.begin(), looks->ids.end(), [&](const char* name) { return v == name; });
        if (!looks->ids.empty()) e.put(looks->key, i32(id != looks->ids.end() ? id - looks->ids.begin() : 0));
        else if (k == "tropical_fish") e.put(looks->key, i32(std::atoll(v.c_str())));
        else e.put(looks->key, str(std::string_view(looks->key) == "variant" ? full(v) : v));
    }
    if (const NbtTag* v = m.get("sound_variant")) e.put("sound_variant", *v);
    if (k == "panda") e.put("HiddenGene", str(m.getString("hiddenGene", "normal")));
    if (k == "wolf" || k == "cat") e.put("CollarColor", num(Type::Byte, m.getInt("collar", 14)));
    if (k == "sheep") e.put("Color", num(Type::Byte, m.getInt("Color"))), byte("sheared", "Sheared");
    if (k == "bogged") byte("sheared", "sheared");
    if (k == "snow_golem") e.put("Pumpkin", NbtTag::ofBool(!m.getBool("sheared")));
    if (k == "goat") {
        const std::int64_t horns = m.getInt("horns", 3);
        e.put("HasLeftHorn", NbtTag::ofBool((horns & 1) != 0)).put("HasRightHorn", NbtTag::ofBool((horns & 2) != 0)), byte("screaming", "IsScreamingGoat");
    }
    if (k == "turtle") {
        byte("hasEgg", "has_egg");
        if (const NbtTag* v = m.get("homePos")) e.put("home_pos", *v);
    }
    if (k == "bee") {
        for (const char* key : {"hive_pos", "flower_pos", "HasNectar", "HasStung"})
            if (const NbtTag* v = m.get(key)) e.put(key, *v);
    }
    if (k == "creeper") byte("powered", "powered"), byte("ignited", "ignited");
    if (k == "shulker") e.put("AttachFace", num(Type::Byte, m.getInt("AttachFace")));
    if (k == "phantom") int32("phantomSize", "size");
    if (k == "slime" || k == "magma_cube" || k == "sulfur_cube") e.put("Size", i32(std::max<std::int64_t>(0, m.getInt("size", 1) - 1)));
    if (k == "enderman") {
        if (const NbtTag* carried = m.get("carried"))
            if (const ItemStack stack = stackFromNbt(*carried); !stack.isEmpty()) e.put("carriedBlockState", str(full(stack.type().name)));
    }
    if (k == "copper_golem") {
        e.put("weather_state", str(kWeathered[std::clamp<std::int64_t>(m.getInt("weather"), 0, 3)]));
        const std::int64_t left = m.getInt("weatherTicks", -1);
        e.put("next_weather_age", num(Type::Long, left < 0 ? left : m.getInt("weatherSeen", c.gameTime) + left));
    }
    if (k == "armor_stand") byte("ShowArms", "ShowArms");
    flag("captain", "PatrolLeader");
    if (m.get("patrolX") != nullptr) e.put("patrol_target", ints({m.getInt("patrolX"), 64, m.getInt("patrolZ")})).put("Patrolling", NbtTag::ofBool(true));
    if (k == "wandering_trader" || k == "trader_llama") int32("despawnDelay", "DespawnDelay");
    if (flaggedBaby(k) && k != "piglin" && k != "zoglin") byte("canBreakDoors", "CanBreakDoors");
    if (k == "tnt_minecart") int32("fuse", "fuse", -1);
    if (k == "furnace_minecart") e.put("Fuel", num(Type::Short, m.getInt("fuel"))).put("PushX", real(Type::Double, m.getDouble("pushX"))).put("PushZ", real(Type::Double, m.getDouble("pushZ")));
    if (k == "hopper_minecart") e.put("Enabled", NbtTag::ofBool(!m.getBool("hopperLocked")));

    if (const NbtTag* offers = m.get("offers"); offers != nullptr && !offers->items.empty()) {
        std::vector<NbtTag> recipes;
        for (const NbtTag& o : offers->items) {
            NbtTag r = NbtTag::compound();
            for (const char* side : {"buy", "buyB", "sell"})
                if (const NbtTag* s = o.get(side); s != nullptr && !s->fields.empty())
                    if (const ItemStack stack = stackFromNbt(*s); !stack.isEmpty()) r.put(side, gameItem(stack));
            if (r.get("buy") == nullptr || r.get("sell") == nullptr) continue;
            for (const char* key : {"uses", "maxUses", "xp", "demand"}) r.put(key, i32(o.getInt(key)));
            r.put("priceMultiplier", real(Type::Float, o.getDouble("priceMultiplier"))).put("specialPrice", i32(0)).put("rewardExp", NbtTag::ofBool(k == "villager" || o.getInt("xp") > 0));
            recipes.push_back(std::move(r));
        }
        e.put("Offers", NbtTag::compound().put("Recipes", NbtTag::ofList(std::move(recipes))));
    }
    if (k == "villager" || k == "zombie_villager") {
        const std::string job = m.getString("profession");
        e.put("VillagerData", NbtTag::compound().put("profession", str(full(job.empty() ? "none" : job))).put("level", i32(m.getInt("level", 1))).put("type", str(full(m.getString("variant", "plains")))));
        int32("xp", "Xp");
        std::vector<NbtTag> gossips;
        if (auto others = take(e, "Gossips")) gossips = std::move(others->items);
        if (const NbtTag* g = m.get("gossip"); g != nullptr && g->numbers.size() == 5 && c.player != std::array<std::int32_t, 4>{})
            for (std::size_t i = 0; i < 5; ++i)
                if (g->numbers[i] > 0) gossips.push_back(NbtTag::compound().put("Target", playerTag(c)).put("Type", str(kGossip[i])).put("Value", i32(g->numbers[i])));
        if (!gossips.empty()) e.put("Gossips", NbtTag::ofList(std::move(gossips)));
        if (const NbtTag* food = m.get("food"); food != nullptr && food->numbers.size() == 11 && k == "villager") {
            std::vector<NbtTag> held;
            if (auto others = take(e, "Inventory")) held = std::move(others->items);
            const auto add = [&](const char* id, std::int64_t n) {  // (eight slots, as a villager has)
                for (; n > 0 && held.size() < 8; n -= 64) held.push_back(NbtTag::compound().put("id", str(full(id))).put("count", i32(std::min<std::int64_t>(n, 64))));
            };
            for (std::size_t f = 0; f < 4; ++f) add(kFood[f], food->numbers[f]);
            for (std::size_t f = 0; f < 6; ++f) add(kFarm[f], food->numbers[5 + f]);
            e.put("Inventory", NbtTag::ofList(std::move(held))).put("FoodLevel", num(Type::Byte, food->numbers[4]));
        }
        if (m.getInt("LastRestock") > 0) e.put("LastRestock", num(Type::Long, m.getInt("LastRestock"))), int32("RestocksToday", "RestocksToday");
        if (k == "zombie_villager") int32("conversion", "ConversionTime", -1);
        if (k == "villager") {
            NbtTag brain = take(e, "Brain").value_or(NbtTag::compound());
            NbtTag memories = take(brain, "memories").value_or(NbtTag::compound());
            for (const auto& [ours, theirs] : kSites) {
                (void)take(memories, theirs);
                if (const NbtTag* pos = m.get(ours); pos != nullptr && pos->numbers.size() == 3)
                    memories.put(theirs, NbtTag::compound().put("value", NbtTag::compound().put("dimension", str("minecraft:overworld")).put("pos", *pos)));
            }
            e.put("Brain", std::move(brain.put("memories", std::move(memories))));
        }
    }
    return e;
}

// Whether a mob would still be there when the game has made its chunk itself: not one of the herd that comes with it.
bool isKept(const NbtTag& m) {
    const MobSpecies* s = mobSpecies(m.getString("id"));
    if (s == nullptr) return false;
    return (s->traits & kMobThings) != 0 || m.getBool("tamed") || m.getBool("horseTamed") || m.getBool("saddled") || m.getInt("leash") != 0 || !m.getString("name").empty() || m.getInt("growth") != 0 ||
           m.get("origin") != nullptr || m.get("rides") != nullptr || (s->kind != MobKind::Passive && m.getBool("persistent")) || m.getString("id") == "villager";
}

// The game's hanging faces (0 down, 1 up, 2 north, 3 south, 4 west, 5 east; a painting's 0 south, 1 west, 2 north, 3 east) by ours (east, west, up, down, south, north).
constexpr int kFacing[] = {5, 4, 1, 0, 3, 2}, kFlat[] = {3, 1, 0, 0, 0, 2};
constexpr int kStepOf[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
int faceOf(const int (&table)[6], std::int64_t theirs, bool flat) {
    for (int i = 0; i < 6; ++i)
        if (table[i] == theirs && !(flat && (i == 2 || i == 3))) return i;
    return 4;
}

NbtTag randomId() {  // (for what has none here: an item, an orb, a frame just hung)
    static std::mutex mutex;
    static std::uint64_t state = 0;
    const std::lock_guard<std::mutex> lock(mutex);
    if (state == 0) state = static_cast<std::uint64_t>(std::chrono::system_clock::now().time_since_epoch().count());
    const auto next = [] {
        std::uint64_t z = state += 0x9E3779B97F4A7C15ull;
        z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9ull, z = (z ^ z >> 27) * 0x94D049BB133111EBull;
        return static_cast<std::int32_t>((z ^ z >> 31) >> 16);
    };
    return ints({next(), (next() & ~0xF000) | 0x4000, (next() & 0x3FFFFFFF) | kOurs, next()});
}

}  // namespace

NbtTag gameItem(const ItemStack& stack) {
    NbtTag components = NbtTag::compound();
    for (const auto& [name, entry] : componentEntries(stack.components)) {  // (either of the two forms a stack keeps them in)
        const std::string value = componentValue(stack.components, name);
        if (auto parsed = parseSnbt(value)) components.put(full(name), std::move(*parsed));
        else log::line("the game's world: component not carried over: %s=%s\n", name.c_str(), value.c_str());
    }
    if (stack.damage != 0) components.put("minecraft:damage", i32(stack.damage));
    if (!stack.customName.empty()) components.put("minecraft:custom_name", str(stack.customName));
    NbtTag t = NbtTag::compound();
    t.put("id", str(full(stack.type().name))).put("count", i32(stack.count));
    if (!components.fields.empty()) t.put("components", std::move(components));
    return t;
}

std::array<std::int32_t, 4> uuidInts(const std::string& text) {
    std::array<std::uint32_t, 4> out{};
    std::size_t digits = 0;
    for (const char ch : text) {
        if (ch == '-') continue;
        const int v = ch >= '0' && ch <= '9' ? ch - '0' : (ch | 32) >= 'a' && (ch | 32) <= 'f' ? (ch | 32) - 'a' + 10 : -1;
        if (v < 0 || digits >= 32) return {};
        out[digits / 8] = out[digits / 8] << 4 | static_cast<std::uint32_t>(v), ++digits;
    }
    if (digits != 32) return {};
    return {static_cast<std::int32_t>(out[0]), static_cast<std::int32_t>(out[1]), static_cast<std::int32_t>(out[2]), static_cast<std::int32_t>(out[3])};
}

bool takesEntity(const NbtTag& e) {
    const std::string k = speciesOf(e);
    if (k == "item" || k == "marker" || k == "experience_orb" || k == "item_frame" || k == "glow_item_frame" || k == "painting") return e.get("Passengers") == nullptr;
    if (mobSpecies(k) == nullptr || k == "leash_knot" || k == "evoker_fangs") return false;
    const NbtTag* riders = e.get("Passengers");
    if (riders == nullptr) return true;
    if (riders->items.size() > 2) return false;
    return std::all_of(riders->items.begin(), riders->items.end(), [](const NbtTag& r) { return mobSpecies(speciesOf(r)) != nullptr && takesEntity(r); });
}

void takeOverBees(const NbtTag& hive, const GameEntityContext& c, GameEntities& out) {
    const NbtTag* bees = hive.get("bees");
    if (bees == nullptr) return;
    const std::int64_t x = hive.getInt("x"), y = hive.getInt("y"), z = hive.getInt("z");
    for (const NbtTag& b : bees->items) {
        const NbtTag* data = b.get("entity_data");
        if (data == nullptr) continue;
        NbtTag e = *data;
        e.put("id", str("minecraft:bee")).put("Pos", doubles(static_cast<double>(x) + 0.5, static_cast<double>(y) + 0.2, static_cast<double>(z) + 0.5)).put("hive_pos", ints({x, y, z}));
        if (e.get("UUID") == nullptr) e.put("UUID", randomId());
        NbtTag m = mobFromGame(std::move(e), c);
        m.put("inHive", i32(std::max<std::int64_t>(1, b.getInt("ticks_in_hive")))).put("hiveStay", i32(b.getInt("min_ticks_in_hive", 600)));
        out.mobs.items.push_back(std::move(m));
    }
}

void takeOverEntities(const NbtTag& list, const GameEntityContext& c, GameEntities& out) {
    const std::size_t before = out.mobs.items.size();
    const std::function<void(const NbtTag&, int)> mob = [&](const NbtTag& e, int mount) {
        const int at = static_cast<int>(out.mobs.items.size());
        NbtTag bare = e;
        (void)take(bare, "Passengers");
        out.mobs.items.push_back(mobFromGame(std::move(bare), c));
        if (mount >= 0) out.mobs.items.back().put("rides", i32(mount));
        if (const NbtTag* riders = e.get("Passengers"))
            for (const NbtTag& r : riders->items) mob(r, at);
    };
    for (const NbtTag& e : list.items) {
        if (!takesEntity(e)) continue;
        const std::string k = speciesOf(e);
        const std::array<double, 3> at = placeOf(e);
        if (k == "item" || k == "marker") {
            ItemEntity i;
            if (const NbtTag* item = e.get("Item")) i.stack = stackFromGame(*item);
            if (k == "marker") {
                const NbtTag* data = e.get("data");
                i.marker = std::make_shared<NbtTag>(data != nullptr ? *data : NbtTag::compound());
                if (const NbtTag* r = e.get("Rotation"); r != nullptr && r->items.size() == 2) i.yaw = static_cast<float>(r->items[0].real), i.pitch = static_cast<float>(r->items[1].real);
            }
            if (i.gone()) continue;
            i.x = i.xo = at[0], i.y = i.yo = at[1], i.z = i.zo = at[2];
            i.age = static_cast<int>(e.getInt("Age")), i.pickupDelay = static_cast<int>(e.getInt("PickupDelay")), i.health = static_cast<int>(e.getInt("Health", 5));
            if (const NbtTag* tags = e.get("Tags")) {
                for (const NbtTag& tag : tags->items) i.tags.push_back(tag.text);
            }
            out.items.push_back(std::move(i));
        } else if (k == "experience_orb") {
            out.orbs.items.push_back(e);
        } else if (k == "painting" || k.ends_with("item_frame")) {
            const bool painting = k == "painting";
            NbtTag t = NbtTag::compound();
            if (const NbtTag* item = e.get("Item"))
                if (const ItemStack stack = stackFromGame(*item); !stack.isEmpty()) t = stackToNbt(stack), t.put("hasItem", NbtTag::ofBool(true));
            const auto pos = cellOf(e.get("block_pos")).value_or(std::array<int, 3>{static_cast<int>(std::floor(at[0])), static_cast<int>(std::floor(at[1])), static_cast<int>(std::floor(at[2]))});
            t.put("x", i32(pos[0])).put("y", i32(pos[1])).put("z", i32(pos[2]));
            if (painting) t.put("face", num(Type::Byte, faceOf(kFlat, e.getInt("facing"), true))).put("asset", str(plain(e.getString("variant", "minecraft:kebab"))));
            else t.put("face", num(Type::Byte, faceOf(kFacing, e.getInt("Facing"), false))).put("glow", NbtTag::ofBool(k[0] == 'g')).put("rotation", num(Type::Byte, e.getInt("ItemRotation") & 7));
            if (e.getBool("Invisible")) t.put("invisible", NbtTag::ofBool(true));
            if (e.getBool("Fixed")) t.put("fixed", NbtTag::ofBool(true));
            NbtTag left = e;
            drop(left, {"id", "Pos", "Motion", "Rotation", "fall_distance", "OnGround", "invulnerable_time", "Item", "block_pos", "facing", "Facing", "variant", "ItemRotation", "Invisible", "Fixed", "PortalCooldown", "Fire"});
            dropIf(left, "Invulnerable", 0), dropIf(left, "Air", 300);
            t.put("origin", packedOrigin(left));
            (painting ? out.paintings : out.frames).items.push_back(std::move(t));
        } else if (const std::string table = e.getString("LootTable"); !table.empty()) {  // (a mineshaft's cart nobody has opened: rolled by us, as one we generated)
            out.loot.push_back({static_cast<int>(std::floor(at[0])), static_cast<int>(std::floor(at[1])), static_cast<int>(std::floor(at[2])), "",
                                std::make_shared<const NbtTag>(NbtTag::compound().put("id", str(full(k))).put("LootTable", str(plain(table))))});
        } else {
            mob(e, -1);
        }
    }
    // Leads a mob holds: the holder's place in the list. (One in another chunk is not found: the lead is off.)
    for (std::size_t i = before; i < out.mobs.items.size(); ++i) {
        NbtTag& m = out.mobs.items[i];
        const auto holder = take(m, "holder");
        if (!holder) continue;
        for (std::size_t o = before; o < out.mobs.items.size(); ++o)
            if (out.mobs.items[o].getInt("uuid") == holder->integer) m.put("leashHolderAt", i32(static_cast<std::int64_t>(o)));
        if (m.get("leashHolderAt") == nullptr) (void)take(m, "leash");
    }
}

void mobsToGame(const NbtTag& mobs, const GameEntityContext& c, const std::function<bool(ChunkPos)>& onlyKept, std::vector<PlacedEntity>& out) {
    if (mobs.type != Type::List) return;
    const std::vector<NbtTag>& list = mobs.items;
    std::multimap<std::int64_t, std::size_t> riders;
    for (std::size_t i = 0; i < list.size(); ++i)
        if (list[i].get("rides") != nullptr) riders.emplace(list[i].getInt("rides"), i);
    const std::function<NbtTag(std::size_t, int)> tree = [&](std::size_t i, int depth) {
        NbtTag e = mobToGame(list[i], c);
        if (const NbtTag* by = list[i].get("leashHolderAt"); by != nullptr && by->integer >= 0 && by->integer < static_cast<std::int64_t>(list.size())) {
            const NbtTag& holder = list[static_cast<std::size_t>(by->integer)];
            const NbtTag origin = originOf(holder);
            const NbtTag* uuid = origin.get("UUID");
            e.put("leash", NbtTag::compound().put("UUID", uuid != nullptr ? *uuid : uuidOf(static_cast<std::uint64_t>(holder.getInt("uuid", 1)))));
        }
        std::vector<NbtTag> on;
        for (auto [it, end] = riders.equal_range(static_cast<std::int64_t>(i)); it != end && depth < 8; ++it) on.push_back(tree(it->second, depth + 1));
        if (!on.empty()) e.put("Passengers", NbtTag::ofList(std::move(on)));
        return e;
    };
    for (std::size_t i = 0; i < list.size(); ++i) {
        const NbtTag& m = list[i];
        // (one inside a hive is the hive's: game_export.cpp. ponytail: one on the player's shoulder is written as standing where they are)
        if (m.get("rides") != nullptr || m.getInt("inHive") > 0 || m.getString("id") == "leash_knot" || m.getString("id") == "evoker_fangs") continue;
        const ChunkPos at = chunkAt(m.getDouble("x"), m.getDouble("z"));
        if (onlyKept(at) && !isKept(m) && riders.count(static_cast<std::int64_t>(i)) == 0) continue;
        out.emplace_back(at, tree(i, 0));
    }
}

void itemsToGame(const std::vector<ItemEntity>& items, const GameEntityContext& c, std::vector<PlacedEntity>& out) {
    for (const ItemEntity& i : items) {
        if (i.gone()) continue;
        NbtTag e = NbtTag::compound();
        e.put("id", str(i.marker ? "minecraft:marker" : "minecraft:item")).put("Pos", doubles(i.x, i.y, i.z)).put("Motion", doubles(i.vx, i.vy, i.vz)).put("UUID", randomId());
        e.put("Rotation", NbtTag::ofList({real(Type::Float, i.yaw), real(Type::Float, i.pitch)}));
        if (i.marker) e.put("data", *i.marker);
        else e.put("Item", gameItem(i.stack)).put("Age", num(Type::Short, i.age)).put("PickupDelay", num(Type::Short, i.pickupDelay)).put("Health", num(Type::Short, i.health));
        if (!i.tags.empty()) {
            std::vector<NbtTag> tags;
            for (const std::string& tag : i.tags) tags.push_back(str(tag));
            e.put("Tags", NbtTag::ofList(std::move(tags)));
        }
        if (i.thrower == -1 && c.player != std::array<std::int32_t, 4>{}) e.put("Thrower", playerTag(c));
        out.emplace_back(chunkAt(i.x, i.z), std::move(e));
    }
}

void orbsToGame(const NbtTag& orbs, std::vector<PlacedEntity>& out) {
    for (const NbtTag& o : orbs.items) {
        NbtTag e = o;
        e.put("id", str("minecraft:experience_orb"));
        if (e.get("UUID") == nullptr) e.put("UUID", randomId());
        const std::array<double, 3> at = placeOf(e);
        out.emplace_back(chunkAt(at[0], at[2]), std::move(e));
    }
}

namespace {
NbtTag hanging(const NbtTag& t, const char* id) {
    NbtTag e = originOf(t);
    const std::int64_t x = t.getInt("x"), y = t.getInt("y"), z = t.getInt("z");
    const int* n = kStepOf[static_cast<std::size_t>(t.getInt("face")) % 6];
    e.put("id", str(id)).put("block_pos", ints({x, y, z})).put("Pos", doubles(static_cast<double>(x) + 0.5 - n[0] * 0.46875, static_cast<double>(y) + 0.5 - n[1] * 0.46875, static_cast<double>(z) + 0.5 - n[2] * 0.46875));
    if (e.get("UUID") == nullptr) e.put("UUID", randomId());
    return e;
}
}  // namespace

void framesToGame(const NbtTag& frames, int dimension, std::vector<PlacedEntity>& out) {
    for (const NbtTag& t : frames.items) {
        if (t.getInt("dimension") != dimension) continue;
        NbtTag e = hanging(t, t.getInt("glow") != 0 ? "minecraft:glow_item_frame" : "minecraft:item_frame");
        e.put("Facing", num(Type::Byte, kFacing[static_cast<std::size_t>(t.getInt("face")) % 6])).put("ItemRotation", num(Type::Byte, t.getInt("rotation")));
        e.put("Invisible", NbtTag::ofBool(t.getBool("invisible"))).put("Fixed", NbtTag::ofBool(t.getBool("fixed")));
        if (t.getInt("hasItem") != 0)
            if (const ItemStack stack = stackFromNbt(t); !stack.isEmpty()) e.put("Item", gameItem(stack));
        out.emplace_back(ChunkPos{static_cast<int>(t.getInt("x")) >> 4, static_cast<int>(t.getInt("z")) >> 4}, std::move(e));
    }
}

void paintingsToGame(const NbtTag& paintings, int dimension, std::vector<PlacedEntity>& out) {
    for (const NbtTag& t : paintings.items) {
        if (t.getInt("dimension") != dimension) continue;
        NbtTag e = hanging(t, "minecraft:painting");
        e.put("facing", num(Type::Byte, kFlat[static_cast<std::size_t>(t.getInt("face")) % 6])).put("variant", str(full(t.getString("variant", t.getString("asset", "kebab")))));
        out.emplace_back(ChunkPos{static_cast<int>(t.getInt("x")) >> 4, static_cast<int>(t.getInt("z")) >> 4}, std::move(e));
    }
}

}  // namespace falcon
