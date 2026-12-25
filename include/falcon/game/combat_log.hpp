#pragma once

#include <string>
#include <utility>
#include <vector>

namespace falcon {

// What hurt the player lately, for the words of their death: a fall right after a blow is that blow's doing. Forgotten after five quiet
// seconds, or fifteen once a mob was in it.
class CombatLog {
public:
    struct Blow {
        bool fall = false, theVoid = false;
        double distance = 0.0;  // how far the player had fallen when it came
        float damage = 0.0f;
        std::string from;       // what they last climbed ("ladder"), empty for nothing
        std::string who, with;  // who dealt it, by name, and the named thing they held; empty for the world
    };
    void add(Blow blow, long long time) {
        bool fight = false;
        for (const Blow& b : blows_) fight = fight || !b.who.empty();
        if (time - last_ > (fight ? 300 : 100) || time < last_) blows_.clear();
        last_ = time;
        if (blows_.size() >= 64) blows_.erase(blows_.begin());
        blows_.push_back(std::move(blow));
    }
    void clear() { blows_.clear(); }

    // The message of a death by falling, and what fills it after the player's own name; an empty key: the plain one ("hit the ground too hard").
    struct Words {
        std::string key;
        std::vector<std::string> values;
    };
    [[nodiscard]] Words fell() const {
        const Blow* why = mainFall();
        if (why == nullptr) return {};
        if (why->fall || why->theVoid) {
            const std::string& on = why->from;
            const bool own = on == "ladder" || on == "vine" || on == "scaffolding" || on.starts_with("weeping_vines") || on.starts_with("twisting_vines");
            return {on.empty()   ? "death.fell.accident.generic"
                    : !own       ? "death.fell.accident.other_climbable"
                    : on == "vine" ? "death.fell.accident.vines"
                                   : "death.fell.accident." + on.substr(0, on.find("_plant")),
                    {}};
        }
        const Blow& last = blows_.back();
        if (!why->who.empty() && why->who != last.who) return named("death.fell.assist", *why);
        if (!last.who.empty()) return named("death.fell.finish", last);
        return {"death.fell.killer", {}};
    }

private:
    static Words named(std::string key, const Blow& b) {
        if (b.with.empty()) return {std::move(key), {b.who}};
        return {key + ".item", {b.who, b.with}};
    }
    // The blow before the longest fall (or that fall itself, with nothing before it), if it was longer than five blocks; else the hardest one that
    // knocked the player off something they were climbing.
    [[nodiscard]] const Blow* mainFall() const {
        const Blow *longest = nullptr, *knocked = nullptr;
        double far = 0.0;
        float hard = 0.0f;
        for (std::size_t i = 0; i < blows_.size(); ++i) {
            const Blow& b = blows_[i];
            const double distance = b.theVoid ? 1.0e9 : b.distance;
            if ((b.fall || b.theVoid) && distance > far) longest = i > 0 ? &blows_[i - 1] : &b, far = distance;
            if (!b.from.empty() && (knocked == nullptr || b.damage > hard)) knocked = &b, hard = b.damage;
        }
        return longest != nullptr && far > 5.0 ? longest : knocked != nullptr && hard > 5.0f ? knocked : nullptr;
    }

    std::vector<Blow> blows_;
    long long last_ = 0;
};

}  // namespace falcon
