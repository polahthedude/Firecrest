#pragma once

#include "falcon/assets/nbt.hpp"
#include "falcon/worldgen/random.hpp"

#include <cstdint>
#include <map>
#include <string>

namespace falcon {

// RandomSequences: the world's named random streams (random_sequences.dat). Each starts from the world seed and its id
// (RandomSequence.createSequence: the seed, unmixed, xor the md5 of the id, then mixed) and goes on from where it was left, saved with the
// world. Trade sets draw their offers from the one they name, so the same seed gives the same offers in the same order.
class RandomSequences {
public:
    void setWorldSeed(std::int64_t seed) { seed_ = seed; }
    [[nodiscard]] worldgen::XoroshiroRandomSource& get(const std::string& id) {
        auto it = streams_.find(id);
        if (it == streams_.end()) {
            it = streams_.emplace(id, fresh(id, start_)).first;
        }
        return it->second;
    }
    // How a stream starts (/random reset <sequence> <seed> <includeWorldSeed> <includeSequenceId>).
    struct Start {
        std::int64_t salt = 0;
        bool worldSeed = true, id = true;
    };
    void reset(const std::string& id, const Start& start) { streams_.insert_or_assign(id, fresh(id, start)); }
    [[nodiscard]] Start usual() const { return start_; }
    int resetAll(const Start* start) {  // /random reset *: all of them start again, from now on that way
        const int count = static_cast<int>(streams_.size());
        streams_.clear();
        if (start != nullptr) start_ = *start;
        return count;
    }
    [[nodiscard]] NbtTag toNbt() const {
        NbtTag all = NbtTag::compound();
        if (start_.salt != 0 || !start_.worldSeed || !start_.id)
            all.put("start", NbtTag::compound().put("salt", NbtTag::ofInteger(NbtTag::Type::Long, start_.salt)).put("world_seed", NbtTag::ofBool(start_.worldSeed)).put("id", NbtTag::ofBool(start_.id)));
        for (const auto& [id, random] : streams_) {
            const worldgen::Seed128 s = random.state();
            NbtTag t = NbtTag::compound();
            t.put("lo", NbtTag::ofInteger(NbtTag::Type::Long, static_cast<std::int64_t>(s.lo))).put("hi", NbtTag::ofInteger(NbtTag::Type::Long, static_cast<std::int64_t>(s.hi)));
            all.put(id, std::move(t));
        }
        return all;
    }
    void fromNbt(const NbtTag& all) {
        streams_.clear();
        start_ = {};
        for (const auto& [id, t] : all.fields) {
            if (id == "start") {  // (no stream: they are "ns:name")
                start_ = {t.getInt("salt"), t.getBool("world_seed"), t.getBool("id")};
                continue;
            }
            streams_.emplace(id, worldgen::XoroshiroRandomSource(static_cast<std::uint64_t>(t.getInt("lo")), static_cast<std::uint64_t>(t.getInt("hi"))));
        }
    }

private:
    [[nodiscard]] worldgen::XoroshiroRandomSource fresh(const std::string& id, const Start& start) const {
        worldgen::Seed128 s = worldgen::upgradeSeedTo128bitUnmixed((start.worldSeed ? seed_ : 0) ^ start.salt);
        if (start.id) {
            const worldgen::Seed128 key = worldgen::seedFromHashOf(id);
            s.lo ^= key.lo;
            s.hi ^= key.hi;
        }
        return worldgen::XoroshiroRandomSource(worldgen::mixStafford13(s.lo), worldgen::mixStafford13(s.hi));
    }
    std::int64_t seed_ = 0;
    Start start_;
    std::map<std::string, worldgen::XoroshiroRandomSource> streams_;
};

}  // namespace falcon
