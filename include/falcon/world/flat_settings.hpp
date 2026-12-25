#pragma once

#include <algorithm>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace falcon {

// What a Superflat world is made of: its layers from the bottom up and its one biome. Kept and shared as the game's preset text,
// "minecraft:bedrock,2*minecraft:dirt,minecraft:grass_block;minecraft:plains".
struct FlatSettings {
    struct Layer {
        std::string block;  // "minecraft:dirt"
        int height = 1;
    };
    std::vector<Layer> layers = {{"minecraft:bedrock", 1}, {"minecraft:dirt", 2}, {"minecraft:grass_block", 1}};
    std::string biome = "minecraft:plains";

    static constexpr int kMostBlocks = 384;  // the world's height
    [[nodiscard]] int height() const {
        int all = 0;
        for (const Layer& l : layers) all += l.height;
        return all;
    }
    [[nodiscard]] std::string text() const {
        std::string out;
        for (const Layer& l : layers) out += (out.empty() ? "" : ",") + (l.height == 1 ? std::string() : std::to_string(l.height) + "*") + l.block;
        return out + ";" + biome;
    }
    // Text with a layer that cannot be read gives no layers (the game's rule); `known` says whether a block of that name exists.
    template <class Known>
    [[nodiscard]] static FlatSettings parse(const std::string& text, const Known& known) {
        FlatSettings out;
        out.layers.clear();
        const std::size_t end = text.find(';');
        const std::string list = text.substr(0, end);
        int room = kMostBlocks;
        for (std::size_t at = 0; at <= list.size() && !list.empty();) {
            const std::size_t next = std::min(list.find(',', at), list.size());
            std::string word = list.substr(at, next - at);
            at = next + 1;
            Layer l;
            if (const std::size_t star = word.find('*'); star != std::string::npos) l.height = std::max(std::atoi(word.substr(0, star).c_str()), 0), word.erase(0, star + 1);
            l.height = std::min(l.height, room);
            room -= l.height;
            if (word.find(':') == std::string::npos) word.insert(0, "minecraft:");
            if (!known(word)) {
                out.layers.clear();
                break;
            }
            l.block = std::move(word);
            if (l.height > 0) out.layers.push_back(std::move(l));
        }
        if (end != std::string::npos) {
            std::string biome = text.substr(end + 1, text.find(';', end + 1) - end - 1);
            if (!biome.empty()) out.biome = biome.find(':') == std::string::npos ? "minecraft:" + biome : std::move(biome);
        }
        return out;
    }
};

}  // namespace falcon
