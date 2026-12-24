#include "falcon/world/rails.hpp"

namespace falcon::rails {

bool isRail(std::string_view name) { return name == "rail" || name == "powered_rail" || name == "detector_rail" || name == "activator_rail"; }

bool exits(std::string_view shape, std::array<std::array<int, 3>, 2>& out) {
    struct Entry {
        std::string_view shape;
        std::array<std::array<int, 3>, 2> e;
    };
    static constexpr Entry kExits[] = {
        {"north_south", {{{0, 0, -1}, {0, 0, 1}}}},     {"east_west", {{{-1, 0, 0}, {1, 0, 0}}}},       {"ascending_east", {{{-1, -1, 0}, {1, 0, 0}}}},
        {"ascending_west", {{{-1, 0, 0}, {1, -1, 0}}}}, {"ascending_north", {{{0, 0, -1}, {0, -1, 1}}}}, {"ascending_south", {{{0, -1, -1}, {0, 0, 1}}}},
        {"south_east", {{{0, 0, 1}, {1, 0, 0}}}},       {"south_west", {{{0, 0, 1}, {-1, 0, 0}}}},      {"north_west", {{{0, 0, -1}, {-1, 0, 0}}}},
        {"north_east", {{{0, 0, -1}, {1, 0, 0}}}},
    };
    for (const Entry& entry : kExits) {
        if (entry.shape == shape) {
            out = entry.e;
            return true;
        }
    }
    return false;
}

namespace {

using Pos = std::array<int, 3>;
constexpr int kNorth = 0, kSouth = 1, kWest = 2, kEast = 3;
constexpr int kDir[4][2] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};

struct Rail {  // RailState
    Pos pos{};
    Block state = Block::Air;
    bool straight = false;  // (powered, detector and activator rails do not curve)
    std::array<Pos, 2> ends{};
    int count = 0;

    [[nodiscard]] bool leadsTo(const Pos& p) const {
        for (int i = 0; i < count; ++i) {
            if (ends[static_cast<std::size_t>(i)][0] == p[0] && ends[static_cast<std::size_t>(i)][2] == p[2]) return true;
        }
        return false;
    }
    [[nodiscard]] bool canJoin(const Pos& other) const { return leadsTo(other) || count < 2; }
};

struct Track {
    const Reader& at;
    const BlockRegistry& registry;
    const std::function<void(int, int, int, Block)>& set;

    [[nodiscard]] bool isRailAt(const Pos& p) const { return isRail(registry.type(at(p[0], p[1], p[2])).name); }

