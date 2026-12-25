#include "falcon/world/redstone.hpp"
#include "falcon/world/light.hpp"
#include "falcon/world/rails.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <unordered_map>
#include <unordered_set>

namespace falcon {

namespace {

// Sets a flag for a scope, then puts back what it was.
struct FlagScope {
    bool& flag;
    bool old;
    explicit FlagScope(bool& f) : flag(f), old(f) { f = true; }
    ~FlagScope() { flag = old; }
};
constexpr int kE = 0, kW = 1, kU = 2, kD = 3, kS = 4, kN = 5;  // the Face order: +X, -X, +Y, -Y, +Z, -Z
constexpr int kDx[6] = {1, -1, 0, 0, 0, 0}, kDy[6] = {0, 0, 1, -1, 0, 0}, kDz[6] = {0, 0, 0, 0, 1, -1};
constexpr const char* kFaceName[6] = {"east", "west", "up", "down", "south", "north"};
constexpr int kHorizontal[4] = {kN, kE, kS, kW};
constexpr int kEvery[6] = {kD, kU, kN, kS, kW, kE};  // Direction.values()
int opp(int face) { return face ^ 1; }

// The bucket of a 16-wide java.util.HashSet a place falls in (Vec3i.hashCode, spread as HashMap does it).
unsigned hashSlot(const std::array<int, 3>& p) {
    const auto u = [](int v) { return static_cast<std::uint32_t>(v); };
    const std::uint32_t h = (u(p[1]) + u(p[2]) * 31u) * 31u + u(p[0]);
    return (h ^ (h >> 16)) & 15u;
}

bool startsWith(const std::string& s, const char* prefix) { return s.rfind(prefix, 0) == 0; }
bool endsWith(const std::string& s, const char* suffix) {
    const std::size_t n = std::char_traits<char>::length(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

// The sound family of a door, trapdoor or gate by what it is made of: "block.wooden_door.open", "block.iron_trapdoor.close", "block.fence_gate.open" ...
std::string openSound(const std::string& name, const char* what, bool open, const char* on = "open", const char* off = "close", bool stone = false) {
    std::string family = "wooden";
    if (name.find("iron") != std::string::npos) family = "iron";
    else if (name.find("copper") != std::string::npos) family = "copper";
    else if (startsWith(name, "bamboo")) family = "bamboo_wood";
    else if (startsWith(name, "cherry")) family = "cherry_wood";
    else if (startsWith(name, "crimson") || startsWith(name, "warped")) family = "nether_wood";
    std::string kind = what;
    if (stone) family = "stone";
    if (kind == "button" && (family == "iron" || family == "copper")) family = "wooden";
    if (kind == "fence_gate") return std::string("block.") + (family == "wooden" ? "" : family + "_") + "fence_gate." + (open ? "open" : "close");
    return "block." + family + "_" + kind + "." + (open ? on : off);
}

}  // namespace

Redstone::Redstone(const Level& level, Host host, std::uint32_t seed) : level_(level), registry_(blockRegistry()), host_(std::move(host)), rng_(seed) {
    if (const char* v = std::getenv("FALCON_WIRE_STEPS")) wireSteps = std::atoi(v);
    kinds_.assign(registry_.blocks().size(), kNone);
    for (std::size_t i = 0; i < kinds_.size(); ++i) {
        const std::string& n = registry_.blocks()[i].name;
        Kind k = kNone;
        if (n == "redstone_wire") {
            k = kWire;
            wireIndex_ = static_cast<int>(i);
        } else if (n == "redstone_torch") k = kTorch;
        else if (n == "redstone_wall_torch") k = kWallTorch;
        else if (n == "lever") k = kLever;
        else if (n == "stone_button" || n == "polished_blackstone_button") k = kStoneButton;
        else if (endsWith(n, "_button")) k = kWoodButton;
        else if (n == "stone_pressure_plate" || n == "polished_blackstone_pressure_plate") k = kStonePlate;
        else if (endsWith(n, "_weighted_pressure_plate")) k = kWeightedPlate;
        else if (endsWith(n, "_pressure_plate")) k = kWoodPlate;
        else if (n == "redstone_lamp") k = kLamp;
        else if (n == "redstone_block") k = kRedstoneBlock;
        else if (n == "repeater") k = kRepeater;
        else if (n == "observer") k = kObserver;
        else if (n == "iron_door") k = kIronDoor;
        else if (endsWith(n, "_door")) k = kDoor;
        else if (n == "iron_trapdoor") k = kIronTrapdoor;
        else if (endsWith(n, "_trapdoor")) k = kTrapdoor;
        else if (endsWith(n, "_fence_gate")) k = kGate;
        else if (n == "tnt") k = kTnt;
        else if (n == "piston") k = kPiston;
        else if (n == "sticky_piston") k = kStickyPiston;
        else if (n == "piston_head") k = kPistonHead;
        else if (n == "comparator") k = kComparator;
        else if (n == "note_block") k = kNoteBlock;
        else if (n == "bell") k = kBell;
        else if (n == "jukebox") k = kJukebox;
        else if (n == "lectern") k = kLectern;
        else if (n == "daylight_detector") k = kDaylight;
        else if (n == "hopper") k = kHopper;
        else if (n == "dropper" || n == "dispenser") k = kDispenser;
        else if (n == "crafter") k = kCrafter;
        else if (endsWith(n, "command_block") || n == "structure_block") k = kMaster;
        else if (n == "tripwire_hook") k = kHook;
        else if (n == "tripwire") k = kTripwire;
        else if (n == "target") k = kTarget;
        else if (n == "sculk_sensor" || n == "calibrated_sculk_sensor") k = kSculk;
        else if (n == "powered_rail" || n == "activator_rail") k = kPoweredRail;
        else if (n == "rail") k = kRail;
        else if (n == "detector_rail") k = kDetectorRail;
        else if (endsWith(n, "copper_bulb")) k = kBulb;
        else if (endsWith(n, "_head") || endsWith(n, "_skull")) k = kSkull;
        else if (n == "trapped_chest") k = kTrappedChest;
        else if (endsWith(n, "lightning_rod")) k = kRod;
        kinds_[i] = k;
    }
    if (wireIndex_ >= 0) {
        const Block wire = registry_.with(registry_.defaultState(wireIndex_), "power", "0");
        wireFirst_ = registry_.blocks()[static_cast<std::size_t>(wireIndex_)].firstState;
        wireStride_ = std::max(1, stateId(registry_.with(wire, "power", "1")) - stateId(wire));
    }
}

int Redstone::faceOf(Block b, const char* property) const {
    const std::string_view v = registry_.get(b, property);
    for (int f = 0; f < 6; ++f) {
        if (v == kFaceName[f]) return f;
    }
    return -1;
}

bool Redstone::sturdy(Block b) const {
    if (support_) return support_->sturdy(b, kU);
    const StateInfo& s = registry_.state(b);
    return s.has(kStateFullCollision) || s.has(kStateOpaqueCube);
}

// BlockBehaviour.isRedstoneConductor: a solid block (not the block of redstone, not a machine part, TNT, glass, glowstone ...) carries power through itself.
bool Redstone::conductor(Block b) const {
    if (support_) return support_->conductor(b);
    const Kind k = kindOf(b);
    return registry_.state(b).has(kStateOpaqueCube) && k != kRedstoneBlock && k != kObserver && k != kPiston && k != kStickyPiston;
}

// The direction from a lever or button to the block it stands on is the opposite of this (FaceAttachedHorizontalDirectionalBlock.getConnectedDirection).
int Redstone::attachedFace(Block b) const {
    const std::string_view face = registry_.get(b, "face");
    if (face == "floor") return kU;
    if (face == "ceiling") return kD;
    return faceOf(b);
}

// What the block at (x, y, z) gives to a neighbour that lies the other way from `dir` (dir points from that neighbour to this block); `direct` is the strong
// kind that a solid block passes on to the blocks round it.
int Redstone::emitted(Block b, int x, int y, int z, int dir, bool direct) const {
    switch (kindOf(b)) {
        case kRedstoneBlock: return direct ? 0 : 15;
        case kWire: {
            // (direct as well: dust powers the block under it and the one it points into, for everything but other dust)
            if (!wiresGivePower_ || dir == kD) return 0;
            const int power = wirePower(b);
            if (power == 0) return 0;
            if (dir == kU) return power;
            return registry_.get(wireState(x, y, z, b), kFaceName[opp(dir)]) != "none" ? power : 0;  // dust gives power along the lines it points: as it lies now, before it is told
        }
        case kLever:
        case kStoneButton:
        case kWoodButton:
            if (!isTrue(b, "powered")) return 0;
            return !direct ? 15 : (attachedFace(b) == dir ? 15 : 0);
        case kStonePlate:
        case kWoodPlate:
            if (!isTrue(b, "powered")) return 0;
            return !direct ? 15 : (dir == kU ? 15 : 0);
        case kWeightedPlate: return !direct || dir == kU ? std::atoi(std::string(registry_.get(b, "power")).c_str()) : 0;
        case kTorch:
            if (!isTrue(b, "lit")) return 0;
            return direct ? (dir == kD ? 15 : 0) : (dir != kU ? 15 : 0);
        case kWallTorch:
            if (!isTrue(b, "lit")) return 0;
            return direct ? (dir == kD ? 15 : 0) : (faceOf(b) != dir ? 15 : 0);
        case kRepeater:
        case kObserver:
            return isTrue(b, "powered") && faceOf(b) == dir ? 15 : 0;
        case kComparator:
            return faceOf(b) == dir ? comparatorStored(x, y, z) : 0;
        case kDaylight: return direct ? 0 : std::atoi(std::string(registry_.get(b, "power")).c_str());  // DaylightDetectorBlock: weak, every way
        case kDetectorRail:
            if (!isTrue(b, "powered")) return 0;
            return !direct || dir == kU ? 15 : 0;
        case kTrappedChest: {  // TrappedChestBlock.getSignal: how many look into it
            const int viewers = host_.chestViewers ? std::clamp(host_.chestViewers(x, y, z), 0, 15) : 0;
            return !direct || dir == kU ? viewers : 0;
        }
        case kRod:
            if (!isTrue(b, "powered")) return 0;
            return !direct || faceOf(b) == dir ? 15 : 0;
        case kJukebox: return !direct && host_.jukeboxPlaying && host_.jukeboxPlaying(x, y, z) ? 15 : 0;
        case kLectern:  // LecternBlock.getSignal / getDirectSignal: 15 while powered, strong only into the block under it
            if (!isTrue(b, "powered")) return 0;
            return !direct ? 15 : (dir == kU ? 15 : 0);
        case kTarget:  // TargetBlock.getSignal: its power, weak, every way
            return direct ? 0 : std::atoi(std::string(registry_.get(b, "power")).c_str());
        case kSculk: {  // SculkSensorBlock: its power, weak every way, strong into the block under it
            const int power = std::atoi(std::string(registry_.get(b, "power")).c_str());
            if (!direct && faceOf(b) >= 0 && faceOf(b) == dir) return 0;  // (a calibrated sensor gives nothing to its input side)
            return !direct ? power : (dir == kU ? power : 0);
        }
        case kHook:  // TripWireHookBlock.getSignal / getDirectSignal: strong only into the block it hangs on
            if (!isTrue(b, "powered")) return 0;
            return !direct ? 15 : (faceOf(b) == dir ? 15 : 0);
        default: return 0;
    }
}

int Redstone::directSignalTo(int x, int y, int z) const {
    int best = 0;
    for (int d = 0; d < 6; ++d) {
        const int nx = x + kDx[d], ny = y + kDy[d], nz = z + kDz[d];
        best = std::max(best, emitted(block(nx, ny, nz), nx, ny, nz, d, true));
    }
    return best;
}

int Redstone::signalAt(int x, int y, int z, int dir) const {  // Level.getSignal(pos, dir)
    const Block b = block(x, y, z);
    const int own = emitted(b, x, y, z, dir, false);
    return conductor(b) ? std::max(own, directSignalTo(x, y, z)) : own;
}

int Redstone::bestNeighborSignal(int x, int y, int z) const {
    int best = 0;
    for (int d = 0; d < 6; ++d) best = std::max(best, signalAt(x + kDx[d], y + kDy[d], z + kDz[d], d));
    return best;
}

bool Redstone::hasNeighborSignal(int x, int y, int z) const {
    for (int d = 0; d < 6; ++d) {
        if (signalAt(x + kDx[d], y + kDy[d], z + kDz[d], d) > 0) return true;
    }
    return false;
}

// RedStoneWireBlock.calculateTargetStrength: the strongest signal given to it by anything but dust, or the strongest dust next to it (also up and down a step) less one.
int Redstone::wireTargetStrength(int x, int y, int z) const {
    wiresGivePower_ = false;
    const int fromOthers = bestNeighborSignal(x, y, z);
    wiresGivePower_ = true;
    int fromDust = 0;
    const auto powerOf = [&](Block b) { return kindOf(b) == kWire ? wirePower(b) : 0; };
    if (fromOthers < 15) {
        const bool aboveBlocks = conductor(block(x, y + 1, z));
        for (const int d : kHorizontal) {
            const int sx = x + kDx[d], sz = z + kDz[d];
            const Block side = block(sx, y, sz);
            fromDust = std::max(fromDust, powerOf(side));
            if (conductor(side) && !aboveBlocks) fromDust = std::max(fromDust, powerOf(block(sx, y + 1, sz)));
            else if (!conductor(side)) fromDust = std::max(fromDust, powerOf(block(sx, y - 1, sz)));
        }
    }
    return std::max(fromOthers, fromDust - 1);
}

// RedStoneWireBlock.shouldConnectTo: dust runs to dust, to a repeater that points along it, to an observer facing it, and to anything that can give a signal.
bool Redstone::connectsTo(Block b, int dir) const {
    switch (kindOf(b)) {
        case kWire: return true;
        case kRepeater: return dir >= 0 && (faceOf(b) == dir || opp(faceOf(b)) == dir);
        case kObserver: return dir >= 0 && faceOf(b) == dir;
        case kLever: case kStoneButton: case kWoodButton: case kStonePlate: case kWoodPlate: case kWeightedPlate: case kTorch: case kWallTorch: case kJukebox: case kLectern: case kComparator:
        case kDaylight: case kTarget: case kSculk: case kHook: case kDetectorRail: case kTrappedChest: case kRod:
        case kRedstoneBlock: return dir >= 0;
        default: return support_ && dir >= 0 && support_->signalSource(b);
    }
}

int Redstone::connectingSide(int x, int y, int z, int dir, bool canConnectUp) const {
    const int sx = x + kDx[dir], sz = z + kDz[dir];
    const Block side = block(sx, y, sz);
    if (canConnectUp) {
        const Kind k = kindOf(side);
        if (kindOf(block(sx, y + 1, sz)) == kWire && (k == kTrapdoor || k == kIronTrapdoor || k == kHopper || sturdy(side))) {
            return (support_ ? support_->sturdy(side, opp(dir)) : sturdy(side)) ? 2 : 1;
        }
    }
    if (connectsTo(side, dir) || (!conductor(side) && kindOf(block(sx, y - 1, sz)) == kWire)) return 1;
    return 0;
}

// RedStoneWireBlock.getConnectionState: the four sides (none, side, up), with a straight line drawn through when it is only connected at one end.
Block Redstone::wireState(int x, int y, int z, Block current) const {
    const bool canConnectUp = !conductor(block(x, y + 1, z));
    int c[6] = {0, 0, 0, 0, 0, 0};
    for (const int d : kHorizontal) c[d] = connectingSide(x, y, z, d, canConnectUp);
    const bool wasDot = registry_.get(current, "north") == "none" && registry_.get(current, "east") == "none" && registry_.get(current, "south") == "none" && registry_.get(current, "west") == "none";
    const bool dotNow = !c[kN] && !c[kE] && !c[kS] && !c[kW];
    if (!(wasDot && dotNow)) {
        const bool n = c[kN] != 0, s = c[kS] != 0, e = c[kE] != 0, w = c[kW] != 0;
        const bool noNS = !n && !s, noEW = !e && !w;
        if (!w && noNS) c[kW] = 1;
        if (!e && noNS) c[kE] = 1;
        if (!n && noEW) c[kN] = 1;
        if (!s && noEW) c[kS] = 1;
    }
    Block state = current;
    static constexpr const char* kValue[3] = {"none", "side", "up"};
    for (const int d : kHorizontal) state = registry_.with(state, kFaceName[d], kValue[c[d]]);
    return state;
}

int Redstone::repeaterInput(int x, int y, int z, Block b) const {
    const int dir = faceOf(b);
    if (dir < 0) return 0;
    const int px = x + kDx[dir], py = y + kDy[dir], pz = z + kDz[dir];
    const int signal = signalAt(px, py, pz, dir);
    if (signal >= 15) return signal;
    const Block source = block(px, py, pz);
    return std::max(signal, kindOf(source) == kWire ? wirePower(source) : 0);
}

// ---------------------------------------------------------------------------------------------------------------
// Work

void Redstone::schedule(int x, int y, int z, int delay, int priority) {
    (void)ticks_->schedule({x, y, z}, TickQueue::kRedstone, delay, priority, registry_.state(block(x, y, z)).block + 1);
}

bool Redstone::set(int x, int y, int z, Block b, int flags) {
    flags_ = flags;
    const bool done = host_.setBlock(x, y, z, b);
    flags_ = -1;
    return done;
}

// CollectingNeighborUpdater.runUpdates: the updates a change sends out run before the rest of the ones that were going on.
void Redstone::process() {
    if (client_) {  // (a server's world: what follows from a change the server works out and tells)
        added_.clear();
        stack_.clear();
        return;
    }
    if (processing_) return;
    processing_ = true;
    wireSteps_ = 0;
    ++edits_;  // (what containers and sensors give may have changed since)
    static constexpr int kOrder[6] = {kW, kE, kD, kU, kN, kS};       // NeighborUpdater.UPDATE_ORDER
    static constexpr int kShapeOrder[6] = {kW, kE, kN, kS, kD, kU};  // BlockBehaviour.UPDATE_SHAPE_ORDER
    int budget = 200000;  // ponytail: the game stops a chain at a million updates
    while (!added_.empty() || !stack_.empty()) {
        while (!added_.empty()) {
            stack_.push_back(added_.back());
            added_.pop_back();
        }
        if (--budget < 0) {
            stack_.clear();
            break;
        }
        Update& u = stack_.back();
        int x = u.x, y = u.y, z = u.z;
        const int source = u.source;
        if (u.shape) {
            int from = u.skip;
            if (u.next < 0) {
                stack_.pop_back();
            } else {
                const int d = kShapeOrder[u.next++];
                if (u.next == 6) stack_.pop_back();
                x += kDx[d], y += kDy[d], z += kDz[d];
                from = opp(d);
            }
            if (y >= kMinY && y < kMaxY) shape(x, y, z, from);
            continue;
        }
        if (u.next < 0) {
            stack_.pop_back();
        } else {
            const int d = kOrder[u.next++], skip = u.skip;
            if (u.next == 6) stack_.pop_back();
            if (d == skip) continue;
            x += kDx[d], y += kDy[d], z += kDz[d];
        }
        if (y >= kMinY && y < kMaxY) evaluate(x, y, z, source);
    }
    processing_ = false;
}

bool Redstone::onlyPower(Block old, Block now) const {
    if (registry_.state(old).block != registry_.state(now).block || !sameForLight(old, now) || !support_ || !support_->sameTraits(old, now)) return false;
    switch (kindOf(now)) {
        case kNone: case kPiston: case kStickyPiston: case kPistonHead: case kTnt: case kRail: return false;
        default: return registry_.state(old).has(kStateWater) == registry_.state(now).has(kStateWater);
    }
}

Block Redstone::supportState(int x, int y, int z, Block b) const {  // (PistonMovingBlockEntity.getCollisionShape of a base going back)
    for (const MovingBlock& m : moving_) {
        if (m.source && !m.extending && m.pos == Pos{x, y, z}) return registry_.with(m.moved, "extended", "true");
    }
    return b;
}

// What a part tells when its power changes, beyond the blocks beside it: the neighbours of the block it stands on or hangs from.
void Redstone::tellBeyond(int x, int y, int z, Block b) {
    const int source = registry_.state(b).block;
    const auto around = [&](int d) { tellAround(x + kDx[d], y + kDy[d], z + kDz[d], source); };
    switch (kindOf(b)) {
        case kTorch:
        case kWallTorch:  // (RedstoneTorchBlock.notifyNeighbors)
            for (const int d : kEvery) around(d);
            return;
        case kRepeater:
        case kComparator:
        case kObserver: tellFront(x, y, z, b); return;
        case kLever:
        case kStoneButton:
        case kWoodButton:
            tellAround(x, y, z, source);
            if (const int f = attachedFace(b); f >= 0) around(opp(f));
            return;
        case kHook:
        case kRod:
            if (const int f = faceOf(b); f >= 0) around(opp(f));
            return;
        case kPoweredRail:
            around(kD);
            if (registry_.get(b, "shape").starts_with("ascending")) around(kU);
            return;
        case kStonePlate: case kWoodPlate: case kWeightedPlate:
            tellAround(x, y, z, source);
            around(kD);
            return;
        case kLectern: case kDetectorRail: case kTrappedChest: case kSculk: around(kD); return;
        default: return;
    }
}

// DiodeBlock.updateNeighborsInFront: the block it points into, then that one's other neighbours.
void Redstone::tellFront(int x, int y, int z, Block b) {
    const int f = faceOf(b);
    if (f < 0) return;
    const int source = registry_.state(b).block, o = opp(f);
    tell(x + kDx[o], y + kDy[o], z + kDz[o], source);
    tellAround(x + kDx[o], y + kDy[o], z + kDz[o], source, f);
}

// RedstoneWireBlock.updateNeighborsOfNeighboringWires: the dust beside this piece, and a step up or down from it, with all round them.
void Redstone::tellCorners(int x, int y, int z) {
    const auto corner = [&](int cx, int cy, int cz) {
        if (kindOf(block(cx, cy, cz)) != kWire) return;
        tellAround(cx, cy, cz, wireIndex_);
        for (const int d : kEvery) tellAround(cx + kDx[d], cy + kDy[d], cz + kDz[d], wireIndex_);
    };
    for (const int d : kHorizontal) corner(x + kDx[d], y, z + kDz[d]);
    for (const int d : kHorizontal) corner(x + kDx[d], conductor(block(x + kDx[d], y, z + kDz[d])) ? y + 1 : y - 1, z + kDz[d]);
}

// RedstoneWireBlock.updateIndirectNeighbourShapes: the dust a step up or down from this piece sees it change too.
void Redstone::showBeyond(int x, int y, int z, Block wire) {
    if (kindOf(wire) != kWire) return;
    for (const int d : kHorizontal) {
        const int sx = x + kDx[d], sz = z + kDz[d];
        if (registry_.get(wire, kFaceName[d]) == "none" || kindOf(block(sx, y, sz)) == kWire) continue;
        for (const int dy : {-1, 1}) {
            if (kindOf(block(sx, y + dy, sz)) == kWire) showOne(sx, y + dy, sz, opp(d));
        }
    }
}

bool Redstone::survives(int x, int y, int z, Block b) const {
    return !support_ || support_->stands(b, x, y, z, [this](int bx, int by, int bz) { return supportState(bx, by, bz, block(bx, by, bz)); });
}

// Level.updateNeighbourForOutputSignal: the comparators beside a block, or beyond one solid block.
void Redstone::tellComparators(int x, int y, int z, int source) {
    for (const int d : kHorizontal) {
        const Block near = block(x + kDx[d], y, z + kDz[d]);
        if (kindOf(near) == kComparator) tell(x + kDx[d], y, z + kDz[d], source);
        else if (conductor(near) && kindOf(block(x + 2 * kDx[d], y, z + 2 * kDz[d])) == kComparator) tell(x + 2 * kDx[d], y, z + 2 * kDz[d], source);
    }
}

void Redstone::blockChanged(int x, int y, int z) {
    if (client_) return;
    const Block b = block(x, y, z);
    const int source = registry_.state(b).block;
    tellBeyond(x, y, z, b);
    tellAround(x, y, z, source);
    tellComparators(x, y, z, source);
    tell(x, y, z, source);
    process();
}

// LevelChunk.setBlockState and Level.setBlock: the old block's farewell, the new one's arrival, the blocks beside it, the comparators, and last
// what the neighbours look like (which observers see and dust joins by).
void Redstone::changed(int x, int y, int z, Block old) {
    if (client_) return void(flags_ = -1);
    ++edits_;
    Block now = block(x, y, z);
    const Kind was = kindOf(old), is = kindOf(now);
    const int source = registry_.state(now).block;
    const bool same = registry_.state(old).block == source;
    int flags = std::exchange(flags_, -1);
    const bool byHand = flags < 0 && !processing_;
    if (flags < 0) {  // (from outside: a part that only changed its power or opened tells nobody but by its shape)
        const bool quiet = same && (is == kComparator || is == kObserver || is == kLamp || is == kDispenser || is == kCrafter || is == kHopper || is == kDoor || is == kIronDoor || is == kTrapdoor ||
                                    is == kIronTrapdoor || is == kGate || is == kSkull || is == kStonePlate || is == kWoodPlate || is == kWeightedPlate);
        flags = quiet ? 0 : kTell;
    }
    if (is == kWire && same && (flags == 0 || solving_) && stateId(now) - stateId(old) == (wirePower(now) - wirePower(old)) * wireStride_) {
        for (const int d : {kW, kE, kN, kS, kD, kU}) {  // (only its power: nothing joins or falls by that, and only an observer sees it)
            if (kindOf(block(x + kDx[d], y + kDy[d], z + kDz[d])) == kObserver) showOne(x + kDx[d], y + kDy[d], z + kDz[d], opp(d));
        }
        if (!solving_) process();
        return;
    }
    const bool moved = (flags & kMoved) != 0, quiet = (flags & kTell) == 0;
    if (solving_) {  // (dust that only got its new power, a whole net at once: updateWires tells the rest)
        for (int d = 0; d < 6; ++d) shape(x + kDx[d], y + kDy[d], z + kDz[d], opp(d));
        return;
    }
    if (!same && !moved && (is == kWire || is == kNoteBlock || is == kRepeater)) {  // (getStateForPlacement: it comes already joined, tuned, locked)
        const Block put = is == kWire ? wireState(x, y, z, now) : is == kNoteBlock ? registry_.with(now, "instrument", noteInstrument(x, y, z)) : registry_.with(now, "locked", locked(x, y, z, now) ? "true" : "false");
        if (put != now) {
            now = put;
            solving_ = true;
            host_.setBlock(x, y, z, now);
            solving_ = false;
        }
    }
    if (!same && (!quiet || moved)) {
        removed(x, y, z, old, moved);
        process();  // (what the old block had to say is done before the new one looks round, unless this is inside another change)
        if (registry_.state(block(x, y, z)).block != source) return;
        now = block(x, y, z);
    }
    if (is != kNone) {
        if (!same) placed(x, y, z, now, moved);
        else if (is == kTorch || is == kWallTorch || is == kRepeater || is == kComparator) tellBeyond(x, y, z, now);
    }
    if (!quiet) {
        if (is != kNone || was != kNone || !same || !support_ || !support_->sameTraits(old, now)) tellAround(x, y, z, source);
        if (support_ && (support_->analogOutput(old) || support_->analogOutput(now))) tellComparators(x, y, z, source);
    }
    if ((flags & kNoShapes) == 0) {
        showBeyond(x, y, z, old);
        showAround(x, y, z);
        showBeyond(x, y, z, now);
    }
    if (same && old != now) {
        switch (is) {  // (what a part tells itself once it is set)
            case kLever: case kStoneButton: case kWoodButton: case kStonePlate: case kWoodPlate: case kWeightedPlate: case kPoweredRail: case kHook: case kRod: case kLectern: case kDetectorRail: case kTrappedChest: case kSculk:
                tellBeyond(x, y, z, now);
                break;
            default: break;
        }
    }
    if ((was == kTripwire || is == kTripwire) && !same) tellHooks(x, y, z, is == kTripwire ? now : registry_.with(old, "powered", "true"));
    process();
    if (same || !byHand) return;
    now = block(x, y, z);  // (setPlacedBy: all have heard of it by now)
    if (kindOf(now) == kRepeater ? repeaterInput(x, y, z, now) > 0 : kindOf(now) == kComparator && comparatorShouldBeOn(x, y, z, now)) schedule(x, y, z, 1);
    else if (isPiston(now)) checkPiston(x, y, z, now);
}

// BlockBehaviour.affectNeighborsAfterRemoval (`moved`: a piston took it along).
void Redstone::removed(int x, int y, int z, Block old, bool moved) {
    if (client_) return;
    const int source = registry_.state(old).block;
    switch (kindOf(old)) {
        case kNone: return;
        case kWire:
            if (moved) return;
            for (const int d : kEvery) tellAround(x + kDx[d], y + kDy[d], z + kDz[d], source);
            powerWire(x, y, z, old);
            tellCorners(x, y, z);
            return;
        case kObserver:
            if (isTrue(old, "powered") && scheduled(x, y, z, old)) tellFront(x, y, z, old);
            return;
        case kLever: case kStoneButton: case kWoodButton: case kStonePlate: case kWoodPlate: case kHook: case kRod:
            if (kindOf(old) == kHook) hookGone(x, y, z, old);
            if (!moved && isTrue(old, "powered")) tellBeyond(x, y, z, old);
            return;
        case kWeightedPlate:
            if (!moved && registry_.get(old, "power") != "0") tellBeyond(x, y, z, old);
            return;
        case kRail:
        case kPoweredRail:
        case kDetectorRail:
            if (moved) return;
            if (registry_.get(old, "shape").starts_with("ascending")) tellAround(x, y + 1, z, source);
            if (kindOf(old) == kRail) return;
            tellAround(x, y, z, source);
            tellAround(x, y - 1, z, source);
            return;
        case kPistonHead: {  // PistonHeadBlock: its base breaks with it
            const int f = faceOf(old);
            const int bx = x - kDx[f], by = y - kDy[f], bz = z - kDz[f];
            const Block base = block(bx, by, bz);
            if (isPiston(base) && isTrue(base, "extended") && faceOf(base) == f && host_.destroyBlock) host_.destroyBlock(bx, by, bz);
            return;
        }
        case kComparator:
            comparatorOut_.erase({x, y, z});
            if (!moved) tellBeyond(x, y, z, old);
            return;
        default:
            if (!moved) tellBeyond(x, y, z, old);
            return;
    }
}

// BlockState.updateShape: the neighbour that lies `from` this block changed.
void Redstone::shape(int x, int y, int z, int from) {
    const Block b = block(x, y, z);
    const auto become = [&](Block next) {
        if (next != b) set(x, y, z, next, 0);
    };
    const auto fall = [&] {
        if (survives(x, y, z, b)) return false;
        flags_ = kTell;
        if (host_.destroyBlock) host_.destroyBlock(x, y, z);
        else host_.setBlock(x, y, z, Block::Air);
        flags_ = -1;
        return true;
    };
    switch (kindOf(b)) {
        case kWire: {
            if (from == kD) {
                (void)fall();
                return;
            }
            if (from == kU) {
                become(wireState(x, y, z, b));
                return;
            }
            static constexpr const char* kValue[3] = {"none", "side", "up"};
            const int side = connectingSide(x, y, z, from, !conductor(block(x, y + 1, z)));
            int joined = 0;
            for (const int d : kHorizontal) joined += registry_.get(b, kFaceName[d]) != "none" ? 1 : 0;
            if ((side != 0) == (registry_.get(b, kFaceName[from]) != "none") && joined != 4) {
                become(registry_.with(b, kFaceName[from], kValue[side]));
                return;
            }
            Block cross = b;
            for (const int d : kHorizontal) cross = registry_.with(cross, kFaceName[d], "side");
            become(wireState(x, y, z, registry_.with(cross, kFaceName[from], kValue[side])));
            return;
        }
        case kRepeater:
            if (from == kD) {
                (void)fall();
                return;
            }
            if (from / 2 != faceOf(b) / 2) become(registry_.with(b, "locked", locked(x, y, z, b) ? "true" : "false"));
            return;
        case kComparator:
            if (from == kD) (void)fall();
            return;
        case kObserver:
            if (faceOf(b) == from && !isTrue(b, "powered")) schedule(x, y, z, 2);
            return;
        case kNoteBlock:  // (what it stands on, or the head on it, is its instrument)
            if (from == kU || from == kD) become(registry_.with(b, "instrument", noteInstrument(x, y, z)));
            return;
        case kTorch:
            if (from == kD) (void)fall();
            return;
        case kWallTorch:
        case kHook:
            if (from == opp(faceOf(b))) (void)fall();
            return;
        case kLever:
        case kStoneButton:
        case kWoodButton:
            if (from == opp(attachedFace(b))) (void)fall();
            return;
        case kStonePlate:
        case kWoodPlate:
        case kWeightedPlate:
            if (from == kD) (void)fall();
            return;
        case kPistonHead: {
            const int f = faceOf(b);
            if (from != opp(f)) return;
            const Block base = block(x - kDx[f], y - kDy[f], z - kDz[f]);
            const bool fits = (isPiston(base) && isTrue(base, "extended") && faceOf(base) == f) || (registry_.type(base).name == "moving_piston" && faceOf(base) == f);
            if (!fits) set(x, y, z, Block::Air, kTell);
            return;
        }
        default: return;
    }
}

// Block.onPlace, and when it was put down rather than pushed here, setPlacedBy and the state it is put down in.
void Redstone::placed(int x, int y, int z, Block b, bool moved) {
    const int source = registry_.state(b).block;
    switch (kindOf(b)) {
        case kWire:
            powerWire(x, y, z, b);
            tellAround(x, y + 1, z, source);
            tellAround(x, y - 1, z, source);
            tellCorners(x, y, z);
            return;
        case kRail:
        case kPoweredRail:
        case kDetectorRail:
            rails::placed([this](int bx, int by, int bz) { return block(bx, by, bz); }, registry_, x, y, z, [this](int bx, int by, int bz, Block r) { host_.setBlock(bx, by, bz, r); },
                          hasNeighborSignal(x, y, z));
            if (kindOf(b) != kRail) tell(x, y, z, source);
            return;
        case kRepeater:
        case kComparator: tellFront(x, y, z, b); return;
        case kObserver:
            if (isTrue(b, "powered") && !scheduled(x, y, z, b)) {
                const Block off = registry_.with(b, "powered", "false");
                set(x, y, z, off, kNoShapes);
                tellFront(x, y, z, off);
            }
            return;
        case kTorch:
        case kWallTorch: tellBeyond(x, y, z, b); return;
        case kPiston:
        case kStickyPiston: checkPiston(x, y, z, b); return;
        case kTarget:
            if (registry_.get(b, "power") != "0" && !scheduled(x, y, z, b)) set(x, y, z, registry_.with(b, "power", "0"), kNoShapes);
            return;
        case kHopper: case kBulb: case kTnt: case kMaster: evaluate(x, y, z, source); return;
        case kLamp: case kDoor: case kIronDoor: case kTrapdoor: case kIronTrapdoor: case kGate: case kSkull:  // (put down where there is power, it comes on or open)
            if (!moved) evaluate(x, y, z, source);
            return;
        case kHook: updateHook(x, y, z, b); return;
        case kDaylight:
            daylights_.insert({x, y, z});
            updateDaylight(x, y, z, b);
            return;
        default: return;  // (a dispenser, a note block, a bell ...: they wait for the next change beside them)
    }
}

// DiodeBlock.isLocked: a powered repeater or comparator pointing into the side of a repeater holds it as it is.
bool Redstone::locked(int x, int y, int z, Block repeater) const {
    const int f = faceOf(repeater);
    for (const int d : kHorizontal) {
        if (d == f || d == opp(f)) continue;
        const int sx = x + kDx[d], sz = z + kDz[d];
        const Block side = block(sx, y, sz);
        if (isDiode(side) && emitted(side, sx, y, sz, d, true) > 0) return true;
    }
    return false;
}

// DefaultRedstoneWireEvaluator.updatePowerStrength: the piece takes the power it should have now, then it and the six blocks round it tell their
// neighbours, in the order a java.util.HashSet of their places goes through them: this is why a contraption can work in one spot and not in the next.
// ponytail: past `wireSteps` pieces set by one chain of updates the rest of the net is worked out at once (updateWires), where the game goes on
// stepping each piece down: the same end, but its parts hear of it nearest first. FALCON_WIRE_STEPS sets the limit.
void Redstone::powerWire(int x, int y, int z, Block wire) {
    const int target = wireTargetStrength(x, y, z), before = wirePower(wire);
    if (target == before) return;
    if (block(x, y, z) == wire) {
        if (++wireSteps_ > wireSteps) {
            updateWires(x, y, z);
            return;
        }
        set(x, y, z, static_cast<Block>(stateId(wire) + (target - before) * wireStride_), 0);
    }
    std::array<Pos, 7> places{Pos{x, y, z}};
    for (std::size_t i = 0; i < 6; ++i) places[i + 1] = {x + kDx[kEvery[i]], y + kDy[kEvery[i]], z + kDz[kEvery[i]]};
    std::stable_sort(places.begin(), places.end(), [](const Pos& a, const Pos& b) { return hashSlot(a) < hashSlot(b); });
    for (const Pos& p : places) tellAround(p[0], p[1], p[2], wireIndex_);
}

// RedStoneWireBlock.updatePowerStrength, for all the dust joined to this at once: the power that comes into each piece from outside is spread
// through the net, strongest first, and each piece is set once to what it ends at. For nets too big to step through (see powerWire).
void Redstone::updateWires(int x, int y, int z) {
    struct Node {
        int x, y, z;
        Block b;
        std::int8_t power, feeds;
        std::array<int, 12> to;
    };
    std::vector<Node> net;
    std::unordered_map<std::uint64_t, int> index;
    const auto key = [](int px, int py, int pz) {
        return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(px) & 0x3FFFFFFu) << 38) | (static_cast<std::uint64_t>(static_cast<std::uint32_t>(pz) & 0x3FFFFFFu) << 12) |
               (static_cast<std::uint32_t>(py) & 0xFFFu);
    };
    const auto node = [&](int px, int py, int pz, Block b) {
        const auto [it, fresh] = index.emplace(key(px, py, pz), static_cast<int>(net.size()));
        if (fresh) net.push_back({px, py, pz, b, 0, 0, {}});
        return it->second;
    };
    node(x, y, z, block(x, y, z));
    for (std::size_t i = 0; i < net.size() && net.size() < 8192; ++i) {  // ponytail: a net of more than 8192 pieces is worked out in parts
        const int px = net[i].x, py = net[i].y, pz = net[i].z;
        const bool roof = conductor(block(px, py + 1, pz)), floor = conductor(block(px, py - 1, pz));
        const auto feed = [&](int to) { net[i].to[static_cast<std::size_t>(net[i].feeds++)] = to; };
        for (const int d : kHorizontal) {
            const int sx = px + kDx[d], sz = pz + kDz[d];
            const Block side = block(sx, py, sz);
            if (kindOf(side) == kWire) feed(node(sx, py, sz, side));
            const bool wall = conductor(side);
            if (!roof) {  // up a step: dust above a wall is joined to this both ways, above anything else it only takes from here
                if (const Block up = block(sx, py + 1, sz); kindOf(up) == kWire) feed(node(sx, py + 1, sz, up));
            }
            if (!wall) {  // down a step: this takes from it, and gives to it when standing on a solid block
                if (const Block down = block(sx, py - 1, sz); kindOf(down) == kWire) {
                    const int to = node(sx, py - 1, sz, down);
                    if (floor) feed(to);
                }
            }
        }
    }
    std::array<std::vector<int>, 16> at;
    wiresGivePower_ = false;
    for (std::size_t i = 0; i < net.size(); ++i) {
        net[i].power = static_cast<std::int8_t>(bestNeighborSignal(net[i].x, net[i].y, net[i].z));
        at[static_cast<std::size_t>(net[i].power)].push_back(static_cast<int>(i));
    }
    wiresGivePower_ = true;
    for (int level = 15; level > 1; --level) {
        for (std::size_t k = 0; k < at[static_cast<std::size_t>(level)].size(); ++k) {
            const Node& from = net[static_cast<std::size_t>(at[static_cast<std::size_t>(level)][k])];
            if (from.power != level) continue;
            for (int f = 0; f < from.feeds; ++f) {
                const int to = from.to[static_cast<std::size_t>(f)];
                if (net[static_cast<std::size_t>(to)].power >= level - 1) continue;
                net[static_cast<std::size_t>(to)].power = static_cast<std::int8_t>(level - 1);
                at[static_cast<std::size_t>(level - 1)].push_back(to);
            }
        }
    }
    {
        const FlagScope solving(solving_);
        for (Node& n : net) {
            const int before = wirePower(n.b);
            if (before == n.power) n.feeds = -1;
            else host_.setBlock(n.x, n.y, n.z, static_cast<Block>(stateId(n.b) + (n.power - before) * wireStride_));
        }
    }
    // Every part within two blocks of a piece that changed (the piece's neighbours, and theirs), once each.
    std::unordered_set<std::uint64_t> told;
    std::vector<Pos> parts;
    for (const Node& n : net) {
        if (n.feeds < 0) continue;
        for (int dx = -2; dx <= 2; ++dx) {
            for (int dy = -2 + std::abs(dx); dy <= 2 - std::abs(dx); ++dy) {
                const int reach = 2 - std::abs(dx) - std::abs(dy);
                for (int dz = -reach; dz <= reach; ++dz) {
                    const int px = n.x + dx, py = n.y + dy, pz = n.z + dz;
                    if (py < kMinY || py >= kMaxY) continue;
                    const Kind k = kindOf(block(px, py, pz));
                    if (k == kNone || k == kWire || !told.insert(key(px, py, pz)).second) continue;
                    parts.push_back({px, py, pz});
                }
            }
        }
    }
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) tell((*it)[0], (*it)[1], (*it)[2], wireIndex_);
}

