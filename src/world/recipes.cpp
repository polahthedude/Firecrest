#include "falcon/world/recipes.hpp"
#include "falcon/util/replace_file.hpp"
#include "falcon/assets/snbt.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/util/console.hpp"

#include <bit>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <functional>
#include <mutex>
#include <set>

namespace falcon {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

std::string_view stripNamespace(std::string_view name) {
    if (name.substr(0, 10) == "minecraft:") name.remove_prefix(10);
    return name;
}

std::optional<json> readJson(const fs::path& file) {
    std::ifstream in(file);
    if (!in) return std::nullopt;
    json doc = json::parse(in, nullptr, false);
    if (doc.is_discarded()) return std::nullopt;
    return doc;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// Tags

void ItemTags::define(const std::string& name, std::vector<std::uint16_t> items) {
    std::sort(items.begin(), items.end());
    items.erase(std::unique(items.begin(), items.end()), items.end());
    tags_[std::string(stripNamespace(name))] = std::move(items);
}

const std::vector<std::uint16_t>& ItemTags::items(std::string_view name) const {
    static const std::vector<std::uint16_t> kNone;
    if (!name.empty() && name.front() == '#') name.remove_prefix(1);
    const auto it = tags_.find(stripNamespace(name));
    return it == tags_.end() ? kNone : it->second;
}

bool ItemTags::contains(std::string_view name) const {
    if (!name.empty() && name.front() == '#') name.remove_prefix(1);
    return tags_.find(stripNamespace(name)) != tags_.end();
}

ItemTags ItemTags::load(const fs::path& gameDataDir, const ItemRegistry& items, std::string& error) {
    ItemTags out;
    const fs::path root = gameDataDir / "data" / "minecraft" / "tags" / "item";
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        error = "no item tags in " + root.string();
        return out;
    }
    // Raw tag files: name -> the entries ("ns:oak_planks", "#ns:logs").
    std::map<std::string, std::vector<std::string>> raw;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file() || it->path().extension() != ".json") continue;
        const auto doc = readJson(it->path());
        if (!doc || !doc->is_object()) continue;
        std::string name = it->path().lexically_relative(root).generic_string();  // (lexically: fs::relative asks the system for real paths, which the Wii's SD card cannot answer)
        name.erase(name.size() - 5);  // ".json"
        std::vector<std::string> values;
        if (const auto v = doc->find("values"); v != doc->end() && v->is_array()) {
            for (const json& e : *v) {
                if (e.is_string()) {
                    values.push_back(e.get<std::string>());
                } else if (e.is_object() && e.contains("id") && e["id"].is_string()) {
                    values.push_back(e["id"].get<std::string>());
                }
            }
        }
        raw[name] = std::move(values);
    }
    std::set<std::string> resolving;
    std::function<const std::vector<std::uint16_t>&(const std::string&)> resolve = [&](const std::string& name) -> const std::vector<std::uint16_t>& {
        static const std::vector<std::uint16_t> kNone;
        if (const auto done = out.tags_.find(name); done != out.tags_.end()) return done->second;
        const auto it = raw.find(name);
        if (it == raw.end() || !resolving.insert(name).second) return kNone;
        std::vector<std::uint16_t> result;
        for (const std::string& entry : it->second) {
            if (!entry.empty() && entry[0] == '#') {
                const std::vector<std::uint16_t>& nested = resolve(std::string(stripNamespace(std::string_view(entry).substr(1))));
                result.insert(result.end(), nested.begin(), nested.end());
            } else if (const auto item = items.find(entry)) {
                result.push_back(itemId(*item));
            }
        }
        resolving.erase(name);
        std::sort(result.begin(), result.end());
        result.erase(std::unique(result.begin(), result.end()), result.end());
        return out.tags_.emplace(name, std::move(result)).first->second;
    };
    for (const auto& [name, values] : raw) {
        (void)values;
        resolve(name);
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------------------
// Matching

CraftingInput CraftingInput::fromGrid(int gridWidth, int gridHeight, const std::vector<ItemStack>& grid) {
    int minX = gridWidth, minY = gridHeight, maxX = -1, maxY = -1, count = 0;
    for (int y = 0; y < gridHeight; ++y) {
        for (int x = 0; x < gridWidth; ++x) {
            if (grid[static_cast<std::size_t>(y * gridWidth + x)].isEmpty()) continue;
            minX = std::min(minX, x);
            minY = std::min(minY, y);
            maxX = std::max(maxX, x);
            maxY = std::max(maxY, y);
            ++count;
        }
    }
    CraftingInput in;
    if (count == 0) return in;
    in.width = maxX - minX + 1;
    in.height = maxY - minY + 1;
    in.left = minX;
    in.top = minY;
    in.ingredientCount = count;
    for (int y = 0; y < in.height; ++y) {
        for (int x = 0; x < in.width; ++x) in.items.push_back(grid[static_cast<std::size_t>((y + minY) * gridWidth + x + minX)]);
    }
    return in;
}

namespace {
bool cellMatches(const Ingredient& ingredient, const ItemStack& stack) {
    if (ingredient.empty()) return stack.isEmpty();
    return !stack.isEmpty() && ingredient.test(stack.item);
}
}  // namespace

bool ShapedRecipe::matches(const CraftingInput& input) const {
    if (input.ingredientCount != ingredientCount || input.width != width || input.height != height) return false;
    const auto oriented = [&](bool mirrored) {
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const Ingredient& ingredient = cells[static_cast<std::size_t>(mirrored ? width - x - 1 + y * width : x + y * width)];
                if (!cellMatches(ingredient, input.at(x, y))) return false;
            }
        }
        return true;
    };
    if (!symmetrical && oriented(true)) return true;
    return oriented(false);
}

bool ShapelessRecipe::matches(const CraftingInput& input) const {
    if (input.ingredientCount != static_cast<int>(ingredients.size())) return false;
    // Every item must be given to a different ingredient that accepts it: a small bipartite matching.
    std::vector<const ItemStack*> stacks;
    for (const ItemStack& s : input.items) {
        if (!s.isEmpty()) stacks.push_back(&s);
    }
    std::vector<int> owner(ingredients.size(), -1);  // ingredient -> the stack index using it
    std::function<bool(int, std::vector<char>&)> assign = [&](int stack, std::vector<char>& seen) {
        for (std::size_t i = 0; i < ingredients.size(); ++i) {
            if (seen[i] || !ingredients[i].test(stacks[static_cast<std::size_t>(stack)]->item)) continue;
            seen[i] = 1;
            if (owner[i] == -1 || assign(owner[i], seen)) {
                owner[i] = stack;
                return true;
            }
        }
        return false;
    };
    for (std::size_t s = 0; s < stacks.size(); ++s) {
        std::vector<char> seen(ingredients.size(), 0);
        if (!assign(static_cast<int>(s), seen)) return false;
    }
    return true;
}

