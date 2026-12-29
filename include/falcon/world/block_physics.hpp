#pragma once

#include "falcon/world/block_behaviours.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/tick_queue.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/collision_shapes.hpp"
#include "falcon/world/item_entity.hpp"
#include "falcon/world/item_stack.hpp"

#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace falcon {

// A block that is falling (FallingBlockEntity): sand, gravel, concrete powder, an anvil.
struct FallingBlock {
    Block block = Block::Air;
    double x = 0.0, y = 0.0, z = 0.0;  // the middle of the bottom of the box
    double xo = 0.0, yo = 0.0, zo = 0.0;
    double vx = 0.0, vy = 0.0, vz = 0.0;
    int time = 0;
    double fallDistance = 0.0;
    bool onGround = false;
    bool cancelDrop = false;  // an anvil that broke on landing
    float hurtPerBlock = 0.0f;  // a stalactite's tip: what it does to who is under it, for each block it fell
    int id = 0;
    [[nodiscard]] Aabb box() const { return {x - 0.49, y, z - 0.49, x + 0.49, y + 0.98, z + 0.49}; }
};

// Primed TNT (PrimedTnt): a block that burns for four seconds and explodes.
struct PrimedTnt {
    double x = 0.0, y = 0.0, z = 0.0;
    double xo = 0.0, yo = 0.0, zo = 0.0;
    double vx = 0.0, vy = 0.0, vz = 0.0;
    int fuse = 80;
    bool onGround = false;
    int id = 0;
    [[nodiscard]] Aabb box() const { return {x - 0.49, y, z - 0.49, x + 0.49, y + 0.98, z + 0.49}; }
};

// What the physics needs to know about the player: where they are, and whether they can be hurt (survival and adventure).
struct PhysicsPlayer {
    Aabb box;
    double eyeY = 0.0;
    bool hurtable = false;
};

// FrostedIceBlock.tick: it always cracks when it has fewer than four frosted ice neighbours (the sides it touches), else one time in three.
inline bool frostedIceMelts(int frostedNeighbours) { return frostedNeighbours < 4; }

// The things that happen to blocks by themselves, as the game does them: blocks that fall, fire that burns and spreads (and starts from lava), TNT that burns and
// explodes and sets off the TNT near it. It works on the player's world through the callbacks of Host, so every change tells the neighbours and the renderer.
class BlockPhysics {
public:
    enum class Blast { Block, Mob, Tnt };  // what blew up, for the *_explosion_drop_decay game rules
    struct Host {
        std::function<bool(int, int, int, Block)> setBlock;                                       // change a block (neighbours are told, the mesh is redone)
        std::function<void(const std::string&, float, float, double, double, double)> sound;     // event, volume, pitch, where
        std::function<void(double, double, double, float, bool)> exploded;                       // an explosion to be seen: where, its power, whether it breaks blocks
        // What a block gives when it is destroyed, still standing at x, y, z; `blast`: the radius of the explosion that thins it out, else 0.
        std::function<std::vector<ItemStack>(Block, int x, int y, int z, float blast)> drops;
        std::function<bool(Blast)> dropDecay;                                                     // whether that blast thins out the drops
        std::function<PhysicsPlayer()> player;
        std::function<void(const std::function<void()>&)> eachPlayer;  // splitscreen: runs it for each of the players, who is then "the player" (none: once)
        std::function<void(float)> hurtPlayer;
        std::function<void(const Aabb&, float, const char*)> crush;  // something fell on who is in that box: how hard, and the death message's name for it
        std::function<void(int, int, int)> destroyBlock;             // Level.destroyBlock: the block there breaks, with what it drops
        std::function<bool(Block, int, int, int)> stands;            // whether what holds that block is still there
        std::function<bool()> waterEvaporates;                       // the Nether
        std::function<void(Block, int, int, int)> debris;            // bits of a block fly, though it stays
        std::function<bool(double x, double z, float amount)> shieldBlocks;  // an explosion at (x, z) the player's shield takes (no damage)
        std::function<void(int, int, int, int&, int&)> light;                                      // the sky and block light of a cell (crops and grass need some)
        std::function<void(double, double, double)> pushPlayer;                                   // adds to the player's velocity
        std::function<void()> beginBatch, endBatch;                                               // many block changes at once (an explosion)
        std::function<bool(int, int, int)> growTree;
        // The other entities an explosion reaches (the mobs): centre, power, and how much of a box the blast sees (Explosion.getSeenPercent).
        std::function<void(double, double, double, float, const std::function<float(const Aabb&)>&)> hurtEntities;
        // A mob hatched from a block (tadpoles from frogspawn, baby turtles from turtle eggs), and the time of day (turtle eggs crack at dawn).
        std::function<void(const std::string&, double, double, double, bool baby)> spawnMob;
        std::function<void(int, int, int)> infestedBreak;  // an infested block broke in a blast: its silverfish comes out there (InfestedBlock.spawnAfterBreak)
        std::function<long long()> dayTime;
        std::function<int()> difficulty;                    // 0 peaceful .. 3 hard: fire catches faster the harder it is (none: normal)
        std::function<bool()> inTheEnd;                      // (bedrock burns for ever there: #infiniburn_end)
        std::function<bool(int, int, int)> dampBiome;       // gameplay/increased_fire_burnout there: what burns goes sooner and fire catches half as easily
        std::function<void(int, int, int)> portalTick;  // a random tick of a nether portal's block
        std::function<bool(int, int, int)> rainingAt;                                             // Level.isRainingAt (fire goes out, farmland stays wet)                                              // a sapling at x, y, z grows its tree (TreeGrower); false: it could not
    };

