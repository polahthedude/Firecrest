#pragma once

#include "falcon/assets/nbt.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/block_support.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/collision_shapes.hpp"
#include "falcon/world/item_stack.hpp"
#include "falcon/world/tick_queue.hpp"

#include <array>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace falcon {

// Redstone, as the game works it out: what gives power (blocks of redstone, levers, buttons, pressure plates, torches, repeaters, observers), how it travels (dust, solid
// blocks that are powered strongly or weakly) and what takes it (lamps, doors, trapdoors, fence gates, TNT, and the parts that pass it on). It works through the same
// Host as the other physics: every change goes through setBlock, which tells the neighbours, which comes back here.
class Redstone {
public:
    struct Host {
        std::function<bool(int, int, int, Block)> setBlock;
        std::function<void(const std::string&, float, float, double, double, double)> sound;  // event, volume, pitch, where
        std::function<void(int, int, int)> primeTnt;                                           // the TNT block there has been taken away: light it
        // Everything that presses plates and strings: its box, whether it lives (the player, a mob) and whether it is an arrow.
        std::function<void(const std::function<void(const Aabb&, bool living, bool arrow)>&)> forEachEntity;
        std::function<bool(int, int, int)> cartOn;                                             // a minecart is on the detector rail there
        std::function<int(int, int, int)> chestViewers;                                        // how many have the trapped chest there open
        std::function<void(int, int, int)> destroyBlock;                                       // break the block there, dropping what it drops (a piston's push)
        // a honey block slid sideways: what stands on it (its feet in the box) is carried `amount` that way (moveStuckEntities)
        std::function<void(const Aabb&, int, int, int, double)> carryEntities;
        std::function<void(const Aabb&, int, int, int, bool)> pushEntities;  // move whatever is in the box out of it that way (at most half a block); true: a slime block launches it
        std::function<int(int, int, int)> containerSignal;                                     // a container's fill for comparators (0..15), -1: no container there
        std::function<void(int, int, int, int&, float&, float&)> daylight;
        std::function<bool(int, int, int)> jukeboxPlaying;  // JukeboxBlock.getSignal: 15 while its song plays
        std::function<int(int, int, int, int)> frameSignal;                                    // the one item frame in that cell looking out that face (ItemFrame.getAnalogOutput, 0..8), -1: none
        std::function<void(int, int, int)> ringBell;  // BellBlock.attemptToRing from power (toward its facing)
        std::function<void(int, int, int, bool)> masterPower;  // a command or structure block heard a change beside it: whether it has a signal now
        std::function<void(int, int, int)> dispense;                                           // a dropper or dispenser fires                     // the sky light there, the night's darkening, the sun's angle (radians)
    };

    Redstone(const Level& level, Host host, std::uint32_t seed);
    ~Redstone() { forgetMovingColliders(level_); }
    Redstone(const Redstone&) = delete;
    Redstone& operator=(const Redstone&) = delete;

    // On a server the redstone is the server's: only the pistons it says move are slid here (Level.isClientSide).
    void beClient() { client_ = true; }
    void pistonEvent(int x, int y, int z, int type);  // a block event of a piston: 0 extend, 1 and 2 retract
    // One game tick: the delayed parts (torches, repeaters, buttons, lamps ...) and the pressure plates.
    void tick();
    // The block at (x, y, z) was `old` and is now what the level holds: the updates the game sends out for it (Block.onPlace, updateNeighborsAt,
    // updateShape), in the game's order.
    void changed(int x, int y, int z, Block old);
    // Something in the block changed that its state does not show (a container's items, a jukebox's song, a trapped chest's lid): the comparators
    // reading it and its neighbours look again.
    void blockChanged(int x, int y, int z);
    // Only the power of a part went from one to the other: nothing for light, water, or what leans on the block to see.
    [[nodiscard]] bool onlyPower(Block old, Block now) const;
    // What the blocks leaning on a cell see there: a piston drawing its head in still holds what is on its back.
    int wireSteps = 600;  // how many pieces of dust one change may set one by one, as the game does; past that the net is set at once
    [[nodiscard]] Block supportState(int x, int y, int z, Block b) const;
    // The game's per-state answers (which blocks carry power, are sturdy, give signals); without them the plain flags are used (tests).
    void setSupport(std::shared_ptr<const BlockSupport> support) { support_ = std::move(support); }
    // A right click on the block: a lever, button, door, trapdoor or fence gate does its thing. True if it did.
    bool use(int x, int y, int z);
    bool strike(int x, int y, int z);  // NoteBlock.attack: a hit note block plays (false: it is none)
    // LecternBlock.signalPageChange: a page turned, so the lectern there is powered for 2 ticks (the redstone round it hears it).
    void pulseLectern(int x, int y, int z);
    // The block there gets its scheduled tick in that many ticks (a target goes dark, a detector rail looks for its cart again).
    void later(int x, int y, int z, int delay) { schedule(x, y, z, delay); }
    void pulseRod(int x, int y, int z);  // LightningRodBlock.onLightningStrike: 8 ticks of power
    // The strength of the signal a block gives a neighbour (for the debug screen and the tests): the best of its six neighbours.
    [[nodiscard]] int bestNeighborSignal(int x, int y, int z) const;
    [[nodiscard]] int storedOutput(int x, int y, int z) const { return comparatorStored(x, y, z); }  // (what the comparator there gives: for the tests)
    [[nodiscard]] int pending() const { return static_cast<int>(ticks_->size()); }
    // The world's shared scheduled ticks (null: this keeps its own); then the session runs them and calls runScheduled for this one's.
    void setTickQueue(TickQueue* ticks) { ticks_ = ticks != nullptr ? ticks : &ownTicks_; }
    void runScheduled(int x, int y, int z);