bool TransmuteRecipe::matches(const CraftingInput& grid) const {
    if (grid.ingredientCount < 2 || grid.ingredientCount > 1 + mostMaterial) return false;
    int inputs = 0, materials = 0;
    for (const ItemStack& s : grid.items) {
        if (s.isEmpty()) continue;
        if (inputs == 0 && input.test(s.item)) ++inputs;
        else if (material.test(s.item)) ++materials;
        else return false;
    }
    return inputs == 1 && materials > 0;
}

namespace {
struct DyeColors {
    const char* name;
    std::uint32_t texture, firework;
};
constexpr DyeColors kDyes[16] = {
    {"white", 0xF9FFFE, 0xF0F0F0}, {"orange", 0xF9801D, 0xEB8844}, {"magenta", 0xC74EBD, 0xC354CD}, {"light_blue", 0x3AB3DA, 0x6689D3},
    {"yellow", 0xFED83D, 0xDECF2A}, {"lime", 0x80C71F, 0x41CD34},  {"pink", 0xF38BAA, 0xD88198},    {"gray", 0x474F52, 0x434343},
    {"light_gray", 0x9D9D97, 0xABABAB}, {"cyan", 0x169C9C, 0x287697}, {"purple", 0x8932B8, 0x7B2FBE}, {"blue", 0x3C44AA, 0x253192},
    {"brown", 0x835432, 0x51301A}, {"green", 0x5E7C16, 0x3B511A}, {"red", 0xB02E26, 0xB3312C}, {"black", 0x1D1D21, 0x1E1B1B},
};
const DyeColors* dyeOf(std::string_view dye) {
    for (const DyeColors& d : kDyes) {
        if (dye == d.name) return &d;
    }
    return nullptr;
}
std::string dyeOfItem(const ItemStack& s) {  // "red" for red_dye, "" for anything else
    const std::string& n = s.type().name;
    return n.ends_with("_dye") ? n.substr(0, n.size() - 4) : std::string();
}

// The game's special crafting (CustomRecipe and the like): rules in code, not a pattern. `stacks` are the filled cells with their place in
// the input.
std::optional<CraftingMatch> specialCraft(const CraftingInput& input) {
    std::vector<std::pair<const ItemStack*, std::size_t>> stacks;
    for (std::size_t i = 0; i < input.items.size(); ++i) {
        if (!input.items[i].isEmpty()) stacks.push_back({&input.items[i], i});
    }
    const auto name = [](const ItemStack* s) -> const std::string& { return s->type().name; };
    const auto make = [](const char* id, int count) {
        const auto item = itemRegistry().find(id);
        return item ? ItemStack(*item, count) : ItemStack();
    };
    const auto snbtList = [](const std::vector<std::uint32_t>& colors) {
        std::string out = "[I;";
        for (std::size_t i = 0; i < colors.size(); ++i) out += (i ? "," : "") + std::to_string(colors[i]);
        return out + "]";
    };
    CraftingMatch m;
    m.recipeIndex = 1000000;
    m.remainders.assign(input.items.size(), ItemStack());
    // FireworkStarRecipe: gunpowder, dyes, at most one shape item, diamond (trail), glowstone dust (twinkle).
    {
        int gunpowder = 0, shapes = 0, trail = 0, twinkle = 0, other = 0;
        std::vector<std::uint32_t> colors;
        std::string shape = "small_ball";
        for (const auto& [s, at] : stacks) {
            const std::string& n = name(s);
            if (n == "gunpowder") ++gunpowder;
            else if (n == "diamond") ++trail;
            else if (n == "glowstone_dust") ++twinkle;
            else if (n == "fire_charge" || n == "gold_nugget" || n == "feather" || n.ends_with("_skull") || (n.ends_with("_head") && n != "piston_head")) {
                ++shapes;
                shape = n == "fire_charge" ? "large_ball" : n == "gold_nugget" ? "star" : n == "feather" ? "burst" : "creeper";
            } else if (const DyeColors* d = dyeOf(dyeOfItem(*s))) colors.push_back(d->firework);
            else ++other;
        }
        if (gunpowder == 1 && !colors.empty() && shapes <= 1 && trail <= 1 && twinkle <= 1 && other == 0) {
            m.result = make("firework_star", 1);
            m.result.components = editComponents("", {}, "firework_explosion",
                                                 "{shape:\"" + shape + "\",colors:" + snbtList(colors) + (trail ? ",has_trail:true" : "") + (twinkle ? ",has_twinkle:true" : "") + "}");
            return m;
        }
    }
    // FireworkStarFadeRecipe: a star and dyes: the dyes its fade colours.
    {
        const ItemStack* star = nullptr;
        std::vector<std::uint32_t> colors;
        bool other = false;
        for (const auto& [s, at] : stacks) {
            if (name(s) == "firework_star" && star == nullptr) star = s;
            else if (const DyeColors* d = dyeOf(dyeOfItem(*s))) colors.push_back(d->firework);
            else other = true;
        }
        if (star != nullptr && !colors.empty() && !other) {
            if (auto tag = parseSnbt(componentValue(star->components, "firework_explosion"))) {
                NbtTag fade;
                fade.type = NbtTag::Type::IntArray;
                for (const std::uint32_t c : colors) fade.numbers.push_back(c);
                tag->put("fade_colors", std::move(fade));
                m.result = *star;
                m.result.count = 1;
                m.result.components = editComponents(star->components, {"firework_explosion"}, "firework_explosion", toSnbt(*tag));
                return m;
            }
        }
    }
    // FireworkRocketRecipe: one paper, 1 to 3 gunpowder (the flight), any stars: three rockets.
    {
        int paper = 0, gunpowder = 0;
        bool other = false;
        std::vector<std::string> stars;
        for (const auto& [s, at] : stacks) {
            const std::string& n = name(s);
            if (n == "paper") ++paper;
            else if (n == "gunpowder") ++gunpowder;
            else if (n == "firework_star") {
                if (const std::string e = componentValue(s->components, "firework_explosion"); !e.empty()) stars.push_back(e);
            } else other = true;
        }
        if (paper == 1 && gunpowder >= 1 && gunpowder <= 3 && !other) {
            std::string list;
            for (std::size_t i = 0; i < stars.size(); ++i) list += (i ? "," : "") + stars[i];
            m.result = make("firework_rocket", 3);
            m.result.components = editComponents("", {}, "fireworks", "{flight_duration:" + std::to_string(gunpowder) + ",explosions:[" + list + "]}");
            return m;
        }
    }
    // DyeRecipe (leather and wolf armour): the item's colour and each dye's averaged, brightness kept (DyedItemColor.applyDyes).
    {
        const ItemStack* target = nullptr;
        std::vector<std::uint32_t> colors;
        bool other = false;
        for (const auto& [s, at] : stacks) {
            const std::string& n = name(s);
            if ((n.starts_with("leather_") || n == "wolf_armor") && target == nullptr && n != "leather") target = s;
            else if (const DyeColors* d = dyeOf(dyeOfItem(*s))) colors.push_back(d->texture);
            else other = true;
        }
        if (target != nullptr && !colors.empty() && !other) {
            int r = 0, g = 0, b = 0, brightest = 0, n = 0;
            if (target->tintColor >= 0) colors.push_back(static_cast<std::uint32_t>(target->tintColor));
            for (const std::uint32_t c : colors) {
                const int cr = static_cast<int>(c >> 16 & 0xFF), cg = static_cast<int>(c >> 8 & 0xFF), cb = static_cast<int>(c & 0xFF);
                brightest += std::max({cr, cg, cb});
                r += cr;
                g += cg;
                b += cb;
                ++n;
            }
            r /= n;
            g /= n;
            b /= n;
            const float f = static_cast<float>(brightest) / static_cast<float>(n), top = static_cast<float>(std::max({r, g, b}));
            r = static_cast<int>(static_cast<float>(r) * f / top);
            g = static_cast<int>(static_cast<float>(g) * f / top);
            b = static_cast<int>(static_cast<float>(b) * f / top);
            const int rgb = (r << 16) + (g << 8) + b;
            m.result = *target;
            m.result.count = 1;
            m.result.tintColor = rgb;
            m.result.components = editComponents(target->components, {"dyed_color"}, "dyed_color", std::to_string(rgb));
            return m;
        }
    }
    // TippedArrowRecipe (crafting_imbue): eight arrows round a lingering potion: eight arrows of it.
    if (input.width == 3 && input.height == 3 && input.ingredientCount == 9 && input.at(1, 1).type().name == "lingering_potion") {
        bool arrows = true;
        for (const auto& [s, at] : stacks) arrows = arrows && (at == 4 || name(s) == "arrow");
        if (arrows) {
            m.result = make("tipped_arrow", 8);
            const std::string potion = componentValue(input.at(1, 1).components, "potion_contents");
            if (!potion.empty()) m.result.components = editComponents("", {}, "potion_contents", potion);
            m.result.tintColor = input.at(1, 1).tintColor;
            m.result.variantName = input.at(1, 1).variantName;
            return m;
        }
    }
    // DecoratedPotRecipe: bricks or sherds in a diamond (back at the top, left, right, front at the bottom).
    if (input.width == 3 && input.height == 3 && input.ingredientCount == 4) {
        const auto ok = [&](int x, int y) {
            const std::string& n = input.at(x, y).type().name;
            return !input.at(x, y).isEmpty() && (n == "brick" || n.ends_with("_pottery_sherd"));
        };
        if (ok(1, 0) && ok(0, 1) && ok(2, 1) && ok(1, 2)) {
            m.result = make("decorated_pot", 1);
            const auto id = [&](int x, int y) { return "\"minecraft:" + input.at(x, y).type().name + "\""; };
            m.result.components = editComponents("", {}, "pot_decorations", "[" + id(1, 0) + "," + id(0, 1) + "," + id(2, 1) + "," + id(1, 2) + "]");
            return m;
        }
    }
    if (stacks.size() == 2) {
        const ItemStack* a = stacks[0].first;
        const ItemStack* b = stacks[1].first;
        // RepairItemRecipe: two of the same worn item, one each: the wear of both and 5% more, and only the curses kept (#curse, each at the
        // higher of the two levels).
        if (a->item == b->item && a->count == 1 && b->count == 1 && a->isDamageable()) {
            const int max = a->maxDamage();
            m.result = make(a->type().name.c_str(), 1);
            m.result.damage = std::max(max - ((max - a->damage) + (max - b->damage) + max * 5 / 100), 0);
            std::vector<std::pair<std::string, int>> curses;
            for (const ItemStack* from : {a, b}) {
                for (const auto& [id, level] : enchantmentList(*from)) {
                    if (id != "binding_curse" && id != "vanishing_curse") continue;
                    auto it = std::find_if(curses.begin(), curses.end(), [&](const auto& c) { return c.first == id; });
                    if (it == curses.end()) curses.emplace_back(id, level);
                    else it->second = std::max(it->second, level);
                }
            }
            if (!curses.empty()) setEnchantments(m.result, curses);
            return m;
        }
        // BannerDuplicateRecipe: a banner with patterns and a plain one of its colour: two of the first (it stays).
        if (a->item == b->item && name(a).ends_with("_banner")) {
            const bool aPatterned = !bannerPatterns(*a).empty(), bPatterned = !bannerPatterns(*b).empty();
            if (aPatterned != bPatterned) {
                const auto& [from, at] = aPatterned ? stacks[0] : stacks[1];
                m.result = *from;
                m.result.count = 1;
                m.remainders[at] = m.result;
                return m;
            }
        }
        // ShieldDecorationRecipe: a plain shield and a banner: the shield in the banner's colour and patterns.
        for (int k = 0; k < 2; ++k) {
            const ItemStack* shield = k == 0 ? a : b;
            const ItemStack* banner = k == 0 ? b : a;
            if (name(shield) == "shield" && name(banner).ends_with("_banner") && componentValue(shield->components, "banner_patterns").empty() &&
                componentValue(shield->components, "base_color").empty()) {
                m.result = *shield;
                m.result.count = 1;
                const std::string& bn = name(banner);
                m.result.components = editComponents(shield->components, {}, "base_color", "\"" + bn.substr(0, bn.size() - 7) + "\"");
                if (const std::string patterns = componentValue(banner->components, "banner_patterns"); !patterns.empty()) {
                    m.result.components = editComponents(m.result.components, {}, "banner_patterns", patterns);
                }
                return m;
            }
        }
    }
    // BookCloningRecipe: a written book (an original or a copy of one) and book and quills: that many copies a generation on; it stays.
    {
        const std::pair<const ItemStack*, std::size_t>* book = nullptr;
        int blanks = 0;
        bool other = false;
        for (const auto& st : stacks) {
            if (name(st.first) == "written_book" && book == nullptr) book = &st;
            else if (name(st.first) == "writable_book") ++blanks;
            else other = true;
        }
        if (book != nullptr && blanks > 0 && !other) {
            auto content = parseSnbt(componentValue(book->first->components, "written_book_content"));
            const int generation = content ? static_cast<int>(content->getInt("generation", 0)) : 0;
            if (generation < 2) {
                m.result = *book->first;
                m.result.count = blanks;
                if (content) {
                    content->put("generation", NbtTag::ofInteger(NbtTag::Type::Int, generation + 1));
                    m.result.components = editComponents(book->first->components, {"written_book_content"}, "written_book_content", toSnbt(*content));
                }
                m.remainders[book->second] = *book->first;
                m.remainders[book->second].count = 1;
                return m;
            }
        }
    }
    // MapExtendingRecipe: a filled map in paper: the map marked to be zoomed out (map_post_processing 1, done once it is in the inventory).
    if (input.width == 3 && input.height == 3 && input.ingredientCount == 9 && input.at(1, 1).type().name == "filled_map") {
        bool paper = true;
        for (const auto& [s, at] : stacks) paper = paper && (at == 4 || name(s) == "paper");
        if (paper) {
            m.result = input.at(1, 1);
            m.result.count = 1;
            m.result.components = editComponents(m.result.components, {"map_post_processing"}, "map_post_processing", "1");
            return m;
        }
    }
    return std::nullopt;
}
}  // namespace

