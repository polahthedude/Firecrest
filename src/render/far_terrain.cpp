#include "falcon/render/far_terrain.hpp"

#include "falcon/render/block_models.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/block_position.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <tuple>

namespace falcon {

namespace {

constexpr char kVertex[] = R"(// vk: far.vert
#version 330 core
layout(location = 0) in vec4 aPos;
layout(location = 1) in vec2 aUv;
layout(location = 2) in vec4 aColor;
uniform mat4 uViewProj;
uniform vec3 uOffset;
out vec4 vColor;
out vec2 vUv;
out float vLayer;
out float vDistance;
void main() {
    vec3 p = aPos.xyz / 8.0 + uOffset;  // (eighths of a block)
    gl_Position = uViewProj * vec4(p, 1.0);
    vColor = aColor;
    vUv = aUv / 8.0;
    vLayer = aPos.w;
    vDistance = length(p.xz);
}
)";

constexpr char kFragment[] = R"(// vk: far.frag
#version 330 core
in vec4 vColor;
in vec2 vUv;
in float vLayer;
in float vDistance;
uniform sampler2DArray uTex;
uniform sampler2D uMosaic;
uniform vec3 uFogColor;
uniform vec2 uFogRange;
uniform vec3 uLight;
out vec4 frag;
void main() {
    vec3 c = vColor.rgb * uLight;
    if (vLayer >= 0.0) c *= texture(uTex, vec3(vUv, vLayer)).rgb;
    else if (vLayer < -1.5) c *= texture(uMosaic, vUv).rgb;
    float fog = clamp((vDistance - uFogRange.x) / max(uFogRange.y - uFogRange.x, 1.0), 0.0, 1.0);
    float a = vColor.a * (vLayer >= 0.0 ? texture(uTex, vec3(vUv, vLayer)).a : 1.0);
    if (a < 0.1) discard;  // (the cut-out pictures: a grass side's overlay, the plants)
    frag = vec4(mix(c, uFogColor, fog), a);
}
)";

using worldgen::LodColumn;
using worldgen::LodGround;

struct Rgb {
    float r, g, b;
};

// What a column's top looks like from afar: the average of its block's picture (the vanilla ones, measured), times the biome's tint where the block is tinted.
Rgb topColour(const LodColumn& c) {
    const Rgb tint{c.r / 255.0f, c.g / 255.0f, c.b / 255.0f};
    const auto times = [&](float k) { return Rgb{tint.r * k, tint.g * k, tint.b * k}; };
    if (c.water) return c.ice ? Rgb{0.57f, 0.72f, 0.99f} : times(0.8f);
    if (c.tree != 0) return times(0.55f);
    switch (c.ground) {
        case LodGround::Grass: return times(0.6f);
        case LodGround::Sand: return {0.86f, 0.81f, 0.64f};
        case LodGround::Terracotta: return {0.6f, 0.37f, 0.26f};
        case LodGround::Snow: return {0.97f, 0.99f, 0.99f};
        case LodGround::Stone: return {0.49f, 0.49f, 0.49f};
        case LodGround::Mycelium: return {0.44f, 0.39f, 0.41f};
        case LodGround::Gravel: return {0.51f, 0.5f, 0.49f};
        case LodGround::Water: return times(0.8f);
    }
    return times(0.6f);
}

// Its sides: earth under grass and leaves, the same block otherwise.
Rgb sideColour(const LodColumn& c) {
    if (!c.water && (c.tree != 0 || c.ground == LodGround::Grass || c.ground == LodGround::Mycelium)) return {0.53f, 0.38f, 0.26f};
    return topColour(c);
}

}  // namespace