    // A block a piston moves (PistonMovingBlockEntity): its cell holds a moving_piston while it slides in, half a block a tick, then it lands.
    struct MovingBlock {
        std::array<int, 3> pos{};
        Block moved = Block::Air;
        int facing = 0;                          // the piston's (E, W, U, D, S, N)
        bool extending = true, source = false;   // source: the piston's own head (retracting: its base)
        float progress = 0.0f, progressO = 0.0f;
        long long ticked = 0;
    };
    [[nodiscard]] const std::vector<MovingBlock>& movingBlocks() const { return moving_; }
    // Every block still sliding lands where it is going.
    void landAll();
    // The blocks sliding, kept with the world (PistonMovingBlockEntity's blockState, facing, progress, extending, source); fromNbt replaces
    // them all (an empty tag: none).
    [[nodiscard]] NbtTag movingToNbt() const;
    void movingFromNbt(const NbtTag& list);
    // What the parts remember outside the world's blocks: each comparator's output, and where the daylight detectors are. fromNbt replaces it.
    [[nodiscard]] NbtTag toNbt() const;
    void fromNbt(const NbtTag& tag);
    // What PistonHeadRenderer draws at the part of the tick: each block state and the corner it is drawn at.
    [[nodiscard]] std::vector<std::pair<Block, std::array<double, 3>>> movingDraws(float partial) const;
    // Where blocks landed since this was last asked: they are drawn on their own until the chunk's mesh has them.
    [[nodiscard]] std::vector<std::array<int, 3>> takeLanded() { return std::exchange(landed_, {}); }

private:
    enum Kind : std::uint8_t {
        kNone, kWire, kTorch, kWallTorch, kLever, kStoneButton, kWoodButton, kStonePlate, kWoodPlate, kWeightedPlate, kLamp, kRedstoneBlock, kRepeater, kObserver, kDoor, kIronDoor, kTrapdoor,
        kIronTrapdoor, kGate, kTnt, kPiston, kStickyPiston, kPistonHead, kComparator, kNoteBlock, kDaylight, kHopper, kDispenser, kCrafter, kHook, kTripwire, kTarget, kPoweredRail, kRail,
        kDetectorRail, kSculk, kBell, kJukebox, kLectern, kBulb, kSkull, kTrappedChest, kRod, kMaster
    };

