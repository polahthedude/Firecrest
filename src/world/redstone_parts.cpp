// More redstone parts: note blocks (NoteBlock), daylight detectors (DaylightDetectorBlock) and comparators (ComparatorBlock), with the analog
// outputs comparators read (containers, cake, composters, cauldrons, end portal frames, respawn anchors, hives).
#include "falcon/world/block_containers.hpp"
#include "falcon/world/redstone.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {
namespace {

constexpr int kDx[6] = {1, -1, 0, 0, 0, 0}, kDy[6] = {0, 0, 1, -1, 0, 0}, kDz[6] = {0, 0, 0, 0, 1, -1};  // E, W, U, D, S, N
int opp(int face) { return face ^ 1; }
// The horizontal faces either side of `facing` (clockwise and counterclockwise).
std::array<int, 2> sides(int facing) {
    constexpr int kE = 0, kW = 1, kS = 4, kN = 5;
    if (facing == kN || facing == kS) return {kE, kW};
    return {kN, kS};
}

}  // namespace

// The analog output a comparator reads from a block (BlockState.getAnalogOutputSignal); -1 for a block that has none.
int Redstone::analogOutput(int x, int y, int z, int from) const {
    const Block b = block(x, y, z);
    const std::string& n = registry_.type(b).name;
    const auto number = [&](const char* p) { return std::atoi(std::string(registry_.get(b, p)).c_str()); };
    if (n == "cake") return (7 - number("bites")) * 2;
    if (n == "composter") return number("level");
    if (n == "lava_cauldron") return 3;
    if (n == "water_cauldron" || n == "powder_snow_cauldron") return number("level");
    if (n == "lava_cauldron") return 3;
    if (n == "cauldron") return 0;
    if (n.ends_with("candle_cake")) return 14;
    if (n.ends_with("copper_bulb")) return isTrue(b, "lit") ? 15 : 0;
    if (n.ends_with("copper_golem_statue")) {
        const std::string_view pose = registry_.get(b, "copper_golem_pose");
        return pose == "star" ? 4 : pose == "running" ? 3 : pose == "sitting" ? 2 : 1;
    }
    if (n == "end_portal_frame") return isTrue(b, "eye") ? 15 : 0;
    if (n == "respawn_anchor") return static_cast<int>(std::floor(number("charges") / 4.0 * 15.0));
    if (n == "beehive" || n == "bee_nest") return number("honey_level");
    if (isShelfBlock(n) && faceOf(b) != from) return 0;  // (ShelfBlock.getAnalogOutputSignal: read only from its back)
    if (host_.containerSignal) return host_.containerSignal(x, y, z);
    return -1;
}

// ComparatorBlock.getInputSignal: the signal into its back, or the analog output of the block behind (through one solid block: the block
// beyond it, or the item frame hung on its far side, whichever gives more).
int Redstone::comparatorInput(int x, int y, int z, Block b) const {
    const int f = faceOf(b);
    if (f < 0) return 0;
    const int px = x + kDx[f], py = y + kDy[f], pz = z + kDz[f];
    int input = signalAt(px, py, pz, f);
    const Block behind = block(px, py, pz);
    if (kindOf(behind) == kWire) input = std::max(input, wirePower(behind));
    if (const int analog = analogOutput(px, py, pz, f); analog >= 0) return analog;
    if (input < 15 && conductor(behind)) {
        const int fx = px + kDx[f], fy = py + kDy[f], fz = pz + kDz[f];
        const int frame = host_.frameSignal ? host_.frameSignal(fx, fy, fz, f) : -1;
        if (const int further = std::max(frame, analogOutput(fx, fy, fz, f)); further >= 0) return further;
    }
    return input;
}

// DiodeBlock.getAlternateSignal through Level.getControlInputSignal: the strongest of the two sides (a block of redstone 15, dust its
// power, a source its direct signal).
int Redstone::comparatorSides(int x, int y, int z, Block b) const {
    int best = 0;
    for (const int d : sides(faceOf(b))) {
        const int sx = x + kDx[d], sy = y + kDy[d], sz = z + kDz[d];
        const Block s = block(sx, sy, sz);
        if (kindOf(s) == kRedstoneBlock) best = std::max(best, 15);
        else if (kindOf(s) == kWire) best = std::max(best, wirePower(s));
        else best = std::max(best, emitted(s, sx, sy, sz, d, true));
    }
    return best;
}

int Redstone::comparatorOutput(int x, int y, int z, Block b) const {  // ComparatorBlock.calculateOutputSignal
    const int input = comparatorInput(x, y, z, b);
    if (input == 0) return 0;
    const int side = comparatorSides(x, y, z, b);
    if (side > input) return 0;
    return registry_.get(b, "mode") == "subtract" ? input - side : input;
}