std::uint32_t dyeFireworkColor(std::string_view dye) {
    const DyeColors* d = dyeOf(dye);
    return d != nullptr ? d->firework : 0;
}
std::uint32_t dyeTextureColor(std::string_view dye) {
    const DyeColors* d = dyeOf(dye);
    return d != nullptr ? d->texture : 0;
}

std::optional<CraftingMatch> RecipeManager::find(const CraftingInput& input) const {
    auto match = findMatch(input);
    if (match && match->remainders.empty()) {  // Item.getCraftingRemainder: a bucket from milk, water, lava or powder snow; a bottle from honey or breath
        match->remainders.assign(input.items.size(), ItemStack());
        for (std::size_t i = 0; i < input.items.size(); ++i) {
            if (input.items[i].isEmpty()) continue;
            const std::string& n = input.items[i].type().name;
            const char* left = n == "milk_bucket" || n == "water_bucket" || n == "lava_bucket" || n == "powder_snow_bucket" ? "bucket"
                             : n == "honey_bottle" || n == "dragon_breath" ? "glass_bottle" : nullptr;
            if (left == nullptr) continue;
            if (const auto item = itemRegistry().find(left)) match->remainders[i] = ItemStack(*item, 1);
        }
    }
    return match;
}

std::optional<CraftingMatch> RecipeManager::findMatch(const CraftingInput& input) const {
    if (input.ingredientCount == 0) return std::nullopt;
    int index = 0;
    for (const ShapedRecipe& r : shaped_) {
        if (r.matches(input)) return CraftingMatch{r.result, index, {}, r.id};
        ++index;
    }
    for (const ShapelessRecipe& r : shapeless_) {
        if (r.matches(input)) return CraftingMatch{r.result, index, {}, r.id};
        ++index;
    }
    for (const TransmuteRecipe& r : transmute_) {
        if (!r.matches(input)) continue;
        // The result item takes over the components (and name) of the item that was transmuted.
        ItemStack out(r.result, r.materialCounts ? input.ingredientCount : 1);
        for (const ItemStack& s : input.items) {
            if (!s.isEmpty() && r.input.test(s.item)) {
                if (r.result == Item::Air) out.item = s.item;
                out.customName = s.customName;
                out.components = s.components;
                break;
            }
        }
        return CraftingMatch{out, index, {}, r.id};
    }
    return specialCraft(input);
}

