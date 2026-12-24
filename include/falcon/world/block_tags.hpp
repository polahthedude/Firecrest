#pragma once

#include "falcon/world/block_registry.hpp"

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace falcon {

// The game's block tags (data/<namespace>/tags/block/**/*.json), read when first asked for and kept: "which blocks does #ns:mineable/pickaxe hold?".
// A tag may name blocks and other tags; both are followed. Thread-safe (the world generator's workers read them too).
class BlockTags {
public:
    BlockTags(std::filesystem::path tagDirectory, const BlockRegistry& registry) : dir_(std::move(tagDirectory)), registry_(registry) {}

    // `tag` is "#ns:mineable/pickaxe" (or without the # or the namespace); `blockIndex` an index into BlockRegistry::blocks().
    [[nodiscard]] bool contains(std::string_view tag, std::size_t blockIndex) const;
    // The tag's blocks (indices) in the order its files list them: what a random pick from the tag counts through. Reads the files anew.
    [[nodiscard]] std::vector<std::size_t> inOrder(std::string_view tag) const;

private:
    const std::vector<std::uint8_t>& members(const std::string& tag) const;

    std::filesystem::path dir_;
    const BlockRegistry& registry_;
    mutable std::mutex mutex_;
    mutable std::unordered_map<std::string, std::vector<std::uint8_t>> cache_;  // (node-based: a member list stays put as others are added)
};

}  // namespace falcon