void Redstone::setOpen(int x, int y, int z, Block b, bool open, bool powered, bool sound) {
    const Kind k = kindOf(b);
    const std::string& name = registry_.type(b).name;
    if (sound && isTrue(b, "open") != open) {
        const char* what = (k == kDoor || k == kIronDoor) ? "door" : (k == kTrapdoor || k == kIronTrapdoor) ? "trapdoor" : "fence_gate";
        snd(openSound(name, what, open), 1.0f, 0.9f + static_cast<float>(rng_() % 1000) / 10000.0f, x, y, z);
    }
    const auto apply = [&](Block from) { return registry_.with(registry_.with(from, "open", open ? "true" : "false"), "powered", powered ? "true" : "false"); };
    host_.setBlock(x, y, z, apply(b));
    if (k == kDoor || k == kIronDoor) {  // a door is two blocks that open together
        const int oy = registry_.get(b, "half") == "lower" ? y + 1 : y - 1;
        const Block other = block(x, oy, z);
        if (registry_.state(other).block == registry_.state(b).block) host_.setBlock(x, oy, z, apply(other));
    }
}

void Redstone::press(int x, int y, int z, Block b, bool on) {  // ButtonBlock.press
    const bool stone = kindOf(b) == kStoneButton;
    host_.setBlock(x, y, z, registry_.with(b, "powered", on ? "true" : "false"));
    snd(openSound(registry_.type(b).name, "button", on, "click_on", "click_off", stone), 1.0f, 1.0f, x, y, z);
    if (on) schedule(x, y, z, stone ? 20 : 30);
}

