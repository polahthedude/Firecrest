#pragma once

// The advancements of the game, read from its data (data/<namespace>/advancement/{story,adventure,husbandry,nether,end}/*.json): what each is called and looks like, which one it
// follows, and what it asks for. The screen (progress_screens.hpp) draws them as trees, one tab for each root; GameSession checks them against what the player has.
//
// A criterion is a trigger (something that happened) and what it asks for, as the data writes it: predicates of entities, items, blocks and places. They are read into
// AdvancementCondition, a small tree over named facts ("entity.entity_type", "damage.dealt"); GameSession reports an event with the facts it knows. A fact asked for and not
// reported is a no, so an advancement is never given for less than it asks.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace falcon {

struct AdvancementContext;

// What a criterion asks for, over the facts of an event. The path is where the data asks for it: "entity.distance.horizontal", "item.items".
struct AdvancementCondition {
    enum class Op : std::uint8_t { All, Any, Not, Has, Exists, Between, Block };
    Op op = Op::All;
    std::int8_t dx = 0, dy = 0, dz = 0;    // Block: beside the place of the event
    std::string path;                      // Block: "" the block's name, else one of its properties
    std::vector<std::string> values;       // Has, Block: any of these (sorted; tags are written out)
    int need = 1;                          // Has: how many of the fact's values must be among them (two phantoms, four sherds)
    double lo = 0.0, hi = 0.0;             // Between
    std::vector<AdvancementCondition> of;  // All, Any, Not
    [[nodiscard]] bool met(const AdvancementContext& context) const;
};

struct AdvancementDef {
    std::string id;           // "story/mine_stone"
    std::string parent;       // "" for the root of a tab
    std::string tab;          // the folder: "story"
    std::string icon;         // "cobblestone" (no "ns:")
    std::string frame = "task";  // task, goal or challenge
    std::string background;   // roots: the picture of the tab, "gui/advancements/backgrounds/stone"
    bool hidden = false;      // not shown until it is done
    bool toast = true;
    std::string title, description;  // a server's own words (empty: the language file's)
    // One criterion: its trigger and what it asks for. `itemSets`: for inventory_changed, a set of item names for each thing that must be in the inventory.
    struct Criterion {
        std::string trigger;
        std::vector<std::set<std::string>> itemSets;
        std::string dimension;  // changed_dimension: the world gone to ("the_nether")
        AdvancementCondition condition;  // everything else it asks for
    };
    std::map<std::string, Criterion> criteria;
    std::vector<std::vector<std::string>> requirements;  // all of these groups, in each one of its criteria
    float x = 0.0f, y = 0.0f;  // where it stands in its tab (x: how far from the root, y: the row)
    std::vector<int> children;

    [[nodiscard]] std::string titleKey() const;        // advancements.story.mine_stone.title
    [[nodiscard]] std::string descriptionKey() const;
};

// What the player has and where, for the criteria.
struct AdvancementContext {
    std::set<std::string> items;  // the names of the items in the inventory ("cobblestone")
    std::string dimension = "overworld";
    std::string event;                                   // what just happened ("player_killed_entity"; "location": a look at where the player is, once a second)
    std::multimap<std::string, std::string> words;       // its facts: "entity.entity_type" "zombie"; more than one value where there are ("damage.type.tags")
    std::map<std::string, double> numbers;               // "damage.dealt" 4.0
    std::function<std::string(int dx, int dy, int dz, const std::string& property)> block;  // the block beside its place: its name ("" asked), or a property ("" when it has none)

    AdvancementContext& is(const std::string& path, std::string value);  // (no "minecraft:")
    AdvancementContext& is(const std::string& path, bool value) { return is(path, std::string(value ? "true" : "false")); }
    AdvancementContext& is(const std::string& path, const char* value) { return is(path, std::string(value)); }
    AdvancementContext& number(const std::string& path, double value) { numbers[path] = value; return *this; }
};

class AdvancementTree {
public:
    // Reads the advancements under `dataDir` (the folder that holds the namespace folder). Missing data is an empty tree.
    [[nodiscard]] static std::shared_ptr<const AdvancementTree> load(const std::filesystem::path& dataDir);

    // A tree of what a server sent (each with its place).
    [[nodiscard]] static std::shared_ptr<const AdvancementTree> fromDefs(std::vector<AdvancementDef> defs);

    [[nodiscard]] const std::vector<AdvancementDef>& all() const { return defs_; }
    [[nodiscard]] const std::vector<int>& roots() const { return roots_; }  // one for each tab, story first
    [[nodiscard]] int indexOf(const std::string& id) const;               // -1 when there is none
    // The advancements of a root's tab, the root first.
    [[nodiscard]] std::vector<int> tabOf(int root) const;

    // Checks every advancement that is not done against `context`. `progress` holds the ids of what is done ("story/mine_stone") and of the criteria that are met
    // ("story/mine_stone#cobblestone"); what becomes done is added to it and told to `onDone`.
    void evaluate(std::set<std::string>& progress, const AdvancementContext& context, const std::function<void(const AdvancementDef&)>& onDone) const;
    // The triggers some criterion not met yet waits for (so that nobody gathers facts for the others).
    [[nodiscard]] std::set<std::string, std::less<>> awaited(const std::set<std::string>& progress) const;
    // Whether the advancement shows in its tab: a root does, a done one does, and so do the ones next to what is done (the reference client shows two steps ahead).
    [[nodiscard]] bool visible(int index, const std::set<std::string>& progress) const;
    // How many of the tab's advancements are done, and how many there are.
    [[nodiscard]] std::pair<int, int> count(int root, const std::set<std::string>& progress) const;

private:
    void link();  // children and roots
    std::vector<AdvancementDef> defs_;
    std::vector<int> roots_;
};

}  // namespace falcon