FarTerrain::FarTerrain(std::shared_ptr<const worldgen::OverworldGenerator> generator, std::vector<worldgen::LodTrees> trees, worldgen::LodTreeBlocks realTrees,
                       worldgen::LodPlantBlocks realPlants, worldgen::LodStructures structures, PriorityPool& pool, BlockModels& models, gl::GLuint quadIndices)
    : surface_(std::make_shared<const worldgen::LodSurface>(
          std::move(generator), std::move(trees),
          worldgen::LodColourMaps{[&models](float t, float d) { return models.grassColor(t, d); }, [&models](float t, float d) { return models.foliageColor(t, d); }},
          std::move(realTrees), std::move(realPlants), std::move(structures))),
      pool_(pool),
      models_(models),
      quadIndices_(quadIndices),
      program_("far", kVertex, kFragment) {
    uViewProj_ = program_.uniform("uViewProj");
    uOffset_ = program_.uniform("uOffset");
    uFogColor_ = program_.uniform("uFogColor");
    uFogRange_ = program_.uniform("uFogRange");
    uLight_ = program_.uniform("uLight");
    uTex_ = program_.uniform("uTex");
    uMosaic_ = program_.uniform("uMosaic");
    const auto layer = [&](const char* name) { return static_cast<std::int16_t>(models.layerFor(std::string("minecraft:block/") + name)); };
    Pictures& p = pictures_;
    p.grass = layer("grass_block_top"), p.grassSide = layer("grass_block_side"), p.grassOverlay = layer("grass_block_side_overlay"), p.dirt = layer("dirt"), p.stone = layer("stone"), p.sand = layer("sand"), p.snow = layer("snow");
    p.terracotta = layer("terracotta"), p.mycelium = layer("mycelium_top"), p.gravel = layer("gravel"), p.water = layer("water_still"), p.ice = layer("ice");
    p.log = layer("oak_log");
    // The grass mosaic (see mosaic_): each block of it the grass top turned 0, 90, 180 or 270 degrees, picked as the chunks' mesher picks it.
    const Image grass = models.layerImage(static_cast<std::uint16_t>(p.grass));
    if (!grass.empty() && grass.width == grass.height) {
        const int n = grass.width, size = n * 8;
        std::vector<unsigned char> pixels(static_cast<std::size_t>(size) * size * 4);
        for (int bz = 0; bz < 8; ++bz)
            for (int bx = 0; bx < 8; ++bx) {
                std::int64_t seed = (positionSeed(bx, 64, bz) ^ 0x5DEECE66DLL) & ((1LL << 48) - 1);
                seed = (seed * 0x5DEECE66DLL + 0xBLL) & ((1LL << 48) - 1);
                const int turns = static_cast<int>((4LL * (seed >> 17)) >> 31);  // (Java's Random.nextInt(4))
                for (int pz = 0; pz < n; ++pz)
                    for (int px = 0; px < n; ++px) {
                        int a = 2 * px + 1 - n, b = 2 * pz + 1 - n;  // (about the middle; a turned model shows the picture turned back)
                        for (int t = 0; t < turns; ++t) std::tie(a, b) = std::pair{b, -a};
                        const std::size_t from = (static_cast<std::size_t>((b + n - 1) / 2) * n + (a + n - 1) / 2) * 4;
                        const std::size_t to = (static_cast<std::size_t>(bz * n + pz) * size + bx * n + px) * 4;
                        std::copy_n(grass.rgba.begin() + static_cast<std::ptrdiff_t>(from), 4, pixels.begin() + static_cast<std::ptrdiff_t>(to));
                    }
            }
        gl::GenTextures(1, &mosaic_);
        gl::BindTexture(gl::TEXTURE_2D, mosaic_);
        gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(gl::RGBA8), size, size, 0, gl::RGBA, gl::UNSIGNED_BYTE, pixels.data());
        gl::GenerateMipmap(gl::TEXTURE_2D);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(gl::NEAREST_MIPMAP_LINEAR));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(gl::NEAREST));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::REPEAT));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::REPEAT));
        p.grass = kMosaic;
    }
    p.leaves = {layer("oak_leaves"), layer("oak_leaves"), layer("birch_leaves"), layer("spruce_leaves"), layer("acacia_leaves"), layer("jungle_leaves"), layer("cherry_leaves"),
                layer("dark_oak_leaves")};
}

FarTerrain::~FarTerrain() {
    if (mosaic_ != 0) gl::DeleteTextures(1, &mosaic_);
    for (auto& [key, tile] : tiles_) release(tile);
}

std::size_t FarTerrain::gridBytes() const {
    std::size_t total = 0;
    for (const auto& [key, tile] : tiles_) total += tile.grid ? tile.grid->columns.size() * sizeof(LodColumn) : 0;
    return total;
}

std::size_t FarTerrain::bytes() const {
    std::size_t total = 0;
    for (const auto& [key, tile] : tiles_) total += static_cast<std::size_t>(tile.parts[0].quads + tile.parts[1].quads) * 4 * sizeof(Vertex) + (tile.grid ? tile.grid->columns.size() * sizeof(LodColumn) : 0);
    return total;
}