// ButtonBlock.checkPressed: a wooden button stays in while an arrow is stuck in it.
void Redstone::buttonCheck(int x, int y, int z, Block b) {
    const bool held = kindOf(b) == kWoodButton && touching(buttonBox(x, y, z, b), false, true) > 0;
    if (held != isTrue(b, "powered")) press(x, y, z, b, held);
    else if (held) schedule(x, y, z, 30);
}

Aabb Redstone::buttonBox(int x, int y, int z, Block b) const {
    const int out = std::max(0, attachedFace(b)), axis = out / 2, wide = out < 2 ? 2 : out > 3 ? 0 : (faceOf(b) < 2 ? 2 : 0);
    double lo[3] = {0.375, 0.375, 0.375}, hi[3] = {0.625, 0.625, 0.625};
    const double thick = isTrue(b, "powered") ? 0.0625 : 0.125;
    lo[axis] = out % 2 == 0 ? 0.0 : 1.0 - thick;
    hi[axis] = lo[axis] + thick;
    lo[wide] = 0.3125, hi[wide] = 0.6875;
    return {x + lo[0], y + lo[1], z + lo[2], x + hi[0], y + hi[1], z + hi[2]};
}

void Redstone::gatherTouches() {
    touches_.clear();
    if (host_.forEachEntity) host_.forEachEntity([this](const Aabb& box, bool living, bool arrow) { touches_.push_back({box, living, arrow}); });
}