// ---------------------------------------------------------------------------------------------------------------
// Loading

namespace {
constexpr char kRecipeCacheMagic[4] = {'F', 'R', 'C', 'B'};  // (B: map cloning; A: what the results carry; 9: campfire cooking; 5: little-endian on every platform, so a PC can make the Wii's; 6: the groups; 7: the book's categories; 8: the transmute recipes' groups and categories)
}  // namespace

class RecipeBuilder {
public:
    RecipeBuilder(RecipeManager& manager, const ItemRegistry& items) : m_(manager), items_(items) {}

    // ---- the binary cache: one small file instead of ~2000 small ones (which take seconds to open) ----
    struct Fingerprint {
        std::uint64_t registrySize = 0;
        std::int64_t registryTime = 0;
        std::int64_t recipeDirTime = 0;
        std::int64_t tagDirTime = 0;
        std::uint32_t itemCount = 0;
        bool operator==(const Fingerprint& o) const {
#ifdef FALCON_CONSOLE
            return registrySize == o.registrySize && itemCount == o.itemCount;  // (no times on the Wii: see fingerprintOf; a PC's cache matches)
#else
            return registrySize == o.registrySize && registryTime == o.registryTime && recipeDirTime == o.recipeDirTime && tagDirTime == o.tagDirTime && itemCount == o.itemCount;
#endif
        }
    };
    static std::optional<Fingerprint> fingerprintOf(const fs::path& dir, const ItemRegistry& items) {
        Fingerprint f;
        std::error_code ec;
        f.registrySize = fs::file_size(dir / "registries.json", ec);
        if (ec) return std::nullopt;
#ifdef FALCON_CONSOLE
        // No times there: Dolphin makes its card image afresh each run and writes every file back after it, so they are all dated anew
        // and the cache never matched: ~1,400 recipe files were opened and parsed while the world was being made (a fifth of the game
        // threads' time). The card's data changes only when make_sd.ps1 copies a new version, which changes registries.json's size.
        f.itemCount = static_cast<std::uint32_t>(items.size());
        return f;
#endif
        f.registryTime = static_cast<std::int64_t>(fs::last_write_time(dir / "registries.json", ec).time_since_epoch().count());
        f.recipeDirTime = static_cast<std::int64_t>(fs::last_write_time(dir / "data" / "minecraft" / "recipe", ec).time_since_epoch().count());
        f.tagDirTime = static_cast<std::int64_t>(fs::last_write_time(dir / "data" / "minecraft" / "tags" / "item", ec).time_since_epoch().count());
        f.itemCount = static_cast<std::uint32_t>(items.size());
        return f;
    }
    // Numbers little-endian whatever the platform (the Wii is big-endian), so one made on a PC reads on the Wii.
    template <typename T>
    static T swapped(T v) {
        if constexpr (std::endian::native == std::endian::big && sizeof(T) > 1) {
            auto* b = reinterpret_cast<unsigned char*>(&v);
            std::reverse(b, b + sizeof(T));
        }
        return v;
    }
    template <typename T>
    static void put(std::ostream& out, const T& v) {
        const T le = swapped(v);
        out.write(reinterpret_cast<const char*>(&le), sizeof(T));
    }
    template <typename T>
    static bool get(std::istream& in, T& v) {
        in.read(reinterpret_cast<char*>(&v), sizeof(T));
        v = swapped(v);
        return static_cast<bool>(in);
    }
    static void put(std::ostream& out, const Fingerprint& f) {
        put(out, f.registrySize), put(out, f.registryTime), put(out, f.recipeDirTime), put(out, f.tagDirTime), put(out, f.itemCount);
    }
    static bool get(std::istream& in, Fingerprint& f) {
        return get(in, f.registrySize) && get(in, f.registryTime) && get(in, f.recipeDirTime) && get(in, f.tagDirTime) && get(in, f.itemCount);
    }
    static void putString(std::ostream& out, const std::string& s) {
        put(out, static_cast<std::uint16_t>(s.size()));
        out.write(s.data(), static_cast<std::streamsize>(s.size()));
    }
    static bool getString(std::istream& in, std::string& s) {
        std::uint16_t n = 0;
        if (!get(in, n)) return false;
        s.resize(n);
        in.read(s.data(), n);
        return static_cast<bool>(in);
    }
    static void putResult(std::ostream& out, const ItemStack& s) {
        put(out, itemId(s.item));
        put(out, static_cast<std::int32_t>(s.count));
        putString(out, s.components);
    }
    static bool getResult(std::istream& in, ItemStack& s) {
        std::uint16_t id = 0;
        std::int32_t count = 0;
        if (!get(in, id) || !get(in, count)) return false;
        s = ItemStack(static_cast<Item>(id), count);
        return getString(in, s.components);
    }