bool Redstone::comparatorShouldBeOn(int x, int y, int z, Block b) const {  // ComparatorBlock.shouldTurnOn
    const int input = comparatorInput(x, y, z, b);
    if (input == 0) return false;
    const int side = comparatorSides(x, y, z, b);
    return input > side || (input == side && registry_.get(b, "mode") == "compare");
}

int Redstone::comparatorStored(int x, int y, int z) const {
    const auto it = comparatorOut_.find({x, y, z});
    return it == comparatorOut_.end() ? 0 : it->second;
}

// ComparatorBlock.checkTickOnNeighbor: a change of what it would give, or of whether it should be on, waits two ticks (high priority when it
// feeds a diode that does not face back).
void Redstone::checkComparator(int x, int y, int z, Block b) {
    if (willTick(x, y, z, b)) return;
    if (comparatorOutput(x, y, z, b) == comparatorStored(x, y, z) && isTrue(b, "powered") == comparatorShouldBeOn(x, y, z, b)) return;
    const int out = opp(faceOf(b));
    const Block front = block(x + kDx[out], y + kDy[out], z + kDz[out]);
    const bool prioritize = isDiode(front) && faceOf(front) != out;
    schedule(x, y, z, 2, prioritize ? -1 : 0);
}

// ComparatorBlock.refreshOutputState.
void Redstone::refreshComparator(int x, int y, int z, Block b) {
    const int before = comparatorStored(x, y, z);
    const int now = comparatorOutput(x, y, z, b);
    comparatorOut_[{x, y, z}] = now;
    ++edits_;
    if (before == now && registry_.get(b, "mode") != "compare") return;
    const bool on = comparatorShouldBeOn(x, y, z, b);
    if (isTrue(b, "powered") != on) set(x, y, z, registry_.with(b, "powered", on ? "true" : "false"), 0);
    tellFront(x, y, z, b);
    process();
}

// NoteBlock.neighborChanged: a rising edge of power plays its note (pitch 2 ^ ((note - 12) / 12)).
void Redstone::checkNoteBlock(int x, int y, int z, Block b) {
    const bool power = hasNeighborSignal(x, y, z);
    if (power == isTrue(b, "powered")) return;
    if (power) playNote(x, y, z, b);
    host_.setBlock(x, y, z, registry_.with(b, "powered", power ? "true" : "false"));
}

namespace {
bool headInstrument(const std::string& s) {  // NoteBlockInstrument.worksAboveNoteBlock
    return s == "zombie" || s == "skeleton" || s == "creeper" || s == "dragon" || s == "wither_skeleton" || s == "piglin" || s == "custom_head";
}
}  // namespace

// NoteBlock.setInstrument: the head on it, else what it stands on.
std::string Redstone::noteInstrument(int x, int y, int z) const {
    if (!support_) return std::string(registry_.get(block(x, y, z), "instrument"));
    const std::string &above = support_->instrument(block(x, y + 1, z)), &below = support_->instrument(block(x, y - 1, z));
    return headInstrument(above) ? above : headInstrument(below) ? "harp" : below;
}

bool Redstone::strike(int x, int y, int z) {
    const Block b = block(x, y, z);
    if (kindOf(b) != kNoteBlock) return false;
    playNote(x, y, z, b);
    return true;
}

void Redstone::playNote(int x, int y, int z, Block b) {
    const std::string instrument(registry_.get(b, "instrument"));
    const bool head = headInstrument(instrument);
    if (!head && !registry_.isAir(block(x, y + 1, z))) return;  // (NoteBlock: only with air above, but for a head)
    const int note = std::atoi(std::string(registry_.get(b, "note")).c_str());
    const std::string event = instrument.empty() ? "harp" : instrument == "dragon" ? "imitate.ender_dragon" : head ? "imitate." + instrument : instrument;
    snd("block.note_block." + event, 3.0f, head ? 1.0f : static_cast<float>(std::pow(2.0, (note - 12) / 12.0)), x, y, z);
}

// DaylightDetectorBlock.updateSignalStrength: the sky light less the night, scaled by the sun's height (inverted: 15 less it).
void Redstone::updateDaylight(int x, int y, int z, Block b) {
    if (!host_.daylight) return;
    int sky = 0;
    float darken = 0.0f, sunAngle = 0.0f;
    host_.daylight(x, y, z, sky, darken, sunAngle);
    int power = static_cast<int>(std::lround(sky - darken));
    if (isTrue(b, "inverted")) {
        power = 15 - power;
    } else if (power > 0) {
        const float target = sunAngle < 3.1415927f ? 0.0f : 6.2831855f;
        sunAngle += (target - sunAngle) * 0.2f;
        power = static_cast<int>(std::lround(power * std::cos(sunAngle)));
    }
    power = std::clamp(power, 0, 15);
    if (std::atoi(std::string(registry_.get(b, "power")).c_str()) != power) host_.setBlock(x, y, z, registry_.with(b, "power", std::to_string(power)));
}

}  // namespace falcon
