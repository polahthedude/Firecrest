#pragma once

// What the commands keep and read besides the world: the functions of the data packs in a world's folder, the number providers of /compute, and the state the
// commands set (schedules, stopwatches, forced chunks, attributes, the tick rate).

#include "falcon/assets/nbt.hpp"

#include <nlohmann/json_fwd.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace falcon {

// The data packs of one world (<world>/datapacks/<name>/, folders with a pack.mcmeta). Falcon reads their functions, function tags and predicates.
// ponytail: folders only (no .zip), and a pack's recipes, loot tables, tags and advancements change nothing (but a sulfur cube's kinds, and the item tags they name).
class DataPacks {
public:
    // Looks at the folder again; `off` are the packs the world has disabled. Later packs win over earlier ones, as `order` has them (the rest by name).
    void read(const std::filesystem::path& folder, const std::set<std::string>& off, const std::vector<std::string>& order);
    [[nodiscard]] const std::vector<std::string>& found() const { return found_; }      // "file/<name>", all of them, in the order they load
    [[nodiscard]] const std::string& description(const std::string& pack) const;        // its pack.mcmeta's, as text
    // The lines of a function ("ns:path"), comments gone and a line that ends in \ joined with the next. Null: no such function.
    [[nodiscard]] const std::vector<std::string>* function(const std::string& id) const;
    // "ns:path" alone, or everything a "#ns:tag" names (tags within tags followed). Empty: nothing by that name.
    [[nodiscard]] std::vector<std::string> named(const std::string& name) const;
    [[nodiscard]] std::vector<std::string> functionNames() const;  // the functions, then the tags with their #
    [[nodiscard]] std::optional<std::filesystem::path> file(const std::string& kind, const std::string& id) const;  // kind "predicate": the file of the last pack that has it
    [[nodiscard]] std::map<std::string, std::filesystem::path> all(const std::string& kind) const;  // every "ns:path" of a kind, with the file of the last pack that has it

private:
    std::vector<std::string> found_, on_;
    std::map<std::string, std::string> about_;
    std::map<std::string, std::vector<std::string>> functions_, tags_;
    std::filesystem::path folder_;
};

// A macro line ("$say $(name)") with the arguments put in; nullopt and `missing` when one of them is not there.
[[nodiscard]] std::optional<std::string> fillMacro(const std::string& line, const NbtTag& arguments, std::string& missing);

[[nodiscard]] nlohmann::json nbtToJson(const NbtTag& tag);

// What a number provider may ask of the world. An unset one answers false, or nothing.
struct ProviderContext {
    std::function<bool(const nlohmann::json& condition)> condition;
    std::function<std::optional<nlohmann::json>(const std::string& id)> named;  // a provider given by its id
    std::function<std::optional<double>(const nlohmann::json& provider)> other;  // score, storage, ...: what needs the world
    std::function<double()> random;                                             // 0 (in) .. 1 (out)
};
// ContextIntProvider / ContextFloatProvider: the value, or nullopt and `error` ("Unknown provider: ..."). Whole numbers divide towards zero, as the game's do.
[[nodiscard]] std::optional<double> computeValue(const nlohmann::json& provider, bool integer, const ProviderContext& context, std::string& error);

// One entity attribute changed by /attribute: another base, and modifiers by their id.
struct AttributeChange {
    std::optional<double> base;
    struct Modifier {
        double amount = 0.0;
        int operation = 0;  // 0 add_value, 1 add_multiplied_base, 2 add_multiplied_total
    };
    std::map<std::string, Modifier> modifiers;
    // The value from what the attribute is without the change (AttributeInstance.calculateValue).
    [[nodiscard]] double apply(double value, double usualBase) const;
};
using AttributeChanges = std::map<std::string, AttributeChange>;  // "movement_speed" -> what was changed

// What the commands of a world have set, saved with it.
struct CommandState {
    struct Scheduled {
        std::string name;  // a function, or a #tag
        std::int64_t at = 0;  // the game time it runs at
    };
    std::vector<Scheduled> scheduled;
    std::map<std::string, double> stopwatches;  // the seconds on each when `stopwatchClock` was 0
    double stopwatchClock = 0.0;                // seconds of real play since the world was opened
    std::array<std::set<std::pair<int, int>>, 3> forced;  // the chunks /forceload marked, by dimension
    std::set<std::string> packsOff;
    std::vector<std::string> packOrder;
    std::map<int, AttributeChanges> attributes;  // by mob id, 0 the player's (only that is saved)
    std::set<std::string> postEffects;
    std::string waypointColor, waypointStyle;
    int defaultGameMode = -1;
    // The clock (ServerTickRateManager; not saved)
    float tickRate = 20.0f;
    bool frozen = false;
    int steps = 0;              // the ticks a frozen game still runs
    std::int64_t sprint = 0;    // the ticks to run as fast as they go
    std::int64_t sprinted = 0;  // of this sprint, so far
    double sprintSeconds = 0.0;
    std::vector<float> tickMillis;  // the last hundred ticks' times (/tick query)
    std::size_t tickAt = 0;
    // /debug start
    bool profiling = false;
    std::int64_t profiledFrom = 0;
    double profileClock = 0.0;

    [[nodiscard]] bool worldRuns() const { return !frozen || steps > 0 || sprint > 0; }
    [[nodiscard]] NbtTag toNbt() const;
    void fromNbt(const NbtTag& tag);
};

}  // namespace falcon