template <class Skip>
FarTerrain::Meshed FarTerrain::mesh(const worldgen::LodGrid& grid, const Level& level, int tileX, int tileZ, const Pictures* pictures, bool occlusion,
                                     const BlockModels* models, bool plants, Skip&& skip) {
    Meshed meshed;
    std::vector<Vertex>* out = &meshed.solid;
    int lift = 0;               // (eighths of a block added to y)
    std::uint8_t alpha = 255;
    // How a face looks: a colour, and a picture (-1: the colour is the picture's average already).
    struct Look {
        Rgb c;
        std::int16_t layer;
        bool operator==(const Look& o) const { return c.r == o.c.r && c.g == o.c.g && c.b == o.c.b && layer == o.layer; }
    };
    const Rgb white{1.0f, 1.0f, 1.0f};
    const auto tint = [](const LodColumn& c) { return Rgb{c.r / 255.0f, c.g / 255.0f, c.b / 255.0f}; };
    // A structure's block: the picture of its top or of a side (a model's first quad that way), tinted when the block is.
    const auto blockLook = [&](const LodColumn& c, std::uint16_t id, bool up) -> Look {
        const StateRender& state = models->render(static_cast<Block>(id));
        if (state.kind == RenderKind::Cube) {
            const int f = up ? kUp : kNorth;
            return {state.faceTint[static_cast<std::size_t>(f)] >= 0 ? tint(c) : white, static_cast<std::int16_t>(state.faceLayer[static_cast<std::size_t>(f)])};
        }
        const ModelQuad* pick = nullptr;
        for (const ModelPart& part : state.parts)
            if (!part.variants.empty() && part.variants[0].quads)
                for (const ModelQuad& q : *part.variants[0].quads)
                    if (pick == nullptr || ((q.face == kUp) == up && (pick->face == kUp) != up)) pick = &q;
        return pick == nullptr ? Look{topColour(c), -1} : Look{pick->tint >= 0 ? tint(c) : white, static_cast<std::int16_t>(pick->layer)};
    };
    const auto lookTop = [&](const LodColumn& c) -> Look {
        if (pictures == nullptr) return {topColour(c), -1};
        if (c.topBlock != 0 && models != nullptr) return blockLook(c, c.topBlock, true);
        const Pictures& p = *pictures;
        if (c.water) return c.ice ? Look{white, p.ice} : Look{tint(c), p.water};
        if (c.tree != 0) return {tint(c), p.leaves[std::min<std::size_t>(c.tree, 7)]};
        switch (c.ground) {
            case LodGround::Grass: return {tint(c), p.grass};
            case LodGround::Sand: return {white, p.sand};
            case LodGround::Terracotta: return {white, p.terracotta};
            case LodGround::Snow: return {white, p.snow};
            case LodGround::Stone: return {white, p.stone};
            case LodGround::Mycelium: return {white, p.mycelium};
            case LodGround::Gravel: return {white, p.gravel};
            case LodGround::Water: return {tint(c), p.water};
        }
        return {tint(c), p.grass};
    };
    const auto bare = [](LodColumn c) { return c.topBlock = c.sideBlock = 0, c; };  // (a structure's column without it: the ground under its eaves)
    const auto lookSide = [&](const LodColumn& c) -> Look {
        if (pictures == nullptr) return {sideColour(c), -1};
        if (c.sideBlock != 0 && models != nullptr) return blockLook(c, c.sideBlock, false);
        if (!c.water && (c.tree != 0 || c.ground == LodGround::Grass || c.ground == LodGround::Mycelium)) return {white, pictures->dirt};
        return lookTop(c);
    };
    const auto put = [&](int x, int y, int z, int u, int v, const Look& look, float shade) {
        const auto byte = [&](float f) { return static_cast<std::uint8_t>(std::clamp(f * shade, 0.0f, 1.0f) * 255.0f + 0.5f); };
        const int k = look.layer == kMosaic ? 1 : 8;  // (eighths of a block; the mosaic is 8 blocks)
        out->push_back({static_cast<std::int16_t>(x * 8), static_cast<std::int16_t>(y * 8 + lift), static_cast<std::int16_t>(z * 8), look.layer,
                        static_cast<std::int16_t>(u * k), static_cast<std::int16_t>(v * k), byte(look.c.r), byte(look.c.g), byte(look.c.b), alpha});
    };
    // A column is its ground (up to `ground`) and maybe a box above it with air between: a tree's leaves, or the top layer of an overhang (a gap the generator found under
    // the top, counted only where a neighbour's top is down by it: open to the side; a closed one is a cave's roof, and the column stays solid).
    const int cells = level.cells(), cell = level.cell, originX = tileX * level.tileChunks * 16, originZ = tileZ * level.tileChunks * 16;
    // (under the sea the ground is the sea floor: the water is a pane over it, drawn after everything else)
    const auto sea = [](const LodColumn& c) { return c.water && !c.ice; };
    const auto top = [&](const LodColumn& c) { return sea(c) ? c.floor + 1 : c.water ? c.height : c.height + 1; };  // (the ice: the sea's top block)
    const auto bed = [&](const LodColumn& c) {  // the sea floor as a column of its own: sand, gravel in the deep
        if (!sea(c)) return c;
        LodColumn b = c;
        b.water = false, b.tree = 0, b.ground = c.floor >= worldgen::LodSurface::kSeaLevel - 8 ? LodGround::Sand : LodGround::Gravel;
        return b;
    };
    const auto gap = [&](int i, int j) {
        const LodColumn& c = grid.at(i, j);
        if (c.under >= c.layerBottom) return false;
        for (const auto [di, dj] : {std::pair{-1, 0}, {1, 0}, {0, -1}, {0, 1}}) {
            const int ni = i + di, nj = j + dj;
            if (ni >= -1 && ni <= cells + 1 && nj >= -1 && nj <= cells + 1 && top(grid.at(ni, nj)) <= c.layerBottom) return true;
        }
        return false;
    };
    const auto ground = [&](int i, int j) {
        const LodColumn& c = grid.at(i, j);
        return c.tree != 0 ? top(c) - c.canopy : gap(i, j) ? c.under + 1 : top(c);
    };
    const auto boxBottom = [&](int i, int j) {  // (no box: the top)
        const LodColumn& c = grid.at(i, j);
        // (a real tree: its leaves' lowest block; a guessed one: three blocks of leaves)
        return c.tree != 0 ? std::max(top(c) - c.canopy, c.layerBottom > 0 ? static_cast<int>(c.layerBottom) : top(c) - 3) : gap(i, j) ? static_cast<int>(c.layerBottom) : top(c);
    };
    // (the pictures repeat a block at a time: u and v count blocks; a wall's v runs down from its top)
    const auto quadY = [&](int x0, int z0, int x1, int z1, int y, const Look& l, float shade) {
        put(x0, y, z0, x0, z0, l, shade), put(x0, y, z1, x0, z1, l, shade), put(x1, y, z1, x1, z1, l, shade), put(x1, y, z0, x1, z0, l, shade);
    };
    const auto wall = [&](int ax, int az, int bx, int bz, int y0, int y1, const Look& l, float shade) {
        const int len = std::abs(bx - ax) + std::abs(bz - az);
        if (y1 > y0) put(ax, y0, az, 0, y1 - y0, l, shade), put(ax, y1, az, 0, 0, l, shade), put(bx, y1, bz, len, 0, l, shade), put(bx, y0, bz, len, y1 - y0, l, shade);
    };
    // Ambient occlusion, as the game's smooth lighting does it on a top: a corner is the average of the face itself and the three blocks beside it over the
    // face (the two sides and the corner between them; both sides solid hide the corner), 0.2 for a solid one. ponytail: on the tops only, not the walls
    // (a wall's darker foot is its bottom block, a quad more a wall); the crease where the ground meets a step is the top's.
    const auto solidAt = [&](int i, int j, int y) { return y < ground(i, j) || (boxBottom(i, j) <= y && y < top(grid.at(i, j))); };
    const auto occluded = [&](int i, int j, int sx, int sz, int y) {
        if (!occlusion) return 1.0f;
        const bool a = solidAt(i + sx, j, y), b = solidAt(i, j + sz, y), c = (a && b) || solidAt(i + sx, j + sz, y);
        return (1.0f + (a ? 0.2f : 1.0f) + (b ? 0.2f : 1.0f) + (c ? 0.2f : 1.0f)) / 4.0f;
    };
    const auto dim = [](Look l, float k) { return l.c = {l.c.r * k, l.c.g * k, l.c.b * k}, l; };
    const Look wood = pictures != nullptr ? Look{white, pictures->log} : Look{{0.40f, 0.31f, 0.19f}, -1};
    // The flat faces (the ground's tops, the sea's panes, the boxes' tops and undersides) of every cell first, then each kind merged into rectangles of equal faces
    // (a field, the sea, a canopy: a few quads). A top darkened at its corners (ambient occlusion) merges only along a way its darkening does not change (the cells
    // along the foot of a straight step: a strip, shaded as the cells were).
    struct Flat {
        bool drawn = false, merge = false;
        int y = 0;
        Look look{};
        float shade = 1.0f;
        std::array<float, 4> ao{1.0f, 1.0f, 1.0f, 1.0f};
        bool operator==(const Flat& o) const { return drawn == o.drawn && y == o.y && look == o.look && shade == o.shade && ao == o.ao; }
        [[nodiscard]] bool alongX() const { return ao[0] == ao[3] && ao[1] == ao[2]; }  // (corners in quadY's order: x0 z0, x0 z1, x1 z1, x1 z0)
        [[nodiscard]] bool alongZ() const { return ao[0] == ao[1] && ao[3] == ao[2]; }
    };
    const auto index = [&](int i, int j) { return static_cast<std::size_t>(j * cells + i); };
    std::array<std::vector<Flat>, 4> flats;  // ground tops, sea panes, box tops, box undersides
    for (auto& f : flats) f.resize(static_cast<std::size_t>(cells) * cells);
    for (int j = 0; j < cells; ++j) {
        for (int i = 0; i < cells; ++i) {
            const int x0 = i * cell, z0 = j * cell, z1 = z0 + cell, x1 = x0 + cell;
            if (skip((originX + x0) >> 4, (originZ + z0) >> 4)) continue;
            const LodColumn& column = grid.at(i, j);
            const LodColumn c = bed(column);
            const int g = ground(i, j), h = top(column), ub = boxBottom(i, j);
            const bool box = ub < h;
            const Look side = lookSide(c);
            // (in the shade of what is over it: the grass under the trees, the rock under an overhang)
            const Look face = c.tree != 0 ? (pictures != nullptr ? Look{tint(c), pictures->grass} : Look{{0.33f, 0.45f, 0.22f}, -1}) : box ? dim(c.topBlock != 0 ? lookTop(bare(c)) : side, 0.7f) : lookTop(c);
            // (its corners in quadY's order: x0 z0, x0 z1, x1 z1, x1 z0)
            Flat& ground0 = flats[0][index(i, j)];
            ground0 = {true, false, g, face, 1.0f, {occluded(i, j, -1, -1, g), occluded(i, j, -1, 1, g), occluded(i, j, 1, 1, g), occluded(i, j, 1, -1, g)}};
            ground0.merge = true;
            // The sea over it: 7/8 of a block below the top of the water's top block, as the chunks draw it; see-through (the picture's own alpha; the flat colour's 0.7).
            if (sea(column)) flats[1][index(i, j)] = {true, true, column.height, pictures != nullptr ? Look{tint(column), pictures->water} : Look{topColour(column), -1}};
            if (box) {
                // The box: its top and underside, and its sides above each neighbour's top.
                const Look upper = lookTop(c), walls = c.tree != 0 ? upper : side;
                flats[2][index(i, j)] = {true, true, h, upper};
                flats[3][index(i, j)] = {true, true, ub, walls, 0.5f};
                wall(x0, z0, x1, z0, std::max(ub, top(grid.at(i, j - 1))), h, walls, 0.8f);
                wall(x0, z1, x1, z1, std::max(ub, top(grid.at(i, j + 1))), h, walls, 0.8f);
                wall(x0, z0, x0, z1, std::max(ub, top(grid.at(i - 1, j))), h, walls, 0.6f);
                wall(x1, z0, x1, z1, std::max(ub, top(grid.at(i + 1, j))), h, walls, 0.6f);
                // A tree's trunk, from the ground to its leaves (a block wide: the fine cells only).
                if (c.trunk && cell == 1) {
                    wall(x0, z0, x1, z0, g, ub, wood, 0.8f), wall(x0, z1, x1, z1, g, ub, wood, 0.8f);
                    wall(x0, z0, x0, z1, g, ub, wood, 0.6f), wall(x1, z0, x1, z1, g, ub, wood, 0.6f);
                }
            }
        }
    }
    std::vector<char> used(static_cast<std::size_t>(cells) * cells);
    for (std::size_t kind = 0; kind < flats.size(); ++kind) {
        const std::vector<Flat>& f = flats[kind];
        std::fill(used.begin(), used.end(), 0);
        if (kind == 1) out = &meshed.water, lift = -1, alpha = pictures != nullptr ? 255 : 178;
        for (int j = 0; j < cells; ++j) {
            for (int i = 0; i < cells; ++i) {
                const Flat& a = f[index(i, j)];
                if (!a.drawn || used[index(i, j)]) continue;
                int e = i + 1, h = j + 1;  // (the rectangle: i .. e, j .. h)
                const auto same = [&](int k, int l) { return !used[index(k, l)] && f[index(k, l)] == a; };
                if (a.merge && a.alongX())
                    while (e < cells && same(e, j)) ++e;
                if (a.merge && a.alongZ())
                    for (bool grow = true; h < cells && grow; h += grow ? 1 : 0)
                        for (int k = i; k < e && grow; ++k) grow = same(k, h);
                for (int l = j; l < h; ++l)
                    for (int k = i; k < e; ++k) used[index(k, l)] = 1;
                const int x0 = i * cell, z0 = j * cell, x1 = e * cell, z1 = h * cell;
                put(x0, a.y, z0, x0, z0, a.look, a.shade * a.ao[0]), put(x0, a.y, z1, x0, z1, a.look, a.shade * a.ao[1]);
                put(x1, a.y, z1, x1, z1, a.look, a.shade * a.ao[2]), put(x1, a.y, z0, x1, z0, a.look, a.shade * a.ao[3]);
            }
        }
        if (kind == 1) out = &meshed.solid, lift = 0, alpha = 255;
    }
    // The north and south walls of the ground, one quad for each stretch of a row along which both sides keep their height and the wall looks the same.
    struct Side {
        bool drawn = false;
        int g = 0;
        Look side{}, edge{}, overlay{};
        bool grassy = false;
        bool operator==(const Side& o) const { return drawn == o.drawn && g == o.g && side == o.side && edge == o.edge && overlay == o.overlay && grassy == o.grassy; }
    };
    const auto sideOf = [&](int k, int j) {
        Side s;
        if (skip((originX + k * cell) >> 4, (originZ + j * cell) >> 4)) return s;
        const LodColumn& column = grid.at(k, j);
        const LodColumn c = bed(column);
        s.drawn = true, s.g = ground(k, j), s.side = lookSide(boxBottom(k, j) < top(column) ? bare(c) : c);
        s.grassy = boxBottom(k, j) >= top(column) && c.tree == 0 && c.topBlock == 0 && !c.water && c.ground == LodGround::Grass;
        s.edge = pictures != nullptr ? Look{white, pictures->grassSide} : Look{topColour(c), -1};
        if (pictures != nullptr && pictures->grassOverlay >= 0) s.overlay = {tint(c), pictures->grassOverlay};  // (the biome's grass over it, as the block's second layer)
        return s;
    };
    // The ground's walls down to each lower neighbour's ground (Minecraft's shade: north and south 0.8, east and west 0.6); a grass block's top block of wall is its
    // side (the grass over the earth's edge), the earth under it. Along each row (north and south walls) and each column (east and west), one quad for each stretch
    // along which both sides keep their height and the wall looks the same.
    for (const bool alongX : {true, false}) {
        for (int line = 0; line < cells; ++line) {
            for (const int d : {-1, 1}) {
                const int at = (d < 0 ? line : line + 1) * cell;  // (the wall's x, or z)
                const auto cellAt = [&](int k) { return alongX ? std::pair{k, line} : std::pair{line, k}; };
                const auto lower = [&](int k) {
                    const auto [ci, cj] = cellAt(k);
                    return alongX ? ground(ci, cj + d) : ground(ci + d, cj);
                };
                const auto edgeWall = [&](int k, int e, int y0, int y1, const Look& l) {
                    const float shade = alongX ? 0.8f : 0.6f;
                    if (alongX) wall(k * cell, at, e * cell, at, y0, y1, l, shade);
                    else wall(at, k * cell, at, e * cell, y0, y1, l, shade);
                };
                for (int k = 0; k < cells;) {
                    const auto [ci, cj] = cellAt(k);
                    const Side s = sideOf(ci, cj);
                    const int y0 = lower(k);
                    int e = k + 1;
                    while (e < cells && lower(e) == y0 && sideOf(cellAt(e).first, cellAt(e).second) == s) ++e;
                    if (s.drawn && y0 < s.g) {
                        if (s.grassy) {
                            edgeWall(k, e, s.g - 1, s.g, s.edge);
                            if (s.overlay.layer >= 0) edgeWall(k, e, s.g - 1, s.g, s.overlay);  // (the same place, drawn after: the depth test lets it through)
                            edgeWall(k, e, y0, s.g - 1, s.side);
                        } else {
                            edgeWall(k, e, y0, s.g, s.side);
                        }
                    }
                    k = e;
                }
            }
        }
    }
    // The plants (the near tiles): each block's own model, its quads as the chunks draw them, a block's place to the eighth. ponytail: Model blocks only (no pumpkins
    // or melons); a quad that is another's back (the same corners) is left out, the far terrain drawing both sides.
    if (plants && models != nullptr && pictures != nullptr && cell == 1) {
        std::vector<const ModelQuad*> kept;
        for (const worldgen::LodGrid::Plant& plant : grid.plants) {
            if (plant.x < 0 || plant.x >= cells || plant.z < 0 || plant.z >= cells || skip((originX + plant.x) >> 4, (originZ + plant.z) >> 4)) continue;
            const StateRender& state = models->render(static_cast<Block>(plant.block));
            if (state.kind != RenderKind::Model) continue;
            const LodColumn& c = grid.at(plant.x, plant.z);
            const Rgb tinted = state.tintSource == static_cast<std::uint8_t>(TintSource::Constant)
                                   ? Rgb{(state.tintConstant >> 16 & 255) / 255.0f, (state.tintConstant >> 8 & 255) / 255.0f, (state.tintConstant & 255) / 255.0f}
                                   : tint(c);
            kept.clear();
            for (const ModelPart& part : state.parts) {
                if (part.variants.empty() || !part.variants[0].quads) continue;
                for (const ModelQuad& q : *part.variants[0].quads) {
                    const auto same = [&](const ModelQuad* o) {
                        for (const auto& p : q.pos)
                            if (std::find(o->pos.begin(), o->pos.end(), p) == o->pos.end()) return false;
                        return true;
                    };
                    if (std::any_of(kept.begin(), kept.end(), same)) continue;
                    kept.push_back(&q);
                    const Rgb k = q.tint >= 0 ? tinted : white;
                    const auto byte = [](float f) { return static_cast<std::uint8_t>(std::clamp(f, 0.0f, 1.0f) * 255.0f + 0.5f); };
                    const auto eighth = [](float f) { return static_cast<std::int16_t>(std::lround(f * 8.0f)); };
                    for (int corner = 0; corner < 4; ++corner) {
                        const auto& p = q.pos[static_cast<std::size_t>(corner)];
                        const auto& uv = q.uv[static_cast<std::size_t>(corner)];
                        out->push_back({static_cast<std::int16_t>(plant.x * 8 + eighth(p[0])), static_cast<std::int16_t>(plant.y * 8 + eighth(p[1])),
                                        static_cast<std::int16_t>(plant.z * 8 + eighth(p[2])), static_cast<std::int16_t>(q.layer), eighth(uv[0]), eighth(uv[1]), byte(k.r), byte(k.g),
                                        byte(k.b), 255});
                    }
                }
            }
        }
    }
    return meshed;
}

