// The scoreboard's own rules (scoreboard.hpp): the operations, ranges, the sidebar's order, saving, and /execute's local coordinates and facing.
#include "test_logic.hpp"

#include "falcon/assets/snbt.hpp"
#include "falcon/game/scoreboard.hpp"

#include <cmath>

using namespace falcon;

void testScoreboard() {
    // OperationArgument: floor division and modulo, swaps, wrapping
    LCHECK(scoreOperation("+=", 5, 3) == std::pair(8, 3));
    LCHECK(scoreOperation("/=", -7, 2) == std::pair(-4, 2));
    LCHECK(scoreOperation("%=", -7, 2) == std::pair(1, 2));
    LCHECK(scoreOperation("%=", 7, -2) == std::pair(-1, -2));
    LCHECK(!scoreOperation("/=", 7, 0));
    LCHECK(scoreOperation("><", 1, 9) == std::pair(9, 1));
    LCHECK(scoreOperation("<", 4, 2) == std::pair(2, 2) && scoreOperation(">", 4, 2) == std::pair(4, 2));
    LCHECK(scoreOperation("+=", 2147483647, 1)->first == -2147483647 - 1);
    LCHECK(!scoreOperation("^=", 1, 1));

    // MinMaxBounds.Ints
    LCHECK(parseIntRange("5") && parseIntRange("5")->contains(5) && !parseIntRange("5")->contains(6));
    LCHECK(parseIntRange("..3")->contains(-100) && !parseIntRange("..3")->contains(4));
    LCHECK(parseIntRange("2..")->contains(2) && !parseIntRange("2..")->contains(1));
    LCHECK(parseIntRange("1..3")->contains(3) && !parseIntRange("1..3")->contains(0));
    LCHECK(!parseIntRange("..") && !parseIntRange("5..1") && !parseIntRange("1.5") && !parseIntRange("x"));

    // The sidebar: highest first, ties by name ignoring case, '#' names hidden, 15 at most
    Scoreboard b;
    b.objectives.push_back({"k", "dummy", "Kills", false});
    b.sidebar = "k";
    b.access("bob", "k") = 3;
    b.access("Alice", "k") = 3;
    b.access("carl", "k") = 9;
    b.access("#hidden", "k") = 99;
    auto rows = b.sidebarRows();
    LCHECK(rows.size() == 3 && rows[0].first == "carl" && rows[1].first == "Alice" && rows[2].first == "bob");
    for (int i = 0; i < 20; ++i) b.access("p" + std::to_string(i), "k") = i;
    LCHECK(b.sidebarRows().size() == 15 && b.sidebarRows()[0].second == 19);

    // Reset, removing an objective, and saving
    LCHECK(b.reset("bob", "k") && !b.score("bob", "k") && !b.reset("bob", "k"));
    b.objectives.push_back({"d", "deathCount", "Deaths", true});
    b.access("carl", "d") = 1;
    Scoreboard c;
    c.fromNbt(b.toNbt());
    LCHECK(c.objectives.size() == 2 && c.objectives[1].hearts && c.objectives[1].criteria == "deathCount" && c.sidebar == "k");
    LCHECK(c.score("carl", "k") == 9 && c.score("carl", "d") == 1 && c.tracked().size() == b.tracked().size());
    {  // through the file format too, with an empty list of scores
        Scoreboard empty;
        empty.objectives.push_back({"h", "dummy", "Horses", false});
        empty.sidebar = "h";
        NbtTag root = NbtTag::compound();
        root.put("weather", NbtTag::compound().put("Scoreboard", empty.toNbt()));
        const auto parsed = parseNbt(serializeNbt(root));
        LCHECK(parsed && parsed->get("weather") && parsed->get("weather")->get("Scoreboard"));
        Scoreboard back;
        if (parsed && parsed->get("weather") && parsed->get("weather")->get("Scoreboard")) back.fromNbt(*parsed->get("weather")->get("Scoreboard"));
        LCHECK(back.objectives.size() == 1 && back.sidebar == "h");
    }
    c.removeObjective("k");
    LCHECK(c.sidebar.empty() && !c.score("carl", "k") && c.score("carl", "d") == 1 && c.tracked().size() == 1);

    // LocalCoordinates: facing south (yaw 0), ^1 ^ ^ is one to the east (+x); ^ ^ ^2 two to the south; looking straight down, forwards is down
    const auto near = [](const std::array<double, 3>& a, double x, double y, double z) { return std::fabs(a[0] - x) < 1e-5 && std::fabs(a[1] - y) < 1e-5 && std::fabs(a[2] - z) < 1e-5; };
    LCHECK(near(localToWorld({0, 64, 0}, 0.0f, 0.0f, 1, 0, 0), 1, 64, 0));
    LCHECK(near(localToWorld({0, 64, 0}, 0.0f, 0.0f, 0, 0, 2), 0, 64, 2));
    LCHECK(near(localToWorld({0, 64, 0}, 90.0f, 0.0f, 0, 0, 1), -1, 64, 0));  // (yaw 90 faces west)
    LCHECK(near(localToWorld({0, 64, 0}, 0.0f, 90.0f, 0, 0, 1), 0, 63, 0));
    LCHECK(near(localToWorld({0, 64, 0}, 0.0f, 0.0f, 0, 1, 0), 0, 65, 0));

    // CommandSourceStack.facing
    const auto [yaw, pitch] = facingRotation({0, 64, 0}, {-5, 64, 0});
    LCHECK(std::fabs(yaw - 90.0f) < 1e-3f && std::fabs(pitch) < 1e-3f);
    const auto [yaw2, pitch2] = facingRotation({0, 64, 0}, {0, 54, 10});
    LCHECK(std::fabs(yaw2) < 1e-3f && std::fabs(pitch2 - 45.0f) < 1e-3f);

    // SNBT and NBT paths (the data commands): parse, print back the game's way, find, make, take away, match
    auto tag = parseSnbt(R"({a: 1b, b: [1, 2, 3], c: {d: "x y", e: 2.5f}, Inv: [{id: "minecraft:apple", count: 3}, {id: "minecraft:stone", count: 1}]})");
    LCHECK(tag.has_value());
    if (!tag) return;
    LCHECK(toSnbt(*tag->get("a")) == "1b" && toSnbt(*tag->get("b")) == "[1, 2, 3]" && toSnbt(*tag->get("c")) == "{d: \"x y\", e: 2.5f}");
    const auto at = [&](const char* text) { return NbtPath::parse(text)->get(*tag); };
    LCHECK(at("b[-1]").size() == 1 && at("b[-1]")[0]->integer == 3 && at("b[]").size() == 3);
    LCHECK(at("c.d").size() == 1 && at("c.d")[0]->text == "x y");
    LCHECK(at(R"(Inv[{id: "minecraft:stone"}].count)").size() == 1 && at(R"(Inv[{id: "minecraft:stone"}].count)")[0]->integer == 1);
    LCHECK(at("nope").empty() && !NbtPath::parse("a..b").has_value());
    LCHECK(NbtPath::parse("a.b.c")->onlyKeys() && !NbtPath::parse("a.b[0]")->onlyKeys() && NbtPath::parse("a[0].b")->firstKey() == "a" && NbtPath::parse("{x:1}.b")->firstKey().empty());
    for (NbtTag* made : NbtPath::parse("new.deep.value")->getOrCreate(*tag)) *made = NbtTag::ofInteger(NbtTag::Type::Int, 7);
    LCHECK(at("new.deep.value").size() == 1 && at("new.deep.value")[0]->integer == 7);
    LCHECK(NbtPath::parse("b[0]")->remove(*tag) == 1 && toSnbt(*tag->get("b")) == "[2, 3]");
    LCHECK(nbtMatches(*parseSnbt("{c: {d: \"x y\"}}"), *tag) && !nbtMatches(*parseSnbt("{a: 2b}"), *tag) && !nbtMatches(*parseSnbt("{a: 1}"), *tag));
}
