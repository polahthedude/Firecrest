#pragma once

#include "falcon/assets/nbt.hpp"

#include <array>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace falcon {

// The scoreboard of a singleplayer world (Scoreboard / ServerScoreboard): objectives, the scores of each holder (the player's name, a mob's,
// or any made-up name like "#temp"), and the objective shown in the sidebar.
// Criteria: dummy and trigger stay as set; the player's own (deathCount, totalKillCount, the stats as minecraft.<type>:<id>) count up,
// and health, food, xp, level, air and armor follow the player (GameSession::tickCriteria). A number format (NumberFormat: "blank",
// "fixed:<text>" or "styled:<colour codes>", empty for the default) on the objective or on one score. ponytail: no playerKillCount or team
// kills (there is one player); formats and display names are kept as legacy text, not as components.
struct Objective {
    std::string name, criteria;
    std::string displayName;  // with colour codes (what the HUD draws)
    bool hearts = false;      // rendertype hearts (only the tab list uses it)
    std::string numberFormat;  // (the default for its scores)
    bool autoUpdate = false;   // displayautoupdate
};

// PlayerTeam: a team of score holders, its look (display name, colour, prefix, suffix) and its rules (kept, not yet acted on in play: friendly
// fire, seeing invisible team-mates, name tags, death messages, collisions).
struct Team {
    std::string name, displayName;
    std::string color = "reset";  // ChatFormatting's name
    std::string prefix, suffix;   // (plain text)
    bool friendlyFire = true, seeFriendlyInvisibles = true;
    std::string nametagVisibility = "always", deathMessageVisibility = "always", collisionRule = "always";
    std::vector<std::string> members;
};

// EntitySelector.pushableBy: whether two bodies push each other, by their teams' collision rules (`same`: they are on one team).
[[nodiscard]] inline bool teamsPush(const std::string& a, const std::string& b, bool same) {
    if (a == "never" || b == "never") return false;
    if ((a == "pushOwnTeam" || b == "pushOwnTeam") && same) return false;
    return (a != "pushOtherTeams" && b != "pushOtherTeams") || same;
}

class Scoreboard {
public:
    std::vector<Team> teams;
    [[nodiscard]] Team* team(const std::string& name);
    [[nodiscard]] const Team* teamOf(const std::string& holder) const;
    bool leaveTeam(const std::string& holder);  // true if it was on one
    // PlayerTeam.formatNameForTeam: the prefix, the name in the team's colour, the suffix (with colour codes), or the name as it is.
    // `shown`: the text to dress in place of the holder's own (a mob's custom name).
    [[nodiscard]] std::string formatName(const std::string& holder, const std::string& shown = {}) const;
    std::vector<Objective> objectives;                           // in the order they were added
    std::map<std::string, std::map<std::string, int>> scores;    // holder -> objective -> value
    std::string sidebar;                                         // the objective the sidebar shows, or none
    std::map<std::string, std::string> displays;                 // the other slots: list, below_name (only kept), sidebar.team.<colour>
    [[nodiscard]] const std::string& sidebarFor(const std::string& holder) const;  // its team's colour's before everyone's
    // What one score carries besides its value (Score): unlocked (a trigger it may /trigger), its display name and number format.
    struct Look {
        bool unlocked = false;
        std::string name, format;
    };
    std::map<std::pair<std::string, std::string>, Look> looks;  // (holder, objective); none: locked, plain
    // The score as shown (NumberFormat.format): its own format, else its objective's, else `plain` before the number.
    [[nodiscard]] std::string scoreText(const std::string& holder, const std::string& objective, int value, const std::string& plain) const;

    [[nodiscard]] Objective* objective(const std::string& name);
    [[nodiscard]] const Objective* objective(const std::string& name) const;
    void removeObjective(const std::string& name);  // with its scores and its display slot
    [[nodiscard]] std::optional<int> score(const std::string& holder, const std::string& objective) const;
    int& access(const std::string& holder, const std::string& objective) { return scores[holder][objective]; }  // (made at 0, as getOrCreatePlayerScore)
    // Takes away one score, or all of a holder's when `objective` is empty; true if there was one.
    bool reset(const std::string& holder, const std::string& objective);
    [[nodiscard]] std::vector<std::string> tracked() const;  // every holder with a score
    // Gui.displayScoreboardSidebar's rows: highest first, then names A to Z ignoring case; no names starting with '#'; at most 15.
    [[nodiscard]] std::vector<std::pair<std::string, int>> sidebarRows(const std::string& shown = {}) const;  // `shown`: that objective's, not the sidebar's

    [[nodiscard]] NbtTag toNbt() const;
    void fromNbt(const NbtTag& tag);
};

// OperationArgument: the new target and source values of `a op b` ("+=", "><", ...); nullopt when dividing by zero or for no such op.
[[nodiscard]] std::optional<std::pair<int, int>> scoreOperation(const std::string& op, int a, int b);

// MinMaxBounds.Ints: "5", "..5", "5..", "2..5"; nullopt when it does not read.
struct IntRange {
    std::optional<int> min, max;
    [[nodiscard]] bool contains(int v) const { return (!min || v >= *min) && (!max || v <= *max); }
};
[[nodiscard]] std::optional<IntRange> parseIntRange(const std::string& text);

// LocalCoordinates: ^left ^up ^forwards from `origin`, turned by the rotation (degrees; yaw 0 faces south).
[[nodiscard]] std::array<double, 3> localToWorld(const std::array<double, 3>& origin, float yaw, float pitch, double left, double up, double forwards);
// CommandSourceStack.facing: the yaw and pitch that look from `from` to `to`.
[[nodiscard]] std::pair<float, float> facingRotation(const std::array<double, 3>& from, const std::array<double, 3>& to);

}  // namespace falcon