bool FarTerrain::fineReady(int chunkX, int chunkZ) const {
    const auto floorDiv = [](int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); };
    const auto it = tiles_.find({0, floorDiv(chunkX, kLevels[0].tileChunks), floorDiv(chunkZ, kLevels[0].tileChunks)});
    return it != tiles_.end() && !it->second.making;
}

void FarTerrain::update(int playerChunkX, int playerChunkZ, int nearChunks, const std::function<bool(int, int)>& drawn, bool idle, bool settled) {
    starved_ = idle || asked_ ? 0 : starved_ + 1;
    const bool urgent = starved_ > (settled ? kStarved : 4 * kStarved);  // (sooner once the chunks round the player are there)
    const auto floorDiv = [](int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); };
    const auto inRing = [&](int level, int dx, int dz) {
        const int d2 = dx * dx + dz * dz, outer = radius();
        return d2 > nearChunks * nearChunks && d2 <= outer * outer;
    };
    // The tiles a level wants: those that hold a chunk of its ring.
    const auto wanted = [&](int level, int tx, int tz) {
        const int t = kLevels[level].tileChunks;
        const int dx = std::max({tx * t - playerChunkX, 0, playerChunkX - (tx * t + t - 1)}), dz = std::max({tz * t - playerChunkZ, 0, playerChunkZ - (tz * t + t - 1)});
        return dx * dx + dz * dz <= radius() * radius();
    };

    // What the worker made: a new fine tile takes the place of the coarse cells under it.
    bool fineArrived = false;
    {
        std::lock_guard<std::mutex> lock(*doneMutex_);
        for (auto& [key, grid] : *done_) {
            asked_ = false;
            if (auto it = tiles_.find(key); it != tiles_.end() && grid == nullptr) {
                it->second.making = false;  // (out of memory: asked for again)
            } else if (it != tiles_.end()) {
                const auto& ms = grid->ms;
                log::line("far tile: heights %.0f, colours %.0f, trees %.0f, structures %.0f, plants %.0f ms\n", ms[0], ms[1], ms[2], ms[3], ms[4]);
                it->second.grid = std::move(grid), it->second.making = false, it->second.meshed = false, fineArrived |= key[0] == 0;
            }
        }
        done_->clear();
    }
    // Tiles no longer wanted go (one tile of slack, so walking along an edge does not make them again and again).
    bool fineGone = false;
    for (auto it = tiles_.begin(); it != tiles_.end();) {
        const auto [level, tx, tz] = it->first;
        const bool keep = it->second.making || wanted(level, tx, tz) || wanted(level, tx - 1, tz) || wanted(level, tx + 1, tz) || wanted(level, tx, tz - 1) || wanted(level, tx, tz + 1);
        if (keep) {
            ++it;
            continue;
        }
        fineGone |= level == 0;
        release(it->second);
        it = tiles_.erase(it);
    }
    // The nearest missing tile is asked for, one at a time, only when no chunk is waiting for the worker: the coarse ones first.
    if ((idle || urgent) && !asked_) {
        for (int level = kCoarse ? 1 : 0; level >= 0 && !asked_; --level) {
            const Level& l = kLevels[level];
            const int r = radius();
            int best = -1, bx = 0, bz = 0;
            for (int tz = floorDiv(playerChunkZ - r, l.tileChunks); tz <= floorDiv(playerChunkZ + r, l.tileChunks); ++tz) {
                for (int tx = floorDiv(playerChunkX - r, l.tileChunks); tx <= floorDiv(playerChunkX + r, l.tileChunks); ++tx) {
                    if (!wanted(level, tx, tz) || tiles_.count({level, tx, tz}) != 0) continue;
                    // (a fine tile wholly inside the loaded chunks is not needed)
                    bool any = false;
                    for (int cz = tz * l.tileChunks; cz < (tz + 1) * l.tileChunks && !any; ++cz)
                        for (int cx = tx * l.tileChunks; cx < (tx + 1) * l.tileChunks && !any; ++cx) any = inRing(level, cx - playerChunkX, cz - playerChunkZ);
                    if (!any) continue;
                    const int cx = tx * l.tileChunks + l.tileChunks / 2 - playerChunkX, cz = tz * l.tileChunks + l.tileChunks / 2 - playerChunkZ;
                    if (best < 0 || cx * cx + cz * cz < best) best = cx * cx + cz * cz, bx = tx, bz = tz;
                }
            }
            if (best < 0) continue;
            const Key key{level, bx, bz};
            tiles_[key];
            ask(key);
            starved_ = 0;
        }
    }
    // Meshed again: new ones; those the hole of the loaded chunks (or the edge of the fine ring) touches when the player crossed into another chunk; every coarse one when
    // fine tiles came or went.
    const auto touches = [&](const Key& key, int px, int pz, int radius) {
        const int t = kLevels[key[0]].tileChunks;
        const int dx = std::max({key[1] * t - px, 0, px - (key[1] * t + t - 1)}), dz = std::max({key[2] * t - pz, 0, pz - (key[2] * t + t - 1)});
        return dx * dx + dz * dz <= (radius + 1) * (radius + 1);
    };
    // Which of a tile's chunks the chunks draw (a bit each; none past the render distance): the LOD gives way to exactly those, so the two never overlap
    // (z-fighting) and a chunk not drawn yet keeps its LOD. The 3 x 3 round the player give way always (walking into the LOD was worse than a hole).
    const auto cut = [&](int cx, int cz) { return (std::abs(cx - playerChunkX) <= 1 && std::abs(cz - playerChunkZ) <= 1) || drawn(cx, cz); };
    const auto drawnBits = [&](const Key& key) {
        std::uint64_t bits = 0;
        if (!touches(key, playerChunkX, playerChunkZ, nearChunks)) return bits;
        const int t = kLevels[key[0]].tileChunks;
        for (int i = 0; i < t * t; ++i)
            if (cut(key[1] * t + i % t, key[2] * t + i / t)) bits |= std::uint64_t{1} << i;
        return bits;
    };
    int budget = 1;  // tiles meshed a frame (on the main thread: more stuttered while the chunks loaded). ponytail: nearest first is not sought
    for (auto& [key, tile] : tiles_) {
        if (tile.making) continue;
        const bool moved = tile.meshedX != playerChunkX || tile.meshedZ != playerChunkZ;
        const int edge = key[0] == 0 ? nearChunks : radius();
        const std::uint64_t bits = drawnBits(key);
        const bool stale = !tile.meshed || bits != tile.meshedBits || (key[0] == 1 && (fineArrived || fineGone)) ||
                           (moved && (touches(key, playerChunkX, playerChunkZ, edge) || touches(key, tile.meshedX, tile.meshedZ, edge) ||
                                      (key[0] == 1 && (touches(key, playerChunkX, playerChunkZ, nearChunks) || touches(key, tile.meshedX, tile.meshedZ, nearChunks)))));
        if (!stale) continue;
        if (!tile.grid) {  // (its columns were let go: asked for again at once; its old mesh, without today's hole, is not drawn meanwhile)
            tile.hidden = bits != tile.meshedBits;
            if (!asked_) tile.making = true, ask(key);
            continue;
        }
        if (budget-- <= 0) continue;
        const int level = key[0];
        const Meshed meshed = mesh(*tile.grid, kLevels[level], key[1], key[2], level == 0 ? &pictures_ : nullptr,
                                   touches(key, playerChunkX, playerChunkZ, kOcclusionRadius - 1),
                                   &models_, touches(key, playerChunkX, playerChunkZ, kPlantRadius - 1), [&](int cx, int cz) {
            const int dx = cx - playerChunkX, dz = cz - playerChunkZ;
            return cut(cx, cz) || dx * dx + dz * dz > radius() * radius() || (level == 1 && inRing(0, dx, dz) && fineReady(cx, cz));  // (a coarse cell gives way to a made fine one)
        });
        tile.meshedX = playerChunkX, tile.meshedZ = playerChunkZ, tile.meshedBits = bits, tile.meshed = true, tile.hidden = false;
        for (int k = 0; k < 2; ++k) {
            const std::vector<Vertex>& vertices = k == 0 ? meshed.solid : meshed.water;
            Tile::Part& part = tile.parts[static_cast<std::size_t>(k)];
            part.quads = static_cast<int>(vertices.size() / 4);
            if (part.buffer == 0) {
                if (vertices.empty()) continue;
                gl::GenBuffers(1, &part.buffer);
                gl::GenVertexArrays(1, &part.vao);
                gl::BindVertexArray(part.vao);
                gl::BindBuffer(gl::ARRAY_BUFFER, part.buffer);
                gl::BindBuffer(gl::ELEMENT_ARRAY_BUFFER, quadIndices_);
                gl::EnableVertexAttribArray(0);
                gl::VertexAttribPointer(0, 4, gl::SHORT, 0, sizeof(Vertex), nullptr);
                gl::EnableVertexAttribArray(1);
                gl::VertexAttribPointer(1, 2, gl::SHORT, 0, sizeof(Vertex), reinterpret_cast<const void*>(8));
                gl::EnableVertexAttribArray(2);
                gl::VertexAttribPointer(2, 4, gl::UNSIGNED_BYTE, 1, sizeof(Vertex), reinterpret_cast<const void*>(12));
                gl::BindVertexArray(0);
            }
            gl::BindBuffer(gl::ARRAY_BUFFER, part.buffer);
            gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(vertices.size() * sizeof(Vertex)), vertices.empty() ? nullptr : vertices.data(), gl::STATIC_DRAW);
        }
        // The columns are kept only by the tiles the loaded chunks' hole may reach soon (they are meshed again when it moves): 2 chunks of walking. The rest let them
        // go (0.08 MB a tile) and ask for them again if the player comes near.
        if (!touches(key, playerChunkX, playerChunkZ, nearChunks + 2)) tile.grid.reset();
    }
}