int Redstone::touching(const Aabb& box, bool livingOnly, bool arrowsOnly) const {
    int n = 0;
    for (const Touch& t : touches_) n += (!livingOnly || t.living) && (!arrowsOnly || t.arrow) && t.box.intersects(box) ? 1 : 0;
    return n;
}

// BasePressurePlateBlock.checkPressed: pressed while something is on it (a stone one: something that lives; a weighted one: by how many).
void Redstone::plateCheck(int x, int y, int z, Block b) {
    const Kind k = kindOf(b);
    const int found = touching({x + 0.0625, static_cast<double>(y), z + 0.0625, x + 0.9375, y + 0.25, z + 0.9375}, k == kStonePlate);
    int signal = found > 0 ? 15 : 0, before = 0;
    if (k == kWeightedPlate) {
        const int most = registry_.type(b).name.starts_with("light") ? 15 : 150;
        signal = (std::min(found, most) * 15 + most - 1) / most;
        before = std::atoi(std::string(registry_.get(b, "power")).c_str());
        if (signal != before) host_.setBlock(x, y, z, registry_.with(b, "power", std::to_string(signal)));
    } else {
        before = isTrue(b, "powered") ? 15 : 0;
        if (signal != before) host_.setBlock(x, y, z, registry_.with(b, "powered", signal > 0 ? "true" : "false"));
    }
    if ((signal > 0) != (before > 0)) {
        const bool on = signal > 0;
        if (k == kWeightedPlate) snd(on ? "block.metal_pressure_plate.click_on" : "block.metal_pressure_plate.click_off", 1.0f, 1.0f, x, y, z);
        else snd(openSound(registry_.type(b).name, "pressure_plate", on, "click_on", "click_off", k == kStonePlate), 1.0f, 1.0f, x, y, z);
    }
    if (signal > 0) schedule(x, y, z, k == kWeightedPlate ? 10 : 20);
}

