#pragma once

#include "falcon/net/multiplayer_client.hpp"
#include "falcon/world/inventory.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace falcon {

// The creative menu's Saved Hotbars: nine hotbars, in <game folder>/hotbar.nbt, the same ones in every world.
class SavedHotbars {
public:
    using Row = std::array<ItemStack, 9>;
    void load(const std::filesystem::path& file);
    [[nodiscard]] bool save(const std::filesystem::path& file) const;
    [[nodiscard]] static bool empty(const Row& row) {
        return std::all_of(row.begin(), row.end(), [](const ItemStack& s) { return s.isEmpty(); });
    }
    std::array<Row, 9> rows;
    bool loaded = false;
};

// The hints a new player gets, one after another: move and look, find a tree, punch it, open the inventory, craft planks. Which comes next is
// kept in the options; a hint shows only when the player has not done the thing by themselves for a while.
class Tutorial {
public:
    enum class Step { Movement, FindTree, PunchTree, OpenInventory, CraftPlanks, None };
    enum class Hint { None, Move, Look, FindTree, PunchTree, OpenInventory, CraftPlanks };
    static constexpr const char* kNames[6] = {"movement", "find_tree", "punch_tree", "open_inventory", "craft_planks", "none"};
    static constexpr int kTicksToLearn = 40;  // of moving, or of looking about

    struct Seen {  // what happened in a tick
        bool survival = false, moved = false, turned = false;
        bool atTree = false;                            // a log or leaves under the crosshair
        bool hasTree = false, hasLog = false, hasPlanks = false;  // in the inventory, or made before
        bool inventoryOpen = false;
        float digging = 0.0f;                           // how far through a log (1: it broke)
    };
    void start(const std::string& name);
    // True when the step changed (it is to be saved).
    bool tick(const Seen& seen);
    [[nodiscard]] const char* name() const { return kNames[static_cast<int>(step_)]; }
    [[nodiscard]] Step step() const { return step_; }
    [[nodiscard]] Hint hint() const;
    [[nodiscard]] float progress() const;  // of the hint that is shown; -1: it has none

private:
    bool go(Step step);
    Step step_ = Step::None;
    int waited_ = 0, moved_ = 0, turned_ = 0, learnedMoving_ = -1, letGo_ = 0;
    float dig_ = 0.0f;
};

// A spectator's hotbar: a menu of places to go to, opened with the middle button or a number key. A number selects, and again uses.
struct SpectatorMenu {
    struct Entry {
        std::string name;
        net::Uuid id{};
        int color = -1;               // a team's
        std::vector<Entry> members;   // a team's
    };
    enum class Slot { Empty, Close, Back, Next, Players, Teams, Entry };
    enum class Page { Root, Players, Teams, Members };

    void open(std::vector<Entry> players, std::vector<Entry> teams, double now);
    [[nodiscard]] Slot slot(int i) const;
    [[nodiscard]] const Entry* entry(int i) const;
    [[nodiscard]] bool usable(int i) const;
    // A slot's key. The player to go to, if that is what was used.
    std::optional<net::Uuid> choose(int i, double now);
    void scroll(int by, double now);
    [[nodiscard]] float alpha(double now) const;  // after three seconds of doing nothing it fades out over two

    bool shown = false;
    int selected = -1;
    Page page = Page::Root;

private:
    [[nodiscard]] const std::vector<Entry>& list() const;
    std::vector<Entry> players_, teams_, members_;
    int first_ = 0;  // the page of the list
    double used_ = 0.0;
};

// Which of a waypoint style's pictures stands for this distance: the first when near, the last when far, the ones between in even steps.
[[nodiscard]] int waypointPicture(double distance, double nearDistance, double farDistance, int pictures);

}  // namespace falcon
