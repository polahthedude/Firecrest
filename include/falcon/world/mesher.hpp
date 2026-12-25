#pragma once

#include "falcon/world/block_render.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/light.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace falcon {

// One corner of a quad, 20 bytes:
//   x, y, z  where it is inside its section, in 1/1024 of a block (a section is 0..16384)
//   layer    which layer of the block texture array to draw
//   u, v     where in that picture, in 1/1024 of a repeat (a quad covering several blocks runs past 1)
//   r, g, b  the tint colour (255 = none)
//   shade    how much light the face's direction gets, 0..255
//   sky, block  the light reaching it from the sky and from blocks, 0..255
struct MeshVertex {
    std::int16_t x, y, z, layer;
    std::int16_t u, v;
    std::uint8_t r, g, b, shade;
    std::uint8_t sky, block, face, unused1;  // face: 1 + the Face the quad lies square to (0: not known)
};
static_assert(sizeof(MeshVertex) == 20);
inline constexpr int kMeshScale = 1024;

// A mesh's vertices until they are in the GPU's buffer: pages of 512 (a whole number of quads, so a quad's 4 are always side by side). A vector that
// doubled as a section's mesh grew wanted ever bigger blocks, and the Wii's heap, in pieces, often had none: the mesh failed and was
// made again later. Only what the mesher, packMesh and the upload use.
template <class Vertex>
class VertexPages {
public:
    static constexpr std::size_t kPage = 512;
    void push_back(const Vertex& v) {
        if (size_ % kPage == 0) pages_.push_back(std::make_unique<Vertex[]>(kPage));
        pages_[size_ / kPage][size_ % kPage] = v;
        ++size_;
    }
    [[nodiscard]] std::size_t size() const { return size_; }
    [[nodiscard]] bool empty() const { return size_ == 0; }
    Vertex& operator[](std::size_t i) { return pages_[i / kPage][i % kPage]; }
    const Vertex& operator[](std::size_t i) const { return pages_[i / kPage][i % kPage]; }
    template <class L, class V>
    struct Iter {
        L* list;
        std::size_t i;
        V& operator*() const { return (*list)[i]; }
        Iter& operator++() {
            ++i;
            return *this;
        }
        bool operator!=(const Iter& o) const { return i != o.i; }
    };
    [[nodiscard]] Iter<const VertexPages, const Vertex> begin() const { return {this, 0}; }
    [[nodiscard]] Iter<const VertexPages, const Vertex> end() const { return {this, size_}; }
    Iter<VertexPages, Vertex> begin() { return {this, 0}; }
    Iter<VertexPages, Vertex> end() { return {this, size_}; }

private:
    std::vector<std::unique_ptr<Vertex[]>> pages_;
    std::size_t size_ = 0;
};
using MeshList = VertexPages<MeshVertex>;

// Which faces of a section can see each other through it, for occlusion culling. The six faces are numbered west (-x), east (+x), down (-y),
// up (+y), north (-z), south (+z), so that the opposite of face f is f ^ 1. Bit (a * 6 + b) is set when a path of cells that do not block sight
// leads from face a to face b. A section that is not known yet counts as open (everything is connected: nothing is hidden behind it).
inline constexpr std::uint64_t kVisibilityOpen = [] {
    std::uint64_t mask = 0;
    for (int a = 0; a < 6; ++a) {
        for (int b = 0; b < 6; ++b) {
            if (a != b) mask |= 1ull << (a * 6 + b);
        }
    }
    return mask;
}();

// The triangles of one section, one list per way of drawing; four vertices per quad (the index list is the same for
// every quad and is shared).
struct SectionMesh {
    MeshList opaque;
    MeshList cutout;
    MeshList translucent;
    // True if the section has leaf faces between two leaf blocks (hidden by nothing, kept by Fancy leaves): the faces the leaf level of
    // detail drops far away. Only sections with some are worth building again when the player comes near or goes far.
    bool leafInterior = false;
    // How the faces of this section connect (see kVisibilityOpen). Solid rock is 0, air is kVisibilityOpen.
    std::uint64_t visibility = kVisibilityOpen;
    // For each quad of the three lists, the way it faces: a Face (0..5) when it lies square to an axis, kAnyFacing (6) otherwise. The
    // renderer puts the quads of one direction together so that a section can skip the directions that turn away from the camera.
    std::vector<std::uint8_t> opaqueFace, cutoutFace, translucentFace;
    [[nodiscard]] bool empty() const { return opaque.empty() && cutout.empty() && translucent.empty(); }
    [[nodiscard]] std::size_t vertexCount() const { return opaque.size() + cutout.size() + translucent.size(); }
};

// A quad a block entity adds to its block from data the block's state does not hold (sign text, banner patterns), in block units of its
// cell, with its own colour; `glow` lights it fully (glowing sign text).
struct ExtraQuad {
    ModelQuad quad;
    std::uint32_t rgb = 0xFFFFFF;
    bool glow = false;
};
struct BlockExtra {
    int x = 0, y = 0, z = 0;  // the cell in the section, 0..15
    std::shared_ptr<const std::vector<ExtraQuad>> quads;
    bool replace = false;  // the block's own model is left out (the quads stand for it, or it is drawn each frame while it moves)
};

// The section and the 26 around it (index (dx+1) + (dy+1)*3 + (dz+1)*9), as the mesher needs to know what
// sits next to its border blocks. Null entries are air.
struct SectionNeighborhood {
    std::array<SectionPtr, 27> sections;
    std::array<std::shared_ptr<const BiomeGrid>, 9> biomes;  // the chunk of the section and the 8 around it, index (dx+1) + 3*(dz+1)
    std::array<std::shared_ptr<const ChunkLight>, 9> lights;  // their light (null: treated as full sky light)
    std::vector<BlockExtra> extras;  // the middle section's block entity quads
    [[nodiscard]] static constexpr int slot(int dx, int dy, int dz) { return (dx + 1) + (dy + 1) * 3 + (dz + 1) * 9; }
};

// Builds the quads of the middle section. `originX/Y/Z` is the block position of its corner (for tints and the choice
// between alternative models). Only faces that can be seen are made, and neighbouring cube faces with the same
// picture are merged into one quad.
// `plain` is for sections so far off that a pixel is about half a block: full cubes and leaves are of one colour, their pictures' average, and lit flat,
// so that faces beside each other merge, grass blocks too; the grass that grows on them is left out.
[[nodiscard]] SectionMesh meshSection(const SectionNeighborhood& around, const BlockRenderProvider& models, int originX, int originY,
                                      int originZ, bool smoothLighting = true, bool cutoutLeaves = true, bool leafLod = false, bool plain = false);

// The section's visibility (SectionMesh::visibility) alone, without meshing it: what cave culling needs to know before deciding
// whether the section is worth meshing at all. Null is air.
[[nodiscard]] std::uint64_t sectionVisibility(const SectionPtr& section);

// Collects the neighbourhood of a section from a level. Below the world is solid bedrock, above it air.
[[nodiscard]] SectionNeighborhood snapshotNeighborhood(const Level& level, int chunkX, int sectionIndex, int chunkZ);

// How many quads a mesh with this many vertices has.
[[nodiscard]] constexpr std::size_t quadCount(std::size_t vertexCount) { return vertexCount / 4; }

}  // namespace falcon