    BlockPhysics(const Level& level, std::shared_ptr<const BlockBehaviours> behaviours, ItemEntities& items, Host host, std::uint32_t seed);

    // One game tick: scheduled block ticks, random ticks near the player, the falling blocks and the TNT.
    void tick();
    // The world's shared scheduled ticks (null: this keeps its own); then the session runs them and calls runScheduled for this one's.
    void setTickQueue(TickQueue* ticks) { queueTicks_ = ticks; }
    void runScheduled(int x, int y, int z);
    // BigDripleafBlock.entityInside for the leaf under a player's feet: standing on its top (feet above 0.6875 of the block) tilts it UNSTABLE.
    void bigDripleafStepOn(int x, int y, int z);
    // BrittleIceBlock.stepOn: someone stands on the block at (x, y, z); brittle ice cracks under them every 24 ticks and gives way at the fourth.
    void stepOnIce(int x, int y, int z);
    // The lower half of a pitcher crop at (x, y, z) a stage on; false when it cannot (grown, too dark, no room).
    bool growPitcher(int x, int y, int z);
    void growthRandomTick(int x, int y, int z, Block b);  // (what a random tick does to a block that grows, spreads or rots)

    // Hooks for the world: a block was placed or changed at (x, y, z).
    void blockPlaced(int x, int y, int z);
    // A neighbour of this block changed: returns what the block turns into (itself if nothing). Schedules a fall for a block that may now fall.
    using Reader = std::function<Block(int, int, int)>;
    [[nodiscard]] Block afterNeighborChange(Block block, int x, int y, int z, const Reader& at);

    // Fire. canPlaceFireAt is BaseFireBlock.canBePlacedAt: the cell is empty and a fire could stand there.
    [[nodiscard]] bool canPlaceFireAt(int x, int y, int z) const;
    [[nodiscard]] Block fireStateAt(int x, int y, int z) const;  // BaseFireBlock.getState
    // TntBlock.prime: the block at (x, y, z) is replaced by primed TNT (the caller has already taken the block away).
    void primeTnt(int x, int y, int z, int fuse = 80);
    // A TNT-sized explosion at a point (power 4 for TNT). `blocks` false: only the entities feel it; `railProof`: rails and the blocks
    // under them are passed through and kept (a lit TNT minecart's blast).
    // `resistanceCap` >= 0: no block but the #wither_immune ones resists more than that (a blue wither skull's: 0.8).
    void explode(double x, double y, double z, float radius, bool blocks = true, bool railProof = false, float resistanceCap = -1.0f, Blast blast = Blast::Block);

    // Another dimension: what was falling, burning or waiting to tick is of the one that was left.
    void reset() {
        falling_.clear();
        tnt_.clear();
        due_.clear();
        queued_.clear();
    }
    [[nodiscard]] const std::vector<FallingBlock>& fallingBlocks() const { return falling_; }
    [[nodiscard]] const std::vector<PrimedTnt>& primedTnt() const { return tnt_; }
    [[nodiscard]] std::vector<FallingBlock>& fallingBlocks() { return falling_; }  // (a geyser throws them up)
    [[nodiscard]] std::vector<PrimedTnt>& primedTnt() { return tnt_; }
    // Whether a falling block or primed TNT has a box overlapping `box` (part of Level.isUnobstructed: frosted ice is not put there).
    [[nodiscard]] bool occupied(const Aabb& box) const {
        for (const auto& f : falling_) if (f.box().intersects(box)) return true;
        for (const auto& t : tnt_) if (t.box().intersects(box)) return true;
        return false;
    }
    [[nodiscard]] bool isGravityBlock(Block b) const { return behaviours_->isFallable(blockRegistry().state(b).block); }
    void spawnFalling(Block block, double x, double y, double z);  // (also for the /summon command)
    void spawnTnt(double x, double y, double z, int fuse = 80);    // primed TNT anywhere (the /summon command)
    // Removes the entities the test selects (the /kill command); how many.
    int killTnt(const std::function<bool(const PrimedTnt&)>& which);
    int killFalling(const std::function<bool(const FallingBlock&)>& which);
    // Game rules that change how it behaves: tnt_explodes (off: TNT cannot be lit), fire_spread_radius_around_player (0: no fire spread; blocks beyond it are not ticked).
    void setTntExplodes(bool on) { tntExplodes_ = on; }
    void setSpreadVines(bool on) { spreadVines_ = on; }
    void setFireSpreadRadius(int blocks) { fireSpreadRadius_ = blocks; }
    [[nodiscard]] bool tntExplodes() const { return tntExplodes_; }
    [[nodiscard]] long long gameTime() const { return time_; }
    // The game rule randomTickSpeed (3): how many blocks of each section get a random tick every game tick.
    void setRandomTickSpeed(int speed) { randomTickSpeed_ = std::max(0, speed); }
    [[nodiscard]] int randomTickSpeed() const { return randomTickSpeed_; }