// BlockState.handleNeighborChanged: something beside it (`source`) changed.
// DiodeBlock.neighborChanged: one with nothing under it goes, and all round it hear of that once more.
bool Redstone::diodeFalls(int x, int y, int z, Block b) {
    if (survives(x, y, z, b)) return false;
    if (host_.destroyBlock) host_.destroyBlock(x, y, z);
    for (const int d : kEvery) tellAround(x + kDx[d], y + kDy[d], z + kDz[d], registry_.state(b).block);
    return true;
}

void Redstone::evaluate(int x, int y, int z, int source) {
    const Block b = block(x, y, z);
    switch (kindOf(b)) {
        case kPiston:
        case kStickyPiston:
            checkPiston(x, y, z, b);
            return;
        case kPistonHead:
            checkPistonHead(x, y, z, b);
            return;
        case kComparator:
            if (!diodeFalls(x, y, z, b)) checkComparator(x, y, z, b);
            return;
        case kHopper: {  // HopperBlock.checkPoweredState: power locks it
            const bool enabled = !hasNeighborSignal(x, y, z);
            if (isTrue(b, "enabled") != enabled) set(x, y, z, registry_.with(b, "enabled", enabled ? "true" : "false"), 0);
            return;
        }
        case kCrafter:
        case kDispenser: {  // DispenserBlock.neighborChanged: power (here or above it) fires it four ticks later, once per rising edge
            const bool power = hasNeighborSignal(x, y, z) || (kindOf(b) == kDispenser && hasNeighborSignal(x, y + 1, z));
            const bool triggered = isTrue(b, "triggered");
            if (power && !triggered) {
                schedule(x, y, z, 4);
                set(x, y, z, registry_.with(b, "triggered", "true"), 0);
            } else if (!power && triggered) {
                set(x, y, z, registry_.with(b, "triggered", "false"), 0);
            }
            return;
        }
        case kNoteBlock:
            checkNoteBlock(x, y, z, b);
            return;
        case kMaster:
            if (host_.masterPower) host_.masterPower(x, y, z, hasNeighborSignal(x, y, z));
            return;
        case kBell: {  // BellBlock.neighborChanged: a rising edge rings it
            const bool power = hasNeighborSignal(x, y, z);
            if (power == isTrue(b, "powered")) return;
            if (power && host_.ringBell) host_.ringBell(x, y, z);
            host_.setBlock(x, y, z, registry_.with(b, "powered", power ? "true" : "false"));
            return;
        }
        case kPoweredRail: {  // PoweredRailBlock.updateState: a signal here, or one along up to 8 powered rails of its kind joined to it
            const bool power = hasNeighborSignal(x, y, z) || railSignal(x, y, z, b, true, 0) || railSignal(x, y, z, b, false, 0);
            if (power != isTrue(b, "powered")) host_.setBlock(x, y, z, registry_.with(b, "powered", power ? "true" : "false"));
            return;
        }
        case kRail: {  // RailBlock.updateState: a signal turns a junction of three
            const auto at = [this](int bx, int by, int bz) { return block(bx, by, bz); };
            const Block from = source >= 0 ? registry_.defaultState(source) : Block::Air;
            if ((support_ ? !support_->signalSource(from) : kindOf(from) == kNone) || rails::railsBeside(at, registry_, x, y, z) != 3) return;
            rails::placed(at, registry_, x, y, z, [this](int bx, int by, int bz, Block r) { host_.setBlock(bx, by, bz, r); }, hasNeighborSignal(x, y, z), false);
            return;
        }
        case kBulb: {  // CopperBulbBlock.checkAndFlip: each rising edge turns it on or off
            const bool power = hasNeighborSignal(x, y, z), before = isTrue(b, "powered");
            if (power == before) return;
            Block next = registry_.with(b, "powered", power ? "true" : "false");
            if (power) {
                const bool lit = !isTrue(b, "lit");
                next = registry_.with(next, "lit", lit ? "true" : "false");
                snd(lit ? "block.copper_bulb.turn_on" : "block.copper_bulb.turn_off", 1.0f, 1.0f, x, y, z);
            }
            host_.setBlock(x, y, z, next);
            return;
        }
        case kSkull:
            if (const bool power = hasNeighborSignal(x, y, z); power != isTrue(b, "powered")) host_.setBlock(x, y, z, registry_.with(b, "powered", power ? "true" : "false"));
            return;
        case kWire: {
            // (one change tells a piece of dust up to a dozen times over: nothing can be new to it until something else has changed)
            auto& seen = settled_[static_cast<std::size_t>((x & 7) | (z & 7) << 3 | (y & 1) << 6)];
            const std::pair<Pos, std::uint32_t> here{Pos{x, y, z}, edits_};
            if (seen == here) return;
            if (!sturdy(block(x, y - 1, z)) && !survives(x, y, z, b)) {
                if (host_.destroyBlock) host_.destroyBlock(x, y, z);
                return;
            }
            powerWire(x, y, z, b);
            if (edits_ == here.second && added_.empty()) seen = here;
            return;
        }
        case kDaylight:  // (one from a world saved before they were remembered)
            if (daylights_.insert({x, y, z}).second) updateDaylight(x, y, z, b);
            return;
        case kTorch:
        case kWallTorch: {
            const bool wall = kindOf(b) == kWallTorch;
            const int f = wall ? opp(faceOf(b)) : kD;  // the way to the block it stands on
            const bool input = f >= 0 && signalAt(x + kDx[f], y + kDy[f], z + kDz[f], f) > 0;
            if (isTrue(b, "lit") == input && !willTick(x, y, z, b)) schedule(x, y, z, 2);
            return;
        }
        case kRepeater: {
            if (diodeFalls(x, y, z, b) || locked(x, y, z, b)) return;
            const bool should = repeaterInput(x, y, z, b) > 0;
            const int delay = std::atoi(std::string(registry_.get(b, "delay")).c_str());
            if (isTrue(b, "powered") != should && !willTick(x, y, z, b)) {
                // DiodeBlock.checkTickOnNeighbor: extremely high when it feeds another diode that does not face back at it, very high when it was
                // on, else high
                const int out = opp(faceOf(b));
                const Block front = out >= 0 ? block(x + kDx[out], y + kDy[out], z + kDz[out]) : Block::Air;
                const int priority = isDiode(front) && faceOf(front) != out ? -3 : isTrue(b, "powered") ? -2 : -1;
                schedule(x, y, z, std::max(1, delay) * 2, priority);
            }
            return;
        }
        case kLamp: {
            const bool lit = isTrue(b, "lit"), should = hasNeighborSignal(x, y, z);
            if (lit && !should) schedule(x, y, z, 4);
            else if (!lit && should) set(x, y, z, registry_.with(b, "lit", "true"), 0);
            return;
        }
        case kDoor:
        case kIronDoor: {
            const bool lower = registry_.get(b, "half") == "lower";
            const bool powered = hasNeighborSignal(x, y, z) || hasNeighborSignal(x, lower ? y + 1 : y - 1, z);
            if (powered != isTrue(b, "powered")) setOpen(x, y, z, b, powered, powered, true);
            return;
        }
        case kTrapdoor:
        case kIronTrapdoor:
        case kGate: {
            const bool powered = hasNeighborSignal(x, y, z);
            if (powered != isTrue(b, "powered")) setOpen(x, y, z, b, powered, powered, true);
            return;
        }
        case kTnt:
            if (hasNeighborSignal(x, y, z)) {
                host_.setBlock(x, y, z, Block::Air);
                if (host_.primeTnt) host_.primeTnt(x, y, z);
            }
            return;
        default: return;
    }
}