void FarTerrain::ask(const Key& key) {
    const Level l = kLevels[key[0]];
    asked_ = true;
    pool_.submit(-1.0f, [surface = surface_, done = done_, mutex = doneMutex_, key, l] {
        std::shared_ptr<const worldgen::LodGrid> grid;
        try {
            grid = std::make_shared<const worldgen::LodGrid>(surface->grid(key[1] * l.tileChunks * 16, key[2] * l.tileChunks * 16, l.cell, l.cells(), l.mode));
        } catch (const std::bad_alloc&) {  // (the heap full: no tile, asked for again later; the pool does not catch)
        }
        std::lock_guard<std::mutex> lock(*mutex);
        done->emplace_back(key, std::move(grid));
    });
}

void FarTerrain::release(Tile& tile) {
    for (Tile::Part& part : tile.parts) {
        if (part.buffer != 0) gl::DeleteBuffers(1, &part.buffer);
        if (part.vao != 0) gl::DeleteVertexArrays(1, &part.vao);
        part = {};
    }
}

void FarTerrain::render(const Matrix4f& viewProj, double camX, double camY, double camZ, const std::array<float, 3>& fogColor, float fogStart, float fogEnd,
                        const std::array<float, 3>& light) {
    program_.use();
    gl::Uniform3f(uLight_, light[0], light[1], light[2]);
    models_.bindTextures(0);
    gl::Uniform1i(uTex_, 0);
    gl::ActiveTexture(gl::TEXTURE0 + 1);
    gl::BindTexture(gl::TEXTURE_2D, mosaic_);
    gl::Uniform1i(uMosaic_, 1);
    gl::ActiveTexture(gl::TEXTURE0);
    gl::UniformMatrix4fv(uViewProj_, 1, 0, viewProj.m.data());
    gl::Uniform3f(uFogColor_, fogColor[0], fogColor[1], fogColor[2]);
    gl::Uniform2f(uFogRange_, fogStart, fogEnd);
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthFunc(gl::LEQUAL);
    gl::DepthMask(1);
    gl::Disable(gl::BLEND);
    gl::Disable(gl::CULL_FACE);  // (walls face either way)
    const Frustum frustum = extractFrustum(viewProj);
    // The ground, then the sea over it (blended, not hiding what is behind it from the chunks drawn after).
    for (int k = 0; k < 2; ++k) {
        if (k == 1) {
            gl::Enable(gl::BLEND);
            gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
            gl::DepthMask(0);
        }
        for (const auto& [key, tile] : tiles_) {
            const Tile::Part& part = tile.parts[static_cast<std::size_t>(k)];
            if (part.quads == 0 || tile.hidden) continue;
            const int t = kLevels[key[0]].tileChunks * 16;
            // (a tile out of view is not drawn: the Wii's vertices are what it runs out of first)
            const float x0 = static_cast<float>(key[1] * t - camX), z0 = static_cast<float>(key[2] * t - camZ);
            if (!frustum.mayContain({x0, -64.0f - static_cast<float>(camY), z0}, {x0 + t, 320.0f - static_cast<float>(camY), z0 + t})) continue;
            gl::Uniform3f(uOffset_, static_cast<float>(key[1] * t - camX), static_cast<float>(-camY), static_cast<float>(key[2] * t - camZ));
            gl::BindVertexArray(part.vao);
            gl::DrawElements(gl::TRIANGLES, part.quads * 6, gl::UNSIGNED_INT, nullptr);
        }
    }
    gl::BindVertexArray(0);
    gl::DepthMask(1);
    gl::Disable(gl::BLEND);
}

}  // namespace falcon
