#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <tuple>
#include <vector>

namespace falcon {

// The world's scheduled block ticks (LevelTicks): every part that waits a few ticks (falling blocks, fire, torches, repeaters, buttons, lamps,
// observers ...) puts its tick here, and they run in the game's order: by the tick they are due, then by priority (TickPriority: -3 extremely
// high to 3 extremely low, repeaters use it), then in the order they were scheduled. A place has at most one tick waiting per owner and `what`
// (redstone: the block it is for; the game: per block type). The ticks of this tick are taken out before the first of them runs, as the game does,
// so a place whose own is still to come can be given another.
class TickQueue {
public:
    enum Owner : std::uint8_t { kPhysics, kRedstone };
    using Pos = std::array<int, 3>;

    // False when that place already has a tick waiting for that owner.
    bool schedule(const Pos& pos, Owner owner, int delay, int priority = 0, int what = 0) {
        if (!waiting_.insert({pos, owner, what}).second) return false;
        due_.insert({now_ + (delay < 1 ? 1 : delay), priority, next_++, pos, owner, what});
        return true;
    }
    [[nodiscard]] bool hasScheduled(const Pos& pos, Owner owner, int what = 0) const { return waiting_.count({pos, owner, what}) != 0; }
    // LevelTicks.willTickThisTick: it is due this very tick and has not run yet.
    [[nodiscard]] bool willTick(const Pos& pos, Owner owner, int what = 0) const { return coming_.count({pos, owner, what}) != 0; }
    [[nodiscard]] int runningWhat() const { return running_; }  // (while a tick runs: the `what` it was scheduled with)
    [[nodiscard]] long long now() const { return now_; }
    [[nodiscard]] std::size_t size() const { return waiting_.size(); }

    // One game tick: the clock moves on and every tick that is due runs (a tick scheduled while they run for this same tick runs too; the game
    // caps a tick at 65536 of them). One whose chunk is not `loaded` waits for it and runs in the first tick after it is back, in its old place in the order.
    void tick(const std::function<void(Owner, const Pos&)>& run, const std::function<bool(int x, int z)>& loaded = {}) {
        ++now_;
        for (auto it = parked_.begin(); it != parked_.end();) {
            if (loaded && !loaded(it->first.first * 16, it->first.second * 16)) {
                ++it;
                continue;
            }
            due_.insert(it->second.begin(), it->second.end());
            it = parked_.erase(it);
        }
        int budget = 65536;
        std::vector<Entry> now;
        while (!due_.empty() && std::get<0>(*due_.begin()) <= now_ && budget-- > 0) {
            if (const Pos& p = std::get<3>(*due_.begin()); loaded && !loaded(p[0], p[2])) {
                parked_[{p[0] >> 4, p[2] >> 4}].push_back(*due_.begin());
                due_.erase(due_.begin());
                continue;
            }
            now.push_back(*due_.begin());
            due_.erase(due_.begin());
            const auto& [at, priority, order, pos, owner, what] = now.back();
            waiting_.erase({pos, owner, what});
            coming_.insert({pos, owner, what});
        }
        for (const auto& [at, priority, order, pos, owner, what] : now) {
            coming_.erase({pos, owner, what});
            running_ = what;
            run(owner, pos);
        }
        running_ = 0;
    }
    // Every tick waiting, in order: its place and owner, in how many ticks, and its priority (for saving; schedule() puts it back).
    void forEach(const std::function<void(const Pos&, Owner, int delay, int priority)>& see) const {
        for (const auto& [chunk, entries] : parked_) {
            for (const auto& [at, priority, order, pos, owner, what] : entries) see(pos, owner, 1, priority);
        }
        for (const auto& [at, priority, order, pos, owner, what] : due_) see(pos, owner, static_cast<int>(at - now_), priority);
    }
    void clear() {
        due_.clear();
        parked_.clear();
        waiting_.clear();
    }

private:
    long long now_ = 0, next_ = 0;
    int running_ = 0;
    using Entry = std::tuple<long long, int, long long, Pos, Owner, int>;
    std::set<Entry> due_;
    std::map<std::pair<int, int>, std::vector<Entry>> parked_;  // due, but their chunk is not in (still in waiting_)
    std::set<std::tuple<Pos, Owner, int>> waiting_, coming_;
};

}  // namespace falcon
