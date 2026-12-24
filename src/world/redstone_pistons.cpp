// Pistons (PistonBaseBlock, PistonStructureResolver, PistonHeadBlock): power from any side but the front, or from the block above them
// (quasi-connectivity), pushes up to twelve blocks (slime and honey drag their neighbours along), sticky ones pull the block in front back.
// Extending and retracting are block events, run at the end of the tick. What moves is a moving_piston in its new cell for two ticks
// (PistonMovingBlockEntity: half a block a tick, landing on the third tick's end), drawn sliding; the player, mobs and items in the way are
// pushed, and a slime block pushed out launches them along its way; a moving block collides where it has got to, and the slides are saved.
// ponytail: a honey block slid sideways carries what stands on it.
#include "falcon/world/redstone.hpp"

#include <algorithm>

namespace falcon {
namespace {

constexpr int kDx[6] = {1, -1, 0, 0, 0, 0}, kDy[6] = {0, 0, 1, -1, 0, 0}, kDz[6] = {0, 0, 0, 0, 1, -1};  // E, W, U, D, S, N (redstone.cpp's order)
constexpr const char* kFaceName[6] = {"east", "west", "up", "down", "south", "north"};
constexpr int kUp = 2, kDown = 3;
int opp(int face) { return face ^ 1; }
using Pos = std::array<int, 3>;
unsigned hashSlot(const Pos& p) {  // (the bucket of a 16-wide java.util.HashMap the place falls in)
    const auto u = [](int v) { return static_cast<std::uint32_t>(v); };
    const std::uint32_t h = (u(p[1]) + u(p[2]) * 31u) * 31u + u(p[0]);
    return (h ^ (h >> 16)) & 15u;
}
Pos step(const Pos& p, int d, int n = 1) { return {p[0] + kDx[d] * n, p[1] + kDy[d] * n, p[2] + kDz[d] * n}; }

// The corner a moving block is at (PistonMovingBlockEntity.getXOff ...: from the cell it left to its own).
std::array<double, 3> movedCorner(const Redstone::MovingBlock& m, float progress) {
    const double t = m.extending ? progress - 1.0 : 1.0 - progress;
    return {m.pos[0] + kDx[m.facing] * t, m.pos[1] + kDy[m.facing] * t, m.pos[2] + kDz[m.facing] * t};
}

}  // namespace

bool Redstone::isPiston(Block b) const { return kindOf(b) == kPiston || kindOf(b) == kStickyPiston; }

// PistonBaseBlock.getNeighborSignal: a signal into any side but the front, or into the block above from any side but below.
bool Redstone::pistonPowered(int x, int y, int z, int facing) const {
    for (int d = 0; d < 6; ++d) {
        if (d != facing && signalAt(x + kDx[d], y + kDy[d], z + kDz[d], d) > 0) return true;
    }
    for (int d = 0; d < 6; ++d) {
        if (d != kDown && signalAt(x + kDx[d], y + 1 + kDy[d], z + kDz[d], d) > 0) return true;
    }
    return false;
}

// PistonBaseBlock.isPushable.
bool Redstone::pushable(Block b, const Pos& p, int moveDir, bool allowDestroy, int pistonFacing) const {
    if (p[1] < kMinY || p[1] >= kMaxY) return false;
    if (registry_.isAir(b)) return true;
    const std::string& name = registry_.type(b).name;
    if (name == "obsidian" || name == "crying_obsidian" || name == "respawn_anchor" || name == "reinforced_deepslate") return false;
    if ((moveDir == kDown && p[1] == kMinY) || (moveDir == kUp && p[1] == kMaxY - 1)) return false;
    const StateInfo& st = registry_.state(b);
    if (!isPiston(b)) {
        if (st.hardness() < 0.0f) return false;
        switch (st.push) {  // PushReaction: 0 normal, 1 destroy, 2 block, 3 ignore, 4 push only
            case 2: return false;
            case 1: return allowDestroy;
            case 4: return moveDir == pistonFacing;
            default: break;
        }
    } else if (isTrue(b, "extended")) {
        return false;
    }
    return !st.has(kStateBlockEntity);
}

namespace {

bool sticky(const BlockRegistry& r, Block b) {
    const std::string& n = r.type(b).name;
    return n == "slime_block" || n == "honey_block";
}
bool stickTogether(const BlockRegistry& r, Block a, Block b) {
    const std::string &na = r.type(a).name, &nb = r.type(b).name;
    if ((na == "honey_block" && nb == "slime_block") || (na == "slime_block" && nb == "honey_block")) return false;
    return sticky(r, a) || sticky(r, b);
}

}  // namespace

// PistonStructureResolver.resolve: what moves (in the order the game lists it) and what is broken. False when the push cannot happen.
bool Redstone::resolvePush(const Pos& piston, int facing, bool extending, std::vector<Pos>& toPush, std::vector<Pos>& toDestroy) const {
    toPush.clear();
    toDestroy.clear();
    const int pushDir = extending ? facing : opp(facing);
    const Pos start = extending ? step(piston, facing) : step(piston, facing, 2);
    const auto at = [&](const Pos& p) { return block(p[0], p[1], p[2]); };
    const auto contains = [&](const Pos& p) { return std::find(toPush.begin(), toPush.end(), p) != toPush.end(); };
    std::function<bool(const Pos&)> branches;
    // addBlockLine
    const std::function<bool(const Pos&, int)> line = [&](const Pos& origin, int dir) -> bool {
        Block s = at(origin);
        if (registry_.isAir(s)) return true;
        if (!pushable(s, origin, pushDir, false, dir)) return true;
        if (origin == piston || contains(origin)) return true;
        int i = 1;
        if (i + static_cast<int>(toPush.size()) > 12) return false;
        while (sticky(registry_, s)) {
            const Pos p = step(origin, opp(pushDir), i);
            const Block t = s;
            s = at(p);
            if (registry_.isAir(s) || !stickTogether(registry_, t, s) || !pushable(s, p, pushDir, false, opp(pushDir)) || p == piston) break;
            if (++i + static_cast<int>(toPush.size()) > 12) return false;
        }
        int j = 0;
        for (int k = i - 1; k >= 0; --k) {
            toPush.push_back(step(origin, opp(pushDir), k));
            ++j;
        }
        for (int l = 1;; ++l) {
            const Pos p = step(origin, pushDir, l);
            const auto found = std::find(toPush.begin(), toPush.end(), p);
            if (found != toPush.end()) {
                // reorderListAtCollision(j, m)
                const int m = static_cast<int>(found - toPush.begin());
                std::vector<Pos> a(toPush.begin(), toPush.begin() + m), b(toPush.end() - j, toPush.end()), c(toPush.begin() + m, toPush.end() - j);
                toPush.clear();
                toPush.insert(toPush.end(), a.begin(), a.end());
                toPush.insert(toPush.end(), b.begin(), b.end());
                toPush.insert(toPush.end(), c.begin(), c.end());
                for (int n = 0; n <= m + j && n < static_cast<int>(toPush.size()); ++n) {
                    if (sticky(registry_, at(toPush[static_cast<std::size_t>(n)])) && !branches(toPush[static_cast<std::size_t>(n)])) return false;
                }
                return true;
            }
            s = at(p);
            if (registry_.isAir(s)) return true;
            if (!pushable(s, p, pushDir, true, pushDir) || p == piston) return false;
            if (registry_.state(s).push == 1) {
                toDestroy.push_back(p);
                return true;
            }
            if (toPush.size() >= 12) return false;
            toPush.push_back(p);
            ++j;
        }
    };
    // addBranchingBlocks: the blocks stuck to a slime or honey block from the sides move along
    branches = [&](const Pos& p) -> bool {
        const Block here = at(p);
        for (int d = 0; d < 6; ++d) {
            if (d / 2 == pushDir / 2) continue;  // (not along the push)
            const Pos q = step(p, d);
            if (stickTogether(registry_, at(q), here) && !line(q, d)) return false;
        }
        return true;
    };
    const Block s = at(start);
    if (!pushable(s, start, pushDir, false, facing)) {
        if (extending && registry_.state(s).push == 1) {
            toDestroy.push_back(start);
            return true;
        }
        return false;
    }
    if (!line(start, pushDir)) return false;
    for (std::size_t i = 0; i < toPush.size(); ++i) {
        if (sticky(registry_, at(toPush[i])) && !branches(toPush[i])) return false;
    }
    return true;
}

// PistonBaseBlock.moveBlocks: each block that moves becomes a moving_piston in the cell it goes to; who hears of it, and when, is the game's order.
bool Redstone::moveBlocks(const Pos& piston, int facing, bool extending) {
    const Pos headPos = step(piston, facing);
    const bool sticky = kindOf(block(piston[0], piston[1], piston[2])) == kStickyPiston || !extending;  // (only a sticky one pulls)
    if (!extending && kindOf(block(headPos[0], headPos[1], headPos[2])) == kPistonHead) set(headPos[0], headPos[1], headPos[2], Block::Air, kNoShapes);
    std::vector<Pos> toPush, toDestroy;
    if (!resolvePush(piston, facing, extending, toPush, toDestroy)) return false;
    const int d = extending ? facing : opp(facing);
    const auto at = [this](const Pos& p) { return block(p[0], p[1], p[2]); };
    std::vector<Block> states, broken;
    for (const Pos& p : toPush) states.push_back(at(p));
    for (std::size_t k = toDestroy.size(); k-- > 0;) {
        const Pos& p = toDestroy[k];
        broken.push_back(at(p));
        flags_ = kNoShapes;
        if (host_.destroyBlock && !client_) host_.destroyBlock(p[0], p[1], p[2]);
        else host_.setBlock(p[0], p[1], p[2], Block::Air);
        flags_ = -1;
    }
    std::vector<std::pair<Pos, Block>> leaving;  // (a java.util.HashMap: gone through by its buckets)
    for (std::size_t k = 0; k < toPush.size(); ++k) leaving.push_back({toPush[k], states[k]});
    std::stable_sort(leaving.begin(), leaving.end(), [](const auto& a, const auto& b) { return hashSlot(a.first) < hashSlot(b.first); });
    for (std::size_t k = toPush.size(); k-- > 0;) {
        const Pos to = step(toPush[k], d);
        std::erase_if(leaving, [&](const auto& e) { return e.first == to; });
        startMoving(to, states[k], facing, extending, false, false, kMoved);
    }
    if (extending) {
        if (const auto head = registry_.find("piston_head")) {
            Block h = registry_.with(*head, "facing", kFaceName[facing]);
            h = registry_.with(h, "type", sticky ? "sticky" : "normal");
            std::erase_if(leaving, [&](const auto& e) { return e.first == headPos; });
            startMoving(headPos, h, facing, true, true, sticky, kMoved);
        }
    }
    for (const auto& [p, was] : leaving) set(p[0], p[1], p[2], Block::Air, kMoved | kNoShapes);
    for (const auto& [p, was] : leaving) {
        showBeyond(p[0], p[1], p[2], was);
        showAround(p[0], p[1], p[2]);
        process();
    }
    for (std::size_t k = 0; k < broken.size(); ++k) {
        const Pos& p = toDestroy[toDestroy.size() - 1 - k];
        removed(p[0], p[1], p[2], broken[k], false);
        showBeyond(p[0], p[1], p[2], broken[k]);
        tellAround(p[0], p[1], p[2], registry_.state(broken[k]).block);
        process();
    }
    for (std::size_t k = toPush.size(); k-- > 0;) {
        tellAround(toPush[k][0], toPush[k][1], toPush[k][2], registry_.state(states[k]).block);
        process();
    }
    if (extending) {
        if (const auto head = registry_.find("piston_head")) tellAround(headPos[0], headPos[1], headPos[2], registry_.state(*head).block);
        process();
    }
    return true;
}

// PistonBaseBlock.checkIfExtend: a piston whose power changed asks for a block event (if a push would work).
void Redstone::checkPiston(int x, int y, int z, Block b) {
    const int facing = faceOf(b);
    if (facing < 0) return;
    const bool power = pistonPowered(x, y, z, facing);
    const bool extended = isTrue(b, "extended");
    std::vector<Pos> push, destroy;
    if (power && !extended) {
        if (resolvePush({x, y, z}, facing, true, push, destroy)) addEvent({x, y, z}, 0);
    } else if (!power && extended) {
        // Type 2: the block in front is still being pushed out (a short pulse): the retraction drops it instead of pulling it.
        const Pos ahead = step({x, y, z}, facing, 2);
        const auto m = std::find_if(moving_.begin(), moving_.end(), [&](const MovingBlock& e) { return e.pos == ahead; });
        const bool drop = m != moving_.end() && m->facing == facing && m->extending && (m->progress < 0.5f || m->ticked == time_ || handlingTick_);
        addEvent({x, y, z}, drop ? 2 : 1);
    }
}

void Redstone::pistonEvent(int x, int y, int z, int type) {
    addEvent({x, y, z}, type);
    runEvents();
}

void Redstone::addEvent(const Pos& p, int type) {
    for (std::size_t i = eventsDone_; i < events_.size(); ++i) {
        if (events_[i].first == p && events_[i].second == type) return;  // (one of a kind waits per place)
    }
    events_.push_back({p, type});
}

// PistonBaseBlock.triggerEvent, run at the end of the tick (ServerLevel.runBlockEvents).
void Redstone::runEvents() {
    for (std::size_t i = 0; i < events_.size() && i < 4096; ++i) {
        const auto [p, type] = events_[i];
        eventsDone_ = i + 1;
        const Block b = block(p[0], p[1], p[2]);
        if (!isPiston(b)) continue;
        const int facing = faceOf(b);
        const bool power = client_ ? type == 0 : pistonPowered(p[0], p[1], p[2], facing);
        if (power && type != 0) {
            set(p[0], p[1], p[2], registry_.with(b, "extended", "true"), 0);
            continue;
        }
        if (!power && type == 0) continue;
        if (type == 0) {
            if (!moveBlocks(p, facing, true)) continue;
            set(p[0], p[1], p[2], registry_.with(b, "extended", "true"), kTell | kMoved);
            snd("block.piston.extend", 0.5f, static_cast<float>(rng_() % 1000) / 1000.0f * 0.25f + 0.6f, p[0], p[1], p[2]);
        } else {
            const Pos head = step(p, facing);
            finishMoving(head, true);  // (a head still sliding out goes)
            startMoving(p, registry_.with(b, "extended", "false"), facing, false, true, kindOf(b) == kStickyPiston, kNoShapes);  // the base draws its head back in
            tellAround(p[0], p[1], p[2], registry_.state(block(p[0], p[1], p[2])).block);
            process();
            showAround(p[0], p[1], p[2]);
            process();
            const Pos front = step(p, facing, 2);
            const auto pushing = std::find_if(moving_.begin(), moving_.end(), [&](const MovingBlock& m) { return m.pos == front; });
            const bool dropped = kindOf(b) == kStickyPiston && pushing != moving_.end() && pushing->facing == facing && pushing->extending;
            if (dropped) finishMoving(front, true);  // (what it was still pushing lands where it was going)
            const Block fb = block(front[0], front[1], front[2]);
            const bool pull = !dropped && type == 1 && kindOf(b) == kStickyPiston && !registry_.isAir(fb) && pushable(fb, front, opp(facing), false, facing) &&
                              (registry_.state(fb).push == 0 || isPiston(fb));
            if (pull) {
                (void)moveBlocks(p, facing, false);
            } else if (!dropped) {
                set(head[0], head[1], head[2], Block::Air, kTell);
            }
            snd("block.piston.contract", 0.5f, static_cast<float>(rng_() % 1000) / 1000.0f * 0.15f + 0.6f, p[0], p[1], p[2]);
        }
    }
    events_.clear();
    eventsDone_ = 0;
}

// PistonHeadBlock.neighborChanged: the base behind it hears what the head does.
void Redstone::checkPistonHead(int x, int y, int z, Block b) {
    const int facing = faceOf(b);
    if (facing < 0) return;
    const Block base = block(x - kDx[facing], y - kDy[facing], z - kDz[facing]);
    if (isPiston(base) && isTrue(base, "extended") && faceOf(base) == facing) tell(x - kDx[facing], y - kDy[facing], z - kDz[facing], registry_.state(b).block);
}

// MovingPistonBlock.newMovingBlockEntity: the cell holds a moving_piston (drawn as nothing in the chunk) until the block lands.
void Redstone::startMoving(const Pos& p, Block moved, int facing, bool extending, bool source, bool sticky, int flags) {
    std::erase_if(moving_, [&](const MovingBlock& m) { return m.pos == p; });
    moving_.push_back({p, moved, facing, extending, source, 0.0f, 0.0f, time_});
    set(p[0], p[1], p[2], registry_.with(registry_.with(*registry_.find("moving_piston"), "facing", kFaceName[facing]), "type", sticky ? "sticky" : "normal"), flags);
    syncMovingColliders();
}

// What collision sees of the moving blocks: each one's shape where it is this tick (PistonMovingBlockEntity.getCollisionShape).
void Redstone::syncMovingColliders() {
    std::vector<MovingCollider>& out = movingColliders(level_);
    out.clear();
    for (const MovingBlock& m : moving_) {
        if (registry_.isAir(m.moved)) continue;
        const std::array<double, 3> c = movedCorner(m, m.progress);
        out.push_back({m.pos, m.moved, {c[0] - m.pos[0], c[1] - m.pos[1], c[2] - m.pos[2]}});
    }
}

NbtTag Redstone::movingToNbt() const {
    std::vector<NbtTag> list;
    for (const MovingBlock& m : moving_) {
        NbtTag t = NbtTag::compound();
        t.put("x", NbtTag::ofInteger(NbtTag::Type::Int, m.pos[0])).put("y", NbtTag::ofInteger(NbtTag::Type::Int, m.pos[1])).put("z", NbtTag::ofInteger(NbtTag::Type::Int, m.pos[2]));
        t.put("blockState", NbtTag::ofString(registry_.describe(m.moved))).put("facing", NbtTag::ofInteger(NbtTag::Type::Int, m.facing));
        t.put("progress", NbtTag::ofInteger(NbtTag::Type::Int, static_cast<int>(m.progress * 2.0f)));  // (halves: it only goes 0, 0.5, 1)
        t.put("extending", NbtTag::ofBool(m.extending)).put("source", NbtTag::ofBool(m.source));
        list.push_back(std::move(t));
    }
    return NbtTag::ofList(std::move(list));
}

void Redstone::movingFromNbt(const NbtTag& list) {
    moving_.clear();
    for (const NbtTag& t : list.items) {
        const auto moved = registry_.parse(t.getString("blockState"));
        if (!moved) continue;
        const float progress = static_cast<float>(t.getInt("progress")) * 0.5f;
        moving_.push_back({{static_cast<int>(t.getInt("x")), static_cast<int>(t.getInt("y")), static_cast<int>(t.getInt("z"))}, *moved,
                           std::clamp(static_cast<int>(t.getInt("facing")), 0, 5), t.getBool("extending"), t.getBool("source"), progress, progress, time_});
    }
    syncMovingColliders();
}

// PistonMovingBlockEntity.finalTick (cut: a move broken off, which takes a piston's own head away) and the end of tick().
void Redstone::landAll() {
    std::vector<Pos> all;
    for (const MovingBlock& m : moving_) all.push_back(m.pos);
    for (const Pos& p : all) finishMoving(p, false);
}

void Redstone::finishMoving(const Pos& p, bool cut) {
    const auto it = std::find_if(moving_.begin(), moving_.end(), [&](const MovingBlock& m) { return m.pos == p; });
    if (it == moving_.end() || (cut && it->progressO >= 1.0f)) return;  // (one that is done lands on its own)
    const MovingBlock m = *it;
    moving_.erase(it);
    syncMovingColliders();
    if (registry_.type(block(p[0], p[1], p[2])).name != "moving_piston") return;
    if (cut && m.source) {
        set(p[0], p[1], p[2], Block::Air, kTell);
        return;
    }
    const int d = m.extending ? m.facing : opp(m.facing);
    if (host_.pushEntities) host_.pushEntities(Aabb{double(p[0]), double(p[1]), double(p[2]), p[0] + 1.0, p[1] + 1.0, p[2] + 1.0}, kDx[d], kDy[d], kDz[d], false);
    // Block.updateFromNeighbourShapes: a note block takes its new place's instrument, an observer sees what it has come to
    Block lands = m.moved;
    if (kindOf(lands) == kNoteBlock) lands = registry_.with(lands, "instrument", noteInstrument(p[0], p[1], p[2]));
    if (!client_ && kindOf(lands) == kObserver && !isTrue(lands, "powered")) (void)ticks_->schedule(p, TickQueue::kRedstone, 2, 0, registry_.state(lands).block + 1);
    if (kindOf(lands) == kPistonHead) {  // (its base went while it slid out: it breaks where it lands)
        const Pos behind = step(p, opp(m.facing));
        const Block base = block(behind[0], behind[1], behind[2]);
        if (!isPiston(base) || !isTrue(base, "extended") || faceOf(base) != m.facing) {
            set(p[0], p[1], p[2], Block::Air, kTell);
            return;
        }
    }
    set(p[0], p[1], p[2], lands, kTell | (cut ? 0 : kMoved));
    tell(p[0], p[1], p[2], registry_.state(lands).block);
    process();
    if (landed_.size() < 256) landed_.push_back(p);  // (nobody draws: not kept for ever)
}

// PistonMovingBlockEntity.tick, after the block events: half a block a tick, pushing what is in the way (moveCollidedEntities); a block
// that got there the tick before lands.
void Redstone::tickMoving() {
    std::vector<Pos> all;
    for (const MovingBlock& m : moving_) all.push_back(m.pos);
    for (const Pos& p : all) {  // (one after the other, in the order they set off: one that lands can change what the next one finds)
        const auto it = std::find_if(moving_.begin(), moving_.end(), [&](const MovingBlock& e) { return e.pos == p; });
        if (it == moving_.end()) continue;
        MovingBlock& m = *it;
        m.ticked = time_;
        m.progressO = m.progress;
        if (m.progressO >= 1.0f) {
            finishMoving(p, false);
            continue;
        }
        const int d = m.extending ? m.facing : opp(m.facing), axis = d / 2;
        const std::array<double, 3> c = movedCorner(m, m.progress);
        std::array<double, 3> lo = c, hi = {c[0] + 1.0, c[1] + 1.0, c[2] + 1.0};
        if (d % 2 == 0) {  // (PistonMath.getMovementArea: the half block in front of it)
            lo[axis] = hi[axis];
            hi[axis] += 0.5;
        } else {
            hi[axis] = lo[axis];
            lo[axis] -= 0.5;
        }
        const bool slime = m.extending && registry_.type(m.moved).name == "slime_block";  // (moveCollidedEntities: a slime block sets the speed along its way to 1)
        if (host_.pushEntities) host_.pushEntities(Aabb{lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]}, kDx[d], kDy[d], kDz[d], slime);
        if (host_.carryEntities && axis != 1 && registry_.type(m.moved).name == "honey_block") {  // (moveStuckEntities: what stands on top goes with it)
            host_.carryEntities(Aabb{c[0], c[1] + 1.0, c[2], c[0] + 1.0, c[1] + 1.5, c[2] + 1.0}, kDx[d], kDy[d], kDz[d], std::min(1.0f, m.progress + 0.5f) - m.progress);
        }
        m.progress = std::min(1.0f, m.progress + 0.5f);
    }
    syncMovingColliders();
}

