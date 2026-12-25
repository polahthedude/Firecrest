#pragma once

// Small things the parts of WorldRenderer share (world_renderer*.cpp).
#include "falcon/gfx/gl.hpp"
#include "falcon/world/mesher.hpp"
#include "falcon/util/console.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <vector>

namespace falcon {

// Which of the new ways of doing things are on. Each can be turned off with an environment variable, to compare the picture and the speed.
inline bool optionOff(const char* name) { return std::getenv(name) != nullptr; }

// The attribute layout of a MeshVertex for the vertex array and array buffer that are bound.
// The world's vertex on the GPU: 16 bytes (the mesher's MeshVertex is 20), with nothing lost that shows.
//   x, y, z, u, v  as the mesher made them (1/1024 of a block, of a texture repeat)
//   extra          the texture layer (12 bits) | the low 4 bits of the sky light << 12
//   r, g, b        the tint times the shade (the shader multiplied them anyway: at most 1/255 of rounding)
//   a              the top 2 bits of the sky light | the block light << 2
// The light is kept in 1/60 steps (0..60): smooth light is the sum of four levels (0..15 each), flat light a level times four, so
// every value the mesher makes fits exactly. The face direction is not kept: the carried light finds it from screen derivatives.
struct PackedVertex {
    std::int16_t x, y, z, u;
    std::int16_t v;
    std::uint16_t extra;
    std::uint8_t r, g, b, a;
};
static_assert(sizeof(PackedVertex) == 16);
inline constexpr int kMaxPackedLayer = 4095;

[[nodiscard]] inline PackedVertex packVertex(const MeshVertex& m) {
    const auto sixtieths = [](int v255) { return static_cast<unsigned>((v255 * 60 + 127) / 255); };  // 0..255 -> 0..60
    const auto shaded = [&](int c) { return static_cast<std::uint8_t>((c * m.shade + 127) / 255); };
    const unsigned sky = sixtieths(m.sky), block = sixtieths(m.block);
    // ponytail: a layer past 4095 (a resource pack with that many block and item pictures) draws the last one; widen extra if it happens.
    const auto layer = static_cast<unsigned>(std::clamp<int>(m.layer, 0, kMaxPackedLayer));
    return {m.x, m.y, m.z, m.u, m.v, static_cast<std::uint16_t>(layer | (sky & 15u) << 12), shaded(m.r), shaded(m.g), shaded(m.b),
            static_cast<std::uint8_t>(sky >> 4 | block << 2)};
}

inline void bindVertexLayout() {
    // x, y, z, u (4 shorts), v and extra (2 shorts: extra is read as a signed short and set right in the shader), r, g, b, a (normalised bytes)
    gl::EnableVertexAttribArray(0);
    gl::VertexAttribPointer(0, 4, gl::SHORT, 0, sizeof(PackedVertex), nullptr);
    gl::EnableVertexAttribArray(1);
    gl::VertexAttribPointer(1, 2, gl::SHORT, 0, sizeof(PackedVertex), reinterpret_cast<const void*>(8));
    gl::EnableVertexAttribArray(2);
    gl::VertexAttribPointer(2, 4, gl::UNSIGNED_BYTE, 1, sizeof(PackedVertex), reinterpret_cast<const void*>(12));
}


// The most quads one section's mesh may hold (the shared index list covers this many).
inline constexpr std::size_t kMaxQuadsPerSection = 4096 * 12;

// The plains sky: pale haze at the horizon, blue overhead (the game's daytime colours).
inline constexpr float kHorizon[3] = {0.753f, 0.847f, 1.0f};

inline constexpr float kZenith[3] = {0.471f, 0.655f, 1.0f};

// Puts the three lists of a mesh into one vertex array (opaque, cutout, translucent) and counts each. A mesh is never
// longer than the shared index list can address. The opaque and cutout quads are put in order of the way they face (east, west, up, down,
// south, north, then the ones at other angles) and each direction counted, so that the draw can leave out the directions that turn away
// from the camera: a face seen from behind is thrown away by the back-face culling anyway, after the vertex work has been done.
// The directions in `leaveOut` (a bit each) are not kept at all; result.leftOut says which of them had any.
template <typename Result>
void packMesh(Result& result, SectionMesh&& mesh, unsigned leaveOut = 0) {
    std::size_t room = kMaxQuadsPerSection * 4;
    const auto take = [&](MeshList& list) {
        const std::size_t n = std::min(list.size(), room) / 4 * 4;
        for (std::size_t i = 0; i < n; ++i) result.vertices.push_back(packVertex(list[i]));
        room -= n;
        return static_cast<int>(n);
    };
    const auto takeSorted = [&](MeshList& list, const std::vector<std::uint8_t>& faces, std::array<int, kFacingGroups>& groups) {
        const std::size_t quads = list.size() / 4;
        const bool tagged = faces.size() == quads;
        std::array<std::size_t, kFacingGroups> count{};
        for (std::size_t q = 0; q < quads; ++q) ++count[tagged ? std::min<std::size_t>(faces[q], kFacingGroups - 1) : kFacingGroups - 1];
        std::size_t kept = 0;
        for (std::size_t g = 0; g < kFacingGroups; ++g) {
            if (count[g] > 0 && (leaveOut >> g & 1u) != 0) {
                result.leftOut |= 1u << g;
                count[g] = 0;
            }
            kept += count[g] * 4;
        }
        // Packed straight from the list, a direction at a time (a sorted copy of it was one more big block per mesh: the Wii's heap went to holes).
        const std::size_t n = std::min(kept, room) / 4 * 4;
        std::size_t emitted = 0;
        for (std::size_t g = 0; g < kFacingGroups && emitted < n; ++g) {
            if (count[g] == 0) continue;
            const auto face = static_cast<std::uint8_t>(g < static_cast<std::size_t>(kFaceCount) ? g + 1 : 0);  // (the shader's carried-light lookup)
            for (std::size_t q = 0; q < quads && emitted < n; ++q) {
                if ((tagged ? std::min<std::size_t>(faces[q], kFacingGroups - 1) : kFacingGroups - 1) != g) continue;
                for (std::size_t i = 0; i < 4; ++i) {
                    MeshVertex v = list[q * 4 + i];
                    v.face = face;
                    result.vertices.push_back(packVertex(v));
                }
                emitted += 4;
            }
        }
        room -= n;
        const int taken = static_cast<int>(n);
        // (If the list was cut short at the end, the last directions lose their share.)
        std::size_t left = static_cast<std::size_t>(taken);
        for (std::size_t g = 0; g < kFacingGroups; ++g) {
            const std::size_t verts = std::min(count[g] * 4, left);
            groups[g] = static_cast<int>(verts);
            left -= verts;
        }
        return taken;
    };
    result.opaqueVertices = takeSorted(mesh.opaque, mesh.opaqueFace, result.opaqueGroups);
    result.cutoutVertices = takeSorted(mesh.cutout, mesh.cutoutFace, result.cutoutGroups);
    result.translucentVertices = take(mesh.translucent);
}

// Vertices moved down in one buffer (bound to both copy targets). GL forbids a copy that overlaps itself, so: pieces no longer than the way they
// go. The Wii's copy is a memmove, and a small hole made thousands of pieces there.
inline void moveDown(std::uint32_t from, std::uint32_t to, std::uint32_t verts) {
#ifdef FALCON_CONSOLE
    const std::uint32_t piece = verts;
#else
    const std::uint32_t piece = from - to;
#endif
    for (std::uint32_t k = 0; piece > 0 && from > to && k < verts; k += piece) {
        gl::CopyBufferSubData(gl::COPY_READ_BUFFER, gl::COPY_WRITE_BUFFER, static_cast<gl::GLintptr>(from + k) * sizeof(PackedVertex),
                              static_cast<gl::GLintptr>(to + k) * sizeof(PackedVertex), static_cast<gl::GLsizeiptr>(std::min(piece, verts - k)) * sizeof(PackedVertex));
    }
}

}  // namespace falcon