void Redstone::pulseLectern(int x, int y, int z) {
    if (client_) return;
    const Block b = block(x, y, z);
    if (kindOf(b) != kLectern) return;
    host_.setBlock(x, y, z, registry_.with(b, "powered", "true"));
    schedule(x, y, z, 2);  // (the power goes off in runScheduled)
}

void Redstone::pulseRod(int x, int y, int z) {
    if (client_) return;
    const Block b = block(x, y, z);
    if (kindOf(b) != kRod) return;
    host_.setBlock(x, y, z, registry_.with(b, "powered", "true"));
    schedule(x, y, z, 8);
}

// PoweredRailBlock.findPoweredRailSignal and isSameRailWithPower: on along the rail one way.
bool Redstone::railSignal(int x, int y, int z, Block rail, bool forward, int depth) const {
    if (depth >= 8) return false;
    const std::string_view shape = registry_.get(rail, "shape");
    const bool ew = shape.ends_with("east") || shape.ends_with("west");
    const int climb = shape.starts_with("ascending_") ? (shape.ends_with("east") ? kE : shape.ends_with("west") ? kW : shape.ends_with("north") ? kN : kS) : -1;
    const int d = ew ? (forward ? kW : kE) : (forward ? kS : kN);
    const int nx = x + kDx[d], nz = z + kDz[d];
    const auto next = [&](int ny) {
        const Block other = block(nx, ny, nz);
        if (registry_.state(other).block != registry_.state(rail).block || !isTrue(other, "powered")) return false;
        const std::string_view theirs = registry_.get(other, "shape");
        if (ew != (theirs.ends_with("east") || theirs.ends_with("west"))) return false;
        return hasNeighborSignal(nx, ny, nz) || railSignal(nx, ny, nz, other, forward, depth + 1);
    };
    return climb == d ? next(y + 1) : next(y) || next(y - 1);
}