    static void writeCache(const fs::path& path, const Fingerprint& fp, const RecipeManager& m) {
        std::error_code ec;
        fs::create_directories(path.parent_path(), ec);
        const fs::path tmp = path.string() + ".tmp";
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return;
        // Every distinct ingredient once; recipes point at them (0 is the empty ingredient).
        std::map<std::vector<std::uint16_t>, std::uint32_t> table;
        std::vector<const std::vector<std::uint16_t>*> ordered;
        const auto indexOf = [&](const Ingredient& ing) -> std::uint32_t {
            if (ing.empty()) return 0;
            const auto it = table.emplace(ing.items, static_cast<std::uint32_t>(table.size() + 1));
            if (it.second) ordered.push_back(&it.first->first);
            return it.first->second;
        };
        for (const ShapedRecipe& r : m.shaped_) {
            for (const Ingredient& i : r.cells) (void)indexOf(i);
        }
        for (const ShapelessRecipe& r : m.shapeless_) {
            for (const Ingredient& i : r.ingredients) (void)indexOf(i);
        }
        for (const TransmuteRecipe& r : m.transmute_) {
            (void)indexOf(r.input);
            (void)indexOf(r.material);
        }
        for (const CookingRecipe& r : m.cooking_) (void)indexOf(r.ingredient);
        for (const SmithingRecipe& r : m.smithing_) {
            (void)indexOf(r.templ);
            (void)indexOf(r.base);
            (void)indexOf(r.addition);
        }
        out.write(kRecipeCacheMagic, 4);
        put(out, fp);
        put(out, static_cast<std::uint32_t>(ordered.size()));
        for (const auto* items : ordered) {
            put(out, static_cast<std::uint16_t>(items->size()));
            for (const std::uint16_t item : *items) put(out, item);
        }
        put(out, static_cast<std::uint32_t>(m.shaped_.size()));
        for (const ShapedRecipe& r : m.shaped_) {
            putString(out, r.id);
            putString(out, r.group);
            put(out, r.category);
            put(out, static_cast<std::uint8_t>(r.width));
            put(out, static_cast<std::uint8_t>(r.height));
            put(out, static_cast<std::uint8_t>(r.symmetrical));
            put(out, static_cast<std::uint8_t>(r.ingredientCount));
            for (const Ingredient& i : r.cells) put(out, indexOf(i));
            putResult(out, r.result);
        }
        put(out, static_cast<std::uint32_t>(m.shapeless_.size()));
        for (const ShapelessRecipe& r : m.shapeless_) {
            putString(out, r.id);
            putString(out, r.group);
            put(out, r.category);
            put(out, static_cast<std::uint8_t>(r.ingredients.size()));
            for (const Ingredient& i : r.ingredients) put(out, indexOf(i));
            putResult(out, r.result);
        }
        put(out, static_cast<std::uint32_t>(m.transmute_.size()));
        for (const TransmuteRecipe& r : m.transmute_) {
            putString(out, r.id);
            putString(out, r.group);
            put(out, r.category);
            put(out, indexOf(r.input));
            put(out, indexOf(r.material));
            put(out, itemId(r.result));
            put(out, r.mostMaterial);
            put(out, static_cast<std::uint8_t>(r.materialCounts));
        }
        put(out, static_cast<std::uint32_t>(m.cooking_.size()));
        for (const CookingRecipe& r : m.cooking_) {
            putString(out, r.id);
            put(out, static_cast<std::uint8_t>(r.kind));
            putString(out, r.group);
            put(out, r.category);
            put(out, indexOf(r.ingredient));
            putResult(out, r.result);
            put(out, static_cast<std::int32_t>(r.cookingTime));
            put(out, r.experience);
        }
        put(out, static_cast<std::uint32_t>(m.smithing_.size()));
        for (const SmithingRecipe& r : m.smithing_) {
            putString(out, r.id);
            put(out, indexOf(r.templ));
            put(out, indexOf(r.base));
            put(out, indexOf(r.addition));
            put(out, itemId(r.result));
            putString(out, r.pattern);
        }
        out.close();
        if (out) {
            replaceFile(tmp, path, ec);
            if (ec) fs::remove(tmp, ec);
        }
    }

