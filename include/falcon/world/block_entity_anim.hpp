#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

// What block entities move between ticks, and how their renderers turn that into a pose: chest and shulker box lids, the bell's swing,
// the decorated pot's wobble. No graphics here (game/game_session_block_anims.cpp draws them).

namespace falcon {

// ChestLidController (chests, trapped and ender chests) and ShulkerBoxBlockEntity.updateAnimation: a tenth of the way a tick toward open
// while someone has it open, then back.
struct LidAnim {
    float value = 0.0f, old = 0.0f;
    bool open = false;
    void tick() {
        old = value;
        value = open ? std::min(value + 0.1f, 1.0f) : std::max(value - 0.1f, 0.0f);
    }
    [[nodiscard]] float at(float partial) const { return old + partial * (value - old); }  // getOpenness / getProgress
    [[nodiscard]] bool still() const { return !open && value == 0.0f && old == 0.0f; }
};

// ChestRenderer: the lid's (and lock's) xRot for an openness, eased (1 - (1 - open)^3) up to a quarter turn.
[[nodiscard]] inline float chestLidXRot(float open) {
    open = 1.0f - open;
    open = 1.0f - open * open * open;
    return -(open * 1.5707964f);
}

// BellBlockEntity: rung (triggerEvent 1) it shakes for 50 ticks toward the side it was hit from; a raider within 32 blocks five ticks in
// makes it resonate, and 40 ticks later the raiders within 48 blocks glow.
struct BellSwing {
    int ticks = 0;
    bool shaking = false;
    int direction = 0;  // clickDirection: 0 north, 1 east, 2 south, 3 west
    bool resonating = false;
    int resonationTicks = 0;
    void ring(int dir) {
        direction = dir;
        ticks = 0;
        shaking = true;
        resonationTicks = 0;
    }
    enum class Event : std::uint8_t { None, Resonate, Glow };
    // BellBlockEntity.tick; `raidersNear()` is asked only when it matters.
    template <class F>
    Event tick(F&& raidersNear) {
        Event e = Event::None;
        if (shaking) ++ticks;
        if (ticks >= 50) shaking = false, ticks = 0;
        if (ticks >= 5 && resonationTicks == 0 && raidersNear()) resonating = true, e = Event::Resonate;
        if (resonating) {
            if (resonationTicks < 40) ++resonationTicks;
            else resonating = false, e = Event::Glow;
        }
        return e;
    }
    // BellModel.setupAnim: the body's xRot and zRot at this moment.
    void bodyRotation(float partial, float& x, float& z) const {
        x = z = 0.0f;
        if (!shaking) return;
        const float f = static_cast<float>(ticks) + partial;
        const float g = std::sin(f / 3.1415927f) / (4.0f + f / 3.0f);
        if (direction == 0) x = -g;
        else if (direction == 2) x = g;
        else if (direction == 1) z = -g;
        else z = g;
    }
    [[nodiscard]] bool still() const { return !shaking && !resonating; }
};

// DecoratedPotBlockEntity.wobble: POSITIVE (an item went in) for 7 ticks, NEGATIVE (it would not) for 10.
struct PotWobble {
    bool positive = false;
    std::int64_t startedAt = 0;
    [[nodiscard]] int duration() const { return positive ? 7 : 10; }
    [[nodiscard]] bool done(std::int64_t gameTime) const { return gameTime - startedAt >= duration(); }
    // DecoratedPotRenderer: the turns (x, y, z radians) about the middle of the base.
    [[nodiscard]] std::array<double, 3> turns(std::int64_t gameTime, float partial) const {
        const float progress = (static_cast<float>(gameTime - startedAt) + partial) / static_cast<float>(duration());
        if (progress < 0.0f || progress > 1.0f) return {0.0, 0.0, 0.0};
        if (positive) {
            const float delta = progress * 6.2831855f;
            const float tiltX = -1.5f * (std::cos(delta) + 0.5f) * std::sin(delta / 2.0f);
            return {tiltX * 0.015625f, 0.0, std::sin(delta) * 0.015625f};
        }
        const float turn = std::sin(-progress * 3.0f * 3.1415927f) * 0.125f;
        return {0.0, turn * (1.0f - progress), 0.0};
    }
};

}  // namespace falcon