void Redstone::runScheduled(int x, int y, int z) {
    const FlagScope handling(handlingTick_);  // (ServerLevel.isHandlingTick)
    const Block b = block(x, y, z);
    if (const int what = ticks_->runningWhat(); what > 0 && what != registry_.state(b).block + 1) return;  // (it was for a block that has gone)
    switch (kindOf(b)) {
        case kLectern:
            if (isTrue(b, "powered")) host_.setBlock(x, y, z, registry_.with(b, "powered", "false"));
            return;
        case kTorch:
        case kWallTorch: {
            const bool wall = kindOf(b) == kWallTorch;
            const int f = wall ? opp(faceOf(b)) : kD;
            const bool input = f >= 0 && signalAt(x + kDx[f], y + kDy[f], z + kDz[f], f) > 0;
            const bool lit = isTrue(b, "lit");
            std::erase_if(torchToggles_, [&](const auto& t) { return time_ - t.second > 60; });
            const auto toggles = [&] { return std::count_if(torchToggles_.begin(), torchToggles_.end(), [&](const auto& t) { return t.first == Pos{x, y, z}; }); };
            if (lit && input) {
                torchToggles_.push_back({{x, y, z}, time_});
                host_.setBlock(x, y, z, registry_.with(b, "lit", "false"));
                if (toggles() >= 8) {  // (put out 8 times in 60 ticks: it burns out for 160)
                    snd("block.redstone_torch.burnout", 0.5f, 2.6f + static_cast<float>(rng_() % 1000) * 0.0008f - 0.4f, x, y, z);
                    schedule(x, y, z, 160);
                }
            } else if (!lit && !input && toggles() < 8) {
                host_.setBlock(x, y, z, registry_.with(b, "lit", "true"));
            }
            return;
        }
        case kRepeater: {
            if (locked(x, y, z, b)) return;
            const bool powered = isTrue(b, "powered"), should = repeaterInput(x, y, z, b) > 0;
            const int delay = std::max(1, std::atoi(std::string(registry_.get(b, "delay")).c_str())) * 2;
            if (powered && !should) {
                set(x, y, z, registry_.with(b, "powered", "false"), 0);
            } else if (!powered) {
                set(x, y, z, registry_.with(b, "powered", "true"), 0);
                if (!should) schedule(x, y, z, delay, -2);
            }
            return;
        }
        case kLamp:
            if (isTrue(b, "lit") && !hasNeighborSignal(x, y, z)) host_.setBlock(x, y, z, registry_.with(b, "lit", "false"));
            return;
        case kComparator:
            refreshComparator(x, y, z, b);
            return;
        case kDispenser:
        case kCrafter:
        case kMaster:
            if (host_.dispense) host_.dispense(x, y, z);
            return;
        case kStoneButton:
        case kWoodButton:
            if (!isTrue(b, "powered")) return;
            gatherTouches();
            buttonCheck(x, y, z, b);
            return;
        case kStonePlate:
        case kWoodPlate:
        case kWeightedPlate:
            gatherTouches();
            plateCheck(x, y, z, b);
            return;
        case kTripwire:
            gatherTouches();
            if (isTrue(b, "powered")) wireCheck(x, y, z);
            return;
        case kHook: updateHook(x, y, z, b); return;
        case kTarget:
            if (registry_.get(b, "power") != "0") host_.setBlock(x, y, z, registry_.with(b, "power", "0"));
            return;
        case kDetectorRail:  // DetectorRailBlock.tick
            if (!isTrue(b, "powered")) return;
            if (host_.cartOn && host_.cartOn(x, y, z)) {
                schedule(x, y, z, 20);
                tellComparators(x, y, z, registry_.state(b).block);  // (what the cart holds may have changed)
                process();
            }
            else host_.setBlock(x, y, z, registry_.with(b, "powered", "false"));
            return;
        case kRod:
            if (isTrue(b, "powered")) host_.setBlock(x, y, z, registry_.with(b, "powered", "false"));
            return;
        case kObserver:
            set(x, y, z, registry_.with(b, "powered", isTrue(b, "powered") ? "false" : "true"), 0);
            if (!isTrue(b, "powered")) schedule(x, y, z, 2);
            tellFront(x, y, z, b);
            process();
            return;
        default: return;
    }
}