    static bool readCache(const fs::path& path, const Fingerprint& fp, RecipeManager& m) {
        std::ifstream in(path, std::ios::binary);
        char magic[4] = {};
        Fingerprint stored;
        std::uint32_t tableSize = 0;
        if (!in.read(magic, 4) || std::memcmp(magic, kRecipeCacheMagic, 4) != 0 || !get(in, stored) || !(stored == fp) || !get(in, tableSize) || tableSize > 100000) return false;
        std::vector<Ingredient> table(tableSize + 1);
        for (std::uint32_t i = 1; i <= tableSize; ++i) {
            std::uint16_t n = 0;
            if (!get(in, n)) return false;
            table[i].items.resize(n);
            for (auto& item : table[i].items) get(in, item);
            if (!in) return false;
        }
        const auto ingredientAt = [&](std::uint32_t index, Ingredient& out) {
            if (index > tableSize) return false;
            out = table[index];
            return true;
        };
        std::uint32_t count = 0;
        if (!get(in, count) || count > 100000) return false;
        for (std::uint32_t k = 0; k < count; ++k) {
            ShapedRecipe r;
            std::uint8_t w = 0, h = 0, sym = 0, ing = 0;
            if (!getString(in, r.id) || !getString(in, r.group) || !get(in, r.category) || !get(in, w) || !get(in, h) || !get(in, sym) || !get(in, ing)) return false;
            r.width = w;
            r.height = h;
            r.symmetrical = sym != 0;
            r.ingredientCount = ing;
            r.cells.resize(static_cast<std::size_t>(w * h));
            for (Ingredient& cell : r.cells) {
                std::uint32_t index = 0;
                if (!get(in, index) || !ingredientAt(index, cell)) return false;
            }
            if (!getResult(in, r.result)) return false;
            m.shaped_.push_back(std::move(r));
        }
        if (!get(in, count) || count > 100000) return false;
        for (std::uint32_t k = 0; k < count; ++k) {
            ShapelessRecipe r;
            std::uint8_t n = 0;
            if (!getString(in, r.id) || !getString(in, r.group) || !get(in, r.category) || !get(in, n)) return false;
            r.ingredients.resize(n);
            for (Ingredient& cell : r.ingredients) {
                std::uint32_t index = 0;
                if (!get(in, index) || !ingredientAt(index, cell)) return false;
            }
            if (!getResult(in, r.result)) return false;
            m.shapeless_.push_back(std::move(r));
        }
        if (!get(in, count) || count > 100000) return false;
        for (std::uint32_t k = 0; k < count; ++k) {
            TransmuteRecipe r;
            std::uint32_t a = 0, b = 0;
            std::uint8_t counts = 0;
            std::uint16_t result = 0;
            if (!getString(in, r.id) || !getString(in, r.group) || !get(in, r.category) || !get(in, a) || !get(in, b) || !get(in, result) || !get(in, r.mostMaterial) || !get(in, counts) || !ingredientAt(a, r.input) || !ingredientAt(b, r.material)) return false;
            r.result = static_cast<Item>(result);
            r.materialCounts = counts != 0;
            m.transmute_.push_back(std::move(r));
        }
        if (!get(in, count) || count > 100000) return false;
        for (std::uint32_t k = 0; k < count; ++k) {
            CookingRecipe r;
            std::uint8_t kind = 0;
            std::uint32_t a = 0;
            std::int32_t time = 0;
            if (!getString(in, r.id) || !get(in, kind) || kind > 4 || !getString(in, r.group) || !get(in, r.category) || !get(in, a) || !ingredientAt(a, r.ingredient) || !getResult(in, r.result) || !get(in, time) || !get(in, r.experience)) return false;
            r.kind = static_cast<CookingKind>(kind);
            r.cookingTime = time;
            m.cooking_.push_back(std::move(r));
        }
        if (!get(in, count) || count > 100000) return false;
        for (std::uint32_t k = 0; k < count; ++k) {
            SmithingRecipe r;
            std::uint32_t a = 0, b = 0, c = 0;
            std::uint16_t result = 0;
            if (!getString(in, r.id) || !get(in, a) || !get(in, b) || !get(in, c) || !get(in, result) || !getString(in, r.pattern) || !ingredientAt(a, r.templ) ||
                !ingredientAt(b, r.base) || !ingredientAt(c, r.addition)) {
                return false;
            }
            r.result = static_cast<Item>(result);
            m.smithing_.push_back(std::move(r));
        }
        return true;
    }

    // An ingredient: an item id, "#tag", or a list of them. False if it names nothing that exists.
    bool ingredient(const json& node, Ingredient& out) const {
        std::vector<std::uint16_t> items;
        const std::function<void(const json&)> add = [&](const json& n) {
            if (n.is_string()) {
                const std::string s = n.get<std::string>();
                if (!s.empty() && s[0] == '#') {
                    const auto& tagItems = m_.tags_.items(s);
                    items.insert(items.end(), tagItems.begin(), tagItems.end());
                } else if (const auto item = items_.find(s)) {
                    items.push_back(itemId(*item));
                }
            } else if (n.is_array()) {
                for (const json& e : n) add(e);
            }
        };
        add(node);
        std::sort(items.begin(), items.end());
        items.erase(std::unique(items.begin(), items.end()), items.end());
        out.items = std::move(items);
        return !out.items.empty();
    }

    // The recipe book's category (RecipeCategory): "building", "redstone", "equipment", "misc" (crafting); "food", "blocks", "misc" (cooking).
    static std::uint8_t bookCategory(const json& doc) {
        static const char* const kNames[] = {"misc", "building", "redstone", "equipment", "food", "blocks"};
        const std::string name = doc.value("category", std::string("misc"));
        for (std::uint8_t i = 0; i < 6; ++i) {
            if (name == kNames[i]) return i;
        }
        return 0;
    }

    bool result(const json& node, ItemStack& out) const {
        if (!node.is_object() || !node.contains("id") || !node["id"].is_string()) return false;
        const auto item = items_.find(node["id"].get<std::string>());
        if (!item) return false;
        out = ItemStack(*item, node.value("count", 1));
        const json none = json::object();
        const json& parts = node.contains("components") ? node["components"] : none;
        if (const auto stew = parts.find("minecraft:suspicious_stew_effects"); stew != parts.end() && stew->is_array()) {  // (the only component a recipe's result has)
            std::string list;
            for (const json& e : *stew) list += (list.empty() ? "" : ",") + std::string("{id:\"") + e.value("id", std::string()) + "\",duration:" + std::to_string(e.value("duration", 160)) + "}";
            out.components = "[suspicious_stew_effects=[" + list + "]]";
        }
        return true;
    }