// PistonHeadRenderer: a head is short while inside its base; a retracting base draws its extended self in place and its head sliding in.
std::vector<std::pair<Block, std::array<double, 3>>> Redstone::movingDraws(float partial) const {
    std::vector<std::pair<Block, std::array<double, 3>>> out;
    const auto headState = registry_.find("piston_head");
    for (const MovingBlock& m : moving_) {
        if (registry_.isAir(m.moved)) continue;
        const float progress = m.progressO + (m.progress - m.progressO) * partial;
        const std::array<double, 3> at = movedCorner(m, progress);
        if (registry_.type(m.moved).name == "piston_head") {
            out.push_back({registry_.with(m.moved, "short", progress <= 0.5f ? "true" : "false"), at});
        } else if (m.source && !m.extending && headState) {
            Block head = registry_.with(*headState, "facing", kFaceName[m.facing]);
            head = registry_.with(head, "type", kindOf(m.moved) == kStickyPiston ? "sticky" : "normal");
            out.push_back({registry_.with(head, "short", progress >= 0.5f ? "true" : "false"), at});
            out.push_back({registry_.with(m.moved, "extended", "true"), {double(m.pos[0]), double(m.pos[1]), double(m.pos[2])}});
        } else {
            out.push_back({m.moved, at});
        }
    }
    return out;
}

}  // namespace falcon