void Redstone::tick() {
    ++time_;
    if (client_) return tickMoving();
    const FlagScope handling(handlingTick_);
    if (ticks_ == &ownTicks_) {  // (else the session has run this tick's scheduled ticks already)
        ownTicks_.tick([this](TickQueue::Owner, const Pos& p) { runScheduled(p[0], p[1], p[2]); });
    }
    // Entity.checkInsideBlocks: what stands in a plate, a string or (an arrow) a wooden button that is not pressed yet presses it.
    gatherTouches();
    for (std::size_t i = 0; i < touches_.size(); ++i) {
        const Aabb box = touches_[i].box;
        const auto cell = [](double v) { return static_cast<int>(std::floor(v)); };
        for (int y = cell(box.minY + 1.0e-7); y <= cell(box.maxY - 1.0e-7); ++y) {
            for (int x = cell(box.minX + 1.0e-7); x <= cell(box.maxX - 1.0e-7); ++x) {
                for (int z = cell(box.minZ + 1.0e-7); z <= cell(box.maxZ - 1.0e-7); ++z) {
                    const Block b = block(x, y, z);
                    switch (kindOf(b)) {
                        case kStonePlate:
                        case kWoodPlate:
                            if (!isTrue(b, "powered")) plateCheck(x, y, z, b);
                            break;
                        case kWeightedPlate:
                            if (registry_.get(b, "power") == "0") plateCheck(x, y, z, b);
                            break;
                        case kTripwire:
                            if (!isTrue(b, "powered")) wireCheck(x, y, z);
                            break;
                        case kWoodButton:
                            if (touches_[i].arrow && !isTrue(b, "powered")) buttonCheck(x, y, z, b);
                            break;
                        default: break;
                    }
                }
            }
        }
    }
    tickDaylights();
    process();
    runEvents();
    tickMoving();
    process();
}

void Redstone::tickDaylights() {
    if (time_ % 20 != 0) return;  // (DaylightDetectorBlock.tickEntity: once a second)
    const std::set<Pos> seen = daylights_;
    for (const Pos& p : seen) {
        const Block b = block(p[0], p[1], p[2]);
        if (!level_.isLoaded(p[0], p[2])) continue;
        if (kindOf(b) != kDaylight) daylights_.erase(p);
        else updateDaylight(p[0], p[1], p[2], b);
    }
}

NbtTag Redstone::toNbt() const {
    const auto num = [](int v) { return NbtTag::ofInteger(NbtTag::Type::Int, v); };
    std::vector<NbtTag> outputs, lights;
    for (const auto& [p, v] : comparatorOut_) {
        if (v == 0) continue;
        NbtTag t = NbtTag::compound();
        t.put("x", num(p[0])).put("y", num(p[1])).put("z", num(p[2])).put("OutputSignal", num(v));
        outputs.push_back(std::move(t));
    }
    for (const Pos& p : daylights_) {
        NbtTag t = NbtTag::compound();
        t.put("x", num(p[0])).put("y", num(p[1])).put("z", num(p[2]));
        lights.push_back(std::move(t));
    }
    NbtTag out = NbtTag::compound();
    if (!outputs.empty()) out.put("comparators", NbtTag::ofList(std::move(outputs)));
    if (!lights.empty()) out.put("daylight_detectors", NbtTag::ofList(std::move(lights)));
    return out;
}

void Redstone::fromNbt(const NbtTag& tag) {
    comparatorOut_.clear();
    daylights_.clear();
    torchToggles_.clear();
    const auto at = [](const NbtTag& t) { return Pos{static_cast<int>(t.getInt("x")), static_cast<int>(t.getInt("y")), static_cast<int>(t.getInt("z"))}; };
    if (const NbtTag* list = tag.get("comparators")) {
        for (const NbtTag& t : list->items) comparatorOut_[at(t)] = static_cast<int>(t.getInt("OutputSignal"));
    }
    if (const NbtTag* list = tag.get("daylight_detectors")) {
        for (const NbtTag& t : list->items) daylights_.insert(at(t));
    }
}

bool Redstone::use(int x, int y, int z) {
    if (client_) return false;
    const Block b = block(x, y, z);
    switch (kindOf(b)) {
        case kRepeater: {  // RepeaterBlock.useWithoutItem: 1, 2, 3, 4 and round again
            const int delay = std::atoi(std::string(registry_.get(b, "delay")).c_str());
            host_.setBlock(x, y, z, registry_.with(b, "delay", std::to_string(delay % 4 + 1)));
            return true;
        }
        case kWire: {  // RedStoneWireBlock.useWithoutItem: a cross that joins nothing becomes a dot, a dot a cross
            int sides = 0;
            for (const int d : kHorizontal) sides += registry_.get(b, kFaceName[d]) != "none" ? 1 : 0;
            if (sides != 0 && sides != 4) return false;
            Block next = b;
            for (const int d : kHorizontal) next = registry_.with(next, kFaceName[d], sides == 0 ? "side" : "none");
            next = wireState(x, y, z, next);
            if (next == b) return false;
            host_.setBlock(x, y, z, next);
            for (const int d : kHorizontal) {  // (updatesOnShapeChange: the solid block it now points into, or no more, passes that on)
                const int sx = x + kDx[d], sz = z + kDz[d];
                if ((registry_.get(next, kFaceName[d]) != "none") != (registry_.get(b, kFaceName[d]) != "none") && conductor(block(sx, y, sz))) tellAround(sx, y, sz, wireIndex_, opp(d));
            }
            process();
            return true;
        }
        case kComparator: {  // ComparatorBlock.useWithoutItem: compare <-> subtract
            const bool subtract = registry_.get(b, "mode") != "subtract";
            snd("block.comparator.click", 0.3f, subtract ? 0.55f : 0.5f, x, y, z);
            host_.setBlock(x, y, z, registry_.with(b, "mode", subtract ? "subtract" : "compare"));
            refreshComparator(x, y, z, block(x, y, z));
            return true;
        }
        case kNoteBlock: {  // NoteBlock.useWithoutItem: the next note, and it plays
            const int note = (std::atoi(std::string(registry_.get(b, "note")).c_str()) + 1) % 25;
            const Block next = registry_.with(b, "note", std::to_string(note));
            host_.setBlock(x, y, z, next);
            playNote(x, y, z, next);
            return true;
        }
        case kDaylight: {  // DaylightDetectorBlock.useWithoutItem: inverted or not
            const Block next = registry_.with(b, "inverted", isTrue(b, "inverted") ? "false" : "true");
            host_.setBlock(x, y, z, next);
            updateDaylight(x, y, z, next);
            return true;
        }
        case kLever: {
            const bool on = !isTrue(b, "powered");
            host_.setBlock(x, y, z, registry_.with(b, "powered", on ? "true" : "false"));
            snd("block.lever.click", 0.3f, on ? 0.6f : 0.5f, x, y, z);
            return true;
        }
        case kStoneButton:
        case kWoodButton:
            if (!isTrue(b, "powered")) press(x, y, z, b, true);
            return true;
        case kDoor:
        case kTrapdoor:
        case kGate: setOpen(x, y, z, b, !isTrue(b, "open"), isTrue(b, "powered"), true); return true;
        default: return false;  // (an iron door or trapdoor only answers to power)
    }
}

}  // namespace falcon