    void shaped(const std::string& id, const json& doc) const {
        if (!doc.contains("pattern") || !doc["pattern"].is_array() || !doc.contains("key") || !doc["key"].is_object()) return;
        ShapedRecipe r;
        r.id = id;
        r.group = doc.value("group", std::string());
        r.category = bookCategory(doc);
        std::vector<std::string> rows;
        for (const json& row : doc["pattern"]) {
            if (!row.is_string()) return;
            rows.push_back(row.get<std::string>());
        }
        if (rows.empty()) return;
        r.height = static_cast<int>(rows.size());
        for (const std::string& row : rows) r.width = std::max(r.width, static_cast<int>(row.size()));
        std::map<char, Ingredient> key;
        for (auto it = doc["key"].begin(); it != doc["key"].end(); ++it) {
            Ingredient ing;
            if (it.key().size() != 1 || !ingredient(it.value(), ing)) return;
            key[it.key()[0]] = std::move(ing);
        }
        r.cells.resize(static_cast<std::size_t>(r.width * r.height));
        for (int y = 0; y < r.height; ++y) {
            for (int x = 0; x < r.width; ++x) {
                const char c = x < static_cast<int>(rows[static_cast<std::size_t>(y)].size()) ? rows[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)] : ' ';
                if (c == ' ') continue;
                const auto k = key.find(c);
                if (k == key.end()) return;
                r.cells[static_cast<std::size_t>(y * r.width + x)] = k->second;
                ++r.ingredientCount;
            }
        }
        r.symmetrical = true;
        for (int y = 0; y < r.height && r.symmetrical; ++y) {
            for (int x = 0; x < r.width; ++x) {
                if (r.cells[static_cast<std::size_t>(y * r.width + x)].items != r.cells[static_cast<std::size_t>(y * r.width + r.width - x - 1)].items) {
                    r.symmetrical = false;
                    break;
                }
            }
        }
        if (!result(doc.value("result", json()), r.result)) return;
        m_.shaped_.push_back(std::move(r));
    }

    void shapeless(const std::string& id, const json& doc) const {
        if (!doc.contains("ingredients") || !doc["ingredients"].is_array()) return;
        ShapelessRecipe r;
        r.id = id;
        r.group = doc.value("group", std::string());
        r.category = bookCategory(doc);
        for (const json& n : doc["ingredients"]) {
            Ingredient ing;
            if (!ingredient(n, ing)) return;
            r.ingredients.push_back(std::move(ing));
        }
        if (r.ingredients.empty() || r.ingredients.size() > 9) return;
        if (!result(doc.value("result", json()), r.result)) return;
        m_.shapeless_.push_back(std::move(r));
    }

    void transmute(const std::string& id, const json& doc) const {
        TransmuteRecipe r;
        r.id = id;
        if (!doc.contains("input") || !doc.contains("material") || !ingredient(doc["input"], r.input) || !ingredient(doc["material"], r.material)) return;
        r.group = doc.value("group", std::string());
        r.category = bookCategory(doc);
        ItemStack out;
        const json made = doc.value("result", json::object());
        if (made.contains("id") && !result(made, out)) return;
        r.result = out.item;
        r.materialCounts = doc.value("add_material_count_to_result", false);
        if (const auto most = doc.find("material_count"); most != doc.end()) r.mostMaterial = static_cast<std::uint8_t>(std::clamp(most->is_number() ? most->get<int>() : most->value("max", 1), 1, 8));
        m_.transmute_.push_back(std::move(r));
    }

    void cooking(const std::string& id, CookingKind kind, const json& doc) const {
        CookingRecipe r;
        r.id = id;
        r.kind = kind;
        r.group = doc.value("group", std::string());
        r.category = bookCategory(doc);
        if (!doc.contains("ingredient") || !ingredient(doc["ingredient"], r.ingredient)) return;
        if (!result(doc.value("result", json()), r.result)) return;
        r.cookingTime = doc.value("cookingtime", 200);
        r.experience = doc.value("experience", 0.0f);
        m_.cooking_.push_back(std::move(r));
    }

    void smithing(const std::string& id, const json& doc, bool trim) const {
        SmithingRecipe r;
        r.id = id;
        if (!doc.contains("template") || !doc.contains("base") || !doc.contains("addition") || !ingredient(doc["template"], r.templ) || !ingredient(doc["base"], r.base) ||
            !ingredient(doc["addition"], r.addition)) {
            return;
        }
        if (trim) {
            r.pattern = std::string(stripNamespace(doc.value("pattern", std::string())));
            if (r.pattern.empty()) return;
        } else {
            ItemStack out;
            if (!result(doc.value("result", json()), out)) return;
            r.result = out.item;
        }
        m_.smithing_.push_back(std::move(r));
    }

    static void addSmithing(RecipeManager& m, SmithingRecipe r) { m.smithing_.push_back(std::move(r)); }
    static void addShaped(RecipeManager& m, ShapedRecipe r) { m.shaped_.push_back(std::move(r)); }
    static void addCooking(RecipeManager& m, CookingRecipe r) { m.cooking_.push_back(std::move(r)); }
    static void addShapeless(RecipeManager& m, ShapelessRecipe r) { m.shapeless_.push_back(std::move(r)); }
    static ItemTags& tags(RecipeManager& m) { return m.tags_; }

private:
    RecipeManager& m_;
    const ItemRegistry& items_;
};

std::shared_ptr<const RecipeManager> RecipeManager::loadFromGameData(const fs::path& dir, const fs::path& cacheDir, const ItemRegistry& items, std::string& error) {
    auto manager = std::make_shared<RecipeManager>();
    const auto fingerprint = RecipeBuilder::fingerprintOf(dir, items);
    const fs::path cachePath = cacheDir / "recipes.cache";
    if (fingerprint && RecipeBuilder::readCache(cachePath, *fingerprint, *manager)) {
        manager->fromGameData_ = true;
        manager->fromCache_ = true;
        return manager;
    }
    manager = std::make_shared<RecipeManager>();
    std::string tagError;
    manager->tags_ = ItemTags::load(dir, items, tagError);
    const fs::path root = dir / "data" / "minecraft" / "recipe";
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        error = "no recipes in " + root.string();
        return nullptr;
    }
    std::vector<fs::path> files;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file() && it->path().extension() == ".json") files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    RecipeBuilder builder(*manager, items);
    for (const fs::path& file : files) {
        const auto doc = readJson(file);
        if (!doc || !doc->is_object()) continue;
        const std::string type = std::string(stripNamespace(doc->value("type", std::string())));
        const std::string id = file.stem().string();
        if (type == "crafting_shaped") {
            builder.shaped(id, *doc);
        } else if (type == "crafting_shapeless") {
            builder.shapeless(id, *doc);
        } else if (type == "crafting_transmute") {
            builder.transmute(id, *doc);
        } else if (type == "smelting") {
            builder.cooking(id, CookingKind::Smelting, *doc);
        } else if (type == "blasting") {
            builder.cooking(id, CookingKind::Blasting, *doc);
        } else if (type == "smoking") {
            builder.cooking(id, CookingKind::Smoking, *doc);
        } else if (type == "campfire_cooking") {
            builder.cooking(id, CookingKind::Campfire, *doc);
        } else if (type == "stonecutting") {
            builder.cooking(id, CookingKind::Stonecutting, *doc);
        } else if (type == "smithing_transform" || type == "smithing_trim") {
            builder.smithing(id, *doc, type == "smithing_trim");
        }
    }
    if (manager->recipeCount() == 0) {
        error = "no crafting recipe could be read from " + root.string();
        return nullptr;
    }
    manager->fromGameData_ = true;
    if (fingerprint) RecipeBuilder::writeCache(cachePath, *fingerprint, *manager);
    return manager;
}

const CookingRecipe* RecipeManager::findCooking(CookingKind kind, const ItemStack& input) const {
    if (input.isEmpty()) return nullptr;
    for (const CookingRecipe& r : cooking_) {
        if (r.kind == kind && r.ingredient.test(input.item)) return &r;
    }
    return nullptr;
}