    static void lead(Rail& r, std::string_view shape) {
        std::array<Pos, 2> e{};
        r.count = exits(shape, e) ? 2 : 0;
        // (exits() counts a slope from its top, one block up)
        const int lift = shape.starts_with("ascending_") ? 1 : 0;
        for (int i = 0; i < r.count; ++i) {
            const Pos& d = e[static_cast<std::size_t>(i)];
            r.ends[static_cast<std::size_t>(i)] = {r.pos[0] + d[0], r.pos[1] + d[1] + lift, r.pos[2] + d[2]};
        }
    }
    [[nodiscard]] Rail read(const Pos& p) const {
        Rail r;
        r.pos = p;
        r.state = at(p[0], p[1], p[2]);
        r.straight = registry.type(r.state).name != "rail";
        lead(r, registry.get(r.state, "shape"));
        return r;
    }
    // The rail at, over or under a place.
    [[nodiscard]] bool find(const Pos& p, Rail& out) const {
        for (const int dy : {0, 1, -1}) {
            const Pos q{p[0], p[1] + dy, p[2]};
            if (isRailAt(q)) return out = read(q), true;
        }
        return false;
    }
    void dropLoose(Rail& r) const {  // removeSoftConnections: an end counts only when the rail there leads back
        int kept = 0;
        for (int i = 0; i < r.count; ++i) {
            Rail other;
            if (find(r.ends[static_cast<std::size_t>(i)], other) && other.leadsTo(r.pos)) r.ends[static_cast<std::size_t>(kept++)] = other.pos;
        }
        r.count = kept;
    }
    [[nodiscard]] bool joins(const Rail& r, int d) const {  // hasNeighborRail
        Rail other;
        if (!find({r.pos[0] + kDir[d][0], r.pos[1], r.pos[2] + kDir[d][1]}, other)) return false;
        dropLoose(other);
        return other.canJoin(r.pos);
    }
    [[nodiscard]] std::string sloped(const Rail& r, std::string shape) const {
        const auto above = [&](int d) { return isRailAt({r.pos[0] + kDir[d][0], r.pos[1] + 1, r.pos[2] + kDir[d][1]}); };
        if (shape == "north_south") return above(kSouth) ? "ascending_south" : above(kNorth) ? "ascending_north" : shape;
        if (shape == "east_west") return above(kWest) ? "ascending_west" : above(kEast) ? "ascending_east" : shape;
        return shape;
    }
    void meet(Rail& r, const Rail& other) const {  // connectTo
        if (r.count < 2) r.ends[static_cast<std::size_t>(r.count++)] = other.pos;
        const auto to = [&](int d) { return r.leadsTo({r.pos[0] + kDir[d][0], r.pos[1], r.pos[2] + kDir[d][1]}); };
        const bool n = to(kNorth), s = to(kSouth), w = to(kWest), e = to(kEast);
        std::string shape = n || s ? "north_south" : w || e ? "east_west" : "north_south";
        if (!r.straight) {
            if (s && e && !n && !w) shape = "south_east";
            if (s && w && !n && !e) shape = "south_west";
            if (n && w && !s && !e) shape = "north_west";
            if (n && e && !s && !w) shape = "north_east";
        }
        const Block next = registry.with(r.state, "shape", sloped(r, shape));
        if (next != r.state) set(r.pos[0], r.pos[1], r.pos[2], next);
    }
};

}  // namespace

int railsBeside(const Reader& at, const BlockRegistry& registry, int x, int y, int z) {
    const Track track{at, registry, {}};
    int n = 0;
    for (const auto& d : kDir) {
        Rail other;
        n += track.find({x + d[0], y, z + d[1]}, other) ? 1 : 0;
    }
    return n;
}

void placed(const Reader& at, const BlockRegistry& registry, int x, int y, int z, const std::function<void(int, int, int, Block)>& set, bool powered, bool isNew) {
    const Track track{at, registry, set};
    if (!track.isRailAt({x, y, z})) return;
    Rail me = track.read({x, y, z});
    const bool n = track.joins(me, kNorth), s = track.joins(me, kSouth), w = track.joins(me, kWest), e = track.joins(me, kEast);
    const bool ns = n || s, ew = w || e;
    std::string shape;
    if (ns && !ew) shape = "north_south";
    if (ew && !ns) shape = "east_west";
    if (!me.straight) {
        if (s && e && !n && !w) shape = "south_east";
        if (s && w && !n && !e) shape = "south_west";
        if (n && w && !s && !e) shape = "north_west";
        if (n && e && !s && !w) shape = "north_east";
    }
    if (shape.empty()) {  // (a junction, or alone: as it was)
        shape = std::string(registry.get(me.state, "shape"));
        if (ns != ew) shape = ns ? "north_south" : "east_west";
        if (!me.straight && ns && ew) {
            struct Corner { bool there; const char* name; };
            const Corner corners[4] = {{s && e, "south_east"}, {s && w, "south_west"}, {n && e, "north_east"}, {n && w, "north_west"}};
            for (int i = 0; i < 4; ++i) {  // (power turns the junction: the last that fits, one way or the other)
                const Corner& c = corners[powered ? i : 3 - i];
                if (c.there) shape = c.name;
            }
        }
    }
    shape = track.sloped(me, shape);
    const Block next = registry.with(me.state, "shape", shape);
    if (next == me.state && !isNew) return;
    if (next != me.state) set(x, y, z, next);
    me.state = next;
    Track::lead(me, shape);
    for (int i = 0; i < me.count; ++i) {
        Rail other;
        if (!track.find(me.ends[static_cast<std::size_t>(i)], other)) continue;
        track.dropLoose(other);
        if (other.canJoin(me.pos)) track.meet(other, me);
    }
}

}  // namespace falcon::rails