    [[nodiscard]] Block block(int x, int y, int z) const { return level_.block(x, y, z); }
    [[nodiscard]] Kind kindOf(Block b) const { return kinds_[registry_.state(b).block]; }
    [[nodiscard]] bool isTrue(Block b, const char* property) const { return registry_.get(b, property) == "true"; }
    [[nodiscard]] int faceOf(Block b, const char* property = "facing") const;
    [[nodiscard]] bool conductor(Block b) const;
    [[nodiscard]] int emitted(Block b, int x, int y, int z, int dir, bool direct) const;
    [[nodiscard]] int signalAt(int x, int y, int z, int dir) const;
    [[nodiscard]] int directSignalTo(int x, int y, int z) const;
    [[nodiscard]] bool hasNeighborSignal(int x, int y, int z) const;
    [[nodiscard]] int wireTargetStrength(int x, int y, int z) const;
    [[nodiscard]] int connectingSide(int x, int y, int z, int dir, bool canConnectUp) const;  // 0 none, 1 side, 2 up
    [[nodiscard]] bool connectsTo(Block b, int dir) const;
    [[nodiscard]] Block wireState(int x, int y, int z, Block current) const;
    [[nodiscard]] int repeaterInput(int x, int y, int z, Block b) const;
    [[nodiscard]] bool sturdy(Block b) const;
    [[nodiscard]] int attachedFace(Block b) const;  // the face of the block a lever or button stands on, as a direction from it to the block

