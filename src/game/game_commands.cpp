// The commands of the game that Falcon can run: the typed text is parsed with the game's own command tree (command_tree.hpp), then the commands that mean something
// in a world without a server are carried out. The ones that need what Falcon does not have (advancements, teams, bossbars ...) say so.
#include "falcon/assets/data_packs.hpp"
#include "falcon/world/game_entities.hpp"
#include "falcon/world/game_world.hpp"
#include "command_runner.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/villager_trades.hpp"
#include "falcon/world/world_pipeline.hpp"

#include <array>
#include <chrono>

namespace falcon {

// The block entity a block keeps its data in: a container's, or a sign's, a banner's, a pot's (what /data and /setblock reach).
namespace {
// The game rules the game has, with the values a new world starts with.
const std::map<std::string, std::string>& gameRuleDefaults() {
    static const std::map<std::string, std::string> rules = {
        {"advance_time", "true"}, {"advance_weather", "true"}, {"allow_entering_nether_using_portals", "true"}, {"block_drops", "true"}, {"block_explosion_drop_decay", "true"},
        {"command_block_output", "true"}, {"command_blocks_work", "true"}, {"drowning_damage", "true"}, {"elytra_movement_check", "true"}, {"ender_pearls_vanish_on_death", "true"},
        {"entity_drops", "true"}, {"fall_damage", "true"}, {"fire_damage", "true"}, {"fire_spread_radius_around_player", "128"}, {"forgive_dead_players", "true"},
        {"freeze_damage", "true"}, {"global_sound_events", "true"}, {"immediate_respawn", "false"}, {"keep_inventory", "false"}, {"lava_source_conversion", "false"},
        {"limited_crafting", "false"}, {"locator_bar", "true"}, {"log_admin_commands", "true"}, {"max_block_modifications", "32768"}, {"max_command_forks", "65536"},
        {"max_command_sequence_length", "65536"}, {"max_entity_cramming", "24"}, {"max_minecart_speed", "8"}, {"max_snow_accumulation_height", "1"}, {"mob_drops", "true"},
        {"mob_explosion_drop_decay", "true"}, {"mob_griefing", "true"}, {"natural_health_regeneration", "true"}, {"player_movement_check", "true"},
        {"players_nether_portal_creative_delay", "0"}, {"players_nether_portal_default_delay", "80"}, {"players_sleeping_percentage", "100"}, {"projectiles_can_break_blocks", "true"},
        {"pvp", "true"}, {"raids", "true"}, {"random_tick_speed", "3"}, {"reduced_debug_info", "false"}, {"respawn_radius", "10"}, {"send_command_feedback", "true"},
        {"show_advancement_messages", "true"}, {"show_death_messages", "true"}, {"spawn_mobs", "true"}, {"spawn_monsters", "true"}, {"spawn_patrols", "true"},
        {"spawn_phantoms", "true"}, {"spawn_wandering_traders", "true"}, {"spawn_wardens", "true"}, {"spawner_blocks_work", "true"}, {"spectators_generate_chunks", "true"},
        {"spread_vines", "true"}, {"tnt_explodes", "true"}, {"tnt_explosion_drop_decay", "false"}, {"universal_anger", "false"}, {"water_source_conversion", "true"}};
    return rules;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------


// A component as text with colour codes: each colour becomes the nearest of the sixteen (what the chat and the HUD's titles take).
std::string legacyText(const StyledText& styled) {
    std::string line;
    for (const TextSpan& span : styled) {
        line += std::string(kSection) + "r";
        if (span.hasColor) {
            // The nearest of the sixteen colour codes.
            static const std::uint32_t kColours[16] = {0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xFFAA00, 0xAAAAAA,
                                                      0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF};
            int best = 15;
            long long bestDistance = 1LL << 60;
            for (int i = 0; i < 16; ++i) {
                const long long dr = static_cast<long long>((span.rgb >> 16) & 255) - ((kColours[i] >> 16) & 255), dg = static_cast<long long>((span.rgb >> 8) & 255) - ((kColours[i] >> 8) & 255),
                                db = static_cast<long long>(span.rgb & 255) - (kColours[i] & 255);
                const long long d = dr * dr + dg * dg + db * db;
                if (d < bestDistance) {
                    bestDistance = d;
                    best = i;
                }
            }
            line += std::string(kSection) + "0123456789abcdef"[best];
        }
        if (span.bold) line += std::string(kSection) + "l";
        if (span.italic) line += std::string(kSection) + "o";
        if (span.underlined) line += std::string(kSection) + "n";
        if (span.strikethrough) line += std::string(kSection) + "m";
        line += span.text;
    }
    return line;
}

void CommandRunner::run() {
    if (elsewhere()) {  // (/execute in: only the player's own dimension is loaded)
        static const std::set<std::string> kPlaced = {"summon", "particle", "playsound", "place", "locate", "setworldspawn", "spawnpoint", "loot", "worldborder"};
        if (kPlaced.count(command) != 0) return fail(tr("argument.pos.unloaded"));
    }
    if (command == "give") return give();
    if (command == "loot") return lootCommand();
    if (command == "clear") return clear();
    if (command == "kill") return kill();
    if (command == "tag") return tagCommand();
    if (command == "team") return teamCommand();
    if (command == "data") return dataCommand();
    if (command == "gamemode") return gamemode();
    if (command == "defaultgamemode") {
        const std::string mode = arg("gamemode");
        s.cmd_.defaultGameMode = mode == "creative" ? 1 : mode == "adventure" ? 2 : mode == "spectator" ? 3 : 0;  // (what a new player starts in: here there is none but this one)
        say(tr("commands.defaultgamemode.success", {tr("gameMode." + mode)}));
        return;
    }
    if (command == "teleport") return teleport();
    if (command == "setblock") return setblock();
    if (command == "fill") return fillBlocks();
    if (command == "gamerule") return gamerule();
    if (command == "experience") return experience();
    if (command == "difficulty") return difficulty();
    if (command == "summon") return summon();
    if (command == "setworldspawn") return spawnpoint(true);
    if (command == "spawnpoint") return spawnpoint(false);
    if (command == "help") return help();
    if (command == "item") return itemReplace();
    if (command == "say" || command == "me" || command == "msg" || command == "tellraw" || command == "teammsg") return messageCommands();
    if (command == "seed") {
        say(tr("commands.seed.success", {std::string("[") + kSection + "a" + std::to_string(s.info_.seed) + kSection + "r]"}));
        return;
    }
    if (command == "list") {
        say(tr("commands.list.players", {"1", "8", s.services_.playerName}));
        return;
    }
    if (command == "save-all") {
        s.save();
        say(tr("commands.save.success"));
        return;
    }
    if (command == "time") return timeCommand();
    if (command == "weather") return weatherCommand();
    if (command == "random") return randomCommand();
    if (command == "rotate") return rotateCommand();
    if (command == "worldborder") return worldBorderCommand();
    if (command == "clone") return cloneCommand();
    if (command == "effect") return effectCommand();
    if (command == "playsound") return playSoundCommand();
    if (command == "stopsound") return stopSoundCommand();
    if (command == "ride") return rideCommand();
    if (command == "enchant") return enchantCommand();
    if (command == "title") return titleCommand();
    if (command == "bossbar") return bossbarCommand();
    if (command == "damage") return damageCommand();
    if (command == "particle") {  // ParticleCommand.sendParticles: count 0 is one moving by delta x speed; else count spread by delta, moving by speed
        std::string name = arg("name");
        if (name.rfind("minecraft:", 0) == 0) name.erase(0, 10);
        Pos at{src.x, src.y, src.z, true};
        if (find("pos") != nullptr) {
            at = position(arg("pos"), false);
            if (!at.ok) return;
        }
        double d[3] = {0.0, 0.0, 0.0};
        if (find("delta") != nullptr) std::sscanf(arg("delta").c_str(), "%lf %lf %lf", &d[0], &d[1], &d[2]);
        const double speed = find("speed") != nullptr ? std::atof(arg("speed").c_str()) : 0.0;
        const int count = find("count") != nullptr ? std::atoi(arg("count").c_str()) : 0;
        std::normal_distribution<double> gauss(0.0, 1.0);
        bool ok = true;
        if (count == 0) {
            ok = s.particles_.spawn(name, at.x, at.y, at.z, d[0] * speed, d[1] * speed, d[2] * speed);
        } else {
            for (int i = 0; i < count && ok; ++i) {
                const double gx = gauss(s.rng_) * d[0], gy = gauss(s.rng_) * d[1], gz = gauss(s.rng_) * d[2];
                const double vx = gauss(s.rng_) * speed, vy = gauss(s.rng_) * speed, vz = gauss(s.rng_) * speed;
                ok = s.particles_.spawn(name, at.x + gx, at.y + gy, at.z + gz, vx, vy, vz);
            }
        }
        if (!ok) return unsupported("/particle " + name);
        return say(tr("commands.particle.success", {"minecraft:" + name}));
    }
    if (command == "locate") return locate();
    if (command == "place") return place();
    if (command == "scoreboard") return scoreboardCommand();
    if (command == "trigger") return triggerCommand();
    if (runMore()) return;
    unsupported("/" + command);
}

// /locate structure <structure or #tag> (LocateCommand.locateStructure) and /locate biome <biome> (LocateCommand.locateBiome); poi is not done.
void CommandRunner::locate() {
    if (has("biome")) return locateBiome();
    if (!has("structure")) return locatePoi();
    const WorldPipeline* pipeline = s.dims_[static_cast<std::size_t>(s.dimension_)].pipeline.get();
    if (pipeline == nullptr) return unsupported("/locate");
    const std::string what = withNamespace(arg("structure"));
    const std::vector<int> wanted = pipeline->structures().structuresNamed(what);
    if (wanted.empty()) return fail(tr("commands.locate.structure.invalid", {what}));
    const int px = static_cast<int>(std::floor(s.player_.x)), py = static_cast<int>(std::floor(s.player_.y)), pz = static_cast<int>(std::floor(s.player_.z));
    const auto found = pipeline->locate(wanted, px, py, pz);
    if (!found) return fail(tr("commands.locate.structure.not_found", {what}));
    const std::string& id = pipeline->structures().structureName(found->structure);
    const std::string name = what[0] == '#' ? what + " (" + id + ")" : id;
    const float dx = static_cast<float>(found->x - px), dz = static_cast<float>(found->z - pz);
    const int distance = static_cast<int>(std::floor(std::sqrt(dx * dx + dz * dz)));
    const std::string where = std::string(kSection) + "a[" + tr("chat.coordinates", {std::to_string(found->x), "~", std::to_string(found->z)}) + "]" + kSection + "r";
    say(tr("commands.locate.structure.success", {name, where, std::to_string(distance)}));
}

// /locate biome: BiomeSource.findClosestBiome3d as LocateCommand calls it: rings 32 blocks apart out to 6400, every 64 blocks of height
// (the player's own first); the nearest hit of the first ring with one. ponytail: no #biome tags.
void CommandRunner::locateBiome() {
    const worldgen::OverworldGenerator* generator = s.activeGenerator();
    if (generator == nullptr) return unsupported("/locate biome");
    const std::string what = withNamespace(arg("biome"));
    const worldgen::BiomeId wanted = generator->biomes().find(what);
    if (wanted == worldgen::kNoBiome) return fail(tr("argument.resource.not_found", {what, "minecraft:worldgen/biome"}));
    const int px = static_cast<int>(std::floor(s.player_.x)), py = static_cast<int>(std::floor(s.player_.y)), pz = static_cast<int>(std::floor(s.player_.z));
    std::vector<int> heights = {py};
    for (int y = -64; y <= 320; y += 64) {
        if (y != py) heights.push_back(y);
    }
    for (int r = 0; r <= 6400 / 32; ++r) {
        long long best = -1;
        int bx = 0, bz = 0;
        for (int i = -r; i <= r; ++i) {
            for (int j = -r; j <= r; ++j) {
                if (std::max(std::abs(i), std::abs(j)) != r) continue;
                const int x = px + i * 32, z = pz + j * 32;
                for (const int y : heights) {
                    if (generator->biomeAt(x, y, z) != wanted) continue;
                    const long long d = static_cast<long long>(x - px) * (x - px) + static_cast<long long>(z - pz) * (z - pz);
                    if (best < 0 || d < best) best = d, bx = x, bz = z;
                    break;
                }
            }
        }
        if (best < 0) continue;
        const int distance = static_cast<int>(std::floor(std::sqrt(static_cast<double>(best))));
        const std::string where = std::string(kSection) + "a[" + tr("chat.coordinates", {std::to_string(bx), "~", std::to_string(bz)}) + "]" + kSection + "r";
        return say(tr("commands.locate.biome.success", {what, where, std::to_string(distance)}));
    }
    fail(tr("commands.locate.biome.not_found", {what}));
}

// /place feature <feature> [pos] and /place structure <structure> [pos] (PlaceCommand); jigsaw and template are not done.
void CommandRunner::place() {
    if (!has("feature") && !has("structure")) return placeMade();
    const WorldPipeline* pipeline = s.dims_[static_cast<std::size_t>(s.dimension_)].pipeline.get();
    if (pipeline == nullptr) return unsupported("/place");
    Pos at{std::floor(src.x), std::floor(src.y), std::floor(src.z), true};
    if (find("pos") != nullptr) {
        at = position(arg("pos"), true);
        if (!at.ok) return;
    }
    const int x = static_cast<int>(at.x), y = static_cast<int>(at.y), z = static_cast<int>(at.z);
    if (!s.renderer_.level().isLoaded(x, z)) return fail(tr("argument.pos.unloaded"));
    const WorldPipeline::ChunkReader read = [this](int cx, int cz) -> const Chunk* { return s.renderer_.level().chunk({cx, cz}); };
    std::vector<DecorationRegion::Write> writes;
    std::string id;
    if (has("feature")) {
        id = withNamespace(arg("feature"));
        if (!pipeline->placeFeature(id, x, y, z, read, writes)) return fail(tr("commands.place.feature.failed"));
    } else {
        id = withNamespace(arg("structure"));
        const std::vector<int> found = pipeline->structures().structuresNamed(id);
        if (found.empty()) return fail(tr("commands.place.structure.invalid", {id}));
        std::string error;
        if (!pipeline->placeStructure(found[0], x, z, read, writes, error)) return fail(tr(error));
    }
    s.renderer_.beginBatch();
    for (const DecorationRegion::Write& w : writes) {
        if (s.renderer_.level().isLoaded(w.x, w.z)) (void)s.setBlock(w.x, w.y, w.z, w.block);
    }
    s.renderer_.endBatch();
    say(tr(has("feature") ? "commands.place.feature.success" : "commands.place.structure.success", {id, std::to_string(x), std::to_string(y), std::to_string(z)}));
}

// LocateCommand.locatePoi: the nearest point of interest of a type (or of a #tag of them) within 256 blocks. ponytail: of the chunks that are loaded.
void CommandRunner::locatePoi() {
    const std::string what = withNamespace(arg("poi"));
    const auto kindOf = [&](Block b) -> std::string {
        const std::string& n = s.registry_->type(b).name;
        if (n.ends_with("_bed")) return s.registry_->get(b, "part") == "head" ? "home" : "";
        if (n == "bell") return "meeting";
        if (n == "beehive" || n == "bee_nest" || n == "nether_portal" || n == "lodestone") return n;
        if (n.ends_with("lightning_rod")) return "lightning_rod";
        return VillagerTrades::professionOfJobSite(n);
    };
    const auto wanted = [&](const std::string& kind) {
        return !kind.empty() && (what[0] == '#' ? inTag("point_of_interest_type", what.substr(1), kind) : stripNamespace(what) == kind);
    };
    long long best = 256LL * 256 + 1;
    std::array<int, 3> at{};
    std::string kind;
    const int px = static_cast<int>(std::floor(src.x)), py = static_cast<int>(std::floor(src.y)), pz = static_cast<int>(std::floor(src.z));
    for (const auto& [pos, chunk] : s.renderer_.level().chunks()) {
        for (int i = 0; chunk && i < kSectionCount; ++i) {
            const SectionPtr& section = chunk->sections[static_cast<std::size_t>(i)];
            if (!section || section->isUniform()) continue;
            if (!section->palette.empty() && std::none_of(section->palette.begin(), section->palette.end(), [&](Block b) { return wanted(kindOf(b)); })) continue;
            for (int c = 0; c < kSectionVolume; ++c) {
                const int x = pos.x * 16 + (c & 15), z = pos.z * 16 + (c >> 4 & 15), y = kMinY + i * 16 + (c >> 8);
                const long long dx = x - px, dy = y - py, dz = z - pz, d = dx * dx + dy * dy + dz * dz;
                if (d >= best) continue;
                const std::string here = kindOf(chunk->at(c & 15, y, c >> 4 & 15));
                if (wanted(here)) best = d, at = {x, y, z}, kind = here;
            }
        }
    }
    if (kind.empty()) return fail(tr("commands.locate.poi.not_found", {what}));
    result = static_cast<int>(std::floor(std::hypot(static_cast<double>(at[0] - px), static_cast<double>(at[2] - pz))));
    const std::string where = std::string(kSection) + "a[" + tr("chat.coordinates", {std::to_string(at[0]), std::to_string(at[1]), std::to_string(at[2])}) + "]" + kSection + "r";
    say(tr("commands.locate.poi.success", {what[0] == '#' ? what + " (minecraft:" + kind + ")" : what, where, std::to_string(result)}));
}

// /place jigsaw and /place template.
void CommandRunner::placeMade() {
    const WorldPipeline* pipeline = s.dims_[static_cast<std::size_t>(s.dimension_)].pipeline.get();
    if (pipeline == nullptr) return unsupported("/place");
    Pos at{std::floor(src.x), std::floor(src.y), std::floor(src.z), true};
    if (const char* key = has("jigsaw") ? "position" : "pos"; find(key) != nullptr) at = position(arg(key), true);
    if (!at.ok) return;
    const std::array<int, 3> from = {static_cast<int>(at.x), static_cast<int>(at.y), static_cast<int>(at.z)};
    if (!s.renderer_.level().isLoaded(from[0], from[2])) return fail(tr("argument.pos.unloaded"));
    const WorldPipeline::ChunkReader read = [this](int cx, int cz) -> const Chunk* { return s.renderer_.level().chunk({cx, cz}); };
    std::vector<DecorationRegion::Write> writes;
    std::string error;
    std::vector<std::string> words;
    if (has("jigsaw")) {
        const std::string pool = withNamespace(arg("pool"));
        const std::vector<std::string>& pools = s.commandContext().names("minecraft:worldgen/template_pool");
        if (std::find(pools.begin(), pools.end(), pool) == pools.end()) return fail(tr("commands.place.jigsaw.invalid", {pool}));
        if (!pipeline->placeJigsaw(pool, withNamespace(arg("target")), std::atoi(arg("max_depth").c_str()), from, read, writes, error, keepJigsaws)) return fail(tr(error));
    } else {
        (void)s.structures();  // (the world's own templates are looked for too)
        const std::string name = withNamespace(arg("template")), rotation = arg("rotation"), mirror = arg("mirror");
        const int turn = rotation == "clockwise_90" ? 1 : rotation == "180" ? 2 : rotation == "counterclockwise_90" ? 3 : 0;
        const float integrity = find("integrity") != nullptr ? static_cast<float>(std::atof(arg("integrity").c_str())) : 1.0f;
        if (!pipeline->placeTemplate(name, from, turn, mirror == "left_right" ? 1 : mirror == "front_back" ? 2 : 0, integrity, read, writes, error)) return fail(tr(error, {name}));
        words.push_back(name);
    }
    s.renderer_.beginBatch();
    for (const DecorationRegion::Write& w : writes) {
        if (s.renderer_.level().isLoaded(w.x, w.z)) (void)s.setBlock(w.x, w.y, w.z, w.block);
    }
    s.renderer_.endBatch();
    if (!has("jigsaw")) {
        const std::string rotation = arg("rotation"), mirror = arg("mirror");
        s.fillTemplate(words.front(), from, rotation == "clockwise_90" ? 1 : rotation == "180" ? 2 : rotation == "counterclockwise_90" ? 3 : 0, mirror == "left_right" ? 1 : mirror == "front_back" ? 2 : 0, withEntities);
    }
    for (const int v : from) words.push_back(std::to_string(v));
    say(tr(has("jigsaw") ? "commands.place.jigsaw.success" : "commands.place.template.success", words));
}

void CommandRunner::give() {
    if (!picksPlayer(arg("targets"))) return;
    std::string id = arg("item");
    const auto made = itemStackArgument(id, 1);  // (the components as written, [potion_contents="minecraft:swiftness"], kept on the stack as text)
    if (!made) return fail("Unknown item '" + id.substr(0, id.find_first_of("[{")) + "'");
    const auto item = std::optional<Item>(made->item);
    const int count = find("count") != nullptr ? std::atoi(arg("count").c_str()) : 1;
    const int stackSize = itemRegistry().item(*item).maxStack;
    if (count > stackSize * 100) return fail(tr("commands.give.failed.toomanyitems", {std::to_string(stackSize * 100), itemDisplayName(ItemStack(*item, 1), s.services_.language)}));
    int left = count;
    while (left > 0) {
        ItemStack stack = *made;
        stack.count = std::min(left, stackSize);
        if (!session::potionOf(stack).empty()) session::dressPotion(stack);
        left -= stack.count;
        s.inventory_.add(stack);
        if (!stack.isEmpty()) s.dropFromPlayer(stack);  // (what does not fit is thrown on the ground, as the game does)
    }
    say(tr("commands.give.success.single", {std::to_string(count), "[" + itemDisplayName(ItemStack(*item, 1), s.services_.language) + "]", s.services_.playerName}));
}

// LootCommand: a loot table rolled (or a fishing table, as if in open water) at the command's place, the items given to the player or
// dropped at a place. ponytail: insert, replace, mine and kill are not done.
void CommandRunner::lootCommand() {
    if (!s.loot_) return unsupported("/loot");
    // The source: a loot table, fishing, a block's drops with a tool (mine), or an entity's own loot table (kill).
    std::vector<ItemStack> items;
    if (!has("mine") && !has("kill")) {  // (has("loot") would match the command's own name)
        std::string table = arg("loot_table");
        if (table.rfind("minecraft:", 0) == 0) table.erase(0, 10);
        s.exploreOrigin_ = {static_cast<int>(std::floor(src.x)), static_cast<int>(std::floor(src.y)), static_cast<int>(std::floor(src.z))};  // (the origin a treasure map searches from)
        items = s.loot_->rollTable(table, s.rng_, has("fish"), 0, &s.exploreOrigin_);
    } else if (has("mine")) {  // LootCommand.dropBlockLoot: the block stays; no tool unless one is named
        const Pos p = position(arg("pos"), true);
        if (!p.ok) return;
        ItemStack tool;
        if (has("mainhand")) tool = s.inventory_.selectedItem();
        else if (has("offhand")) tool = s.inventory_.offhand();
        else if (find("tool") != nullptr) {
            const auto made = itemStackArgument(arg("tool"), 1);
            if (!made) return fail("Unknown item '" + arg("tool") + "'");
            tool = *made;
        }
        const std::array<int, 3> at = {static_cast<int>(p.x), static_cast<int>(p.y), static_cast<int>(p.z)};
        items = s.loot_->drops(s.renderer_.level().block(at[0], at[1], at[2]), tool, s.rng_, &at);
    } else {  // kill: the entity's loot table, as if the one running it had killed it (it is not killed)
        const std::vector<Found> found = entities(*selector(arg("target")));
        if (found.empty()) return fail(tr("argument.entity.notfound.entity"));
        if (found.size() > 1) return fail(tr("argument.entity.toomany"));
        const Mob* m = found[0].mob != 0 && s.mobSim_ ? s.mobSim_->find(found[0].mob) : nullptr;
        items = s.loot_->rollTable(m != nullptr ? "entities/" + std::string(m->species->id) : "entities/player", s.rng_, false);
    }
    std::erase_if(items, [](const ItemStack& stack) { return stack.isEmpty(); });
    const auto report = [&](const std::vector<ItemStack>& shown) {
        result = static_cast<int>(shown.size());
        if (shown.size() == 1) return say(tr("commands.drop.success.single", {std::to_string(shown[0].count), "[" + itemDisplayName(shown[0], s.services_.language) + "]"}));
        say(tr("commands.drop.success.multiple", {std::to_string(shown.size())}));
    };
    // The target: the player's inventory (the rest thrown), the ground, a container's free room, or slots set in turn.
    if (has("give")) {
        if (!picksPlayer(arg("players"))) return;
        for (ItemStack stack : items) {
            s.inventory_.add(stack);
            if (!stack.isEmpty()) s.dropFromPlayer(stack);
        }
        return report(items);
    }
    if (has("spawn")) {
        const Pos at = position(arg("targetPos"), false);
        if (!at.ok) return;
        for (const ItemStack& stack : items) s.itemEntities_.spawn(stack, at.x, at.y, at.z, 0.0, 0.0, 0.0, 10, s.randomFloat() * 6.2831855f);
        return report(items);
    }
    BlockStorage* container = nullptr;
    std::array<int, 3> pos{};
    if (has("insert") || has("block")) {
        const Pos at = position(arg("targetPos"), true);
        if (!at.ok) return;
        pos = {static_cast<int>(at.x), static_cast<int>(at.y), static_cast<int>(at.z)};
        const StorageKind kind = storageKindOf(s.registry_->type(s.renderer_.level().block(pos[0], pos[1], pos[2])).name);
        if (kind == StorageKind::None) return fail(tr("commands.item.target.not_a_container", {std::to_string(pos[0]), std::to_string(pos[1]), std::to_string(pos[2])}));
        container = &s.storages_.ensure(pos, kind);
    }
    if (has("insert")) {  // LootCommand.blockDistribute: each stack merged into like stacks, then into empty slots; what does not fit is lost
        std::vector<ItemStack> inserted;
        for (ItemStack stack : items) {
            const ItemStack whole = stack;
            for (int pass = 0; pass < 2 && !stack.isEmpty(); ++pass) {
                for (int i = 0; i < container->items.size() && !stack.isEmpty(); ++i) {
                    ItemStack& slot = container->items.item(i);
                    if (pass == 0 && (slot.isEmpty() || !isSameItemSameComponents(slot, stack))) continue;
                    if (pass == 1 && !slot.isEmpty()) continue;
                    const int room = pass == 1 ? stack.maxStackSize() : slot.maxStackSize() - slot.count;
                    const int moved = std::min(room, stack.count);
                    if (moved <= 0) continue;
                    if (pass == 1) slot = stack.copyWithCount(moved);
                    else slot.count += moved;
                    stack.shrink(moved);
                }
            }
            if (stack.count < whole.count) inserted.push_back(whole);
        }
        if (s.redstone_) s.redstone_->blockChanged(pos[0], pos[1], pos[2]);
        return report(inserted);
    }
    // replace: `count` slots from `slot` on (all the drops when no count), each the next drop or emptied (LootCommand.setSlots)
    const std::string slotName = arg("slot");
    const int count = find("count") != nullptr ? std::atoi(arg("count").c_str()) : static_cast<int>(items.size());
    std::vector<ItemStack> set;
    if (container != nullptr) {
        const int slot = slotName.rfind("container.", 0) == 0 ? std::atoi(slotName.c_str() + 10) : -1;
        if (slot < 0 || slot >= container->items.size()) return fail(tr("commands.item.target.no_such_slot", {slotName}));
        for (int i = 0; i < count && slot + i < container->items.size(); ++i) {
            container->items.item(slot + i) = i < static_cast<int>(items.size()) ? items[static_cast<std::size_t>(i)] : ItemStack();
            if (i < static_cast<int>(items.size())) set.push_back(items[static_cast<std::size_t>(i)]);
        }
        if (s.redstone_) s.redstone_->blockChanged(pos[0], pos[1], pos[2]);
        return report(set);
    }
    if (!picksPlayer(arg("entities"))) return;
    const int slot = playerSlot(slotName);
    if (slot < 0) return fail(tr("commands.item.target.no_such_slot", {slotName}));
    const bool single = slotName.rfind("weapon", 0) == 0 || slotName.rfind("armor", 0) == 0;  // (one slot, not a run)
    for (int i = 0; i < (single ? std::min(count, 1) : count) && (single || slot + i < 36); ++i) {
        s.inventory_.item(slot + i) = i < static_cast<int>(items.size()) ? items[static_cast<std::size_t>(i)] : ItemStack();
        if (i < static_cast<int>(items.size())) set.push_back(items[static_cast<std::size_t>(i)]);
    }
    report(set);
}

// SlotArgument for the player: weapon(.mainhand / .offhand), armor.*, hotbar.N, inventory.N, container.N as an inventory index; -1 if none.
int CommandRunner::playerSlot(const std::string& slotName) const {
    const auto number = [&](const std::string& prefix) { return slotName.rfind(prefix, 0) == 0 ? std::atoi(slotName.c_str() + prefix.size()) : -1; };
    if (slotName == "weapon" || slotName == "weapon.mainhand") return s.inventory_.selected;
    if (slotName == "weapon.offhand") return Inventory::kOffhand;
    if (slotName == "armor.feet") return Inventory::kFeet;
    if (slotName == "armor.legs") return Inventory::kLegs;
    if (slotName == "armor.chest") return Inventory::kChest;
    if (slotName == "armor.head") return Inventory::kHead;
    if (const int h = number("hotbar."); h >= 0 && h < 9) return h;
    if (const int i = number("inventory."); i >= 0 && i < 27) return 9 + i;
    if (const int c = number("container."); c >= 0 && c < 36) return c;
    return -1;
}

void CommandRunner::clear() {
    if (find("targets") != nullptr && !picksPlayer(arg("targets"))) return;
    const std::string filter = arg("item");  // an item id (an item predicate may be a tag too: those are not known here)
    std::optional<Item> item;
    if (!filter.empty()) {
        if (filter[0] == '#') return fail("Firecrest does not know item tags in /clear yet");
        item = itemRegistry().find(filter.substr(0, filter.find_first_of("[{")));
        if (!item) return fail("Unknown item '" + filter + "'");
    }
    const int limit = find("maxCount") != nullptr ? std::atoi(arg("maxCount").c_str()) : -1;
    int total = 0;
    for (int slot = 0; slot < Inventory::kSize; ++slot) {
        ItemStack& stack = s.inventory_.item(slot);
        if (stack.isEmpty() || (item && stack.item != *item)) continue;
        total += stack.count;
    }
    if (total == 0) return fail(tr("clear.failed.single", {s.services_.playerName}));
    if (limit == 0) return say(tr("commands.clear.test.single", {std::to_string(total), s.services_.playerName}));
    int toRemove = limit < 0 ? total : std::min(limit, total), removed = 0;
    for (int slot = 0; slot < Inventory::kSize && toRemove > 0; ++slot) {
        ItemStack& stack = s.inventory_.item(slot);
        if (stack.isEmpty() || (item && stack.item != *item)) continue;
        const int take = std::min(stack.count, toRemove);
        stack.shrink(take);
        if (stack.isEmpty()) stack = ItemStack();
        toRemove -= take;
        removed += take;
    }
    say(tr("commands.clear.success.single", {std::to_string(removed), s.services_.playerName}));
}

// ---- NBT data (DataCommands) ----

// EntityDataAccessor / BlockDataAccessor / StorageDataAccessor: the target named by `kindWord` ("entity", "block", "storage") and `text`.
std::optional<CommandRunner::DataTarget> CommandRunner::dataTarget(const std::string& kindWord, const std::string& text) {
    DataTarget t;
    if (kindWord == "storage") {
        t.kind = 's';
        t.id = text.find(':') == std::string::npos ? "minecraft:" + text : text;
        t.name = t.id;
        return t;
    }
    if (kindWord == "block") {
        const Pos p = position(text, true);
        if (!p.ok) return std::nullopt;
        t.kind = 'b';
        t.pos = {static_cast<int>(p.x), static_cast<int>(p.y), static_cast<int>(p.z)};
        if (blockEntityKindOf(s.registry_->type(s.renderer_.level().block(t.pos[0], t.pos[1], t.pos[2])).name) == StorageKind::None) {
            fail(tr("commands.data.block.invalid"));
            return std::nullopt;
        }
        (void)s.masterData(t.pos[0], t.pos[1], t.pos[2]);  // (a command, structure or jigsaw block nobody opened yet: its defaults)
        return t;
    }
    const SelectorPtr selRead = selector(text);
    const Selector& sel = *selRead;
    if (!selectorOptionsKnown(sel)) return std::nullopt;
    const std::vector<Found> found = entities(sel, true);
    if (found.empty()) {
        fail(tr("argument.entity.notfound.entity"));
        return std::nullopt;
    }
    if (found.size() > 1) {
        fail(tr("argument.entity.toomany"));
        return std::nullopt;
    }
    t.kind = 'e';
    t.mob = found[0].mob;
    const Mob* m = t.mob != 0 && s.mobSim_ ? s.mobSim_->find(t.mob) : nullptr;
    t.name = t.mob >= kItem ? nameOf(t.mob) : m == nullptr ? s.services_.playerName : tr("entity.minecraft." + std::string(m->species->id));
    return t;
}

// The same of an item lying about. (All of it, whatever is asked for: it is small, but for the item's own.)
NbtTag CommandRunner::itemNbt(const ItemEntity& e, const NbtTag* only) {
    const auto real = [](NbtTag::Type type, double v) {
        NbtTag t;
        t.type = type;
        t.real = v;
        return t;
    };
    const auto three = [&](double a, double b, double c) { return NbtTag::ofList({real(NbtTag::Type::Double, a), real(NbtTag::Type::Double, b), real(NbtTag::Type::Double, c)}); };
    NbtTag t = NbtTag::compound();
    std::vector<NbtTag> tags;
    for (const std::string& tag : e.tags) tags.push_back(NbtTag::ofString(tag));
    t.put("Tags", NbtTag::ofList(std::move(tags)));
    t.put("Pos", three(e.x, e.y, e.z)).put("Motion", three(e.vx, e.vy, e.vz)).put("Rotation", NbtTag::ofList({real(NbtTag::Type::Float, e.yaw), real(NbtTag::Type::Float, e.pitch)}));
    if (e.marker) {
        t.put("id", NbtTag::ofString("minecraft:marker"));
        if (only == nullptr || only->contains("data")) t.put("data", *e.marker);
        return t;
    }
    t.put("id", NbtTag::ofString("minecraft:item")).put("Age", NbtTag::ofInteger(NbtTag::Type::Short, e.age)).put("PickupDelay", NbtTag::ofInteger(NbtTag::Type::Short, e.pickupDelay));
    t.put("Health", NbtTag::ofInteger(NbtTag::Type::Short, e.health)).put("Fire", NbtTag::ofInteger(NbtTag::Type::Short, e.burn)).put("OnGround", NbtTag::ofBool(e.onGround));
    if (only == nullptr || only->contains("Item")) {
        t.put("Item", gameItem(e.stack));
    }
    return t;
}

// What an entity's saveWithoutId gives, for the parts Falcon keeps.
NbtTag CommandRunner::entityNbt(bool isPlayer, const Mob* m, const NbtTag* only) {
    const auto want = [&](const char* key) { return only == nullptr || only->type != NbtTag::Type::Compound || only->contains(key); };
    const auto dbl = [](double v) {
        NbtTag t;
        t.type = NbtTag::Type::Double;
        t.real = v;
        return t;
    };
    const auto flt = [](double v) {
        NbtTag t;
        t.type = NbtTag::Type::Float;
        t.real = v;
        return t;
    };
    const auto list = [](std::vector<NbtTag> items) { return NbtTag::ofList(std::move(items)); };
    const auto item = [](const ItemStack& st, int slot) {
        NbtTag t = NbtTag::compound();
        if (slot >= 0) t.put("Slot", NbtTag::ofInteger(NbtTag::Type::Byte, slot));
        t.put("id", NbtTag::ofString("minecraft:" + st.type().name)).put("count", NbtTag::ofInteger(NbtTag::Type::Int, st.count));
        if (!st.components.empty()) {
            if (const auto c = parseSnbt(st.components.front() == '[' ? "{}" : st.components)) t.put("components", *c);
        }
        return t;
    };
    NbtTag t = NbtTag::compound();
    if (isPlayer) {
        const Player& p = s.player_;
        if (want("Pos")) t.put("Pos", list({dbl(p.x), dbl(p.y), dbl(p.z)}));
        if (want("Motion")) t.put("Motion", list({dbl(p.vx), dbl(p.vy), dbl(p.vz)}));
        if (want("Rotation")) t.put("Rotation", list({flt(p.yaw), flt(p.pitch)}));
        t.put("Health", flt(s.vitals_.health)).put("FoodLevel", NbtTag::ofInteger(NbtTag::Type::Int, s.vitals_.food)).put("foodSaturationLevel", flt(s.vitals_.saturation));
        t.put("XpLevel", NbtTag::ofInteger(NbtTag::Type::Int, s.vitals_.level)).put("XpP", flt(s.vitals_.progress));
        t.put("SelectedItemSlot", NbtTag::ofInteger(NbtTag::Type::Int, s.inventory_.selected)).put("OnGround", NbtTag::ofBool(p.onGround));
        t.put("Air", NbtTag::ofInteger(NbtTag::Type::Short, s.airSupply_)).put("playerGameType", NbtTag::ofInteger(NbtTag::Type::Int, s.info_.gameType));
        static const char* const kDims[3] = {"minecraft:overworld", "minecraft:the_nether", "minecraft:the_end"};
        t.put("Dimension", NbtTag::ofString(kDims[std::clamp(s.dimension_, 0, 2)]));
        if (want("SelectedItem") && !s.inventory_.selectedItem().isEmpty()) t.put("SelectedItem", item(s.inventory_.selectedItem(), -1));
        if (want("Inventory")) {
            std::vector<NbtTag> inv;
            for (int k = 0; k < 36; ++k) {
                if (!s.inventory_.item(k).isEmpty()) inv.push_back(item(s.inventory_.item(k), k));
            }
            t.put("Inventory", list(std::move(inv)));
        }
        NbtTag equipment = NbtTag::compound();
        static const std::pair<const char*, int> kWorn[5] = {{"head", Inventory::kHead}, {"chest", Inventory::kChest}, {"legs", Inventory::kLegs}, {"feet", Inventory::kFeet}, {"offhand", Inventory::kOffhand}};
        for (const auto& [slot, index] : kWorn) {
            if (want("equipment") && !s.inventory_.item(index).isEmpty()) equipment.put(slot, item(s.inventory_.item(index), -1));
        }
        if (want("equipment")) t.put("equipment", std::move(equipment));
    } else {
        t.put("id", NbtTag::ofString("minecraft:" + std::string(m->species->id)));
        if (want("Pos")) t.put("Pos", list({dbl(m->x), dbl(m->y), dbl(m->z)}));
        if (want("Motion")) t.put("Motion", list({dbl(m->vx), dbl(m->vy), dbl(m->vz)}));
        if (want("Rotation")) t.put("Rotation", list({flt(m->yaw), flt(0.0)}));
        t.put("Health", flt(m->health)).put("OnGround", NbtTag::ofBool(m->onGround)).put("Age", NbtTag::ofInteger(NbtTag::Type::Int, m->growth));
        t.put("Fire", NbtTag::ofInteger(NbtTag::Type::Short, m->burn)).put("PersistenceRequired", NbtTag::ofBool(m->persistent));
        if (!m->customName.empty()) t.put("CustomName", NbtTag::ofString(m->customName)).put("CustomNameVisible", NbtTag::ofBool(m->customNameVisible));
        if (m->noAi) t.put("NoAI", NbtTag::ofBool(true));
        if (m->cartItems && want("Items")) {
            std::vector<NbtTag> held;
            for (int i = 0; i < m->cartItems->size(); ++i) {
                if (!m->cartItems->item(i).isEmpty()) held.push_back(item(m->cartItems->item(i), i));
            }
            t.put("Items", list(std::move(held)));
        }
        NbtTag uuid;
        uuid.type = NbtTag::Type::IntArray;
        uuid.numbers = {static_cast<std::int32_t>(m->uuid >> 32), static_cast<std::int32_t>(m->uuid & 0xFFFFFFFF), static_cast<std::int32_t>(0x80000000u), static_cast<std::int32_t>(m->uuid & 0xFFFF)};
        t.put("UUID", std::move(uuid));
        NbtTag equipment = NbtTag::compound();
        static const char* const kGear[6] = {"head", "chest", "legs", "feet", "mainhand", "offhand"};
        for (std::size_t g = 0; g < 6; ++g) {
            if (!want("equipment")) break;
            if (const ItemStack worn = gearStack(*m, g); !worn.isEmpty()) equipment.put(kGear[g], item(worn, -1));
        }
        if (want("equipment")) t.put("equipment", std::move(equipment));
    }
    if (want("Tags")) {
        std::vector<NbtTag> tags;
        for (const std::string& tag : isPlayer ? s.playerTags_ : m->tags) tags.push_back(NbtTag::ofString(tag));
        t.put("Tags", list(std::move(tags)));
    }
    return t;
}

NbtTag* CommandRunner::storageOf(const DataTarget& t) {
    if (t.kind != 's') return nullptr;
    for (auto& [id, data] : s.commandStorage_.fields) {
        if (id == t.id) return &data;
    }
    return nullptr;
}

NbtTag& CommandRunner::lookAt(const DataTarget& t, NbtTag& room, const NbtPath* path) {
    if (NbtTag* const kept = storageOf(t)) return *kept;
    if (t.kind == 'e' && path != nullptr && !path->firstKey().empty()) {
        const Mob* const m = t.mob != 0 && s.mobSim_ ? s.mobSim_->find(t.mob) : nullptr;
        NbtTag only = NbtTag::compound();
        only.put(path->firstKey(), NbtTag());
        if (const ItemEntity* const e = itemOf(t.mob)) return room = itemNbt(*e, &only);
        return room = entityNbt(m == nullptr, m, &only);
    }
    return room = readData(t);
}

NbtTag CommandRunner::readData(const DataTarget& t) {
    if (t.kind == 's') {
        const NbtTag* had = s.commandStorage_.get(t.id);
        return had != nullptr ? *had : NbtTag::compound();
    }
    if (t.kind == 'b') {
        NbtTag out = NbtTag::compound();
        out.put("x", NbtTag::ofInteger(NbtTag::Type::Int, t.pos[0])).put("y", NbtTag::ofInteger(NbtTag::Type::Int, t.pos[1])).put("z", NbtTag::ofInteger(NbtTag::Type::Int, t.pos[2]));
        if (BlockStorage* storage = s.storages_.find(t.pos)) {
            std::vector<NbtTag> items;
            for (int k = 0; k < storage->items.size(); ++k) {
                const ItemStack& st = storage->items.item(k);
                if (st.isEmpty()) continue;
                NbtTag e = NbtTag::compound();
                e.put("Slot", NbtTag::ofInteger(NbtTag::Type::Byte, k));
                for (auto& [key, value] : stackToNbt(st).fields) e.put(key, std::move(value));
                e.put("id", NbtTag::ofString("minecraft:" + st.type().name));
                items.push_back(std::move(e));
            }
            if (storage->items.size() > 0) out.put("Items", NbtTag::ofList(std::move(items)));
            for (const auto& [key, value] : storage->data.fields) out.put(key, value);
        }
        return out;
    }
    if (const ItemEntity* const e = itemOf(t.mob)) return itemNbt(*e);
    const Mob* m = t.mob != 0 && s.mobSim_ ? s.mobSim_->find(t.mob) : nullptr;
    return entityNbt(m == nullptr, m);
}

// Puts changed data back: all of a storage; a block entity's Items and its other data; a mob's Pos, Motion, Rotation, Health, Age, Fire,
// PersistenceRequired and Tags. The player's data cannot be changed (the game's "Unable to modify player data").
bool CommandRunner::writeData(const DataTarget& t, NbtTag data) {
    if (t.kind == 's') {
        s.commandStorage_.put(t.id, std::move(data));
        return true;
    }
    if (t.kind == 'b') {
        BlockStorage& storage = s.storages_.ensure(t.pos, blockEntityKindOf(s.registry_->type(s.renderer_.level().block(t.pos[0], t.pos[1], t.pos[2])).name));
        for (const auto& [key, value] : data.fields) {
            if (key == "Items") {
                for (int k = 0; k < storage.items.size(); ++k) storage.items.item(k) = ItemStack();
                for (const NbtTag& e : value.items) {
                    const int slot = static_cast<int>(e.getInt("Slot"));
                    if (slot < 0 || slot >= storage.items.size()) continue;
                    NbtTag plain = e;
                    plain.put("id", NbtTag::ofString(stripNamespace(e.getString("id"))));
                    storage.items.item(slot) = stackFromNbt(plain);
                }
            } else if (key != "x" && key != "y" && key != "z" && key != "id") {
                storage.data.put(key, value);
            }
        }
        if (storage.kind == StorageKind::Skull) {  // (another head: its skin is looked up anew)
            std::erase_if(storage.data.fields, [](const auto& f) { return f.first == "skin" || f.first == "skin_of"; });
            s.wantHeadSkin(storage);
        }
        s.renderer_.remeshBlock(t.pos[0], t.pos[1], t.pos[2]);  // (a sign's text, a banner's patterns)
        return true;
    }
    const auto three = [&](const char* key, double& a, double& b, double& c) {
        if (const NbtTag* l = data.get(key); l != nullptr && l->items.size() == 3) a = nbtNumber(l->items[0]), b = nbtNumber(l->items[1]), c = nbtNumber(l->items[2]);
    };
    if (ItemEntity* const e = itemOf(t.mob)) {
        three("Pos", e->x, e->y, e->z);
        three("Motion", e->vx, e->vy, e->vz);
        const auto number = [&](const char* key, int& to) {
            if (const NbtTag* n = data.get(key)) to = static_cast<int>(nbtNumber(*n));
        };
        number("Age", e->age), number("PickupDelay", e->pickupDelay), number("Health", e->health), number("Fire", e->burn);
        if (const NbtTag* r = data.get("Rotation"); r != nullptr && r->items.size() == 2) e->yaw = static_cast<float>(nbtNumber(r->items[0])), e->pitch = static_cast<float>(nbtNumber(r->items[1]));
        if (const NbtTag* own = data.get("data"); own != nullptr && e->marker) *e->marker = *own;
        if (const NbtTag* stack = data.get("Item"); stack != nullptr && !e->marker) {
            if (ItemStack made = stackFromGame(*stack); !made.isEmpty()) e->stack = std::move(made);
        }
        if (const NbtTag* tags = data.get("Tags")) {
            e->tags.clear();
            for (const NbtTag& tag : tags->items) e->tags.push_back(tag.text);
        }
        return true;
    }
    Mob* m = t.mob != 0 && s.mobSim_ ? s.mobSim_->find(t.mob) : nullptr;
    if (m == nullptr) {
        fail(tr("commands.data.entity.invalid"));
        return false;
    }
    three("Pos", m->x, m->y, m->z);
    three("Motion", m->vx, m->vy, m->vz);
    if (const NbtTag* r = data.get("Rotation"); r != nullptr && !r->items.empty()) m->yaw = static_cast<float>(nbtNumber(r->items[0]));
    if (const NbtTag* h = data.get("Health")) m->health = static_cast<float>(nbtNumber(*h));
    if (const NbtTag* p = data.get("powered")) m->charged = nbtNumber(*p) != 0.0;  // (a charged creeper)
    if (const NbtTag* c = data.get("Color"); c != nullptr && std::string_view(m->species->id) == "sheep") m->color = static_cast<int>(nbtNumber(*c)) & 15;
    if (const NbtTag* t = data.get("Type"); t != nullptr && std::string_view(m->species->id) == "mooshroom") m->variant = t->text == "brown" ? "brown" : "red";
    if (const NbtTag* a = data.get("Age")) m->growth = static_cast<int>(nbtNumber(*a));
    if (const NbtTag* f = data.get("Fire")) m->burn = static_cast<int>(nbtNumber(*f));
    if (const NbtTag* p = data.get("PersistenceRequired")) m->persistent = nbtNumber(*p) != 0.0;
    if (const NbtTag* n = data.get("CustomName")) {  // (a plain string, or a text component: its "text")
        m->customName = n->type == NbtTag::Type::String ? n->text : n->getString("text");
        if (!m->customName.empty()) m->persistent = true;
    }
    if (const NbtTag* v = data.get("CustomNameVisible")) m->customNameVisible = nbtNumber(*v) != 0.0;
    if (const NbtTag* v = data.get("NoAI")) m->noAi = nbtNumber(*v) != 0.0;
    if (const NbtTag* items = data.get("Items"); items != nullptr && m->cartItems) setCartItems(*m, *items);
    if (const NbtTag* tags = data.get("Tags")) {
        m->tags.clear();
        for (const NbtTag& tag : tags->items) m->tags.push_back(tag.text);
    }
    return true;
}

// DataCommands: get (whole, at a path, scaled), merge, modify (set, merge, append, prepend, insert; from value, another target's path, or a
// string's part), remove.
void CommandRunner::dataCommand() {
    std::vector<std::string> kinds;  // (the target's kind word, then the source's)
    for (const std::string& l : literals) {
        if (l == "entity" || l == "block" || l == "storage") kinds.push_back(l);
    }
    if (kinds.empty()) return;
    const auto target = dataTarget(kinds[0], arg("target"));
    if (!target) return;
    NbtTag room;
    // (a storage is changed where it is: a pack keeps all it knows in one and writes to it many times a tick, and each time it was copied whole three times)
    NbtTag* const kept = storageOf(*target);
    const auto modifiedMessage = [&] {
        if (target->kind == 's') return say(tr("commands.data.storage.modified", {target->id}));
        if (target->kind == 'b') return say(tr("commands.data.block.modified", {std::to_string(target->pos[0]), std::to_string(target->pos[1]), std::to_string(target->pos[2])}));
        say(tr("commands.data.entity.modified", {target->name}));
    };
    const auto pathOf = [&](const std::string& text) -> std::optional<NbtPath> {
        auto path = NbtPath::parse(text);
        if (!path) fail(tr("arguments.nbtpath.node.invalid"));
        return path;
    };
    if (has("get")) {
        if (find("path") == nullptr) {
            const NbtTag& data = lookAt(*target, room);
            const std::string text = silent() ? std::string() : toSnbt(data);
            result = static_cast<int>(data.fields.size());
            if (target->kind == 's') return say(tr("commands.data.storage.query", {target->id, text}));
            if (target->kind == 'b') return say(tr("commands.data.block.query", {std::to_string(target->pos[0]), std::to_string(target->pos[1]), std::to_string(target->pos[2]), text}));
            return say(tr("commands.data.entity.query", {target->name, text}));
        }
        const auto path = pathOf(arg("path"));
        if (!path) return;
        const std::vector<NbtTag*> found = path->get(lookAt(*target, room, &*path));
        if (found.empty()) return fail(tr("arguments.nbtpath.nothing_found", {path->text()}));
        if (found.size() > 1) return fail(tr("commands.data.get.multiple"));
        const NbtTag& tag = *found[0];
        if (find("scale") != nullptr) {
            if (!tag.isNumber()) return fail(tr("commands.data.get.invalid", {path->text()}));
            const double scale = std::atof(arg("scale").c_str());
            result = static_cast<int>(std::floor(nbtNumber(tag) * scale));
            const std::string v = std::to_string(result), sc = arg("scale");
            if (target->kind == 's') return say(tr("commands.data.storage.get", {path->text(), target->id, sc, v}));
            if (target->kind == 'b') return say(tr("commands.data.block.get", {path->text(), std::to_string(target->pos[0]), std::to_string(target->pos[1]), std::to_string(target->pos[2]), sc, v}));
            return say(tr("commands.data.entity.get", {path->text(), target->name, sc, v}));
        }
        // getSingleTag: a number's value, a string's length, a list's or compound's size
        result = tag.isNumber() ? static_cast<int>(std::floor(nbtNumber(tag))) : tag.type == NbtTag::Type::String ? static_cast<int>(tag.text.size())
                 : tag.type == NbtTag::Type::List ? static_cast<int>(tag.items.size()) : static_cast<int>(tag.fields.size() + tag.numbers.size());
        const std::string text = silent() ? std::string() : toSnbt(tag);
        if (target->kind == 's') return say(tr("commands.data.storage.query", {target->id, text}));
        if (target->kind == 'b') return say(tr("commands.data.block.query", {std::to_string(target->pos[0]), std::to_string(target->pos[1]), std::to_string(target->pos[2]), text}));
        return say(tr("commands.data.entity.query", {target->name, text}));
    }
    // CompoundTag.merge: compounds into compounds, everything else replaced. Whether that changed anything.
    const std::function<bool(NbtTag&, const NbtTag&)> merge = [&](NbtTag& into, const NbtTag& from) {
        bool changed = false;
        for (const auto& [key, value] : from.fields) {
            bool done = false;
            for (auto& [k, v] : into.fields) {
                if (k != key) continue;
                if (v.type == NbtTag::Type::Compound && value.type == NbtTag::Type::Compound) changed = merge(v, value) || changed;
                else if (!(v == value)) v = value, changed = true;
                done = true;
            }
            if (!done) into.fields.emplace_back(key, value), changed = true;
        }
        return changed;
    };
    if (has("merge") && find("targetPath") == nullptr) {
        const auto patch = parseSnbt(arg("nbt"));
        if (!patch) return fail("Invalid NBT");
        NbtTag& data = kept != nullptr ? *kept : (room = readData(*target));
        if (!merge(data, *patch)) return fail(tr("commands.data.merge.failed"));
        if (kept == nullptr && !writeData(*target, std::move(room))) return;
        return modifiedMessage();
    }
    if (has("remove")) {
        const auto path = pathOf(arg("path"));
        if (!path) return;
        const int removed = path->remove(kept != nullptr ? *kept : (room = readData(*target)));
        if (removed == 0) return fail(tr("arguments.nbtpath.nothing_found", {path->text()}));
        result = removed;
        if (kept == nullptr && !writeData(*target, std::move(room))) return;
        return modifiedMessage();
    }
    // modify <targetPath> (set|merge|append|prepend|insert <index>) (value <nbt> | from <kind> <source> [<sourcePath>] | string <kind> <source> [<sourcePath> [<start> [<end>]]])
    const auto targetPath = pathOf(arg("targetPath"));
    if (!targetPath) return;
    std::vector<NbtTag> values;
    if (has("value")) {
        const auto v = parseSnbt(arg("value"));
        if (!v) return fail("Invalid NBT");
        values.push_back(*v);
    } else if (has("from") || has("string")) {
        if (kinds.size() < 2) return;
        const auto source = dataTarget(kinds[1], arg("source"));
        if (!source) return;
        NbtTag sourceRoom;
        if (find("sourcePath") != nullptr) {
            const auto sp = pathOf(arg("sourcePath"));
            if (!sp) return;
            for (NbtTag* v : sp->get(lookAt(*source, sourceRoom, &*sp))) values.push_back(*v);
            if (values.empty()) return fail(tr("arguments.nbtpath.nothing_found", {sp->text()}));
        } else {
            values.push_back(lookAt(*source, sourceRoom));
        }
        if (has("string")) {  // (the text of each, cut from start to end)
            for (NbtTag& v : values) {
                std::string text = v.type == NbtTag::Type::String ? v.text : toSnbt(v);
                const int size = static_cast<int>(text.size());
                int start = find("start") != nullptr ? std::atoi(arg("start").c_str()) : 0, end = find("end") != nullptr ? std::atoi(arg("end").c_str()) : size;
                if (start < 0) start += size;
                if (end < 0) end += size;
                if (start < 0 || end > size || start > end) return fail(tr("commands.data.modify.invalid_substring", {std::to_string(start), std::to_string(end)}));
                v = NbtTag::ofString(text.substr(static_cast<std::size_t>(start), static_cast<std::size_t>(end - start)));
            }
        }
    } else {
        return unsupported("/data modify ... " + (literals.empty() ? std::string() : literals.back()));
    }
    // The change made to the tags at the path; nullopt: refused (nothing was changed yet, or in a copy).
    const auto change = [&](const std::vector<NbtTag*>& all) -> std::optional<bool> {
        bool changed = false;
        for (NbtTag* at : all) {
            if (has("set")) {
                if (!(*at == values.front())) *at = values.front(), changed = true;
            } else if (has("merge")) {
                if (at->type == NbtTag::Type::End) *at = NbtTag::compound(), changed = true;
                if (at->type != NbtTag::Type::Compound || values.front().type != NbtTag::Type::Compound) return fail(tr("commands.data.modify.expected_object", {toSnbt(values.front())})), std::nullopt;
                changed = merge(*at, values.front()) || changed;
            } else {  // append, prepend, insert <index>
                if (at->type == NbtTag::Type::End) at->type = NbtTag::Type::List, changed = true;
                if (at->type != NbtTag::Type::List) return fail(tr("commands.data.modify.expected_list", {toSnbt(*at)})), std::nullopt;
                int index = has("append") ? static_cast<int>(at->items.size()) : has("prepend") ? 0 : std::atoi(arg("index").c_str());
                if (index < 0) index += static_cast<int>(at->items.size()) + 1;
                if (index < 0 || index > static_cast<int>(at->items.size())) return fail(tr("commands.data.modify.invalid_index", {std::to_string(index)})), std::nullopt;
                at->items.insert(at->items.begin() + index, values.begin(), values.end());
                changed = changed || !values.empty();
            }
        }
        return changed;
    };
    if (kept != nullptr && targetPath->onlyKeys()) {
        if (const std::vector<NbtTag*> there = targetPath->get(*kept); there.size() == 1) {
            const std::optional<bool> changed = change(there);
            if (!changed) return;
            return *changed ? modifiedMessage() : fail(tr("commands.data.merge.failed"));
        }
    }
    const NbtTag before = kept != nullptr ? NbtTag() : readData(*target);
    room = kept != nullptr ? *kept : before;
    if (!change(targetPath->getOrCreate(room))) return;
    if (room == (kept != nullptr ? *kept : before)) return fail(tr("commands.data.merge.failed"));
    if (!writeData(*target, std::move(room))) return;
    modifiedMessage();
}

// TeamCommand: add, remove, empty, join, leave, list, modify (displayName, color, friendlyFire, seeFriendlyInvisibles, nametagVisibility,
// deathMessageVisibility, collisionRule, prefix, suffix). A text component is kept as its plain text.
void CommandRunner::teamCommand() {
    Scoreboard& b = s.scoreboard_;
    const std::string name = arg("team");
    const auto plain = [&](const std::string& component) {
        const StyledText styled = parseChatComponentJson(component);
        return styled.empty() ? component : plainText(styled);
    };
    const auto shown = [](const Team& t) { return "[" + t.displayName + "]"; };
    if (has("add")) {
        if (b.team(name) != nullptr) return fail(tr("commands.team.add.duplicate"));
        Team t;
        t.name = name;
        t.displayName = find("displayName") != nullptr ? plain(arg("displayName")) : name;
        b.teams.push_back(t);
        return say(tr("commands.team.add.success", {shown(t)}));
    }
    if (has("list") && find("team") == nullptr) {
        if (b.teams.empty()) return say(tr("commands.team.list.teams.empty"));
        std::string all;
        for (const Team& t : b.teams) all += (all.empty() ? "" : ", ") + shown(t);
        return say(tr("commands.team.list.teams.success", {std::to_string(b.teams.size()), all}));
    }
    if (has("leave")) {
        const std::vector<Holder> who = holders(arg("members"));
        if (who.empty()) return;
        int left = 0;
        for (const Holder& h : who) left += b.leaveTeam(h.name) ? 1 : 0;
        return say(who.size() == 1 ? tr("commands.team.leave.success.single", {who[0].shown}) : tr("commands.team.leave.success.multiple", {std::to_string(who.size())}));
    }
    Team* t = b.team(name);
    if (t == nullptr) return fail(tr("team.notFound", {name}));
    if (has("remove")) {
        const std::string was = shown(*t);
        b.teams.erase(b.teams.begin() + (t - b.teams.data()));
        return say(tr("commands.team.remove.success", {was}));
    }
    if (has("empty")) {
        if (t->members.empty()) return fail(tr("commands.team.empty.unchanged"));
        const std::size_t n = t->members.size();
        t->members.clear();
        return say(tr("commands.team.empty.success", {std::to_string(n), shown(*t)}));
    }
    if (has("list")) {
        if (t->members.empty()) return say(tr("commands.team.list.members.empty", {shown(*t)}));
        std::string all;
        for (const std::string& m : t->members) all += (all.empty() ? "" : ", ") + m;
        return say(tr("commands.team.list.members.success", {shown(*t), std::to_string(t->members.size()), all}));
    }
    if (has("join")) {  // (no members: whoever runs it)
        const std::vector<Holder> who = holders(find("members") != nullptr ? arg("members") : "@s");
        if (who.empty()) return;
        for (const Holder& h : who) {
            b.leaveTeam(h.name);
            b.team(name)->members.push_back(h.name);
        }
        t = b.team(name);
        return say(who.size() == 1 ? tr("commands.team.join.success.single", {who[0].shown, shown(*t)}) : tr("commands.team.join.success.multiple", {std::to_string(who.size()), shown(*t)}));
    }
    // modify
    const auto setWord = [&](std::string& field, const char* option, const std::vector<std::string>& choices) {
        for (const std::string& c : choices) {
            if (!has(c)) continue;
            if (field == c) return fail(tr(std::string("commands.team.option.") + option + ".unchanged"));
            field = c;
            return say(tr(std::string("commands.team.option.") + option + ".success", {shown(*t), c}));
        }
    };
    const auto setFlag = [&](bool& field, const char* option) {
        const bool v = arg("allowed") == "true";
        if (field == v) return fail(tr(std::string("commands.team.option.") + option + (v ? ".alreadyEnabled" : ".alreadyDisabled")));
        field = v;
        say(tr(std::string("commands.team.option.") + option + (v ? ".enabled" : ".disabled"), {shown(*t)}));
    };
    if (has("displayName")) {
        const std::string v = plain(arg("displayName"));
        if (t->displayName == v) return fail(tr("commands.team.option.name.unchanged"));
        t->displayName = v;
        return say(tr("commands.team.option.name.success", {shown(*t)}));
    }
    if (has("color")) {
        if (has("reset")) {
            t->color = "reset";
            return say(tr("commands.team.option.color.clear.success", {shown(*t)}));
        }
        const std::string v = arg("value");
        if (t->color == v) return fail(tr("commands.team.option.color.unchanged"));
        t->color = v;
        return say(tr("commands.team.option.color.success", {shown(*t), v}));
    }
    if (has("friendlyFire")) return setFlag(t->friendlyFire, "friendlyfire");
    if (has("seeFriendlyInvisibles")) return setFlag(t->seeFriendlyInvisibles, "seeFriendlyInvisibles");
    if (has("nametagVisibility")) return setWord(t->nametagVisibility, "nametagVisibility", {"always", "never", "hideForOtherTeams", "hideForOwnTeam"});
    if (has("deathMessageVisibility")) return setWord(t->deathMessageVisibility, "deathMessageVisibility", {"always", "never", "hideForOtherTeams", "hideForOwnTeam"});
    if (has("collisionRule")) return setWord(t->collisionRule, "collisionRule", {"always", "never", "pushOtherTeams", "pushOwnTeam"});
    if (has("prefix")) {
        t->prefix = plain(arg("prefix"));
        return say(tr("commands.team.option.prefix.success", {t->prefix}));
    }
    if (has("suffix")) {
        t->suffix = plain(arg("suffix"));
        return say(tr("commands.team.option.suffix.success", {t->suffix}));
    }
}

// TagCommand: add <name>, remove <name>, list for the entities the selector finds (the player and the mobs).
void CommandRunner::tagCommand() {
    const SelectorPtr selRead = selector(arg("targets"));
    const Selector& sel = *selRead;
    if (!selectorOptionsKnown(sel)) return;
    const std::vector<Found> found = entities(sel, true);
    if (found.empty()) return fail(tr("argument.entity.notfound.entity"));
    const auto tagsOf = [&](const Found& f) -> std::vector<std::string>* {
        if (f.mob == 0) return &s.playerTags_;
        if (ItemEntity* e = itemOf(f.mob)) return &e->tags;
        Mob* m = s.mobSim_ ? s.mobSim_->find(f.mob) : nullptr;
        return m != nullptr ? &m->tags : nullptr;
    };
    const auto nameOf = [&](const Found& f) { return this->nameOf(f.mob); };
    const std::string tag = arg("name");
    if (has("add") || has("remove")) {
        const bool adding = has("add");
        int changed = 0;
        for (const Found& f : found) {
            std::vector<std::string>* tags = tagsOf(f);
            if (tags == nullptr) continue;
            const auto it = std::find(tags->begin(), tags->end(), tag);
            if (adding && it == tags->end() && tags->size() < 1024) tags->push_back(tag), ++changed;
            else if (!adding && it != tags->end()) tags->erase(it), ++changed;
        }
        if (changed == 0) return fail(tr(adding ? "commands.tag.add.failed" : "commands.tag.remove.failed"));
        const std::string kind = adding ? "commands.tag.add.success." : "commands.tag.remove.success.";
        return say(found.size() == 1 ? tr(kind + "single", {tag, nameOf(found[0])}) : tr(kind + "multiple", {tag, std::to_string(found.size())}));
    }
    std::vector<std::string> all;  // list
    for (const Found& f : found) {
        if (const std::vector<std::string>* tags = tagsOf(f)) {
            for (const std::string& t : *tags) {
                if (std::find(all.begin(), all.end(), t) == all.end()) all.push_back(t);
            }
        }
    }
    std::string joined;
    for (const std::string& t : all) joined += (joined.empty() ? "" : ", ") + t;
    if (found.size() == 1) {
        if (all.empty()) return say(tr("commands.tag.list.single.empty", {nameOf(found[0])}));
        return say(tr("commands.tag.list.single.success", {nameOf(found[0]), std::to_string(all.size()), joined}));
    }
    if (all.empty()) return say(tr("commands.tag.list.multiple.empty", {std::to_string(found.size())}));
    say(tr("commands.tag.list.multiple.success", {std::to_string(found.size()), std::to_string(all.size()), joined}));
}

void CommandRunner::kill() {
    const std::string text = find("targets") != nullptr ? arg("targets") : "@s";
    const SelectorPtr selRead = selector(text);
    const Selector& sel = *selRead;
    if (!selectorOptionsKnown(sel)) return;
    int killed = 0;
    std::string lastName;
    if ((sel.kind == 's' && src.mob >= kItem) || sel.kind == 'e' || sel.kind == 'n') {
        std::vector<Found> found = entities(sel, true);
        std::erase_if(found, [](const Found& f) { return f.mob < kItem; });
        for (const Found& f : found) {
            if (ItemEntity* item = itemOf(f.mob)) lastName = nameOf(f.mob), item->stack = ItemStack(), item->marker.reset(), ++killed;
        }
    }
    const bool asMob = sel.kind == 's' && src.mob != 0;  // (/execute as a mob run kill @s)
    const bool everything = sel.kind == 'e' || sel.kind == 'n';
    const auto limitIt = sel.options.find("limit");
    const int limit = limitIt != sel.options.end() ? std::atoi(limitIt->second.c_str()) : 1 << 30;
    if (picksPlayer(text, false) && killed < limit) {
        if (!s.dead_) {
            s.vitals_.health = 0.0f;
            s.hurtCause_ = "genericKill";
            s.hurtByMob_ = false;
            s.die();
        }
        ++killed;
        lastName = s.services_.playerName;
    }
    if (asMob && s.mobSim_) {
        if (Mob* mob = s.mobSim_->find(src.mob); mob != nullptr && !mob->dead() && typePasses(sel, mob->species->id) &&
                                                 optionsPass(sel, false, mob, mob->x, mob->y, mob->z, mob->width, mob->height, mob->yaw, 0.0f)) {
            mob->invulnerable = 0;
            s.mobSim_->hurt(mob->id, 1.0e6f, mob->x, mob->z, 0.0f, false);
            ++killed;
            lastName = tr("entity.minecraft." + std::string(mob->species->id));
        }
    }
    if (everything) {
        if (s.physics_) {
            if (typePasses(sel, "tnt")) {
                const int n = s.physics_->killTnt([&](const PrimedTnt& e) { return killed < limit && distancePasses(sel, e.x, e.y, e.z); });
                killed += n;
                if (n > 0) lastName = tr("entity.minecraft.tnt");
            }
            if (typePasses(sel, "falling_block")) {
                const int n = s.physics_->killFalling([&](const FallingBlock& e) { return killed < limit && distancePasses(sel, e.x, e.y, e.z); });
                killed += n;
                if (n > 0) lastName = tr("entity.minecraft.falling_block");
            }
        }
        if (s.mobSim_) {  // the mobs: each is killed as a blow from nowhere would (drops and all)
            for (Mob& mob : s.mobSim_->mobs()) {
                if (mob.dead() || killed >= limit || !typePasses(sel, mob.species->id) || !distancePasses(sel, mob.x, mob.y, mob.z) ||
                    !optionsPass(sel, false, &mob, mob.x, mob.y, mob.z, mob.width, mob.height, mob.yaw, 0.0f)) {
                    continue;
                }
                mob.invulnerable = 0;
                s.mobSim_->hurt(mob.id, 1.0e6f, mob.x, mob.z, 0.0f, false);
                ++killed;
                lastName = tr("entity.minecraft." + std::string(mob.species->id));
            }
        }
    }
    if (killed == 0) return fail(tr("argument.entity.notfound.entity"));
    result = killed;
    say(killed == 1 ? tr("commands.kill.success.single", {lastName}) : tr("commands.kill.success.multiple", {std::to_string(killed)}));
}

void CommandRunner::gamemode() {
    const std::string mode = arg("gamemode");
    const int type = mode == "survival" ? 0 : mode == "creative" ? 1 : mode == "adventure" ? 2 : 3;
    if (find("target") != nullptr && !picksPlayer(arg("target"))) return;
    s.setGameType(type);
    say(tr("commands.gamemode.success.self", {tr("gameMode." + mode)}));
}

void CommandRunner::teleport() {
    // teleport <location> | <destination> | <targets> <location> | <targets> <destination>, then optionally a rotation or something to face
    std::vector<int> who;
    if (find("targets") == nullptr) who.push_back(src.mob);
    else {
        const SelectorPtr selRead = selector(arg("targets"));
        const Selector& sel = *selRead;
        if (!selectorOptionsKnown(sel)) return;
        for (const Found& e : entities(sel, true)) who.push_back(e.mob);
        if (who.empty()) return fail(tr("argument.entity.notfound.entity"));
    }
    if (who[0] < 0) return fail(tr("permissions.requires.entity"));
    Pos target;
    std::optional<float> yaw, pitch;
    std::string toName;
    int dimension = src.dimension;
    if (find("location") != nullptr) {
        target = position(arg("location"), false);
        if (!target.ok) return;
    } else {
        const auto dest = oneEntity(arg("destination"), true);
        if (!dest) return;
        target = {dest->x, dest->y, dest->z, true};
        yaw = dest->yaw, pitch = dest->pitch;
        toName = nameOf(dest->mob);
        dimension = -1;  // (whoever it is, it is here)
    }
    if (target.y < kMinY - 64 || target.y > kMaxY + 64) return fail(tr("commands.teleport.invalidPosition"));
    if (const std::string* rotation = find("rotation")) {
        const std::size_t space = rotation->find(' ');
        const auto turn = [](const std::string& w, float base) { return !w.empty() && w[0] == '~' ? base + static_cast<float>(w.size() > 1 ? std::atof(w.c_str() + 1) : 0.0) : static_cast<float>(std::atof(w.c_str())); };
        yaw = turn(rotation->substr(0, space), src.yaw);
        pitch = turn(space == std::string::npos ? "~" : rotation->substr(space + 1), src.pitch);
    } else if (find("facingLocation") != nullptr) {
        const Pos at = position(arg("facingLocation"), false);
        if (!at.ok) return;
        std::tie(yaw, pitch) = facingRotation({target.x, target.y, target.z}, {at.x, at.y, at.z});
    } else if (find("facingEntity") != nullptr) {
        const auto seen = oneEntity(arg("facingEntity"), true);
        if (!seen) return;
        std::tie(yaw, pitch) = facingRotation({target.x, target.y, target.z}, {seen->x, arg("facingAnchor") == "eyes" ? seen->eyeY : seen->y, seen->z});
    }
    const bool away = dimension >= 0 && dimension != s.dimension_;
    if (away && std::any_of(who.begin(), who.end(), [](int id) { return id != 0; })) return fail(tr("argument.pos.unloaded"));  // ponytail: only the player can be sent to a dimension that is not loaded
    for (const int id : who) {
        if (away) {
            s.travelTo(dimension, target.x, target.y, target.z, false);
            if (yaw) s.player_.yaw = *yaw;
            if (pitch) s.player_.pitch = std::clamp(*pitch, -90.0f, 90.0f);
        } else moveEntity(id, target.x, target.y, target.z, yaw, pitch);
    }
    result = static_cast<int>(who.size());
    const std::string first = who.size() == 1 ? nameOf(who[0]) : std::to_string(who.size()), kind = who.size() == 1 ? "single" : "multiple";
    if (!toName.empty()) return say(tr("commands.teleport.success.entity." + kind, {first, toName}));
    say(tr("commands.teleport.success.location." + kind, {first, decimals(target.x), decimals(target.y), decimals(target.z)}));
}

void CommandRunner::setblock() {
    const Pos p = position(arg("pos"), true);
    if (!p.ok) return;
    const auto block = blockState(arg("block"));
    if (!block) return fail("Unknown block type '" + arg("block") + "'");
    const int x = static_cast<int>(p.x), y = static_cast<int>(p.y), z = static_cast<int>(p.z);
    if (y < kMinY || y >= kMaxY) return fail(tr("argument.pos.outofworld"));
    if (!s.renderer_.level().isLoaded(x, z)) return fail(tr("argument.pos.unloaded"));
    const Block old = s.renderer_.level().block(x, y, z);
    const std::string mode = has("destroy") ? "destroy" : has("keep") ? "keep" : "replace";
    if (mode == "keep" && !s.registry_->isAir(old)) return fail(tr("commands.setblock.failed"));
    if (mode == "destroy" && !s.registry_->isAir(old)) s.breakBlockAt(x, y, z, false, false);
    if (old == *block && mode != "destroy") return fail(tr("commands.setblock.failed"));
    s.setBlock(x, y, z, *block);
    if (const Block placed = *block; s.support_ && s.support_->isLowerHalf(placed)) s.renderer_.setBlock(x, y + 1, z, s.support_->upperHalf(placed));  // (a tall plant or a door is two blocks)
    // BlockInput.place: the block entity takes the {...} given with the block (a sign's front_text, a chest's Items ...)
    if (const std::size_t brace = arg("block").find('{'); brace != std::string::npos) {
        if (const auto patch = parseSnbt(arg("block").substr(brace)); patch && patch->type == NbtTag::Type::Compound) {
            if (const StorageKind kind = blockEntityKindOf(s.registry_->type(*block).name); kind != StorageKind::None) (void)s.storages_.ensure({x, y, z}, kind);
            if (const auto target = dataTarget("block", std::to_string(x) + " " + std::to_string(y) + " " + std::to_string(z))) {
                NbtTag data = readData(*target);
                for (const auto& [key, value] : patch->fields) data.put(key, value);
                (void)writeData(*target, std::move(data));
            }
        }
    }
    say(tr("commands.setblock.success", {std::to_string(x), std::to_string(y), std::to_string(z)}));
}

void CommandRunner::fillBlocks() {
    const Pos a = position(arg("from"), true), b = position(arg("to"), true);
    if (!a.ok || !b.ok) return;
    const auto block = blockState(arg("block"));
    if (!block) return fail("Unknown block type '" + arg("block") + "'");
    const int x0 = static_cast<int>(std::min(a.x, b.x)), x1 = static_cast<int>(std::max(a.x, b.x));
    const int y0 = static_cast<int>(std::min(a.y, b.y)), y1 = static_cast<int>(std::max(a.y, b.y));
    const int z0 = static_cast<int>(std::min(a.z, b.z)), z1 = static_cast<int>(std::max(a.z, b.z));
    if (y0 < kMinY || y1 >= kMaxY) return fail(tr("argument.pos.outofworld"));
    const long long volume = static_cast<long long>(x1 - x0 + 1) * (y1 - y0 + 1) * (z1 - z0 + 1);
    const std::string maxText = s.gameRules_.count("max_block_modifications") != 0 ? s.gameRules_.at("max_block_modifications") : "32768";
    if (volume > std::atoll(maxText.c_str())) return fail(tr("commands.fill.toobig", {maxText, std::to_string(volume)}));
    for (int x = x0; x <= x1; x += 16) {
        for (int z = z0; z <= z1; z += 16) {
            if (!s.renderer_.level().isLoaded(x, z) || !s.renderer_.level().isLoaded(std::min(x + 15, x1), std::min(z + 15, z1))) return fail(tr("argument.pos.unloaded"));
        }
    }
    const std::string mode = has("destroy") ? "destroy" : has("hollow") ? "hollow" : has("keep") ? "keep" : has("outline") ? "outline" : "replace";
    const std::string filter = arg("filter");
    const Block air = Block::Air;
    int changed = 0;
    s.renderer_.beginBatch();
    for (int y = y0; y <= y1; ++y) {
        for (int z = z0; z <= z1; ++z) {
            for (int x = x0; x <= x1; ++x) {
                const bool edge = x == x0 || x == x1 || y == y0 || y == y1 || z == z0 || z == z1;
                const Block old = s.renderer_.level().block(x, y, z);
                Block now = *block;
                if (mode == "hollow" && !edge) now = air;
                else if (mode == "outline" && !edge) continue;
                else if (mode == "keep" && !s.registry_->isAir(old)) continue;
                else if (mode == "replace" && !filter.empty() && !matches(old, filter)) continue;
                if (old == now) continue;
                if (mode == "destroy" && !s.registry_->isAir(old)) s.breakBlockAt(x, y, z, false, false);
                if (s.setBlock(x, y, z, now)) ++changed;
            }
        }
    }
    s.renderer_.endBatch();
    if (changed == 0) return fail(tr("commands.fill.failed"));
    result = changed;
    say(tr("commands.fill.success", {std::to_string(changed)}));
}

// CloneCommands: the blocks of a box copied to another place (replace, masked: no air, filtered: only those that match; force: may overlap,
// move: the source becomes air). ponytail: what containers hold is not copied; another dimension (from / to) is not supported.
void CommandRunner::cloneCommand() {
    for (const char* side : {"sourceDimension", "targetDimension"}) {  // (from / to a dimension: only the player's own is loaded)
        if (find(side) != nullptr && s.dimensionIndex(arg(side)) != s.dimension_) return fail(tr("argument.pos.unloaded"));
    }
    const Pos a = position(arg("begin"), true), b = position(arg("end"), true), d = position(arg("destination"), true);
    if (!a.ok || !b.ok || !d.ok) return;
    const int x0 = static_cast<int>(std::min(a.x, b.x)), x1 = static_cast<int>(std::max(a.x, b.x));
    const int y0 = static_cast<int>(std::min(a.y, b.y)), y1 = static_cast<int>(std::max(a.y, b.y));
    const int z0 = static_cast<int>(std::min(a.z, b.z)), z1 = static_cast<int>(std::max(a.z, b.z));
    const int dx = static_cast<int>(d.x) - x0, dy = static_cast<int>(d.y) - y0, dz = static_cast<int>(d.z) - z0;
    const long long volume = static_cast<long long>(x1 - x0 + 1) * (y1 - y0 + 1) * (z1 - z0 + 1);
    const std::string maxText = s.gameRules_.count("max_block_modifications") != 0 ? s.gameRules_.at("max_block_modifications") : "32768";
    if (volume > std::atoll(maxText.c_str())) return fail(tr("commands.clone.toobig", {maxText, std::to_string(volume)}));
    const bool overlap = x0 + dx <= x1 && x1 + dx >= x0 && y0 + dy <= y1 && y1 + dy >= y0 && z0 + dz <= z1 && z1 + dz >= z0;
    if (!has("force") && overlap) return fail(tr("commands.clone.overlap"));
    if (y0 + dy < kMinY || y1 + dy >= kMaxY || y0 < kMinY || y1 >= kMaxY) return fail(tr("argument.pos.outofworld"));
    for (int x = x0; x <= x1; ++x) {
        for (int z = z0; z <= z1; ++z) {
            if (!s.renderer_.level().isLoaded(x, z) || !s.renderer_.level().isLoaded(x + dx, z + dz)) return fail(tr("argument.pos.unloaded"));
        }
    }
    const bool masked = has("masked"), filtered = has("filtered"), move = has("move"), strict = has("strict");
    (void)strict;  // (ponytail: strict should tell no neighbour of the change; the blocks round it hear of it here)
    const std::string filter = arg("filter");
    struct Cell {
        int x, y, z;
        Block block;
    };
    std::vector<Cell> cells;
    for (int y = y0; y <= y1; ++y) {
        for (int z = z0; z <= z1; ++z) {
            for (int x = x0; x <= x1; ++x) {
                const Block bl = s.renderer_.level().block(x, y, z);
                if (masked && s.registry_->isAir(bl)) continue;
                if (filtered && !matches(bl, filter)) continue;
                cells.push_back({x, y, z, bl});
            }
        }
    }
    // (CloneCommands: the block entities' data goes along; the ones replaced or moved away are cleared first, so nothing spills)
    std::map<std::array<int, 3>, BlockStorage> held;
    for (const Cell& c : cells) {
        if (BlockStorage* st = s.storages_.find({c.x, c.y, c.z})) held.emplace(std::array<int, 3>{c.x, c.y, c.z}, *st);
    }
    int changed = 0;
    s.renderer_.beginBatch();
    if (move) {
        for (const Cell& c : cells) (void)s.storages_.take({c.x, c.y, c.z}), (void)s.setBlock(c.x, c.y, c.z, Block::Air);
    }
    for (const Cell& c : cells) {
        const std::array<int, 3> to = {c.x + dx, c.y + dy, c.z + dz};
        (void)s.storages_.take(to);
        if (s.renderer_.level().block(to[0], to[1], to[2]) != c.block && s.setBlock(to[0], to[1], to[2], c.block)) ++changed;
        if (const auto it = held.find({c.x, c.y, c.z}); it != held.end()) s.storages_.ensure(to, it->second.kind) = it->second;
    }
    s.renderer_.endBatch();
    if (changed == 0) return fail(tr("commands.clone.failed"));
    result = changed;
    say(tr("commands.clone.success", {std::to_string(changed)}));
}

// EffectCommands: give an effect (seconds, or for ever; an amplifier) or clear one or all.
void CommandRunner::effectCommand() {
    std::string id = arg("effect");
    if (id.rfind("minecraft:", 0) == 0) id.erase(0, 10);
    {  // mobs among the targets (@e, @n, @s run as a mob): each gets it (Mobs::addEffect) or loses it
        const SelectorPtr selRead = selector(arg("targets"));
        const Selector& sel = *selRead;
        if (!selectorOptionsKnown(sel)) return;
        int changed = 0, mobs = 0;
        bool player = false;
        std::string shownName;  // (of the one it worked on)
        for (const Found& f : entities(sel)) {
            if (f.mob == 0) {
                player = true;
                continue;
            }
            ++mobs;
            Mob* m = s.mobSim_ ? s.mobSim_->find(f.mob) : nullptr;
            if (m == nullptr) continue;
            if (changed == 0) shownName = m->customName.empty() ? tr("entity.minecraft." + std::string(m->species->id)) : m->customName;
            if (has("clear")) {
                if (find("effect") == nullptr) changed += m->effects.all().empty() ? 0 : 1, m->effects.clear();
                else changed += m->effects.remove(id) ? 1 : 0;
                continue;
            }
            const bool instant = instantEffect(id) || id == "saturation";
            const int amp = find("amplifier") != nullptr ? std::clamp(std::atoi(arg("amplifier").c_str()), 0, 255) : 0;
            const int duration = has("infinite") ? -1 : find("seconds") != nullptr ? std::atoi(arg("seconds").c_str()) * 20 : instant ? 1 : 600;
            changed += s.mobSim_->addEffect(m->id, {id, amp, duration, true}) ? 1 : 0;
        }
        if (mobs > 0 && !player) {
            const bool all = has("clear") && find("effect") == nullptr;
            const bool one = changed == 0 ? mobs == 1 : changed == 1;  // (told of the ones it worked on)
            const std::string who = one ? shownName : std::to_string(changed == 0 ? mobs : changed), some = one ? ".single" : ".multiple";
            if (changed == 0) return fail(all ? tr("commands.effect.clear.everything.failed") : has("clear") ? tr("commands.effect.clear.specific.failed" + some, {who}) : tr("commands.effect.give.failed" + some, {"1", who}));
            result = changed;
            if (all) return say(tr("commands.effect.clear.everything.success" + some, {who}));
            return say(tr((has("clear") ? "commands.effect.clear.specific.success" : "commands.effect.give.success") + some + ".new", {std::to_string(changed), who}));
        }
    }
    if (!picksPlayer(arg("targets"))) return;
    if (has("clear")) {
        if (find("effect") == nullptr) {
            if (s.effects_.all().empty()) return fail(tr("commands.effect.clear.everything.failed"));
            s.effects_.clear();
            s.absorption_ = 0.0f;
            return say(tr("commands.effect.clear.everything.success.single", {s.services_.playerName}));
        }
        if (!s.effects_.remove(id)) return fail(tr("commands.effect.clear.specific.failed.single", {s.services_.playerName}));
        return say(tr("commands.effect.clear.specific.success.single.new", {"1", s.services_.playerName}));
    }
    StatusEffect e;
    e.id = id;
    e.amplifier = find("amplifier") != nullptr ? std::clamp(std::atoi(arg("amplifier").c_str()), 0, 255) : 0;
    const bool instant = id == "instant_health" || id == "instant_damage" || id == "saturation";
    e.duration = has("infinite") ? -1 : find("seconds") != nullptr ? std::atoi(arg("seconds").c_str()) * 20 : instant ? 1 : 600;  // (default 30 s)
    if (s.effects_.find(id) != nullptr && s.effects_.find(id)->amplifier > e.amplifier) return fail(tr("commands.effect.give.failed.single", {"1", s.services_.playerName}));
    s.addEffect(e);
    say(tr("commands.effect.give.success.single.new", {"1", s.services_.playerName}));
}

// EnchantCommand: the enchantment at the level (1 when left out) on the item in the player's hand, if the item takes it and it goes with what
// is on it already (a level it has already that is higher stays).
void CommandRunner::enchantCommand() {
    if (!picksPlayer(arg("targets"))) return;
    std::string id = arg("enchantment");
    if (id.rfind("minecraft:", 0) == 0) id.erase(0, 10);
    const auto set = currentEnchantments();
    const EnchantmentDef* def = set ? set->find(id) : nullptr;
    if (def == nullptr) return fail(tr("argument.resource.not_found", {"minecraft:" + id, "minecraft:enchantment"}));
    const int level = find("level") != nullptr ? std::atoi(arg("level").c_str()) : 1;
    if (level > def->maxLevel) return fail(tr("commands.enchant.failed.level", {std::to_string(level), std::to_string(def->maxLevel)}));
    ItemStack& held = s.inventory_.selectedItem();
    if (held.isEmpty()) return fail(tr("commands.enchant.failed.itemless", {s.services_.playerName}));
    auto list = enchantmentList(held);
    bool fits = def->supports(held.item);
    for (const auto& [other, otherLevel] : list) {
        const EnchantmentDef* o = set->find(other);
        if (o != nullptr && o != def && !Enchantments::compatible(*def, *o)) fits = false;
    }
    if (!fits) return fail(tr("commands.enchant.failed.incompatible", {itemDisplayName(held, s.services_.language)}));
    bool found = false;
    for (auto& [other, otherLevel] : list) {
        if (other == id) otherLevel = std::max(otherLevel, level), found = true;  // (ItemEnchantments.Mutable.upgrade)
    }
    if (!found) list.emplace_back(id, level);
    setEnchantments(held, list);
    std::string name = tr("enchantment.minecraft." + id);
    if (level != 1 || def->maxLevel != 1) name += " " + tr("enchantment.level." + std::to_string(level));
    say(tr("commands.enchant.success.single", {name, s.services_.playerName}));
}

// TitleCommand: the title, the subtitle (shown with the next title), the action bar, the fade times, clearing and resetting them.
void CommandRunner::titleCommand() {
    if (!picksPlayer(arg("targets"))) return;
    const std::string& who = s.services_.playerName;
    if (has("clear") || has("reset")) {
        s.clearTitles(has("reset"));
        return say(tr(has("reset") ? "commands.title.reset.single" : "commands.title.cleared.single", {who}));
    }
    if (has("times")) {  // (a time argument: ticks, or a number with t, s or d)
        const auto ticks = [this](const char* name) {
            const std::string t = arg(name);
            const double n = std::atof(t.c_str());
            const char unit = t.empty() ? 't' : t.back();
            return static_cast<int>(std::lround(n * (unit == 's' ? 20.0 : unit == 'd' ? 24000.0 : 1.0)));
        };
        s.setTitleTimes(ticks("fadeIn"), ticks("stay"), ticks("fadeOut"));
        return say(tr("commands.title.times.single", {who}));
    }
    const std::string text = component(arg("title"));
    if (has("actionbar")) {
        s.setActionBar(text);
        return say(tr("commands.title.show.actionbar.single", {who}));
    }
    s.setTitle(text, has("subtitle"));
    say(tr(has("subtitle") ? "commands.title.show.subtitle.single" : "commands.title.show.title.single", {who}));
}

// BossBarCommands: add, remove, list, set (name, color, style, value, max, visible, players), get. The players are the player or no one.
void CommandRunner::bossbarCommand() {
    auto& bars = s.bossbars_;
    std::string id = arg("id");
    if (!id.empty() && id.find(':') == std::string::npos) id = "minecraft:" + id;
    const auto shown = [&](const GameSession::CustomBossbar& b) { return tr("chat.square_brackets", {b.name + kSection + "r"}); };
    const auto named = [&](const std::string& raw) { return component(raw); };
    if (has("list")) {
        if (bars.empty()) return say(tr("commands.bossbar.list.bars.none"));
        std::string list;
        for (const auto& b : bars) list += (list.empty() ? "" : ", ") + shown(b);
        return say(tr("commands.bossbar.list.bars.some", {std::to_string(bars.size()), list}));
    }
    auto it = std::find_if(bars.begin(), bars.end(), [&](const GameSession::CustomBossbar& b) { return b.id == id; });
    if (has("add")) {
        if (it != bars.end()) return fail(tr("commands.bossbar.create.failed", {id}));
        GameSession::CustomBossbar b;
        b.id = id;
        b.name = named(arg("name"));
        bars.push_back(b);
        return say(tr("commands.bossbar.create.success", {shown(bars.back())}));
    }
    if (it == bars.end()) return fail(tr("commands.bossbar.unknown", {id}));
    GameSession::CustomBossbar& b = *it;
    if (has("remove")) {
        const std::string was = shown(b);
        bars.erase(it);
        return say(tr("commands.bossbar.remove.success", {was}));
    }
    const std::string who = s.services_.playerName;
    if (has("get")) {
        if (has("value")) {
            result = b.value;
            return say(tr("commands.bossbar.get.value", {shown(b), std::to_string(b.value)}));
        }
        if (has("max")) {
            result = b.max;
            return say(tr("commands.bossbar.get.max", {shown(b), std::to_string(b.max)}));
        }
        if (has("visible")) {
            result = b.visible ? 1 : 0;
            return say(tr(b.visible ? "commands.bossbar.get.visible.visible" : "commands.bossbar.get.visible.hidden", {shown(b)}));
        }
        result = b.player ? 1 : 0;
        return say(b.player ? tr("commands.bossbar.get.players.some", {shown(b), "1", who}) : tr("commands.bossbar.get.players.none", {shown(b)}));
    }
    // set
    if (has("name")) {
        b.name = named(arg("name"));
        return say(tr("commands.bossbar.set.name.success", {shown(b)}));
    }
    if (has("color")) {
        static const char* const kColors[7] = {"blue", "green", "pink", "purple", "red", "white", "yellow"};
        for (const char* c : kColors) {
            if (has(c)) b.color = c;
        }
        return say(tr("commands.bossbar.set.color.success", {shown(b)}));
    }
    if (has("style")) {
        static const char* const kStyles[5] = {"progress", "notched_6", "notched_10", "notched_12", "notched_20"};
        for (const char* st : kStyles) {
            if (has(st)) b.style = st;
        }
        return say(tr("commands.bossbar.set.style.success", {shown(b)}));
    }
    if (has("value")) {
        b.value = std::atoi(arg("value").c_str());
        return say(tr("commands.bossbar.set.value.success", {shown(b), std::to_string(b.value)}));
    }
    if (has("max")) {
        b.max = std::max(1, std::atoi(arg("max").c_str()));
        b.value = std::min(b.value, b.max);
        return say(tr("commands.bossbar.set.max.success", {shown(b), std::to_string(b.max)}));
    }
    if (has("visible")) {
        b.visible = arg("visible") == "true";
        return say(tr(b.visible ? "commands.bossbar.set.visible.success.visible" : "commands.bossbar.set.visible.success.hidden", {shown(b)}));
    }
    if (has("players")) {
        b.player = !arg("targets").empty() && picksPlayer(arg("targets"));
        return say(b.player ? tr("commands.bossbar.set.players.success.some", {shown(b), "1", who}) : tr("commands.bossbar.set.players.success.none", {shown(b)}));
    }
    unsupported("/bossbar");
}

// DamageCommand: the player takes the damage (the damage type's armour and protection rules are not looked at: a generic hit).
void CommandRunner::damageCommand() {
    const auto who = oneEntity(arg("target"));
    if (!who) return;
    const float amount = static_cast<float>(std::atof(arg("amount").c_str()));
    const std::string type = stripNamespace(arg("damageType", "generic"));
    const bool through = inTag("damage_type", "bypasses_armor", type);
    std::array<double, 3> from = {who->x, who->y, who->z};
    int by = -1;  // (who gets the blame: none)
    if (find("location") != nullptr) {
        const Pos at = position(arg("location"), false);
        if (!at.ok) return;
        from = {at.x, at.y, at.z};
    } else if (find("entity") != nullptr) {
        const auto dealer = oneEntity(arg(find("cause") != nullptr ? "cause" : "entity"));
        if (!dealer) return;
        from = {dealer->x, dealer->y, dealer->z};
        by = dealer->mob;
    }
    const auto is = [&](const char* tag) { return inTag("damage_type", tag, type); };
    const auto kind = is("is_fall") ? GameSession::DamageKind::Fall : is("is_fire") ? GameSession::DamageKind::Fire : is("is_explosion") ? GameSession::DamageKind::Explosion
                    : is("is_projectile") ? GameSession::DamageKind::Projectile : GameSession::DamageKind::Generic;
    std::string message = type;  // (what the death message goes by)
    if (std::istringstream in = datapacks::open(s.dataRoot_ / "data" / "minecraft" / "damage_type" / (type + ".json")); in) {
        const auto doc = nlohmann::json::parse(in, nullptr, false);
        if (doc.is_object()) message = doc.value("message_id", type);
    }
    const bool hit = who->mob == 0 ? s.hurt(amount, true, through, kind, message.c_str())
                                   : s.mobSim_ && s.mobSim_->hurt(who->mob, amount, from[0], from[2], by >= 0 ? 0.4f : 0.0f, by == 0, through, std::max(by, 0));
    if (!hit) return fail(tr("commands.damage.invulnerable"));
    say(tr("commands.damage.success", {arg("amount"), nameOf(who->mob)}));
}

// The sound source a command names (playsound's and stopsound's literals), none when it names none (stopsound's "*" names none too).
std::optional<SoundSource> CommandRunner::namedSource() const {
    struct NamedSource {
        const char* name;
        SoundSource source;
    };
    static constexpr NamedSource kSources[] = {{"master", SoundSource::Master}, {"music", SoundSource::Music}, {"record", SoundSource::Records}, {"weather", SoundSource::Weather},
                                               {"block", SoundSource::Blocks},   {"hostile", SoundSource::Hostile}, {"neutral", SoundSource::Neutral}, {"player", SoundSource::Players},
                                               {"ambient", SoundSource::Ambient}, {"voice", SoundSource::Voice}, {"ui", SoundSource::Ui}};
    for (const NamedSource& n : kSources) {
        if (has(n.name)) return n.source;
    }
    return std::nullopt;
}

// StopSoundCommand: the player's sounds stopped, of one source or all ("*" or none), of one event or all.
void CommandRunner::stopSoundCommand() {
    if (!picksPlayer(arg("targets"))) return;
    std::string sound = find("sound") != nullptr ? arg("sound") : std::string();
    if (sound.rfind("minecraft:", 0) == 0) sound.erase(0, 10);
    const std::optional<SoundSource> source = namedSource();
    s.services_.sounds.stopSounds(sound, source);
    std::string sourceName;
    for (const char* n : {"master", "music", "record", "weather", "block", "hostile", "neutral", "player", "ambient", "voice", "ui"}) {
        if (has(n)) sourceName = n;
    }
    if (sound.empty()) return say(tr(source ? "commands.stopsound.success.source.any" : "commands.stopsound.success.sourceless.any", {sourceName}));
    say(tr(source ? "commands.stopsound.success.source.sound" : "commands.stopsound.success.sourceless.sound", source ? std::vector<std::string>{"minecraft:" + sound, sourceName} : std::vector<std::string>{"minecraft:" + sound}));
}

// RideCommand: the player gets on a mob (the first the vehicle selector finds, any kind: one with no rider's controls just carries the
// player about) or off the one ridden; a mob (@e, @n) onto another mob, or off it.
void CommandRunner::rideCommand() {
    // A mob as the rider (@e / @n): it mounts the vehicle mob or gets off (RideCommand: not itself, not its own rider, the mount free).
    if (const SelectorPtr rsRead = selector(arg("target")); (rsRead->kind == 'e' || rsRead->kind == 'n') && s.mobSim_) {
        const Selector& rs = *rsRead;
        if (!selectorOptionsKnown(rs)) return;
        const auto first = [&](const Selector& sel, int not1) -> Mob* {
            Mob* best = nullptr;
            double bestDistance = 0.0;
            for (Mob& mob : s.mobSim_->mobs()) {
                if (mob.dead() || mob.id == not1 || !typePasses(sel, mob.species->id) || !distancePasses(sel, mob.x, mob.y, mob.z)) continue;
                const double dx = mob.x - s.player_.x, dy = mob.y - s.player_.y, dz = mob.z - s.player_.z, d = dx * dx + dy * dy + dz * dz;
                if (best == nullptr || (sel.kind == 'n' && d < bestDistance)) best = &mob, bestDistance = d;
                if (sel.kind != 'n') break;
            }
            return best;
        };
        Mob* rider = first(rs, 0);
        if (rider == nullptr) return fail(tr("argument.entity.notfound.entity"));
        const std::string riderName = tr("entity.minecraft." + std::string(rider->species->id));
        if (has("dismount")) {
            Mob* under = rider->vehicle != 0 ? s.mobSim_->find(rider->vehicle) : nullptr;
            if (under == nullptr) return fail(tr("commands.ride.not_riding", {riderName}));
            leaveSeat(*under, rider->id);
            rider->vehicle = 0;
            return say(tr("commands.ride.dismount.success", {riderName, tr("entity.minecraft." + std::string(under->species->id))}));
        }
        if (Mob* under = rider->vehicle != 0 ? s.mobSim_->find(rider->vehicle) : nullptr)
            return fail(tr("commands.ride.already_riding", {riderName, tr("entity.minecraft." + std::string(under->species->id))}));
        const SelectorPtr vsRead = selector(arg("vehicle"));
        const Selector& vs = *vsRead;
        if (vs.kind == 's' || vs.kind == 'p' || vs.kind == 'a' || vs.kind == 'r') return fail(tr("commands.ride.mount.failure.cant_ride_players"));
        Mob* mount = first(vs, rider->id);
        if (mount == nullptr) return fail(tr("argument.entity.notfound.entity"));
        if (mount->id == rider->passenger || mount->id == rider->passenger2 || mount->vehicle == rider->id) return fail(tr("commands.ride.mount.failure.loop"));
        if ((mount->passenger != 0) + (mount->passenger2 != 0) + (s.mount_ == mount->id) >= Mobs::seatsOf(*mount)) return fail(tr("commands.ride.mount.failure.generic"));
        (void)seatRider(*mount, *rider);
        return say(tr("commands.ride.mount.success", {riderName, tr("entity.minecraft." + std::string(mount->species->id))}));
    }
    if (!picksPlayer(arg("target"))) return;
    const std::string& who = s.services_.playerName;
    const Mob* riding = s.mobSim_ ? s.mobSim_->find(s.mount_) : nullptr;
    if (has("dismount")) {
        if (riding == nullptr) return fail(tr("commands.ride.not_riding", {who}));
        const std::string name = tr("entity.minecraft." + std::string(riding->species->id));
        s.dismount();
        return say(tr("commands.ride.dismount.success", {who, name}));
    }
    if (riding != nullptr) return fail(tr("commands.ride.already_riding", {who, tr("entity.minecraft." + std::string(riding->species->id))}));
    const SelectorPtr selRead = selector(arg("vehicle"));
    const Selector& sel = *selRead;
    if (!selectorOptionsKnown(sel)) return;
    if (s.mobSim_ && s.sleepTicks_ < 0 && (sel.kind == 'e' || sel.kind == 'n')) {
        const Mob* best = nullptr;
        double bestDistance = 0.0;
        for (const Mob& mob : s.mobSim_->mobs()) {  // (@n takes the nearest, @e the first)
            if (mob.dead() || !typePasses(sel, mob.species->id) || !distancePasses(sel, mob.x, mob.y, mob.z)) continue;
            const double dx = mob.x - s.player_.x, dy = mob.y - s.player_.y, dz = mob.z - s.player_.z, d = dx * dx + dy * dy + dz * dz;
            if (best == nullptr || (sel.kind == 'n' && d < bestDistance)) best = &mob, bestDistance = d;
            if (sel.kind != 'n') break;
        }
        if (best != nullptr) {
            s.mount_ = best->id;
            return say(tr("commands.ride.mount.success", {who, tr("entity.minecraft." + std::string(best->species->id))}));
        }
    }
    if (sel.kind == 's' || sel.kind == 'p' || sel.kind == 'a' || sel.kind == 'r') return fail(tr("commands.ride.mount.failure.cant_ride_players"));
    fail(tr("argument.entity.notfound.entity"));
}

// PlaySoundCommand: a sound at a place (default: the player's), in a source, at a volume and pitch.
void CommandRunner::playSoundCommand() {
    std::string sound = arg("sound");
    if (sound.rfind("minecraft:", 0) == 0) sound.erase(0, 10);
    const SoundSource source = namedSource().value_or(SoundSource::Master);
    if (find("targets") != nullptr && !picksPlayer(arg("targets"))) return;
    Pos at{s.player_.x, s.player_.eyeY(), s.player_.z, true};
    if (find("pos") != nullptr) {
        at = position(arg("pos"), false);
        if (!at.ok) return;
    }
    const float volume = find("volume") != nullptr ? static_cast<float>(std::atof(arg("volume").c_str())) : 1.0f;
    const float pitch = find("pitch") != nullptr ? static_cast<float>(std::atof(arg("pitch").c_str())) : 1.0f;
    const std::array<double, 3> where = {at.x, at.y, at.z};
    s.playWorldSound(sound, source, volume, pitch, &where);
    say(tr("commands.playsound.success.single", {sound, s.services_.playerName}));
}

// RandomCommand: a number from a range, for the one who asked (value) or told to all (roll). ponytail: no named sequences.
void CommandRunner::randomCommand() {
    if (has("reset")) {  // RandomCommand.resetSequence / resetAllSequences
        RandomSequences::Start start;
        if (find("seed") != nullptr) start = {std::atoll(arg("seed").c_str()), arg("includeWorldSeed", "true") == "true", arg("includeSequenceId", "true") == "true"};
        if (has("*")) {
            result = s.randomSequences_.resetAll(find("seed") != nullptr ? &start : nullptr);
            return say(tr("commands.random.reset.all.success", {std::to_string(result)}));
        }
        const std::string id = withNamespace(arg("sequence"));
        s.randomSequences_.reset(id, find("seed") != nullptr ? start : s.randomSequences_.usual());
        return say(tr("commands.random.reset.success", {id}));
    }
    const std::string range = arg("range");
    const std::size_t dots = range.find("..");
    const std::string low = range.substr(0, dots), high = dots == std::string::npos ? low : range.substr(dots + 2);
    const long long from = low.empty() ? std::numeric_limits<int>::min() : std::atoll(low.c_str()), to = high.empty() ? std::numeric_limits<int>::max() : std::atoll(high.c_str());
    if (to - from < 1) return fail(tr("commands.random.error.range_too_small"));
    if (to - from >= std::numeric_limits<int>::max()) return fail(tr("commands.random.error.range_too_large"));
    if (find("sequence") != nullptr) result = s.randomSequences_.get(withNamespace(arg("sequence"))).nextIntBetweenInclusive(static_cast<int>(from), static_cast<int>(to));
    else result = static_cast<int>(std::uniform_int_distribution<long long>(from, to)(s.rng_));
    if (has("roll")) return tell(tr("commands.random.roll", {nameOf(src.mob), std::to_string(result), std::to_string(from), std::to_string(to)}));
    say(tr("commands.random.sample.success", {std::to_string(result)}));
}

// RotateCommand: turns the player or a mob to a rotation, or toward a place or an entity.
void CommandRunner::rotateCommand() {
    const std::vector<Found> found = entities(*selector(arg("target")), true);
    if (found.empty()) return fail(tr("argument.entity.notfound.entity"));
    if (found.size() > 1) return fail(tr("argument.entity.toomany"));
    const Found& who = found[0];
    float yaw = who.yaw, pitch = who.pitch;
    if (const std::string* rotation = find("rotation")) {
        const std::size_t space = rotation->find(' ');
        const auto turn = [](const std::string& w, float base) { return !w.empty() && w[0] == '~' ? base + static_cast<float>(std::atof(w.c_str() + 1)) : static_cast<float>(std::atof(w.c_str())); };
        yaw = turn(rotation->substr(0, space), src.yaw);
        pitch = turn(space == std::string::npos ? "~" : rotation->substr(space + 1), src.pitch);
    } else {
        double to[3];
        if (find("facingLocation") != nullptr) {
            const Pos at = position(arg("facingLocation"), false);
            if (!at.ok) return;
            to[0] = at.x, to[1] = at.y, to[2] = at.z;
        } else {
            const std::vector<Found> seen = entities(*selector(arg("facingEntity")), true);
            if (seen.size() != 1) return fail(tr(seen.empty() ? "argument.entity.notfound.entity" : "argument.entity.toomany"));
            to[0] = seen[0].x, to[1] = find("facingAnchor") != nullptr && arg("facingAnchor") == "eyes" ? seen[0].eyeY : seen[0].y, to[2] = seen[0].z;
        }
        const double dx = to[0] - who.x, dy = to[1] - who.y, dz = to[2] - who.z;  // (Entity.lookAt from the feet, the command's anchor)
        yaw = static_cast<float>(std::atan2(dz, dx) * 180.0 / 3.14159265358979) - 90.0f;
        pitch = static_cast<float>(-std::atan2(dy, std::sqrt(dx * dx + dz * dz)) * 180.0 / 3.14159265358979);
    }
    pitch = std::clamp(pitch, -90.0f, 90.0f);
    if (who.mob == 0) {
        s.player_.yaw = yaw, s.player_.pitch = pitch;
        return say(tr("commands.rotate.success", {s.services_.playerName}));
    }
    if (ItemEntity* e = itemOf(who.mob)) {
        e->yaw = yaw;
        if (e->marker) e->pitch = pitch;
        return say(tr("commands.rotate.success", {nameOf(who.mob)}));
    }
    Mob* m = s.mobSim_ ? s.mobSim_->find(who.mob) : nullptr;
    if (m == nullptr) return;
    m->yaw = m->yawo = yaw;
    m->headYaw = 0.0f;
    m->headPitch = pitch;
    say(tr("commands.rotate.success", {tr("entity.minecraft." + std::string(m->species->id))}));
}

// WeatherCommand: clear, rain or thunder, for the duration given (ticks, or with s or d) or one the game draws.
void CommandRunner::weatherCommand() {
    long long ticks = -1;
    if (find("duration") != nullptr) {
        const auto parsed = daycycle::parseTime(arg("duration"));
        if (!parsed || *parsed < 1) return fail(tr("argument.time.invalid_unit"));
        ticks = *parsed;
    }
    const auto duration = [&](int (*draw)(std::mt19937&)) { return ticks >= 0 ? static_cast<int>(ticks) : draw(s.rng_); };
    if (has("clear")) {
        s.weather_.set(duration(&Weather::rainDelay), 0, false, false);
        return say(tr("commands.weather.set.clear"));
    }
    if (has("rain")) {
        s.weather_.set(0, duration(&Weather::rainDuration), true, false);
        return say(tr("commands.weather.set.rain"));
    }
    if (has("thunder")) {
        s.weather_.set(0, duration(&Weather::thunderDuration), true, true);
        return say(tr("commands.weather.set.thunder"));
    }
    fail(tr("command.unknown.argument"));
}

// WorldBorderCommand.
void CommandRunner::worldBorderCommand() {
    WorldBorder& b = s.border_;
    const auto num = [](double v) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "%.1f", v);
        return std::string(buf);
    };
    if (has("get")) return say(tr("commands.worldborder.get", {std::to_string(static_cast<long long>(b.size() + 0.5))}));
    if (has("center")) {
        const Pos at = position(arg("pos"), true);
        if (!at.ok) return;
        if (b.centerX == at.x && b.centerZ == at.z) return fail(tr("commands.worldborder.center.failed"));
        b.centerX = at.x;
        b.centerZ = at.z;
        return say(tr("commands.worldborder.center.success", {num(at.x), num(at.z)}));
    }
    if (has("damage")) {
        if (has("amount")) {
            const double v = std::atof(arg("damagePerBlock").c_str());
            if (v == b.damagePerBlock) return fail(tr("commands.worldborder.damage.amount.failed"));
            b.damagePerBlock = v;
            return say(tr("commands.worldborder.damage.amount.success", {num(v)}));
        }
        const double v = std::atof(arg("distance").c_str());
        if (v == b.safeZone) return fail(tr("commands.worldborder.damage.buffer.failed"));
        b.safeZone = v;
        return say(tr("commands.worldborder.damage.buffer.success", {num(v)}));
    }
    if (has("warning")) {
        if (find("time") != nullptr) {
            b.warningTime = std::atoi(arg("time").c_str());
            return say(tr("commands.worldborder.warning.time.success", {std::to_string(b.warningTime)}));
        }
        b.warningBlocks = std::atoi(arg("distance").c_str());
        return say(tr("commands.worldborder.warning.distance.success", {std::to_string(b.warningBlocks)}));
    }
    // set / add: a size, over a time (the minecraft:time argument: ticks, or with s or d)
    double size = std::atof(arg("distance").c_str());
    if (has("add")) size += b.size();
    if (size < 1.0) return fail(tr("commands.worldborder.set.failed.small"));
    if (size > WorldBorder::kMaxSize) return fail(tr("commands.worldborder.set.failed.big", {std::to_string(static_cast<long long>(WorldBorder::kMaxSize))}));
    long long ticks = 0;
    if (find("time") != nullptr) {
        const auto parsed = daycycle::parseTime(arg("time"));
        if (!parsed) return fail(tr("argument.time.invalid_unit"));
        ticks = *parsed;
    }
    if (size == b.size() && ticks == 0) return fail(tr("commands.worldborder.set.failed.nochange"));
    const double before = b.size();
    b.setSize(size, ticks);
    if (ticks > 0) return say(tr(size < before ? "commands.worldborder.set.shrink" : "commands.worldborder.set.grow", {num(size), std::to_string(ticks / 20)}));
    say(tr("commands.worldborder.set.immediate", {num(size)}));
}

// /time set <time|marker>, add <time>, query <time|gametime|timeline>, pause, resume, rate <factor> (and the same after `of <clock>`: the Overworld's clock is the only one that runs)
void CommandRunner::timeCommand() {
    const std::string clock = "minecraft:overworld";
    if (has("pause")) {
        if (s.timePaused_) return fail(tr("commands.time.pause.already_paused", {clock}));
        s.timePaused_ = true;
        return say(tr("commands.time.pause", {clock}));
    }
    if (has("resume")) {
        if (!s.timePaused_) return fail(tr("commands.time.pause.already_running", {clock}));
        s.timePaused_ = false;
        return say(tr("commands.time.resume", {clock}));
    }
    if (has("rate")) {
        const double rate = std::atof(arg("rate").c_str());
        if (rate == s.timeRate_) return fail(tr("commands.time.rate.already_same", {clock, arg("rate")}));
        s.timeRate_ = rate;
        return say(tr("commands.time.rate", {clock, arg("rate")}));
    }
    if (has("query")) {
        result = static_cast<int>(has("gametime") ? s.gameTime_ % 2147483647 : s.dayTime_ % daycycle::kTicksPerDay);
        if (has("gametime")) return say(tr("commands.time.query.gametime", {std::to_string(s.gameTime_)}));
        if (has("timeline")) {
            if (has("repetition")) return say(tr("commands.time.query.timeline.repetitions", {arg("timeline"), std::to_string(s.dayTime_ / daycycle::kTicksPerDay)}));
            return say(tr("commands.time.query.timeline", {arg("timeline"), std::to_string(s.dayTime_ % daycycle::kTicksPerDay)}));
        }
        return say(tr("commands.time.query", {std::to_string(s.dayTime_ % daycycle::kTicksPerDay)}));
    }
    long long ticks = 0;
    if (find("timemarker") != nullptr) {
        std::string marker = arg("timemarker");
        if (marker.rfind("minecraft:", 0) == 0) marker.erase(0, 10);
        if (marker == "day") ticks = 1000;
        else if (marker == "noon") ticks = 6000;
        else if (marker == "night") ticks = 13000;
        else if (marker == "midnight" || marker == "roll_village_siege") ticks = 18000;
        else if (marker == "wake_up_from_sleep") ticks = 0;
        else return fail(tr("commands.time.no_time_marker_found", {arg("timemarker"), clock}));
        // A marker is the next time of day that has it, not a day number: the day count stays.
        s.dayTime_ = s.dayTime_ - s.dayTime_ % daycycle::kTicksPerDay + ticks;
        if (s.dayTime_ < 0) s.dayTime_ = ticks;
        return say(tr("commands.time.set", {std::to_string(s.dayTime_)}));
    }
    const auto parsed = daycycle::parseTime(arg("time"));
    if (!parsed) return fail("Invalid time '" + arg("time") + "'");
    ticks = *parsed;
    if (has("add")) s.dayTime_ += ticks;
    else s.dayTime_ = ticks;
    say(tr("commands.time.set", {std::to_string(s.dayTime_)}));
}

void CommandRunner::gamerule() {
    // gamerule <rule> [<value>]: the rule is the literal typed (with or without "ns:")
    std::string rule;
    for (const std::string& word : literals) {
        if (word != "gamerule") rule = stripNamespace(word);
    }
    if (gameRuleDefaults().count(rule) == 0) return fail("Unknown game rule '" + rule + "'");
    const std::string* value = find("value");
    if (value == nullptr) {
        const std::string now = s.gameRules_.count(rule) != 0 ? s.gameRules_.at(rule) : gameRuleDefaults().at(rule);
        return say(tr("commands.gamerule.query", {rule, now}));
    }
    s.gameRules_[rule] = *value;
    s.applyGameRule(rule, *value);
    say(tr("commands.gamerule.set", {rule, *value}));
}

namespace {
int xpForNextLevel(int level) { return level >= 30 ? 112 + (level - 30) * 9 : level >= 15 ? 37 + (level - 15) * 5 : 7 + level * 2; }
int pointsAtLevel(int level) {
    int total = 0;
    for (int l = 0; l < level; ++l) total += xpForNextLevel(l);
    return total;
}
}  // namespace

void CommandRunner::experience() {
    if (!picksPlayer(arg("target"))) return;
    const bool levels = has("levels");
    Vitals& v = s.vitals_;
    const int totalNow = pointsAtLevel(v.level) + static_cast<int>(v.progress * static_cast<float>(xpForNextLevel(v.level)));
    const auto setTotal = [&](int total) {
        total = std::max(total, 0);
        int level = 0;
        while (total >= xpForNextLevel(level)) total -= xpForNextLevel(level++);
        v.level = level;
        v.progress = static_cast<float>(total) / static_cast<float>(xpForNextLevel(level));
    };
    if (has("query")) {
        return say(levels ? tr("commands.experience.query.levels", {s.services_.playerName, std::to_string(v.level)})
                          : tr("commands.experience.query.points", {s.services_.playerName, std::to_string(totalNow)}));
    }
    const int amount = std::atoi(arg("amount").c_str());
    if (has("set")) {
        if (amount < 0) return fail(tr("commands.experience.set.points.invalid"));
        if (levels) {
            v.level = amount;
            v.progress = 0.0f;
        } else {
            setTotal(amount);
        }
        return say(levels ? tr("commands.experience.set.levels.success.single", {std::to_string(amount), s.services_.playerName})
                          : tr("commands.experience.set.points.success.single", {std::to_string(amount), s.services_.playerName}));
    }
    if (levels) v.level = std::max(0, v.level + amount);
    else setTotal(totalNow + amount);
    say(levels ? tr("commands.experience.add.levels.success.single", {std::to_string(amount), s.services_.playerName})
               : tr("commands.experience.add.points.success.single", {std::to_string(amount), s.services_.playerName}));
}

void CommandRunner::difficulty() {
    static const char* kNames[] = {"peaceful", "easy", "normal", "hard"};
    std::string level;
    for (const std::string& word : literals) {
        for (const char* name : kNames) {
            if (word == name) level = word;
        }
    }
    if (level.empty()) return say(tr("commands.difficulty.query", {tr(std::string("options.difficulty.") + kNames[s.difficulty_])}));
    for (int i = 0; i < 4; ++i) {
        if (level == kNames[i]) s.difficulty_ = i;
    }
    say(tr("commands.difficulty.success", {tr("options.difficulty." + level)}));
}

void CommandRunner::summon() {
    const std::string entity = stripNamespace(arg("entity"));
    Pos at = find("pos") != nullptr ? position(arg("pos"), false) : Pos{src.x, src.y, src.z, true};
    if (!at.ok) return;
    std::string nbt = arg("nbt");
    if (entity == "tnt") {
        if (!s.physics_ || !s.physics_->tntExplodes()) return fail("TNT cannot be summoned: the game rule tnt_explodes is off");
        int fuse = 80;
        if (const std::size_t f = nbt.find("fuse:"); f != std::string::npos) fuse = std::atoi(nbt.c_str() + f + 5);
        s.physics_->spawnTnt(at.x, at.y, at.z, fuse);
    } else if (entity == "falling_block") {
        std::string name = "sand";
        if (const std::size_t n = nbt.find("Name:"); n != std::string::npos) {
            std::size_t q = nbt.find_first_of("\"'", n);
            if (q != std::string::npos) {
                const std::size_t e = nbt.find(nbt[q], q + 1);
                if (e != std::string::npos) name = nbt.substr(q + 1, e - q - 1);
            }
        }
        const auto block = s.registry_->find(name);
        if (!block || !s.physics_) return fail("Unknown block type '" + name + "'");
        s.physics_->spawnFalling(*block, at.x, at.y, at.z);
    } else if (entity == "item") {
        std::string id = "stone";
        int count = 1;
        if (const std::size_t n = nbt.find("id:"); n != std::string::npos) {
            std::size_t q = nbt.find_first_of("\"'", n);
            if (q != std::string::npos) {
                const std::size_t e = nbt.find(nbt[q], q + 1);
                if (e != std::string::npos) id = stripNamespace(nbt.substr(q + 1, e - q - 1));
            }
        }
        if (const std::size_t c = nbt.find("count:"); c != std::string::npos) count = std::max(1, std::atoi(nbt.c_str() + c + 6));
        const auto item = itemRegistry().find(id);
        if (!item || *item == Item::Air) return fail("Unknown item '" + id + "'");
        const int made = s.itemEntities_.spawn(ItemStack(*item, count), at.x, at.y, at.z, 0.0, 0.0, 0.0, 10, s.randomFloat() * 6.2831855f).id;
        if (auto given = parseSnbt(arg("nbt", "{}"))) {
            std::erase_if(given->fields, [](const auto& f) { return f.first == "Pos"; });  // (SummonCommand: where it was told, whatever the data says)
            (void)writeData({'e', kItem + made, {}, {}, {}}, std::move(*given));
        }
    } else if (entity == "marker") {
        const int made = addMarker(at.x, at.y, at.z);
        if (auto given = parseSnbt(arg("nbt", "{}"))) {
            std::erase_if(given->fields, [](const auto& f) { return f.first == "Pos"; });
            (void)writeData({'e', made, {}, {}, {}}, std::move(*given));
        }
    } else if (entity == "experience_orb") {
        const std::size_t v = nbt.find("Value:");
        s.orbs_.spawn(at.x, at.y, at.z, v == std::string::npos ? 0 : std::max(0, std::atoi(nbt.c_str() + v + 6)));
    } else if (s.mobSim_ && mobSpecies(entity) != nullptr) {
        if (Mob* mob = s.mobSim_->spawn(entity, at.x, at.y, at.z, true)) {
            mob->yaw = mob->yawo = s.randomFloat() * 360.0f - 180.0f;
            // The NBT as text (ponytail: values found by their keys, not parsed as SNBT).
            const auto value = [&](const std::string& key, std::size_t from = 0) {
                const std::size_t k = nbt.find(key, from);
                if (k == std::string::npos) return std::string();
                std::size_t b = k + key.size();
                while (b < nbt.size() && (nbt[b] == ' ' || nbt[b] == '"' || nbt[b] == '\'')) ++b;
                std::size_t e = b;
                while (e < nbt.size() && nbt[e] != '"' && nbt[e] != '\'' && nbt[e] != ',' && nbt[e] != '}') ++e;
                return stripNamespace(nbt.substr(b, e - b));
            };
            if (const std::size_t riders = nbt.find("Passengers:"); riders != std::string::npos) {  // {Passengers:[{id:"skeleton"}]}: the first one rides it
                const std::size_t k = nbt.find("id:", riders);
                std::size_t b = k == std::string::npos ? nbt.size() : k + 3;
                while (b < nbt.size() && (nbt[b] == ' ' || nbt[b] == '"' || nbt[b] == '\'')) ++b;
                std::size_t e = b;
                while (e < nbt.size() && nbt[e] != '"' && nbt[e] != '\'' && nbt[e] != ',' && nbt[e] != '}') ++e;
                const std::string riderId = stripNamespace(nbt.substr(b, e - b));
                const int mountId = mob->id;
                if (Mob* rider = mobSpecies(riderId) != nullptr ? s.mobSim_->spawn(riderId, at.x, at.y, at.z, true) : nullptr) {
                    mob = s.mobSim_->find(mountId);  // (the list may have moved)
                    (void)seatRider(*mob, *rider);
                }
                nbt = nbt.substr(0, riders);  // (the rest is the rider's: not this mob's)
            }
            if (const std::size_t held = nbt.find("carriedBlockState:"); held != std::string::npos && entity == "enderman") {
                if (const auto item = itemRegistry().find(stripNamespace(value("Name:", held)))) mob->carried = ItemStack(*item, 1);
            }
            if (const std::size_t eq = nbt.find("equipment:"); eq != std::string::npos) {  // {equipment:{head:{id:"iron_helmet"},mainhand:{...}}}
                if (const std::size_t at = nbt.find("body:", eq); at != std::string::npos) {  // (a mount's armour, and its saddle)
                    if (const auto item = itemRegistry().find(value("id:", at))) mob->body = ItemStack(*item, 1);
                }
                if (nbt.find("saddle:", eq) != std::string::npos && std::string_view(mob->species->id) != "copper_golem") mob->saddled = true;
                static const char* const kSlots[6] = {"head:", "chest:", "legs:", "feet:", "mainhand:", "offhand:"};
                for (std::size_t i = 0; i < 6; ++i) {
                    const std::size_t at = nbt.find(kSlots[i], eq);
                    if (at == std::string::npos) continue;
                    const std::string id = value("id:", at);
                    gearName(*mob, i) = id;
                    // its components:{...} (enchantments ...), kept as written: the braces that open after "components:", up to the one that closes them
                    const std::size_t open = nbt.find('{', at), parts = nbt.find("components:", at);
                    std::size_t close = open, depth = 0;
                    for (; close < nbt.size(); ++close) {
                        if (nbt[close] == '{') ++depth;
                        else if (nbt[close] == '}' && --depth == 0) break;
                    }
                    mob->gearComponents[i] = {id, {}};  // (none given: not what spawning rolled for its default gear)
                    if (parts == std::string::npos || parts > close) continue;
                    const std::size_t from = nbt.find('{', parts);
                    std::size_t to = from;
                    for (depth = 0; to < close; ++to) {
                        if (nbt[to] == '{') ++depth;
                        else if (nbt[to] == '}' && --depth == 0) break;
                    }
                    mob->gearComponents[i] = {id, nbt.substr(from, to + 1 - from)};
                }
            }
            if (const std::string stage = value("weather_state:"); !stage.empty()) {  // (a copper golem's {weather_state:"oxidized"})
                mob->weather = stage == "exposed" ? 1 : stage == "weathered" ? 2 : stage == "oxidized" ? 3 : 0;
            }
            if (const std::string size = value("Size:"); !size.empty()) s.mobSim_->resize(mob->id, std::atoi(size.c_str()) + 1);  // (Size 0 is the smallest)
            if (const std::size_t k = nbt.find("CustomName:"); k != std::string::npos) {  // (a quoted string, or a text component's "text")
                std::size_t q = nbt.find_first_of("\"'", k + 11);
                if (const std::size_t t = nbt.find("text:", k + 11); t != std::string::npos && t < nbt.find_first_of(",}", k + 11) + 1) q = nbt.find_first_of("\"'", t);
                if (q != std::string::npos) {
                    const std::size_t end = nbt.find(nbt[q], q + 1);
                    mob->customName = nbt.substr(q + 1, end == std::string::npos ? std::string::npos : end - q - 1);
                    mob->persistent = true;
                }
            }
            if (const std::string v = value("CustomNameVisible:"); !v.empty()) mob->customNameVisible = v[0] == '1' || v[0] == 't';
            if (const std::string v = value("NoAI:"); !v.empty()) mob->noAi = v[0] == '1' || v[0] == 't';
            if (mob->cartItems && nbt.find("Items:") != std::string::npos) {
                if (const auto given = parseSnbt(nbt); given && given->get("Items") != nullptr) setCartItems(*mob, *given->get("Items"));
            }
            if (entity == "warden" && nbt.find("is_emerging") != std::string::npos) s.mobSim_->emerge(mob->id);  // (Brain:{memories:{"minecraft:is_emerging":{value:{}}}})
            if (const std::string pick = value("CanPickUpLoot:"); !pick.empty()) mob->canPickUpLoot = pick[0] == '1' || pick[0] == 't';
            if (const std::string lead = value("PatrolLeader:"); !lead.empty()) {
                mob->captain = lead[0] == '1' || lead[0] == 't';  // (PatrollingMonster: PatrolLeader)
                if (mob->captain && mob->armor[0].empty()) makeCaptain(*mob);
            }
            if (const std::string health = value("Health:"); !health.empty()) mob->health = std::max(1.0f, static_cast<float>(std::atof(health.c_str())));  // (LivingEntity: Health)
            if (const std::string age = value("Age:"); !age.empty() && std::atoi(age.c_str()) < 0 && mob->growth == 0 && mob->size <= 0) {  // (AgeableMob: Age, below 0 a baby)
                mob->growth = std::atoi(age.c_str());
                mob->fitSize();
            }
            if (const std::string v = value("IsBaby:"); !v.empty() && (v[0] == '1' || v[0] == 't') != (mob->growth < 0)) {  // (Zombie, Piglin, Zoglin: IsBaby, for good)
                mob->growth = mob->growth < 0 ? 0 : -2000000000;
                mob->fitSize();
            }
            if (const std::string trap = value("SkeletonTrap:"); entity == "skeleton_horse" && !trap.empty()) mob->trap = trap[0] == '1' || trap[0] == 't';
            if (const std::string pumpkin = value("Pumpkin:"); entity == "snow_golem" && !pumpkin.empty()) mob->sheared = pumpkin[0] == '0' || pumpkin[0] == 'f';  // (SnowGolem: Pumpkin)
            if (const std::string v = value("powered:"); entity == "creeper" && !v.empty()) mob->charged = v[0] == '1' || v[0] == 't';  // (Creeper: powered)
            if (const std::string v = value("Color:"); entity == "sheep" && !v.empty()) mob->color = std::atoi(v.c_str()) & 15;  // (Sheep: Color)
            if (const std::string v = value("Type:"); entity == "mooshroom" && !v.empty()) mob->variant = v.find("brown") != std::string::npos ? "brown" : "red";  // (MushroomCow: Type)
            if (const std::string v = value("variant:"); !v.empty() && (entity == "pig" || entity == "cow" || entity == "chicken" || entity == "wolf" || entity == "cat")) {
                mob->variant = v.rfind("minecraft:", 0) == 0 ? v.substr(10) : v;  // (VariantHolder: variant, "minecraft:warm")
            }
            const bool horse = horseFamily(entity);
            if (horse) {  // (AbstractHorse / Llama: Variant, Strength, ChestedHorse, equipment:{body:{id:...}})
                if (const std::string v = value("Variant:"); !v.empty()) mob->coat = std::atoi(v.c_str());
                if (const std::string v = value("Strength:"); !v.empty()) mob->strength = std::clamp(std::atoi(v.c_str()), 1, 5);
                if (const std::string v = value("ChestedHorse:"); !v.empty() && (v[0] == '1' || v[0] == 't') && chestedKind(entity)) {
                    mob->chested = true;
                    mob->cartItems = std::make_shared<SimpleContainer>(15);
                }
            }
            if (const std::size_t b = nbt.find("body:"); b != std::string::npos && (horse || entity == "wolf")) {
                if (const auto it = itemRegistry().find(value("id:", b))) mob->body = ItemStack(*it, 1);
            }
            if (entity == "copper_golem") mob->poppy = nbt.find("saddle:{") != std::string::npos;  // (its antenna is its saddle slot)
            else if (nbt.find("saddle:{") != std::string::npos || nbt.find("SaddleItem:") != std::string::npos) mob->saddled = true;  // (equipment:{saddle:{id:...}})
            if (horse && (nbt.find("Owner:") != std::string::npos || nbt.find("Tame:1") != std::string::npos)) {  // (a horse's own taming)
                mob->horseTamed = mob->persistent = true;
            } else if (nbt.find("Owner:") != std::string::npos || nbt.find("Tame:1") != std::string::npos) {  // a pet of the player's (any owner counts as the player)
                mob->tamed = mob->persistent = true;
                if (entity == "wolf") mob->health = 40.0f;
                const std::string sit = value("Sitting:");
                mob->sitting = !sit.empty() && (sit[0] == '1' || sit[0] == 't');
            }
            if (entity == "wandering_trader") s.stockWanderingTrader(*mob);
            if (entity == "villager") {  // VillagerData
                const std::string level = value("level:");
                s.setUpVillager(*mob, value("profession:"), level.empty() ? 1 : std::atoi(level.c_str()), value("type:").empty() ? "plains" : value("type:"));
            }
            if (entity == "zombie_villager" && nbt.find("VillagerData:") != std::string::npos) {  // (no offers: those it had as a villager)
                const std::string level = value("level:");
                mob->profession = value("profession:") == "none" ? "" : value("profession:");
                mob->variant = value("type:").empty() ? "plains" : value("type:");
                mob->villagerLevel = std::clamp(level.empty() ? 1 : std::atoi(level.c_str()), 1, 5);
            }
            if (const std::string t = value("ConversionTime:"); entity == "zombie_villager" && !t.empty() && std::atoi(t.c_str()) > 0) mob->conversion = std::atoi(t.c_str());
            // (Entity Fire: the ticks it burns for; a whole key only, so "HasVisualFire:" does not count)
            for (std::size_t at = nbt.find("Fire:"); at != std::string::npos; at = nbt.find("Fire:", at + 1)) {
                if (at > 0 && std::string_view("{, ").find(nbt[at - 1]) == std::string_view::npos) continue;
                mob->burn = std::atoi(nbt.c_str() + at + 5);
                break;
            }
            if (const std::string age = value("Age:"); !age.empty() && std::atoi(age.c_str()) < 0 && mob->growth == 0) {  // (AgeableMob: Age, a baby)
                mob->growth = std::atoi(age.c_str());
                mob->fitSize();
            }
            if (const auto given = parseSnbt(arg("nbt", "{}"))) {
                NbtTag rest = NbtTag::compound();
                for (const char* key : {"Tags", "Motion", "Rotation"}) {
                    if (const NbtTag* v = given->get(key)) rest.put(key, *v);
                }
                if (!rest.fields.empty()) (void)writeData({'e', mob->id, {}, {}, {}}, std::move(rest));
            }
        }
    } else {
        return fail("Firecrest has no " + tr("entity.minecraft." + entity) + " yet");
    }
    say(tr("commands.summon.success", {tr("entity.minecraft." + entity)}));
}

void CommandRunner::spawnpoint(bool world) {
    Pos at = find("pos") != nullptr ? position(arg("pos"), true) : Pos{std::floor(s.player_.x), std::floor(s.player_.y), std::floor(s.player_.z), true};
    if (!at.ok) return;
    if (!world && find("targets") != nullptr && !picksPlayer(arg("targets"))) return;
    s.spawn_ = {at.x + 0.5, at.y, at.z + 0.5};
    s.spawnKept_ = false;  // (kept with the next save)
    const std::string rotation = arg("rotation");
    const std::string angle = rotation.empty() ? "0.0" : rotation.substr(0, rotation.find(' '));
    if (world) return say(tr("commands.setworldspawn.success", {std::to_string(static_cast<int>(at.x)), std::to_string(static_cast<int>(at.y)), std::to_string(static_cast<int>(at.z)), angle}));
    say(tr("commands.spawnpoint.success.single", {std::to_string(static_cast<int>(at.x)), std::to_string(static_cast<int>(at.y)), std::to_string(static_cast<int>(at.z)), angle, "minecraft:overworld", s.services_.playerName}));
}

void CommandRunner::help() {
    const CommandTree& tree = *s.commands_;
    if (const std::string* name = find("command")) {
        std::string first = stripNamespace(name->substr(0, name->find(' ')));
        const CommandNode* node = tree.resolve({first});
        if (node == nullptr || (node->restricted && !s.info_.allowCommands)) return fail(tr("commands.help.failed"));
        const CommandNode& target = tree.continuation(*node);
        for (const auto& child : target.children) {
            if (child->restricted && !s.info_.allowCommands) continue;
            say("/" + first + " " + child->usageText() + (child->children.empty() ? "" : " ..."));
        }
        return say(commandUsageLine(tree, *node, s.info_.allowCommands));
    }
    for (const auto& root : tree.root().children) {
        if (root->restricted && !s.info_.allowCommands) continue;
        say(commandUsageLine(tree, *root, s.info_.allowCommands));
    }
}

// item replace entity <targets> <slot> with <item> [<count>]
// "diamond_pickaxe[damage=200]": the item with its components kept as text, the damage component as the stack's wear.
std::optional<ItemStack> itemStackArgument(std::string id, int count) {
    std::string components;
    if (const std::size_t bracket = id.find_first_of("[{"); bracket != std::string::npos) {
        components = id.substr(bracket);
        id.erase(bracket);
        if (components == "[]") components.clear();
    }
    const auto item = itemRegistry().find(id);
    if (!item || *item == Item::Air) return std::nullopt;
    ItemStack stack(*item, std::max(1, count));
    stack.components = components;
    if (const std::size_t at = components.find("damage="); at != std::string::npos && (at == 0 || components[at - 1] == '[' || components[at - 1] == ',')) {
        stack.damage = std::clamp(std::atoi(components.c_str() + at + 7), 0, std::max(0, stack.maxDamage()));
    }
    for (const auto& [name, entry] : componentEntries(components)) {  // custom_name="Home" (a plain string; a text component is not read)
        const std::size_t open = entry.find('"'), close = entry.rfind('"');
        if (name == "custom_name" && open != std::string::npos && close > open) stack.customName = entry.substr(open + 1, close - open - 1);
    }
    return stack;
}

// SlotRanges: the slots a name stands for ("container.3", "armor.*") on each owner the target picks. Null after an error.
std::optional<std::vector<CommandRunner::Slots>> CommandRunner::slotsOf(const std::string& target, bool block, const std::string& slots, bool source) {
    const std::size_t dot = slots.find('.');
    const std::string group = slots.substr(0, dot), which = dot == std::string::npos ? "" : slots.substr(dot + 1);
    const auto range = [&](Slots& out, int first, int count) {
        if (which == "*") for (int k = 0; k < count; ++k) out.list.push_back(first + k);
        else if (!which.empty() && std::isdigit(static_cast<unsigned char>(which[0])) && std::atoi(which.c_str()) < count) out.list.push_back(first + std::atoi(which.c_str()));
    };
    std::vector<Slots> owners;
    if (block) {
        const Pos p = position(target, true);
        if (!p.ok) return std::nullopt;
        const std::array<int, 3> pos = {static_cast<int>(p.x), static_cast<int>(p.y), static_cast<int>(p.z)};
        const StorageKind kind = storageKindOf(s.registry_->type(s.renderer_.level().block(pos[0], pos[1], pos[2])).name);
        if (kind == StorageKind::None) {
            fail(tr(source ? "commands.item.source.not_a_container" : "commands.item.target.not_a_container", {std::to_string(pos[0]), std::to_string(pos[1]), std::to_string(pos[2])}));
            return std::nullopt;
        }
        owners.push_back({-1, pos, {}});
        if (group == "container") range(owners[0], 0, s.storages_.ensure(pos, kind).items.size());
    } else {
        const SelectorPtr selRead = selector(target);
        const Selector& sel = *selRead;
        if (!selectorOptionsKnown(sel)) return std::nullopt;
        for (const Found& e : entities(sel)) {
            Slots o{e.mob, {}, {}};
            const bool player = e.mob == 0;
            const Mob* m = !player && s.mobSim_ ? s.mobSim_->find(e.mob) : nullptr;
            if (player && group == "container") range(o, 0, 36);
            else if (player && group == "hotbar") range(o, 0, 9);
            else if (player && group == "inventory") range(o, 9, 27);
            else if (player && group == "enderchest") range(o, kEnder, 27);
            else if (m != nullptr && m->cartItems && (group == "container" || group == "horse")) range(o, 0, m->cartItems->size());
            else if (group == "weapon") {
                if (which.empty() || which == "mainhand" || which == "*") o.list.push_back(player ? s.inventory_.selected : -1);
                if (which == "offhand" || which == "*") o.list.push_back(player ? Inventory::kOffhand : -2);
            } else if (group == "armor") {
                static const char* const kArmor[4] = {"head", "chest", "legs", "feet"};
                static const int kPlayer[4] = {Inventory::kHead, Inventory::kChest, Inventory::kLegs, Inventory::kFeet};
                for (int k = 0; k < 4; ++k) {
                    if (which == "*" || which == kArmor[k]) o.list.push_back(player ? kPlayer[k] : -3 - k);
                }
            }
            owners.push_back(std::move(o));
        }
        if (owners.empty()) {
            fail(tr("argument.entity.notfound.entity"));
            return std::nullopt;
        }
    }
    return owners;
}

// (a mob's slots here: -1 its hand, -2 the other, -3 to -6 its armour from the head down)
static std::size_t gearSlot(int slot) { return slot == -1 ? 4 : slot == -2 ? 5 : static_cast<std::size_t>(-3 - slot); }

ItemStack CommandRunner::slotItem(const Slots& owner, int slot) {
    if (owner.mob == -1) return s.storages_.find(owner.pos) != nullptr ? s.storages_.find(owner.pos)->items.item(slot) : ItemStack();
    if (owner.mob == 0) return slot >= kEnder ? s.enderChest_.item(slot - kEnder) : s.inventory_.item(slot);
    const Mob* m = s.mobSim_ ? s.mobSim_->find(owner.mob) : nullptr;
    if (m == nullptr) return {};
    if (slot >= 0) return m->cartItems->item(slot);
    return gearStack(*m, gearSlot(slot));
}

bool CommandRunner::setSlot(const Slots& owner, int slot, const ItemStack& stack) {
    if (owner.mob == -1) {
        BlockStorage* storage = s.storages_.find(owner.pos);
        if (storage == nullptr) return false;
        storage->items.item(slot) = stack;
        if (s.redstone_) s.redstone_->blockChanged(owner.pos[0], owner.pos[1], owner.pos[2]);
        return true;
    }
    if (owner.mob == 0) {
        if (slot >= kEnder) s.enderChest_.item(slot - kEnder) = stack;
        else s.inventory_.item(slot) = stack;
        return true;
    }
    Mob* m = s.mobSim_ ? s.mobSim_->find(owner.mob) : nullptr;
    if (m == nullptr) return false;
    if (slot >= 0) m->cartItems->item(slot) = stack;
    else setGear(*m, gearSlot(slot), stack);
    return true;
}

// ItemCommands: modify | (replace | fill | override) ... with <item> [count] | from <source> <slots> [modifier]. replace gives the stacks to the first slots, fill goes
// round them until every slot has one, override empties the slots left over.
void CommandRunner::itemReplace() {
    // (the words before the slots are of the target, those after "from" of the source)
    const auto from = std::find(literals.begin(), literals.end(), "from");
    const auto isBlock = [](auto a, auto b) { return std::find(a, b, "block") != b; };
    const bool block = isBlock(literals.begin(), from);
    const auto owners = slotsOf(arg("target"), block, arg("slots"), false);
    if (!owners) return;
    if (std::all_of(owners->begin(), owners->end(), [](const Slots& o) { return o.list.empty(); })) return fail(tr("commands.item.target.no_such_slot", {arg("slots")}));
    std::shared_ptr<const nlohmann::json> modifier;
    if (find("modifier") != nullptr) {
        modifier = dataArgument("item_modifier", arg("modifier"));
        if (!modifier || !s.loot_) return fail(tr("argument.resource_or_id.no_such_element", {withNamespace(arg("modifier")), "minecraft:item_modifier"}));
    }
    const std::array<int, 3> here = {static_cast<int>(std::floor(src.x)), static_cast<int>(std::floor(src.y)), static_cast<int>(std::floor(src.z))};
    const auto modified = [&](ItemStack stack) {
        if (modifier && !stack.isEmpty()) s.loot_->modify(*modifier, stack, s.rng_, &here);
        stack.count = std::min(stack.count, stack.isEmpty() ? 0 : stack.maxStackSize());
        return stack;
    };
    std::vector<ItemStack> items;
    if (has("with")) {
        const auto made = itemStackArgument(arg("item"), 1);
        if (!made) return fail("Unknown item '" + arg("item").substr(0, arg("item").find_first_of("[{")) + "'");
        ItemStack stack = *made;
        stack.count = std::min(std::max(1, find("count") != nullptr ? std::atoi(arg("count").c_str()) : 1), stack.maxStackSize());
        if (!session::potionOf(stack).empty()) session::dressPotion(stack);
        items.push_back(std::move(stack));
    } else if (from != literals.end()) {
        const auto sources = slotsOf(arg("source"), isBlock(from, literals.end()), arg("sourceSlots"), true);
        if (!sources) return;
        for (const Slots& o : *sources) {
            for (const int slot : o.list) items.push_back(modified(slotItem(o, slot)));
        }
        if (items.empty()) return fail(tr("commands.item.source.no_such_slot", {arg("sourceSlots")}));
    }
    const bool modify = has("modify"), fillAll = has("fill"), override_ = has("override");
    int changed = 0, touched = 0;
    for (const Slots& o : *owners) {
        const int before = changed;
        for (std::size_t i = 0; i < o.list.size(); ++i) {
            if (!modify && !fillAll && !override_ && i >= items.size()) break;
            const ItemStack old = modify ? slotItem(o, o.list[i]) : ItemStack();
            if (modify && old.isEmpty()) continue;
            changed += setSlot(o, o.list[i], modify ? modified(old) : fillAll ? items[i % items.size()] : i < items.size() ? items[i] : ItemStack()) ? 1 : 0;
        }
        touched += changed > before ? 1 : 0;
    }
    if (changed == 0) return fail(tr("commands.item.target.no_changes", {arg("slots")}));
    result = changed;
    const std::string item = items.size() == 1 ? "[" + itemDisplayName(items[0], s.services_.language) + "]" : std::string();
    const std::string verb = modify ? "modify" : changed == 1 && !item.empty() ? "set" : "replace", known = verb == "replace" && !item.empty() ? ".known_item" : "";
    std::vector<std::string> words;
    if (block) {
        const std::array<int, 3>& at = owners->front().pos;
        if (verb != "set") words.push_back(std::to_string(changed));
        for (const int v : at) words.push_back(std::to_string(v));
        if (verb == "set" || !known.empty()) words.push_back(item);
        return say(tr("commands.item.block." + verb + ".success" + known, words));
    }
    if (verb != "set" && touched == 1) words.push_back(std::to_string(changed));
    std::string who = std::to_string(touched);
    if (touched == 1) {
        for (const Slots& o : *owners) who = o.list.empty() ? who : nameOf(o.mob);
    }
    words.push_back(who);
    if (verb == "set" || !known.empty()) words.push_back(item);
    say(tr("commands.item.entity." + verb + ".success." + (touched == 1 ? "single" : "multiple") + known, words));
}

void CommandRunner::messageCommands() {
    const std::string name = nameOf(src.mob);  // (/execute as a mob: its name speaks)
    // (A data pack's chat type, when the world has one, in the game's words' place.)
    const auto typed = [&](const char* type, const char* key, const std::string& words) {
        const std::string own = s.packChat(type, name, words, name);
        return own.empty() ? tr(key, {name, words}) : own;
    };
    if (command == "say") return tell(typed("say_command", "chat.type.announcement", arg("message")));
    if (command == "me") return tell(typed("emote_command", "chat.type.emote", arg("action")));
    if (command == "msg") {
        if (!picksPlayer(arg("targets"))) return;
        const std::string grey = std::string(kSection) + "7" + kSection + "o";
        const std::string out = s.packChat("msg_command_outgoing", name, arg("message"), name), in = s.packChat("msg_command_incoming", name, arg("message"), name);
        tell(out.empty() ? grey + tr("commands.message.display.outgoing", {name, arg("message")}) : out);
        tell(in.empty() ? grey + tr("commands.message.display.incoming", {name, arg("message")}) : in);
        return;
    }
    if (command == "tellraw") {
        if (!picksPlayer(arg("targets"))) return;
        const std::string raw = arg("message");
        nlohmann::json parsed = nlohmann::json::parse(raw, nullptr, false);
        if (parsed.is_discarded()) {
            const auto tag = parseSnbt(raw);
            if (!tag || (tag->type != NbtTag::Type::Compound && tag->type != NbtTag::Type::List)) return tell(raw);
            parsed = nbtToJson(*tag);
        }
        s.addChatMessage(parseChatComponent(resolved(parsed)));
        return;
    }
    // TeamMsgCommand: to the speaker's own team, of which only the player can read it
    const Mob* speaker = src.mob != 0 && s.mobSim_ ? s.mobSim_->find(src.mob) : nullptr;
    const Team* team = s.scoreboard_.teamOf(src.mob == 0 ? s.services_.playerName : speaker != nullptr ? mobHolder(*speaker) : std::string());
    if (team == nullptr) return fail(tr("commands.teammsg.failed.noteam"));
    const std::string shown = "[" + team->displayName + kSection + "r]";
    if (src.mob == 0) return tell(tr("chat.type.team.sent", {shown, name, arg("message")}));
    if (const Team* mine = s.scoreboard_.teamOf(s.services_.playerName); mine != nullptr && mine->name == team->name) tell(tr("chat.type.team.text", {shown, name, arg("message")}));
}

// ScoreboardCommand: objectives add / remove / list / setdisplay / modify, players set / add / remove / get / reset / list / operation.
// Only the sidebar slot is shown. (Teams: teamCommand.)
// TriggerCommand: the player's own score on a trigger objective, once it is enabled (and locked again after): plus one, plus a value, or set.
void CommandRunner::triggerCommand() {
    Scoreboard& b = s.scoreboard_;
    const Objective* o = objectiveNamed(arg("objective"));
    if (o == nullptr) return;
    if (o->criteria != "trigger") return fail(tr("commands.trigger.failed.invalid"));
    const std::string& me = s.services_.playerName;
    const auto look = b.looks.find({me, o->name});
    if (!b.score(me, o->name) || look == b.looks.end() || !look->second.unlocked) return fail(tr("commands.trigger.failed.unprimed"));
    look->second.unlocked = false;
    int& v = b.access(me, o->name);
    const std::string name = tr("chat.square_brackets", {o->displayName + kSection + "r"});
    const int value = std::atoi(arg("value").c_str());
    if (has("set")) v = value;
    else v = static_cast<int>(static_cast<unsigned int>(v) + static_cast<unsigned int>(has("add") ? value : 1));
    result = v;
    say(has("set") ? tr("commands.trigger.set.success", {name, arg("value")}) : has("add") ? tr("commands.trigger.add.success", {name, arg("value")}) : tr("commands.trigger.simple.success", {name}));
}

void CommandRunner::scoreboardCommand() {
    Scoreboard& b = s.scoreboard_;
    const auto shown = [&](const Objective& o) { return tr("chat.square_brackets", {o.displayName + kSection + "r"}); };  // getFormattedDisplayName (its colour ends with it)
    const auto component = [&](const std::string& raw) { return this->component(raw); };
    const auto joined = [](const std::vector<std::string>& list) {
        std::string out;
        for (const std::string& item : list) out += (out.empty() ? "" : ", ") + item;
        return out;
    };
    if (has("objectives")) {
        if (has("list")) {
            std::vector<std::string> names;
            for (const Objective& o : b.objectives) names.push_back(shown(o));
            result = static_cast<int>(names.size());
            return say(names.empty() ? tr("commands.scoreboard.objectives.list.empty") : tr("commands.scoreboard.objectives.list.success", {std::to_string(names.size()), joined(names)}));
        }
        if (has("add")) {
            const std::string name = arg("objective");
            if (b.objective(name) != nullptr) return fail(tr("commands.scoreboard.objectives.add.duplicate"));
            b.objectives.push_back({name, arg("criteria"), find("displayName") != nullptr ? component(arg("displayName")) : name, false});
            result = static_cast<int>(b.objectives.size());
            return say(tr("commands.scoreboard.objectives.add.success", {shown(b.objectives.back())}));
        }
        const Objective* named = find("objective") != nullptr ? objectiveNamed(arg("objective")) : nullptr;
        if (find("objective") != nullptr && named == nullptr) return;
        if (has("remove")) {
            const std::string text = shown(*named);
            b.removeObjective(named->name);
            result = static_cast<int>(b.objectives.size());
            return say(tr("commands.scoreboard.objectives.remove.success", {text}));
        }
        if (has("setdisplay")) {
            const std::string slot = arg("slot");
            std::string& shownThere = slot == "sidebar" ? b.sidebar : b.displays[slot];
            result = 0;
            if (named == nullptr) {
                if (shownThere.empty()) return fail(tr("commands.scoreboard.objectives.display.alreadyEmpty"));
                shownThere.clear();
                return say(tr("commands.scoreboard.objectives.display.cleared", {slot}));
            }
            if (shownThere == named->name) return fail(tr("commands.scoreboard.objectives.display.alreadySet"));
            shownThere = named->name;
            return say(tr("commands.scoreboard.objectives.display.set", {slot, named->displayName}));
        }
        Objective& o = *b.objective(named->name);  // modify
        result = 0;
        if (has("displayname")) {
            const std::string display = component(arg("displayName"));
            if (display == o.displayName) return;
            o.displayName = display;
            return say(tr("commands.scoreboard.objectives.modify.displayname", {o.name, shown(o)}));
        }
        if (has("rendertype")) {
            if (has("hearts") == o.hearts) return;
            o.hearts = has("hearts");
            return say(tr("commands.scoreboard.objectives.modify.rendertype", {shown(o)}));
        }
        if (has("numberformat")) {
            o.numberFormat = numberFormat(component);
            return say(tr(o.numberFormat.empty() ? "commands.scoreboard.objectives.modify.objectiveFormat.clear" : "commands.scoreboard.objectives.modify.objectiveFormat.set", {shown(o)}));
        }
        const bool on = arg("value") == "true";  // displayautoupdate: a score's own display name is taken from its holder again with each change (ponytail: Falcon's rows always are)
        if (o.autoUpdate == on) return;
        o.autoUpdate = on;
        say(tr(std::string("commands.scoreboard.objectives.modify.displayAutoUpdate.") + (on ? "enable" : "disable"), {shown(o)}));
        return;
    }
    // players
    if (has("enable") || has("display")) {  // (enableTrigger; setScoreDisplay / setScoreNumberFormat)
        const std::vector<Holder> targets = holders(arg("targets"));
        if (targets.empty()) return;
        const Objective* o = objectiveNamed(arg("objective"));
        if (o == nullptr) return;
        const std::string name = shown(*o), n = std::to_string(targets.size());
        if (has("enable")) {
            if (o->criteria != "trigger") return fail(tr("commands.scoreboard.players.enable.invalid"));
            int changed = 0;
            for (const Holder& t : targets) {
                (void)b.access(t.name, o->name);
                Scoreboard::Look& look = b.looks[{t.name, o->name}];
                changed += look.unlocked ? 0 : 1;
                look.unlocked = true;
            }
            if (changed == 0) return fail(tr("commands.scoreboard.players.enable.failed"));
            result = changed;
            return say(targets.size() == 1 ? tr("commands.scoreboard.players.enable.success.single", {name, targets[0].shown}) : tr("commands.scoreboard.players.enable.success.multiple", {name, n}));
        }
        const bool naming = has("name");
        const std::string value = naming ? (find("name") != nullptr ? component(arg("name")) : std::string()) : numberFormat(component);
        for (const Holder& t : targets) {
            (void)b.access(t.name, o->name);
            (naming ? b.looks[{t.name, o->name}].name : b.looks[{t.name, o->name}].format) = value;
        }
        result = static_cast<int>(targets.size());
        const std::string key = std::string("commands.scoreboard.players.display.") + (naming ? "name." : "numberFormat.") + (value.empty() ? "clear" : "set") + ".success." + (targets.size() == 1 ? "single" : "multiple");
        std::vector<std::string> args;
        if (naming && !value.empty()) args.push_back(value + kSection + "r");
        args.push_back(targets.size() == 1 ? targets[0].shown : n);
        args.push_back(name);
        return say(tr(key, args));
    }
    if (has("list")) {
        if (find("target") == nullptr) {
            const std::vector<std::string> names = b.tracked();
            result = static_cast<int>(names.size());
            return say(names.empty() ? tr("commands.scoreboard.players.list.empty") : tr("commands.scoreboard.players.list.success", {std::to_string(names.size()), joined(names)}));
        }
        const std::vector<Holder> one = holders(arg("target"));
        if (one.empty()) return;
        std::vector<std::pair<std::string, int>> rows;
        for (const Objective& o : b.objectives) {
            if (const auto v = b.score(one[0].name, o.name)) rows.emplace_back(shown(o), *v);
        }
        result = static_cast<int>(rows.size());
        if (rows.empty()) return say(tr("commands.scoreboard.players.list.entity.empty", {one[0].shown}));
        say(tr("commands.scoreboard.players.list.entity.success", {one[0].shown, std::to_string(rows.size())}));
        for (const auto& [objective, value] : rows) say(tr("commands.scoreboard.players.list.entity.entry", {objective, std::to_string(value)}));
        return;
    }
    const std::vector<Holder> targets = holders(arg(find("target") != nullptr ? "target" : "targets"));
    if (targets.empty()) return;
    const std::string objectiveName = arg(find("targetObjective") != nullptr ? "targetObjective" : "objective");
    if (has("reset") && find("objective") == nullptr) {
        for (const Holder& h : targets) b.reset(h.name, "");
        result = static_cast<int>(targets.size());
        return say(targets.size() == 1 ? tr("commands.scoreboard.players.reset.all.single", {targets[0].shown}) : tr("commands.scoreboard.players.reset.all.multiple", {std::to_string(targets.size())}));
    }
    const Objective* o = objectiveNamed(objectiveName);
    if (o == nullptr) return;
    const std::string name = shown(*o), n = std::to_string(targets.size());
    if (has("get")) {
        const auto v = b.score(targets[0].name, o->name);
        if (!v) return fail(tr("commands.scoreboard.players.get.null", {o->name, targets[0].shown}));
        result = *v;
        return say(tr("commands.scoreboard.players.get.success", {targets[0].shown, std::to_string(*v), name}));
    }
    if (has("reset")) {
        for (const Holder& h : targets) b.reset(h.name, o->name);
        result = static_cast<int>(targets.size());
        return say(targets.size() == 1 ? tr("commands.scoreboard.players.reset.specific.single", {name, targets[0].shown}) : tr("commands.scoreboard.players.reset.specific.multiple", {name, n}));
    }
    int total = 0;
    if (has("operation")) {
        const std::vector<Holder> sources = holders(arg("source"));
        if (sources.empty()) return;
        const Objective* from = objectiveNamed(arg("sourceObjective"));
        if (from == nullptr) return;
        for (const Holder& t : targets) {
            for (const Holder& h : sources) {
                const int bValue = b.access(h.name, from->name), aValue = b.access(t.name, o->name);
                const auto done = scoreOperation(arg("operation"), aValue, bValue);
                if (!done) return fail(tr(arg("operation") == "/=" || arg("operation") == "%=" ? "arguments.operation.div0" : "arguments.operation.invalid"));
                b.access(t.name, o->name) = done->first;
                if (arg("operation") == "><") b.access(h.name, from->name) = done->second;
            }
            total += b.access(t.name, o->name);
        }
        result = total;
        return say(targets.size() == 1 ? tr("commands.scoreboard.players.operation.success.single", {name, targets[0].shown, std::to_string(total)}) : tr("commands.scoreboard.players.operation.success.multiple", {name, n}));
    }
    const int value = std::atoi(arg("score").c_str());
    for (const Holder& t : targets) {
        int& v = b.access(t.name, o->name);
        v = has("set") ? value : has("add") ? static_cast<int>(static_cast<unsigned int>(v) + static_cast<unsigned int>(value)) : static_cast<int>(static_cast<unsigned int>(v) - static_cast<unsigned int>(value));
        total += v;
    }
    result = total;
    const std::string verb = has("set") ? "set" : has("add") ? "add" : "remove", key = "commands.scoreboard.players." + verb + ".success.";
    if (verb == "set") return say(targets.size() == 1 ? tr(key + "single", {name, targets[0].shown, arg("score")}) : tr(key + "multiple", {name, n, arg("score")}));
    say(targets.size() == 1 ? tr(key + "single", {arg("score"), name, targets[0].shown, std::to_string(total)}) : tr(key + "multiple", {arg("score"), name, n}));
}

// ExecuteCommand: the modifiers in order, each forking the contexts (as, at: one for each entity found) or dropping some (if, unless),
// then the command after "run" once for each context left, or the test the command ends with. ponytail: not done are
// if/unless predicate, function and stopwatch, and `in` another dimension (commands only reach the one the player is in).
void CommandRunner::execute(const CommandParse& parse, const std::string& text) {
    struct Store {
        bool success;
        std::vector<std::string> holders;
        std::string objective;
        std::optional<DataTarget> data;  // (store into a storage, a block or an entity: at `path`, as `type`, times `scale`)
        std::string path, type;
        double scale = 1.0;
        std::string bossbar;  // (store into a custom bossbar's value, or its max with bossbarMax)
        bool bossbarMax = false;
    };
    struct Context {
        Source src;
        std::vector<Store> stores;
    };
    std::vector<Context> contexts{{src, {}}};
    const auto word = [&](std::size_t i) { return i < parse.parts.size() ? text.substr(parse.parts[i].start, parse.parts[i].end - parse.parts[i].start) : std::string(); };
    // One context for each entity the selector finds in each context (`change` makes it from the entity).
    const auto fork = [&](const std::string& selectorText, const auto& change) {
        std::vector<Context> next;
        for (const Context& c : contexts) {
            src = c.src;
            const SelectorPtr selRead = selector(selectorText);
            const Selector& sel = *selRead;
            if (!selectorOptionsKnown(sel)) return false;
            for (const Found& e : entities(sel, true)) {
                Context n = c;
                change(n.src, e);
                next.push_back(std::move(n));
            }
        }
        contexts = std::move(next);
        return true;
    };
    const auto keep = [&](const Context& c, int value, bool ok) {  // ExecuteCommand.storeValue
        for (const Store& st : c.stores) {
            for (const std::string& h : st.holders) s.scoreboard_.access(h, st.objective) = st.success ? (ok ? 1 : 0) : (ok ? value : 0);
            for (GameSession::CustomBossbar& b : s.bossbars_) {
                if (st.bossbar.empty() || b.id != st.bossbar) continue;
                const int v = st.success ? (ok ? 1 : 0) : (ok ? value : 0);
                if (st.bossbarMax) b.max = std::max(1, v);
                else b.value = v;
            }
            if (st.data) {  // (ExecuteCommand.storeData: the number put at the path in that type)
                const double v = (st.success ? (ok ? 1.0 : 0.0) : (ok ? value : 0)) * st.scale;
                NbtTag tag;
                if (st.type == "float" || st.type == "double") tag.type = st.type == "float" ? NbtTag::Type::Float : NbtTag::Type::Double, tag.real = v;
                else tag = NbtTag::ofInteger(st.type == "byte" ? NbtTag::Type::Byte : st.type == "short" ? NbtTag::Type::Short : st.type == "long" ? NbtTag::Type::Long : NbtTag::Type::Int,
                                             static_cast<std::int64_t>(std::floor(v)));
                if (const auto path = NbtPath::parse(st.path)) {
                    NbtTag room;
                    NbtTag* const kept = storageOf(*st.data);
                    for (NbtTag* at : path->getOrCreate(kept != nullptr ? *kept : (room = readData(*st.data)))) *at = tag;
                    if (kept == nullptr) (void)writeData(*st.data, std::move(room));
                }
            }
        }
    };
    // A test of if/unless (the words from `i`, at "if"): how many pass (1 or 0, or a count of entities); nullopt after an error.
    const auto test = [&](std::size_t i) -> std::optional<int> {
        const std::string kind = word(i + 1);
        if (kind == "block" || kind == "loaded") {
            if (kind == "loaded" && elsewhere()) return 0;
            const Pos p = position(word(i + 2), true);
            if (!p.ok) return std::nullopt;
            const bool loaded = s.renderer_.level().isLoaded(static_cast<int>(p.x), static_cast<int>(p.z)) && p.y >= kMinY && p.y < kMaxY;
            if (kind == "loaded") return loaded ? 1 : 0;
            if (!loaded) {
                fail(tr("argument.pos.unloaded"));
                return std::nullopt;
            }
            return matches(s.renderer_.level().block(static_cast<int>(p.x), static_cast<int>(p.y), static_cast<int>(p.z)), word(i + 3)) ? 1 : 0;
        }
        if (kind == "entity") {
            const SelectorPtr selRead = selector(word(i + 2));
            const Selector& sel = *selRead;
            if (!selectorOptionsKnown(sel)) return std::nullopt;
            return static_cast<int>(entities(sel, true).size());
        }
        if (kind == "dimension") return s.dimensionIndex(word(i + 2)) == (src.dimension >= 0 ? src.dimension : s.dimension_) ? 1 : 0;
        if (kind == "data") {  // data <entity|block|storage> <target> <path>: how many tags the path finds
            const auto target = dataTarget(word(i + 2), word(i + 3));
            if (!target) return std::nullopt;
            const auto path = NbtPath::parse(word(i + 4));
            if (!path) {
                fail(tr("arguments.nbtpath.node.invalid"));
                return std::nullopt;
            }
            NbtTag room;
            return static_cast<int>(path->get(lookAt(*target, room, &*path)).size());
        }
        if (kind == "biome") {  // a biome or a #tag
            const Pos p = position(word(i + 2), true);
            if (!p.ok) return std::nullopt;
            const std::string biome(s.biomeNameAt(static_cast<int>(p.x), static_cast<int>(p.y), static_cast<int>(p.z)));
            const std::string want = word(i + 3);
            if (want.empty() || want[0] != '#') return stripNamespace(biome) == stripNamespace(want) ? 1 : 0;
            return s.biomeInTag(biome, want.substr(1)) ? 1 : 0;
        }
        if (kind == "predicate") {
            const auto predicate = dataArgument("predicate", word(i + 2));
            if (!predicate) {
                fail(tr("argument.resource_or_id.no_such_element", {withNamespace(word(i + 2)), "minecraft:predicate"}));
                return std::nullopt;
            }
            return predicateMet(*predicate, src.mob) ? 1 : 0;
        }
        if (kind == "stopwatch") {
            const auto& all = s.cmd_.stopwatches;
            const auto it = all.find(withNamespace(word(i + 2)));
            if (it == all.end()) {
                fail(tr("commands.stopwatch.does_not_exist", {withNamespace(word(i + 2))}));
                return std::nullopt;
            }
            return inRange(word(i + 3), it->second + s.stopwatchClock()) ? 1 : 0;
        }
        if (kind == "function") {  // passes when one of them returned something other than 0
            const std::vector<std::string> list = packs(s).named(withNamespace(word(i + 2)));
            if (list.empty()) {
                fail(tr("arguments.function.unknown", {withNamespace(word(i + 2))}));
                return std::nullopt;
            }
            for (const std::string& id : list) {
                Frame out;
                int ran = 0;
                std::string error;
                if (call(s, id, nullptr, src, frame != nullptr ? frame->depth + 1 : 1, out, ran, error) && out.done) return out.ok && out.value != 0 ? 1 : 0;
            }
            return 0;
        }
        if (kind == "slots") {  // how many slots of that name there are
            const auto owners = slotsOf(word(i + 3), word(i + 2) == "block", word(i + 4), true);
            if (!owners) return std::nullopt;
            int count = 0;
            for (const Slots& o : *owners) count += static_cast<int>(o.list.size());
            return count;
        }
        if (kind == "blocks") {  // blocks <start> <end> <destination> all|masked: the count of blocks when the two boxes match (air in the first skipped when masked)
            const Pos a = position(word(i + 2), true), b = position(word(i + 3), true), d = position(word(i + 4), true);
            if (!a.ok || !b.ok || !d.ok) return std::nullopt;
            const int x0 = static_cast<int>(std::min(a.x, b.x)), y0 = static_cast<int>(std::min(a.y, b.y)), z0 = static_cast<int>(std::min(a.z, b.z));
            const int x1 = static_cast<int>(std::max(a.x, b.x)), y1 = static_cast<int>(std::max(a.y, b.y)), z1 = static_cast<int>(std::max(a.z, b.z));
            if (static_cast<long long>(x1 - x0 + 1) * (y1 - y0 + 1) * (z1 - z0 + 1) > 32768) {
                fail(tr("commands.execute.blocks.toobig", {"32768", std::to_string(static_cast<long long>(x1 - x0 + 1) * (y1 - y0 + 1) * (z1 - z0 + 1))}));
                return std::nullopt;
            }
            const bool masked = word(i + 5) == "masked";
            const Level& level = s.renderer_.level();
            int count = 0;
            for (int y = y0; y <= y1; ++y) {
                for (int z = z0; z <= z1; ++z) {
                    for (int x = x0; x <= x1; ++x) {
                        const Block from = level.block(x, y, z);
                        if (masked && s.registry_->isAir(from)) continue;
                        if (from != level.block(static_cast<int>(d.x) + x - x0, static_cast<int>(d.y) + y - y0, static_cast<int>(d.z) + z - z0)) return 0;
                        ++count;
                    }
                }
            }
            return count;
        }
        if (kind == "items") {  // items entity <targets> | block <pos>, <slots>, <item>: how many items there match (ItemPredicateArgument: an id, * or #tag)
            const bool block = word(i + 2) == "block";
            const std::string slots = word(i + 4), predicate = word(i + 5);
            std::string id = predicate.substr(0, predicate.find_first_of("[{"));
            static std::optional<ItemTags> tags;
            if (!id.empty() && id[0] == '#' && !tags) {
                std::string error;
                tags = ItemTags::load(s.dataRoot_, itemRegistry(), error);
            }
            const auto matchesItem = [&](const ItemStack& st) {
                if (st.isEmpty()) return false;
                if (id == "*") return true;
                if (!id.empty() && id[0] == '#') {
                    const auto& list = tags->items(id.substr(1));
                    return std::binary_search(list.begin(), list.end(), static_cast<std::uint16_t>(st.item));
                }
                return st.type().name == stripNamespace(id);
            };
            const auto owners = slotsOf(word(i + 3), block, slots, true);
            if (!owners) return std::nullopt;
            int count = 0;
            for (const Slots& o : *owners) {
                for (const int k : o.list) {
                    if (const ItemStack st = slotItem(o, k); matchesItem(st)) count += st.count;
                }
            }
            return count;
        }
        // score <target> <objective> (matches <range> | <op> <source> <objective>)
        const std::vector<Holder> target = holders(word(i + 2));
        if (target.empty() || objectiveNamed(word(i + 3)) == nullptr) return std::nullopt;
        const auto a = s.scoreboard_.score(target[0].name, word(i + 3));
        if (word(i + 4) == "matches") {
            const auto range = parseIntRange(word(i + 5));
            if (!range) {
                fail(tr("argument.range.empty"));
                return std::nullopt;
            }
            return a && range->contains(*a) ? 1 : 0;
        }
        const std::vector<Holder> source = holders(word(i + 5));
        if (source.empty() || objectiveNamed(word(i + 6)) == nullptr) return std::nullopt;
        const auto bValue = s.scoreboard_.score(source[0].name, word(i + 6));
        if (!a || !bValue) return 0;
        const std::string op = word(i + 4);
        return (op == "<" ? *a < *bValue : op == "<=" ? *a <= *bValue : op == "=" ? *a == *bValue : op == ">" ? *a > *bValue : *a >= *bValue) ? 1 : 0;
    };
    std::size_t i = 1;
    while (i < parse.parts.size()) {
        const std::string w = word(i);
        if (parse.parts[i].node->redirectsToRoot) {  // run <command>: once in each context
            const std::string command = text.substr(std::min(text.size(), parse.parts[i].end + 1));
            for (const Context& c : contexts) {
                int value = 0;
                bool ok = false;
                perform(s, command, &c.src, &value, &ok, frame);
                keep(c, value, ok);
                result = value;
                failed = !ok;
                if (frame != nullptr && frame->done) return;  // (its /return ended the function)
            }
            return;
        }
        if (w == "as" || w == "at") {
            const bool at = w == "at";
            if (!fork(word(i + 1), [&](Source& n, const Found& e) {
                    if (!at) return void(n.mob = e.mob);
                    n.x = e.x, n.y = e.y, n.z = e.z, n.yaw = e.yaw, n.pitch = e.pitch;
                })) return;
            i += 2;
        } else if ((w == "positioned" || w == "rotated") && word(i + 1) == "as") {
            const bool position = w == "positioned";
            if (!fork(word(i + 2), [&](Source& n, const Found& e) {
                    if (position) n.x = e.x, n.y = e.y, n.z = e.z;
                    else n.yaw = e.yaw, n.pitch = e.pitch;
                })) return;
            i += 3;
        } else if (w == "positioned" && word(i + 1) != "over") {
            for (Context& c : contexts) {
                src = c.src;
                const Pos p = position(word(i + 1), false);
                if (!p.ok) return;
                c.src.x = p.x, c.src.y = p.y, c.src.z = p.z;
                c.src.eyes = false;  // (ExecuteCommand: withAnchor(FEET). A ray of steps would go up by the eyes' height at each)
            }
            i += 2;
        } else if (w == "positioned") {  // over <heightmap>: up or down to the top of that heightmap there (Level.getHeight)
            const std::string type = word(i + 2);
            const auto counts = [&](Block b) {
                if (s.registry_->isAir(b)) return false;
                if (type == "world_surface" || type == "world_surface_wg") return true;
                const StateInfo& st = s.registry_->state(b);
                const bool solid = !collisionShapes().boxes(b).empty();
                if (type == "ocean_floor" || type == "ocean_floor_wg") return solid;
                if (type == "motion_blocking_no_leaves") {
                    const std::string& n = s.registry_->type(b).name;
                    if (n.size() > 7 && n.compare(n.size() - 7, 7, "_leaves") == 0) return false;
                }
                return solid || st.has(kStateLiquid) || st.has(kStateWater);
            };
            for (Context& c : contexts) {
                const int x = static_cast<int>(std::floor(c.src.x)), z = static_cast<int>(std::floor(c.src.z));
                int top = kMinY;
                const Chunk* const chunk = s.renderer_.level().chunk({chunkOf(x), chunkOf(z)});
                for (int y = chunk != nullptr ? chunk->top(x & 15, z & 15) - 1 : kMinY - 1; y >= kMinY; --y) {
                    if (counts(s.renderer_.level().block(x, y, z))) {
                        top = y + 1;
                        break;
                    }
                }
                c.src.y = top;
            }
            i += 3;
        } else if (w == "rotated") {  // <yaw> <pitch>, either may be ~ (relative)
            const std::string rot = word(i + 1);
            const std::size_t space = rot.find(' ');
            const auto angle = [](const std::string& t, float base) { return !t.empty() && t[0] == '~' ? base + static_cast<float>(t.size() > 1 ? std::atof(t.c_str() + 1) : 0.0) : static_cast<float>(std::atof(t.c_str())); };
            for (Context& c : contexts) {
                c.src.yaw = angle(rot.substr(0, space), c.src.yaw);
                c.src.pitch = angle(space == std::string::npos ? "~" : rot.substr(space + 1), c.src.pitch);
            }
            i += 2;
        } else if (w == "facing" && word(i + 1) == "entity") {
            const bool eyes = word(i + 3) == "eyes";
            if (!fork(word(i + 2), [&](Source& n, const Found& e) { std::tie(n.yaw, n.pitch) = facingRotation(anchorPoint(n), {e.x, eyes ? e.eyeY : e.y, e.z}); })) return;
            i += 4;
        } else if (w == "facing") {
            for (Context& c : contexts) {
                src = c.src;
                const Pos p = position(word(i + 1), false);
                if (!p.ok) return;
                std::tie(c.src.yaw, c.src.pitch) = facingRotation(anchorPoint(c.src), {p.x, p.y, p.z});
            }
            i += 2;
        } else if (w == "summon") {  // a new mob at each context's place becomes its executor
            const std::string id = stripNamespace(word(i + 1));
            if (id != "marker" && (!s.mobSim_ || mobSpecies(id) == nullptr)) return unsupported("/execute summon " + id);
            for (Context& c : contexts) {
                if (id == "marker") {
                    c.src.mob = addMarker(c.src.x, c.src.y, c.src.z);
                    continue;
                }
                if (Mob* m = s.mobSim_->spawn(id, c.src.x, c.src.y, c.src.z, true)) c.src.mob = m->id;
            }
            i += 2;
        } else if (w == "on") {  // the executor becomes the entity related to it (origin: none of these mobs has one)
            const std::string relation = word(i + 1);
            std::vector<Context> next;
            for (const Context& c : contexts) {
                const Mob* m = c.src.mob != 0 && s.mobSim_ ? s.mobSim_->find(c.src.mob) : nullptr;
                const auto become = [&](int mob) {
                    Context n = c;
                    n.src.mob = mob;
                    next.push_back(std::move(n));
                };
                if (m == nullptr) {  // (the player: what it rides)
                    if (relation == "vehicle" && s.mount_ != 0) become(s.mount_);
                    if (relation == "attacker" && s.playerHurtBy_ != 0 && s.gameTime_ - s.playerHurtAt_ < 100 && s.mobSim_ && s.mobSim_->find(s.playerHurtBy_)) become(s.playerHurtBy_);
                    continue;
                }
                if (relation == "attacker" && m->lastHurtBy != 0 && m->age - m->lastHurtByAge < 100) become(m->lastHurtBy == -1 ? 0 : m->lastHurtBy);
                else if (relation == "controller" && s.mount_ == m->id) become(0);  // (getControllingPassenger: the player riding it, or a mob on it)
                else if (relation == "controller" && m->passenger != 0) become(m->passenger);
                else if (relation == "vehicle" && m->vehicle != 0) become(m->vehicle);
                else if (relation == "passengers" && m->passenger != 0) {
                    become(m->passenger);
                    if (m->passenger2 != 0) become(m->passenger2);
                }
                else if (relation == "passengers" && s.mount_ == m->id) become(0);
                else if ((relation == "target" && m->target == 1) || (relation == "owner" && m->tamed) || (relation == "leasher" && m->leash == 1)) become(0);
            }
            contexts = std::move(next);
            i += 2;
        } else if (w == "anchored") {
            for (Context& c : contexts) c.src.eyes = word(i + 1) == "eyes";
            i += 2;
        } else if (w == "align") {  // the axes named go down to whole blocks
            const std::string axes = word(i + 1);
            for (Context& c : contexts) {
                if (axes.find('x') != std::string::npos) c.src.x = std::floor(c.src.x);
                if (axes.find('y') != std::string::npos) c.src.y = std::floor(c.src.y);
                if (axes.find('z') != std::string::npos) c.src.z = std::floor(c.src.z);
            }
            i += 2;
        } else if (w == "in") {
            const std::string name = word(i + 1);
            const int to = s.dimensionIndex(name);
            if (to < 0) return fail(tr("argument.dimension.invalid", {name}));
            for (Context& c : contexts) {  // (CommandSourceStack.withLevel: the Nether's blocks are eight of the others')
                const int was = c.src.dimension >= 0 ? c.src.dimension : s.dimension_;
                const double scale = s.dims_[static_cast<std::size_t>(was)].rules.scale / s.dims_[static_cast<std::size_t>(to)].rules.scale;
                c.src.x *= scale, c.src.z *= scale;
                c.src.dimension = to;
            }
            i += 2;
        } else if (w == "store" && (word(i + 2) == "storage" || word(i + 2) == "entity" || word(i + 2) == "block")) {  // store result|success <kind> <target> <path> <type> <scale>
            for (Context& c : contexts) {
                src = c.src;
                const auto target = dataTarget(word(i + 2), word(i + 3));
                if (!target) return;
                Store st{word(i + 1) == "success", {}, {}, target, word(i + 4), word(i + 5), std::atof(word(i + 6).c_str())};
                c.stores.push_back(std::move(st));
            }
            i += 7;
        } else if (w == "store" && word(i + 2) == "bossbar") {  // store result|success bossbar <id> value|max
            std::string id = word(i + 3);
            if (id.find(':') == std::string::npos) id = "minecraft:" + id;
            if (std::none_of(s.bossbars_.begin(), s.bossbars_.end(), [&](const GameSession::CustomBossbar& b) { return b.id == id; })) return fail(tr("commands.bossbar.unknown", {id}));
            for (Context& c : contexts) {
                Store st{word(i + 1) == "success", {}, {}, std::nullopt, {}, {}, 1.0, id, word(i + 4) == "max"};
                c.stores.push_back(std::move(st));
            }
            i += 5;
        } else if (w == "store") {
            if (word(i + 2) != "score") return unsupported("/execute store " + word(i + 1) + " " + word(i + 2));
            for (Context& c : contexts) {
                src = c.src;
                const std::vector<Holder> hs = holders(word(i + 3));
                if (hs.empty() || objectiveNamed(word(i + 4)) == nullptr) return;
                Store st{word(i + 1) == "success", {}, word(i + 4), std::nullopt, {}, {}, 1.0};
                for (const Holder& h : hs) st.holders.push_back(h.name);
                c.stores.push_back(std::move(st));
            }
            i += 5;
        } else if (w == "if" || w == "unless") {
            const std::string kind = word(i + 1);
            if (kind != "block" && kind != "entity" && kind != "score" && kind != "loaded" && kind != "dimension" && kind != "biome" && kind != "items" && kind != "data" && kind != "blocks" && kind != "predicate" && kind != "stopwatch" && kind != "function" && kind != "slots") {
                return unsupported("/execute " + w + " " + kind);
            }
            const std::size_t used = kind == "score" ? (word(i + 4) == "matches" ? 6 : 7) : kind == "items" || kind == "blocks" ? 6 : kind == "data" || kind == "slots" ? 5 : kind == "block" || kind == "biome" || kind == "stopwatch" ? 4 : 3;
            const bool isIf = w == "if", last = i + used >= parse.parts.size();
            std::vector<Context> kept;
            for (const Context& c : contexts) {
                src = c.src;
                const std::optional<int> count = test(i);
                if (!count) return;
                const bool pass = (*count > 0) == isIf;
                if (!last) {
                    if (pass) kept.push_back(c);
                    continue;
                }
                // The command ends with the test: "Test passed" (with the count for if entity) or "Test failed".
                const bool counted = kind == "entity" || kind == "items" || kind == "data" || kind == "slots";
                if (pass) say(counted && isIf && *count > 1 ? tr("commands.execute.conditional.pass_count", {std::to_string(*count)}) : tr("commands.execute.conditional.pass"));
                else fail(counted && !isIf ? tr("commands.execute.conditional.fail_count", {std::to_string(*count)}) : tr("commands.execute.conditional.fail"));
                result = pass ? (counted && isIf ? *count : 1) : 0;
                keep(c, result, pass);
            }
            if (last) return;
            contexts = std::move(kept);
            i += used;
        } else {
            return unsupported("/execute " + w + (word(i + 1).empty() ? "" : " " + word(i + 1)));
        }
    }
}

namespace {
// FALCON_PROFILE_COMMANDS=1: what each command costs by itself (what it ran left out), the dearest every ten seconds.
class CommandCost {
public:
    explicit CommandCost(const std::string& text) {
        static const bool wanted = std::getenv("FALCON_PROFILE_COMMANDS") != nullptr;
        if (!wanted) return;
        text_ = &text, ++depth, outer_ = inside, inside = 0.0, began_ = std::chrono::steady_clock::now();
    }
    ~CommandCost() {
        if (text_ == nullptr) return;
        const auto now = std::chrono::steady_clock::now();
        const double all = std::chrono::duration<double, std::milli>(now - began_).count();
        auto& [ms, times] = costs[*text_];
        ms += all - inside, ++times;
        inside = outer_ + all;
        if (--depth > 0) return;
        inside = 0.0;
        if (now - told > std::chrono::seconds(10)) {
            std::array<const std::pair<const std::string, std::pair<double, int>>*, 14> dear{};  // (no copies: a console with packs has no memory to spare for them)
            double sum = 0.0;
            for (const auto& entry : costs) {
                sum += entry.second.first;
                const auto* one = &entry;
                for (auto& place : dear) {
                    if (one != nullptr && (place == nullptr || place->second.first < one->second.first)) std::swap(place, one);
                }
            }
            log::line("[command profile] %.0f ms in %zu commands\n", sum, costs.size());
            for (const auto* one : dear) {
                if (one != nullptr) log::line("[command profile]   %.1f ms, %d times: %.150s\n", one->second.first, one->second.second, one->first.c_str());
            }
            costs.clear(), told = now;
        }
    }
    CommandCost(const CommandCost&) = delete;
    CommandCost& operator=(const CommandCost&) = delete;

private:
    const std::string* text_ = nullptr;
    double outer_ = 0.0;
    std::chrono::steady_clock::time_point began_;
    static inline int depth = 0;
    static inline double inside = 0.0;  // ms, of the commands run by the one that is running
    static inline std::chrono::steady_clock::time_point told;
    static inline std::map<std::string, std::pair<double, int>> costs;
};
}  // namespace

void CommandRunner::perform(GameSession& s, const std::string& text, const Source* from, int* result, bool* ok, Frame* frame) {
    const CommandCost cost(text);
    if (result != nullptr) *result = 0;
    if (ok != nullptr) *ok = false;
    if (!s.commands_) {
        s.addChatMessage(std::string(kSection) + "cThe game's command list is missing, so Firecrest cannot run commands");
        return;
    }
    const auto read = [&] {
        CommandContext context = s.commandContext();
        if (frame != nullptr) context.cheats = context.upToRun = true;  // (functions run as a game master, whatever the world allows its player)
        auto parse = std::make_shared<const CommandParse>(parseCommand(*s.commands_, context, text));
        // ponytail: the game does not load a function with a mistake in it at all; here that line is left out
        if (!parse->complete && frame != nullptr && frame->said == nullptr) falcon::log::line("function line \"%s\": %s\n", text.c_str(), parse->error.c_str());
        return parse;
    };
    const auto kept = frame != nullptr ? CommandCache::of(CommandCache::of(s).lines, text, read) : read();
    const CommandParse& parse = *kept;
    if (!parse.complete) {
        if (frame != nullptr && frame->said != nullptr) {  // (a command block keeps the mistake as its output)
            *frame->said = std::string(kSection) + "c" + (parse.error.rfind("command.", 0) == 0 ? s.services_.language.get(parse.error) : parse.error);
            return;
        }
        if (frame != nullptr) return;
        // The game's own report: the error in red, then the command up to the mistake with a marker at it.
        const std::string message = parse.error.rfind("command.", 0) == 0 ? s.services_.language.get(parse.error) : parse.error;
        s.addChatMessage(std::string(kSection) + "c" + message);
        // (CommandSuggestions / Commands.performCommand: the last ten characters before the mistake, the rest underlined, then the marker)
        const std::string full = "/" + text;
        const std::size_t cursor = std::min(parse.errorAt + 1, full.size());
        const std::size_t start = cursor > 10 ? cursor - 10 : 0;
        std::string line = std::string(kSection) + "7" + (cursor > 10 ? "..." : "") + full.substr(start, cursor - start);
        if (cursor < full.size()) line += std::string(kSection) + "c" + kSection + "n" + full.substr(cursor);
        line += std::string(kSection) + "c" + kSection + "o" + s.services_.language.get("command.context.here");
        s.addChatMessage(line);
        return;
    }
    CommandRunner runner{s, {}, {}, {}};
    runner.src = from != nullptr ? *from : Source{0, s.player_.x, s.player_.y, s.player_.z, s.player_.yaw, s.player_.pitch, false};
    runner.frame = frame;
    if (parse.parts.front().node->name == "execute") {
        runner.execute(parse, text);
    } else {
        for (const CommandPart& part : parse.parts) {
            const std::string word = text.substr(part.start, part.end - part.start);
            if (part.node->isArgument()) runner.args.emplace_back(part.node->name, word);
            else runner.literals.push_back(word);
            if (part.node->redirectsToRoot) break;  // (return run <command>: the rest is that command's)
        }
        const CommandNode& first = *parse.parts.front().node;
        runner.command = first.redirect.empty() ? first.name : first.redirect.front();
        if (runner.command == "return") runner.returnCommand(parse, text);
        else runner.run();
    }
    if (result != nullptr) *result = runner.failed ? 0 : runner.result;
    if (ok != nullptr) *ok = !runner.failed;
}

// ---------------------------------------------------------------------------------------------------------------
// GameSession

// The ids of a registry, or one of the lists of its own (templates), from command-registries.json. Only the list asked for is kept: the whole file is 1.6 MB.
// It is read off the text ("minecraft:recipe": { "ids": ["...", ...]): a parser going through all of it took the Wii seconds.
std::vector<std::string> GameSession::readRegistryNames(const std::string& registry) const {
    if (registry == "minecraft:dimension") return dimensionIds_;
    std::vector<std::string> names;
    std::ifstream in(dataRoot_ / "command-registries.json", std::ios::binary);
    const bool inRegistry = registry.find(':') != std::string::npos;
    // (the file comes in pieces of 16 KB: a state for the key looked for, then one for the list)
    const std::string key = "\"" + registry + "\"";
    std::string piece(16384, '\0'), word;
    bool inText = false, inList = false, sawRegistries = !inRegistry, found = false, ids = !inRegistry, done = false;
    while (in && !done) {
        in.read(piece.data(), static_cast<std::streamsize>(piece.size()));
        for (std::streamsize i = 0; i < in.gcount() && !done; ++i) {
            const char ch = piece[static_cast<std::size_t>(i)];
            if (ch == '"') {
                inText = !inText;
                if (inText) {
                    word.clear();
                    continue;
                }
                if (inList) names.push_back(word.find(':') == std::string::npos ? "minecraft:" + word : word);
                continue;
            }
            if (inText) {
                word += ch;
                continue;
            }
            if (ch == ':' && !inList) {  // `word` was a key
                if (!sawRegistries) sawRegistries = word == "by_registry";
                else if (!found) found = "\"" + word + "\"" == key;
                else if (!ids) ids = word == "ids";
                word.clear();
            } else if (ch == '[' && found && ids) inList = true;
            else if (ch == ']' && inList) done = true;
        }
    }
    // What a data pack adds to the registry (worldgen/structure, worldgen/biome, loot_table ...): completion and the argument's check want it.
    if (datapacks::active() && !names.empty()) {
        const std::size_t colon = registry.find(':');
        const std::filesystem::path dir = dataRoot_ / "data" / "minecraft" / (colon == std::string::npos ? registry : registry.substr(colon + 1));
        std::set<std::string> known(names.begin(), names.end());
        for (const std::filesystem::path& file : datapacks::list(dir)) {
            if (const std::string id = datapacks::idOf(dir, file); known.insert(id).second) names.push_back(id);
        }
    }
    return names;
}

CommandContext GameSession::commandContext() const {
    CommandContext c;
    c.singleplayer = !remote_;
    c.live = [this](const std::string& kind) {  // what this world has made of its own
        std::vector<std::string> out;
        if (kind == "objective") for (const Objective& o : scoreboard_.objectives) out.push_back(o.name);
        else if (kind == "team") for (const Team& t : scoreboard_.teams) out.push_back(t.name);
        else if (kind == "holder") out = scoreboard_.tracked();
        else if (kind == "bossbar") for (const CustomBossbar& b : bossbars_) out.push_back(b.id);
        else if (kind == "stopwatch") for (const auto& [id, seconds] : cmd_.stopwatches) out.push_back(id);
        else if (kind == "storage") for (const auto& [id, data] : commandStorage_.fields) out.push_back(id);
        else if (kind == "function") out = packs_.functionNames();
        else if (kind.starts_with("criterion ") && advancementTree_) {
            if (const int at = advancementTree_->indexOf(stripNamespace(kind.substr(10))); at >= 0) {
                for (const auto& [name, c] : advancementTree_->all()[static_cast<std::size_t>(at)].criteria) out.push_back(name);
            }
        } else if (kind == "datapack") {
            out = {"\"vanilla\""};
            for (const std::string& p : packs_.found()) out.push_back("\"" + p + "\"");
        }
        return out;
    };
    c.playerName = services_.playerName;
    c.cheats = info_.allowCommands;
    c.names = [this](const std::string& registry) -> const std::vector<std::string>& {
        auto it = registryNames_.find(registry);
        if (it != registryNames_.end()) return it->second;
        std::vector<std::string> names;
        if (registry == "minecraft:item") {
            for (const ItemType& t : itemRegistry().items()) {
                if (t.name != "air") names.push_back("minecraft:" + t.name);
            }
        } else if (registry == "minecraft:block") {
            for (const BlockType& t : registry_->blocks()) names.push_back("minecraft:" + t.name);
        } else {
            names = readRegistryNames(registry);
        }
        std::sort(names.begin(), names.end());
        return registryNames_.emplace(registry, std::move(names)).first->second;
    };
    return c;
}

void GameSession::applyGameRule(const std::string& rule, const std::string& value) {
    const bool on = value == "true";
    if (rule == "random_tick_speed" && physics_) physics_->setRandomTickSpeed(std::atoi(value.c_str()));
    else if (rule == "tnt_explodes" && physics_) physics_->setTntExplodes(on);
    else if (rule == "fire_spread_radius_around_player" && physics_) physics_->setFireSpreadRadius(std::atoi(value.c_str()));
    else if (rule == "spread_vines" && physics_) physics_->setSpreadVines(on);
    else if (rule == "water_source_conversion") fluids_.setMakesSources(on);
    else if (rule == "lava_source_conversion") lavaFluids_.setMakesSources(on);
}

namespace {
std::string mobName(const Mob& m, const Language& language) { return !m.customName.empty() ? m.customName : language.get("entity.minecraft." + std::string(m.species->id)); }
}  // namespace

// Who a blow comes from: the mob, or for a shot whose shooter is gone (or the dispenser's) the shot itself.
void GameSession::hurtFrom(int id) {
    const Mob* by = mobSim_ && id != 0 ? mobSim_->find(id) : nullptr;
    const Projectile* shot = mobSim_ ? mobSim_->shot() : nullptr;
    if (id == 0 && shot == nullptr) return;
    playerHurtBy_ = id, playerHurtAt_ = gameTime_;
    hurtWho_.clear(), hurtWith_.clear();
    if (by != nullptr) {
        hurtWho_ = mobName(*by, services_.language);
        if (const auto item = itemRegistry().find(by->mainHand); item) {
            ItemStack weapon(*item, 1);
            weapon.components = gearComponentsOf(*by, 0);
            if (weapon.components.find("custom_name") != std::string::npos) hurtWith_ = "[" + itemDisplayName(weapon, services_.language) + "]";
        }
    } else if (shot != nullptr) {
        hurtWho_ = services_.language.get(std::string("entity.minecraft.") + session::shotType(*shot));
    }
}

// CombatTracker.getDeathMessage: what killed the player, told in the chat unless the game rule show_death_messages is off. A mob's blow
// names it, and its weapon when that has a name of its own; anything else names the mob that hit the player in the last five seconds.
void GameSession::tellDeath() {
    std::string key = std::string("death.attack.") + hurtCause_;
    std::vector<std::string> values = {seatName()};
    const std::string_view cause = hurtCause_;
    CombatLog::Words fell = cause == "fall" ? combat_.fell() : CombatLog::Words{};
    if (!fell.key.empty()) {
        key = std::move(fell.key);
        for (std::string& v : fell.values) values.push_back(std::move(v));
    } else if (hurtByMob_) {  // (named even when it is gone)
        values.push_back(hurtWho_);
        if (!hurtWith_.empty()) values.push_back(hurtWith_), key += ".item";
    } else if (const Mob* by = mobSim_ && playerHurtBy_ != 0 && gameTime_ - playerHurtAt_ <= 100 ? mobSim_->find(playerHurtBy_) : nullptr; by != nullptr && !by->dead()) {
        values.push_back(mobName(*by, services_.language));  // (LivingEntity.getKillCredit)
        key += ".player";
    } else if (cause == "mob") {
        key = "death.attack.generic";
    }
    combat_.clear();
    deathMessage_ = fill(services_.language.get(key), values);
    if (gameRuleOn("show_death_messages")) addChatMessage(deathMessage_);
}

void GameSession::globalSound(const std::string& event, SoundSource source, float volume, const std::array<double, 3>& at) {
    playWorldSound(event, source, volume, 1.0f, gameRuleOn("global_sound_events") ? nullptr : &at);
}

const std::map<std::string, std::string>& GameSession::knownGameRules() { return gameRuleDefaults(); }

std::string GameSession::gameRuleValue(const std::string& rule) const {
    const auto it = gameRules_.find(rule);
    if (it != gameRules_.end()) return it->second;
    const auto known = gameRuleDefaults().find(rule);
    return known != gameRuleDefaults().end() ? known->second : std::string();
}

void GameSession::setGameRule(const std::string& rule, const std::string& value) {
    if (gameRuleDefaults().count(rule) == 0) return;
    gameRules_[rule] = value;
    applyGameRule(rule, value);
}

// A new advancement: remembered, and told to the chat the way the game does ("<name> has made the advancement [Title]") unless the game rule says not to.
bool GameSession::grantAdvancement(const std::string& id) {
    if (!advancements_.insert(id).second) return false;
    if (const int at = advancementTree_ ? advancementTree_->indexOf(id) : -1; at >= 0) toastAdvancement(advancementTree_->all()[static_cast<std::size_t>(at)]);
    if (gameRuleOn("show_advancement_messages")) {
        const std::string slash = id.find('/') == std::string::npos ? id : id.substr(0, id.find('/')) + "." + id.substr(id.find('/') + 1);
        const int at = advancementTree_ ? advancementTree_->indexOf(id) : -1;
        const std::string own = at >= 0 ? advancementTree_->all()[static_cast<std::size_t>(at)].title : std::string();  // (a data pack's or a server's words)
        const std::string title = own.empty() ? services_.language.get("advancements." + slash + ".title") : own;
        const std::string frame = at >= 0 ? advancementTree_->all()[static_cast<std::size_t>(at)].frame : "task";  // (a goal is reached, a challenge completed)
        addChatMessage(fill(services_.language.get("chat.type.advancement." + frame), {services_.playerName, "[" + title + "]"}));
    }
    return true;
}

bool GameSession::gameRuleOn(const std::string& rule) const {
    const auto it = gameRules_.find(rule);
    if (it != gameRules_.end()) return it->second == "true";
    return gameRuleDefaults().count(rule) != 0 && gameRuleDefaults().at(rule) == "true";
}

void GameSession::runCommand(const std::string& text) { CommandRunner::perform(*this, text, nullptr, nullptr, nullptr); }

}  // namespace falcon