std::shared_ptr<const RecipeManager> RecipeManager::makeMinimal(const ItemRegistry& items) {
    auto manager = std::make_shared<RecipeManager>();
    const auto id = [&](const char* name) { return itemId(items.find(name).value_or(Item::Air)); };
    ItemTags& tags = RecipeBuilder::tags(*manager);
    tags.define("planks", {id("oak_planks")});
    tags.define("oak_logs", {id("oak_log")});
    Ingredient planks;
    planks.items = tags.items("planks");
    Ingredient logs;
    logs.items = tags.items("oak_logs");
    const auto stack = [&](const char* name, int count) { return ItemStack(items.find(name).value_or(Item::Air), count); };

    ShapelessRecipe oakPlanks;
    oakPlanks.id = "oak_planks";
    oakPlanks.ingredients = {logs};
    oakPlanks.result = stack("oak_planks", 4);
    RecipeBuilder::addShapeless(*manager, oakPlanks);

    ShapedRecipe sticks;
    sticks.id = "stick";
    sticks.width = 1;
    sticks.height = 2;
    sticks.cells = {planks, planks};
    sticks.symmetrical = true;
    sticks.ingredientCount = 2;
    sticks.result = stack("stick", 4);
    RecipeBuilder::addShaped(*manager, sticks);

    ShapedRecipe table;
    table.id = "crafting_table";
    table.width = 2;
    table.height = 2;
    table.cells = {planks, planks, planks, planks};
    table.symmetrical = true;
    table.ingredientCount = 4;
    table.result = stack("crafting_table", 1);
    RecipeBuilder::addShaped(*manager, table);

    const auto single = [&](const char* name) {
        Ingredient i;
        i.items = {id(name)};
        return i;
    };
    ShapelessRecipe whiteDye;
    whiteDye.id = "white_dye";
    whiteDye.ingredients = {single("bone_meal")};
    whiteDye.result = stack("white_dye", 1);
    RecipeBuilder::addShapeless(*manager, whiteDye);

    ShapelessRecipe magenta;
    magenta.id = "magenta_dye_from_blue_red_pink";
    magenta.ingredients = {single("blue_dye"), single("red_dye"), single("pink_dye")};
    magenta.result = stack("magenta_dye", 3);
    RecipeBuilder::addShapeless(*manager, magenta);

    // Something to cook (the furnace tests): cobblestone in a furnace or a blast furnace (not in a smoker, which only takes food).
    const auto cook = [&](const char* from, const char* to, CookingKind kind, int time, float xp) {
        if (!items.find(from) || !items.find(to)) return;
        CookingRecipe r;
        r.id = std::string(to) + "_from_" + from + (kind == CookingKind::Blasting ? "_blasting" : "");
        r.kind = kind;
        r.ingredient = single(from);
        r.result = stack(to, 1);
        r.cookingTime = time;
        r.experience = xp;
        RecipeBuilder::addCooking(*manager, std::move(r));
    };
    cook("cobblestone", "stone", CookingKind::Smelting, 200, 0.1f);
    cook("cobblestone", "stone", CookingKind::Blasting, 200, 0.1f);  // (the game's blasting recipes say 200 too: the blast furnace goes through it twice as fast)
    if (items.find("netherite_upgrade_smithing_template") && items.find("netherite_ingot") && items.find("netherite_pickaxe")) {  // the smithing tests
        SmithingRecipe up;
        up.id = "netherite_pickaxe_smithing";
        up.templ = single("netherite_upgrade_smithing_template");
        up.base = single("diamond_pickaxe");
        up.addition = single("netherite_ingot");
        up.result = *items.find("netherite_pickaxe");
        RecipeBuilder::addSmithing(*manager, std::move(up));
        if (items.find("sentry_armor_trim_smithing_template") && items.find("amethyst_shard")) {
            SmithingRecipe trim;
            trim.id = "sentry_armor_trim_smithing_template_smithing_trim";
            trim.templ = single("sentry_armor_trim_smithing_template");
            trim.base = single("iron_chestplate");
            trim.addition = single("amethyst_shard");
            trim.pattern = "sentry";
            RecipeBuilder::addSmithing(*manager, std::move(trim));
        }
    }
    if (items.find("stone_slab") && items.find("stone_bricks")) {  // the stonecutter tests: stone into two slabs or a brick
        for (const auto& [to, count] : {std::pair<const char*, int>{"stone_slab", 2}, {"stone_bricks", 1}}) {
            CookingRecipe r;
            r.id = std::string(to) + "_from_stone_stonecutting";
            r.kind = CookingKind::Stonecutting;
            r.ingredient = single("stone");
            r.result = stack(to, count);
            RecipeBuilder::addCooking(*manager, std::move(r));
        }
    }
    return manager;
}

// ---------------------------------------------------------------------------------------------------------------

namespace {
// The session installs the recipes from a loading thread while the main thread already plays.
std::mutex g_recipesMutex;
std::shared_ptr<const RecipeManager> g_recipes;
}  // namespace

void installRecipeManager(std::shared_ptr<const RecipeManager> manager) {
    std::lock_guard<std::mutex> lock(g_recipesMutex);
    g_recipes = std::move(manager);
}
const RecipeManager* recipeManager() {
    std::lock_guard<std::mutex> lock(g_recipesMutex);
    return g_recipes.get();
}
std::shared_ptr<const RecipeManager> currentRecipeManager() {
    std::lock_guard<std::mutex> lock(g_recipesMutex);
    return g_recipes;
}

void unlockByIngredients(const RecipeManager& recipes, const std::vector<Item>& held, std::set<std::string>& unlocked,
                         std::vector<Item>* fresh) {
    std::vector<std::uint16_t> ids;
    for (const Item item : held) ids.push_back(itemId(item));
    std::sort(ids.begin(), ids.end());  // (an ingredient's items are sorted too)
    const auto wanted = [&](const Ingredient& ingredient) {
        return std::any_of(ingredient.items.begin(), ingredient.items.end(), [&](std::uint16_t id) { return std::binary_search(ids.begin(), ids.end(), id); });
    };
    const auto unlock = [&](const std::string& id, const ItemStack& result) {
        if (unlocked.insert(id).second && fresh != nullptr) fresh->push_back(result.item);
    };
    for (const ShapedRecipe& r : recipes.shaped()) {
        if (std::any_of(r.cells.begin(), r.cells.end(), wanted)) unlock(r.id, r.result);
    }
    for (const ShapelessRecipe& r : recipes.shapeless()) {
        if (std::any_of(r.ingredients.begin(), r.ingredients.end(), wanted)) unlock(r.id, r.result);
    }
    for (const CookingRecipe& r : recipes.cooking()) {
        if (r.kind != CookingKind::Stonecutting && wanted(r.ingredient)) unlock(r.id, r.result);
    }
    for (const TransmuteRecipe& r : recipes.transmute()) {
        if (wanted(r.input) || wanted(r.material)) unlock(r.id, r.shown());
    }
}

}  // namespace falcon