    void frostedIceGone(int x, int y, int z);  // a piece of frosted ice there has gone: its lone neighbours melt

private:
    void schedule(int x, int y, int z, int delay);
    TickQueue* queueTicks_ = nullptr;
    void tryFall(int x, int y, int z);
    void dropStalactite(int x, int y, int z);
    bool crackIce(int x, int y, int z);  // CrackingIceBlock.slightlyMelt: a stage further; true when that was the last and it is gone
    void crackIceRound(int x, int y, int z, int delay);  // CrackingIceBlock.propagateMelting
    void updateBubbleColumn(int x, int y, int z);
    [[nodiscard]] Block bubbleColumnOver(Block below, Block here) const;  // what a cell of still water turns into over `below`
    void bigDripleafTick(int x, int y, int z);
    void eyeblossomTick(int x, int y, int z, bool random);
    [[nodiscard]] bool coralWet(int x, int y, int z) const;
    void tickFalling(FallingBlock& e);
    void landFalling(FallingBlock& e);
    void tickTnt(PrimedTnt& e);
    void fireTick(int x, int y, int z);
    void checkBurnOut(int x, int y, int z, int chance, int age);
    void lavaRandomTick(int x, int y, int z);
    void chorusFlowerTick(int x, int y, int z, Block b);
    int column_ = -1, water_ = -1, soulSand_ = -1, magma_ = -1;  // (bubble columns)
    int frogspawn_ = -2;  // (its block index: it does not tick at random in the game, see randomTicks)
    int snifferEgg_ = -2;  // (the same for a sniffer egg: SnifferEggBlock.tick is a scheduled tick)
    void moreRandomTicks(int x, int y, int z, Block b, const std::string& name);  // stems, kelp, vines, bamboo, ice, snow, mushrooms, amethyst, copper ...  // grass, leaves, crops, cane, farmland, saplings (random_ticks.cpp)
    void randomTicks();
    // The players: one, or splitscreen's two.
    [[nodiscard]] std::pair<std::array<PhysicsPlayer, 2>, int> players() const;
    [[nodiscard]] bool isFree(Block b) const;
    [[nodiscard]] bool canBurn(Block b) const;
    [[nodiscard]] bool fireCanSurvive(Block fire, int x, int y, int z, const Reader& at) const;
    [[nodiscard]] bool validFireLocation(int x, int y, int z, const Reader& at) const;
    [[nodiscard]] int igniteOddsAround(int x, int y, int z) const;
    [[nodiscard]] Block fireWithAge(int x, int y, int z, int age, const Reader& at) const;
    [[nodiscard]] bool touchesWater(int x, int y, int z, const Reader& at) const;
    [[nodiscard]] float seenPercent(double cx, double cy, double cz, const Aabb& box) const;
    [[nodiscard]] int nextInt(int bound) { return bound <= 1 ? 0 : static_cast<int>(rng_() % static_cast<std::uint32_t>(bound)); }
    [[nodiscard]] float nextFloat() { return static_cast<float>(rng_() >> 8) * (1.0f / 16777216.0f); }
    [[nodiscard]] Block block(int x, int y, int z) const { return level_.block(x, y, z); }

    const Level& level_;
    const BlockRegistry& registry_;
    std::shared_ptr<const BlockBehaviours> behaviours_;
    ItemEntities& items_;
    Host host_;
    std::mt19937 rng_;
    long long time_ = 0;
    std::multimap<long long, std::array<int, 3>> due_;
    std::set<std::array<int, 3>> queued_;
    std::map<std::array<int, 3>, bool> drips_;  // cauldrons a stalactite drips into (true: lava), filled when their tick comes (AbstractCauldronBlock.tick)
    std::vector<FallingBlock> falling_;
    std::vector<PrimedTnt> tnt_;
    int nextId_ = 1;
    int fireBlock_ = -1, soulFireBlock_ = -1;
    int randomTickSpeed_ = 3;
    bool tntExplodes_ = true;
    bool spreadVines_ = true;
    int fireSpreadRadius_ = 128;
};

}  // namespace falcon