    // One of the game's updates (CollectingNeighborUpdater): `next` the direction it is at, or -1 for the one place itself. Two kinds share the
    // queue, in the order they are sent: "something beside you changed" (neighborChanged: power) and "your neighbour that way looks different now"
    // (updateShape: dust joins, a repeater locks, an observer sees; `skip` is the way to that neighbour).
    struct Update {
        int x, y, z;
        std::int16_t source;  // the block that changed (its index)
        std::int8_t next, skip;
        bool shape;           // (what this makes of a block tells nobody but by its own shape: Block.UPDATE_NEIGHBORS is taken off)
    };
    void tell(int x, int y, int z, int source) { added_.push_back({x, y, z, static_cast<std::int16_t>(source), -1, -1, false}); }
    void tellAround(int x, int y, int z, int source, int skip = -1) { added_.push_back({x, y, z, static_cast<std::int16_t>(source), 0, static_cast<std::int8_t>(skip), false}); }
    void showAround(int x, int y, int z) { added_.push_back({x, y, z, -1, 0, -1, true}); }
    void showOne(int x, int y, int z, int from) { added_.push_back({x, y, z, -1, -1, static_cast<std::int8_t>(from), true}); }
    // Level.setBlock's flags, for what goes through Host::setBlock from here.
    enum Flags : int { kTell = 1, kNoShapes = 16, kMoved = 64 };  // (kMoved: a piston takes it along)
    bool set(int x, int y, int z, Block b, int flags);
    void shape(int x, int y, int z, int from);
    void removed(int x, int y, int z, Block old, bool moved);
    void showBeyond(int x, int y, int z, Block wire);
    void tellCorners(int x, int y, int z);
    void tellFront(int x, int y, int z, Block b);
    [[nodiscard]] bool survives(int x, int y, int z, Block b) const;
    [[nodiscard]] bool scheduled(int x, int y, int z, Block b) const { return ticks_->hasScheduled({x, y, z}, TickQueue::kRedstone, registry_.state(b).block + 1); }
    [[nodiscard]] bool willTick(int x, int y, int z, Block b) const { return ticks_->willTick({x, y, z}, TickQueue::kRedstone, registry_.state(b).block + 1); }
    void powerWire(int x, int y, int z, Block wire);
    int flags_ = -1;     // (what the change on its way was made with; -1: by the block's own habit)
    std::uint32_t edits_ = 0;  // counts the changes of blocks and of what comparators give
    std::array<std::pair<std::array<int, 3>, std::uint32_t>, 128> settled_{};  // the dust last found to be right, and at which count
    int wireSteps_ = 0;  // (how many pieces of dust this chain of updates has set)
    void tellBeyond(int x, int y, int z, Block b);
    void tellComparators(int x, int y, int z, int source);
    void updateWires(int x, int y, int z);
    [[nodiscard]] bool locked(int x, int y, int z, Block repeater) const;
    [[nodiscard]] bool isDiode(Block b) const { return kindOf(b) == kRepeater || kindOf(b) == kComparator; }
    [[nodiscard]] int wirePower(Block b) const { return (stateId(b) - wireFirst_) / wireStride_ % 16; }
    void placed(int x, int y, int z, Block b, bool moved);
    [[nodiscard]] bool diodeFalls(int x, int y, int z, Block b);
    [[nodiscard]] bool railSignal(int x, int y, int z, Block rail, bool forward, int depth) const;
    void evaluate(int x, int y, int z, int source);
    // redstone_pistons.cpp
    using Pos = std::array<int, 3>;
    [[nodiscard]] bool isPiston(Block b) const;
    [[nodiscard]] bool pistonPowered(int x, int y, int z, int facing) const;
    [[nodiscard]] bool pushable(Block b, const Pos& p, int moveDir, bool allowDestroy, int pistonFacing) const;
    bool resolvePush(const Pos& piston, int facing, bool extending, std::vector<Pos>& toPush, std::vector<Pos>& toDestroy) const;
    bool moveBlocks(const Pos& piston, int facing, bool extending);
    void checkPiston(int x, int y, int z, Block b);
    void checkPistonHead(int x, int y, int z, Block b);
    void addEvent(const Pos& p, int type);
    void runEvents();
    void startMoving(const Pos& p, Block moved, int facing, bool extending, bool source, bool sticky, int flags);
    void finishMoving(const Pos& p, bool cut);
    void tickMoving();
    void syncMovingColliders();
    std::vector<MovingBlock> moving_;
    std::vector<Pos> landed_;
    bool client_ = false;
    bool handlingTick_ = false;  // (in a scheduled tick: a retracting piston then drops what it has not finished pushing)
    void tickDaylights();
    // redstone_tripwire.cpp
    void updateHook(int x, int y, int z, Block hook, int from = -1, Block wire = Block::Air);
    void wireCheck(int x, int y, int z);
    void tellHooks(int x, int y, int z, Block wire);
    void hookGone(int x, int y, int z, Block hook);
    // redstone_parts.cpp
    [[nodiscard]] int analogOutput(int x, int y, int z, int from) const;  // from: the face the comparator reads it from
    [[nodiscard]] int comparatorInput(int x, int y, int z, Block b) const;
    [[nodiscard]] int comparatorSides(int x, int y, int z, Block b) const;
    [[nodiscard]] int comparatorOutput(int x, int y, int z, Block b) const;
    [[nodiscard]] bool comparatorShouldBeOn(int x, int y, int z, Block b) const;
    [[nodiscard]] int comparatorStored(int x, int y, int z) const;
    void checkComparator(int x, int y, int z, Block b);
    void refreshComparator(int x, int y, int z, Block b);
    void checkNoteBlock(int x, int y, int z, Block b);
    void playNote(int x, int y, int z, Block b);
    [[nodiscard]] std::string noteInstrument(int x, int y, int z) const;
    void updateDaylight(int x, int y, int z, Block b);
    std::map<Pos, int> comparatorOut_;  // the signal each comparator gives (the game keeps it in the block entity)
    std::set<Pos> daylights_;           // daylight detectors seen, looked at every 20 ticks
    std::vector<std::pair<Pos, int>> events_;
    std::size_t eventsDone_ = 0;
    void schedule(int x, int y, int z, int delay, int priority = 0);
    void process();
    void setOpen(int x, int y, int z, Block b, bool open, bool powered, bool sound);
    void press(int x, int y, int z, Block b, bool on);
    void plateCheck(int x, int y, int z, Block b);
    void buttonCheck(int x, int y, int z, Block b);
    [[nodiscard]] Aabb buttonBox(int x, int y, int z, Block b) const;
    struct Touch {
        Aabb box;
        bool living, arrow;
    };
    void gatherTouches();
    [[nodiscard]] int touching(const Aabb& box, bool livingOnly, bool arrowsOnly = false) const;
    std::vector<Touch> touches_;
    void snd(const std::string& event, float volume, float pitch, int x, int y, int z) const {
        if (host_.sound) host_.sound(event, volume, pitch, x + 0.5, y + 0.5, z + 0.5);
    }

    const Level& level_;
    const BlockRegistry& registry_;
    Host host_;
    std::mt19937 rng_;
    std::vector<Kind> kinds_;
    std::shared_ptr<const BlockSupport> support_;
    int wireIndex_ = -1, wireFirst_ = 0, wireStride_ = 1;  // (a wire state's power, read without its properties' names)
    long long time_ = 0;
    mutable bool wiresGivePower_ = true;  // (off while a wire works out its own strength, so that dust does not read dust through the signal it gives)
    bool processing_ = false, solving_ = false;
    TickQueue ownTicks_;
    TickQueue* ticks_ = &ownTicks_;
    std::vector<Update> added_, stack_;
    std::vector<std::pair<Pos, long long>> torchToggles_;  // RedstoneTorchBlock.RECENT_TOGGLES
};

}  // namespace falcon
