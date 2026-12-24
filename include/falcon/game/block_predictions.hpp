#pragma once

#include "falcon/world/block_registry.hpp"

#include <algorithm>
#include <array>
#include <map>

namespace falcon {

// BlockStatePredictionHandler: on a server a block the player puts down or breaks changes here at once, before the server has heard of it. What the
// server says of that place until it has acknowledged the act (block_changed_ack) is about the time before it: it is kept, not shown, or a block just
// put down under a jump would go away and come back. With the acknowledgement the server's word counts again.
class BlockPredictions {
public:
    struct Held {
        int sequence = 0;                  // the act that changed the place last
        Block server{};                    // what the server has there, as far as it has said
        std::array<double, 3> player{};    // where the player was then: put back there if the server's block turns out to be in the way
    };
    // A change is about to be made here by the act numbered `sequence`; `now` is what stands there. An act the server has answered already holds nothing.
    void changing(const std::array<int, 3>& at, int sequence, Block now, const std::array<double, 3>& player) {
        if (sequence <= acknowledged_) return;
        const auto [it, added] = held_.try_emplace(at, Held{sequence, now, player});
        if (!added) it->second.sequence = sequence;
    }
    // The server says what is at a place: true when that is to wait.
    bool serverSays(const std::array<int, 3>& at, Block block) {
        const auto it = held_.find(at);
        if (it == held_.end()) return false;
        it->second.server = block;
        return true;
    }
    // The server has dealt with every act up to `sequence`: `apply(at, held, moveBack)` gets what it has at each place they changed. `moveBack` is false
    // when the server has moved the player since.
    template <class Apply>
    void acknowledge(int sequence, const Apply& apply) {
        acknowledged_ = std::max(acknowledged_, sequence);
        for (auto it = held_.begin(); it != held_.end();) {
            if (it->second.sequence > sequence) {
                ++it;
                continue;
            }
            const auto entry = *it;
            it = held_.erase(it);
            apply(entry.first, entry.second, teleported_ < sequence);
        }
    }
    void teleported(int sequence) { teleported_ = sequence; }  // the server moved the player, after the act of this number
    void clear() { held_.clear(); }
    [[nodiscard]] std::size_t waiting() const { return held_.size(); }

private:
    std::map<std::array<int, 3>, Held> held_;
    int acknowledged_ = 0, teleported_ = -1;
};

}  // namespace falcon
