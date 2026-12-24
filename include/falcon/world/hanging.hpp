#pragma once

// Item frames and paintings: the rules that need no world (the session's frames and paintings use them; game_session_frames.cpp).
#include "falcon/world/collision_shapes.hpp"
#include "falcon/world/item_stack.hpp"

#include <array>
#include <string>

namespace falcon::hanging {

// The six ways a frame can look out of its cell, as the rest of Falcon numbers faces: east, west, up, down, south, north.
inline constexpr int kStep[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};

// ItemFrame.calculateBoundingBox: from the middle of its cell, 0.46875 back towards the block it hangs on; 1/16 thick along that axis and
// 12/16 square across it (16/16 holding a map). A floor or ceiling frame lies flat the same way.
inline Aabb frameBox(const std::array<int, 3>& pos, int face, bool map) {
    const int* n = kStep[face];
    const double half = map ? 0.5 : 0.375, thin = 1.0 / 32.0;
    double c[3], h[3];
    for (int k = 0; k < 3; ++k) {
        c[k] = pos[static_cast<std::size_t>(k)] + 0.5 - n[k] * 0.46875;
        h[k] = n[k] != 0 ? thin : half;
    }
    return {c[0] - h[0], c[1] - h[1], c[2] - h[2], c[0] + h[0], c[1] + h[1], c[2] + h[2]};
}

// ItemFrame.getAnalogOutput: what a comparator reads through the block the frame hangs on: 0 empty, else its rotation (0..7) plus one.
inline int frameSignal(bool holdsItem, int rotation) { return holdsItem ? rotation % 8 + 1 : 0; }

// The variant a painting item's `painting/variant` component asks for, without its namespace ("kebab"); "" when it has none.
// ponytail: a variant written out inline (an object rather than an id) is not read.
inline std::string paintingVariantOf(const ItemStack& stack) {
    for (const auto& [name, entry] : componentEntries(stack.components)) {
        if (name != "painting/variant") continue;
        std::size_t p = entry.find("painting/variant") + 16;
        while (p < entry.size() && (entry[p] == '"' || entry[p] == ' ' || entry[p] == '=' || entry[p] == ':')) ++p;
        std::string id = entry.substr(p);
        while (!id.empty() && (id.back() == '"' || id.back() == '\'' || id.back() == ' ')) id.pop_back();
        if (!id.empty() && (id[0] == '"' || id[0] == '\'')) id.erase(0, 1);
        if (id.starts_with("minecraft:")) id.erase(0, 10);
        return id;
    }
    return {};
}

}  // namespace falcon::hanging
