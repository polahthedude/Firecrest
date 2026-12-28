// The game's OpenGL calls drawn with the Wii's GX (phase 2 of the port). The game's code stays as it is: these functions take the
// places of OpenGL's in the gl:: table (platform_wii.cpp's load() puts them there) and do what each call does in OpenGL, as far
// as the Wii's fixed pipeline can.
//
// A program is known by the "// vk: <name>" line its shaders carry (the Vulkan backend reads the same line), and each program the
// Wii knows is a GX set-up of its own: gui (the menus, the HUD, text: a picture times a colour, with an alpha cut-off), panorama
// (the title screen's cube map), world (the blocks, particles, held items), sky, entity and arm (models), lines and cracks.
// A draw with any other program is skipped (and counted: the log says how many), as is any draw into a frame buffer object.
#include "frame_times.hpp"
#include "falcon/gfx/gl.hpp"

#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <malloc.h>
#include <new>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unistd.h>
#include <unordered_set>
#include <vector>

namespace falcon::wii {

namespace {

using namespace falcon::gl;

// ---- textures: GX's RGB5A3 (4x4 tiles of 32 bytes, a big-endian 16-bit texel each: 1 rrrrr ggggg bbbbb where opaque, else 0 aaa rrrr gggg bbbb) ----
// Half the memory of RGBA8 (the game's own pictures would not fit beside it), at 5 bits a colour where opaque and 4 + 3 bits of alpha where not.
// GX takes 1024 x 1024 at most: a bigger picture is kept at half its size (or a quarter ...), every other texel of it, nearest.
struct Texture {
    u8* data = nullptr;
    int width = 0, height = 0;  // as kept
    int shift = 0;              // how many halvings from the game's size
    bool linear = false;
    bool repeatS = false, repeatT = false;
    unsigned version = 0;       // counts the changes to the picture
    int levels = 1;             // mip levels it has room for: each after the one before in the same buffer, GX's layout (a level is at least one tile)
    unsigned filled = 1;        // which levels have had pixels (bit per level)
    int maxLevel = 1000;        // TEXTURE_MAX_LEVEL (the Mipmap Levels option)
    int anisotropy = 1;         // TEXTURE_MAX_ANISOTROPY (Texture Filtering)
    // A big picture changed a part at a time (the item icons' atlas): Dolphin's texture cache (its default, "fast" accuracy) checks 128
    // samples of a picture for changes, and a new 32 x 32 icon in a 1024 x 256 atlas mostly went unseen: the icon was not drawn until
    // something else changed it. Such a picture lives in a block with room to slide: changed, it moves 32 bytes along before its next
    // draw, and a picture at a new address is one Dolphin reads afresh. (block: what was allocated; null when data is the block itself.)
    u8* block = nullptr;
    int slide = 0;
    bool moved = false;
    bool whole = false;  // came in one piece, not a part at a time
    long parkedAt = -1;  // where in kParkedFile its pixels are, unchanged since (parkPictures); -1: not there
    bool grey = false;  // kept as IA8, a grey and an alpha of 8 bits each: soft-edged grey pictures (the vignette), which RGB5A3's 3 bits of alpha band
};
constexpr int kSlides = 64;  // ponytail: 2 KB of room; a slot comes round again after 64 changes, by then long gone from Dolphin's cache
void release(Texture& t) {
    std::free(t.block != nullptr ? t.block : t.data);
    t.block = t.data = nullptr;
}
// ---- frames in flight ----
// Three frame buffers: one on the TV, one waiting for its retrace, one being drawn. The CPU goes on with the next frame while the GPU
// draws the last one, and a frame that takes longer than a retrace is made up for by the one in hand; with two buffers, and the CPU
// waiting for both the GPU and the TV, a frame of 17 ms was shown for 33.
// Counts: frames given to the GPU, finished by it (its draw sync token), put on the TV (the retrace interrupt).
volatile u32 framesMade = 0, framesDrawn = 0, framesShown = 0;
// Before memory the GPU may still be reading for the frame before (a mesh, a display list) is written or freed.
void waitForGpu() {
    if (framesDrawn != framesMade) GX_DrawDone();
}
// Counted up by every change of the state a world draw is set up from, so that the next section's draw knows it still stands.
unsigned stateSerial = 0;
const float* worldOffset = nullptr;  // (the section's place, uOffset, of the world program last set up: its change is no change of the rest)
void leaveWorld();

std::unordered_map<GLuint, Texture> textures;
std::array<GLuint, 8> bound{};  // the TEXTURE_2D of each unit
unsigned activeUnit = 0;
bool texturesChanged = false;

std::size_t levelBytes(int width, int height) { return static_cast<std::size_t>((width + 3) / 4) * ((height + 3) / 4) * 32; }
std::size_t levelOffset(const Texture& t, int level) {
    std::size_t at = 0;
    for (int l = 0; l < level; ++l) at += levelBytes(std::max(t.width >> l, 1), std::max(t.height >> l, 1));
    return at;
}
// The mip levels the picture can be drawn with: those filled from the base up.
int usableLevels(const Texture& t) {
    int n = 0;
    while (n < t.levels && n <= t.maxLevel && (t.filled >> n & 1u)) ++n;
    return std::max(n, 1);
}

u16* texelAt(u8* data, int width, int x, int y) {
    const int tilesWide = (width + 3) / 4;
    return reinterpret_cast<u16*>(data + ((y / 4) * tilesWide + x / 4) * 32) + (y % 4) * 4 + x % 4;
}
u16* texelAt(const Texture& t, int x, int y) { return texelAt(t.data, t.width, x, y); }

void putTexel(u16* at, const u8* rgba) {
    *at = rgba[3] >= 0xE0 ? static_cast<u16>(0x8000 | (rgba[0] >> 3) << 10 | (rgba[1] >> 3) << 5 | rgba[2] >> 3)
                                        : static_cast<u16>((rgba[3] >> 5) << 12 | (rgba[0] >> 4) << 8 | (rgba[1] >> 4) << 4 | rgba[2] >> 4);
}
void putTexel(Texture& t, int x, int y, const u8* rgba) {
    if (t.grey) *texelAt(t, x, y) = static_cast<u16>(rgba[3] << 8 | rgba[1]);
    else putTexel(texelAt(t, x, y), rgba);
}
// Whether a picture is a big one of greys with soft edges.
bool softGrey(const u8* rgba, int width, int height) {
    if (width < 128 || height < 128) return false;
    bool soft = false;
    for (const u8* end = rgba + static_cast<std::size_t>(width) * height * 4; rgba != end; rgba += 4) {
        if (rgba[3] == 0) continue;
        if (std::max({rgba[0], rgba[1], rgba[2]}) - std::min({rgba[0], rgba[1], rgba[2]}) > 8) return false;
        soft = soft || rgba[3] != 255;
    }
    return soft;
}

void getTexel(const Texture& t, int x, int y, float rgb[3]) {
    const u16 v = *texelAt(t, x, y);
    if (t.grey) {
        rgb[0] = rgb[1] = rgb[2] = (v & 255) / 255.0f;
        return;
    }
    if (v & 0x8000) {
        for (int k = 0; k < 3; ++k) rgb[k] = ((v >> (10 - 5 * k)) & 31) / 31.0f;
    } else {
        for (int k = 0; k < 3; ++k) rgb[k] = ((v >> (8 - 4 * k)) & 15) / 15.0f;
    }
}

std::size_t textureBytes(const Texture& t) { return levelOffset(t, t.levels); }

// A 2D texture array (the blocks' pictures): each layer a picture of its own, since GX has no arrays. A draw changes picture where the
// layer changes, and each layer repeats on its own (the mesher's merged faces repeat a picture across a run of blocks).
struct TextureArray {
    std::vector<Texture> layers;
};
std::unordered_map<GLuint, TextureArray> textureArrays;
std::array<GLuint, 8> boundArray{};

// A cube map: its six faces as pictures of their own, at most 256 a side (the menus' panorama: 6 x 1024 x 1024 would be 24 MB).
struct CubeMap {
    std::array<Texture, 6> faces;
};
std::unordered_map<GLuint, CubeMap> cubeMaps;
std::array<GLuint, 8> boundCube{};

bool allocate(Texture& t) {
    const bool slides = t.width * t.height > 256 * 256;  // (a big one: see Texture::block)
    const std::size_t bytes = textureBytes(t) + (slides ? kSlides * 32 : 0);
    t.data = static_cast<u8*>(memalign(32, bytes));
    if (const std::new_handler handler = std::get_new_handler(); t.data == nullptr && handler != nullptr) {
        try {
            handler();  // (the main thread's reserve, game.cpp: a picture that finds no room stays undrawn for good)
            t.data = static_cast<u8*>(memalign(32, bytes));
        } catch (const std::bad_alloc&) {
        }
    }
    t.block = slides ? t.data : nullptr;
    t.slide = 0;
    if (t.data == nullptr) {
        std::printf("[gx] no memory for a %dx%d texture\n", t.width, t.height);
        return false;
    }
    std::memset(t.data, 0, textureBytes(t));
    return true;
}

// Pictures only the title has use for, kept on the card while a world is played. In GX's own form: decoding their PNGs again wants 4 MB in one piece.
constexpr const char* kParkedFile = "sd:/falcon/cache/pictures.bin";
bool park(Texture& t, std::FILE*& file, long& end) {
    if (t.data == nullptr) return true;
    if (t.parkedAt < 0) {
        if (end < 0) return false;  // (a write failed before)
        if (file == nullptr && (file = std::fopen(kParkedFile, end == 0 ? "wb" : "ab")) == nullptr) return false;
        if (std::fwrite(t.data, 1, textureBytes(t), file) != textureBytes(t) || std::fflush(file) != 0 || fsync(fileno(file)) != 0) return false;
        t.parkedAt = end;
        end += static_cast<long>(textureBytes(t));
    }
    release(t);
    return true;
}
// Back from the card for a draw. (No memory, or the card is out: not drawn, and tried again at the next.)
bool unpark(Texture& t) {
    std::FILE* f = std::fopen(kParkedFile, "rb");
    if (f == nullptr) return false;
    const bool read = allocate(t) && std::fseek(f, t.parkedAt, SEEK_SET) == 0 && std::fread(t.data, 1, textureBytes(t), f) == textureBytes(t);
    std::fclose(f);
    if (!read) {
        release(t);
        return false;
    }
    DCFlushRange(t.data, textureBytes(t));
    texturesChanged = true;
    return true;
}

void upload(Texture& t, GLsizei width, GLsizei height, GLenum format, GLenum type, const void* pixels, int largest) {
    ++stateSerial;
    GX_DrawDone();  // (the GPU may still be reading the old picture)
    release(t);
    t.parkedAt = -1;
    t.whole = pixels != nullptr;
    t.shift = 0;
    t.levels = 1;
    t.filled = 1;
    while ((width >> t.shift) > largest || (height >> t.shift) > largest) ++t.shift;
    t.width = std::max(width >> t.shift, 1);
    t.height = std::max(height >> t.shift, 1);
    t.data = nullptr;
    t.grey = pixels != nullptr && format == RGBA && type == UNSIGNED_BYTE && softGrey(static_cast<const u8*>(pixels), width, height);
    // A picture with no pixels yet takes no memory until some arrive (subImage): render targets get none at all, since nothing is drawn into them here.
    if (pixels == nullptr || format != RGBA || (type != UNSIGNED_BYTE && type != FLOAT)) return;
    if (!allocate(t)) return;
    {  // (FLOAT: the world's light map)
        for (int y = 0; y < t.height; ++y) {
            for (int x = 0; x < t.width; ++x) {
                const std::size_t at = ((static_cast<std::size_t>(y) << t.shift) * width + (static_cast<std::size_t>(x) << t.shift)) * 4;
                u8 rgba[4];
                for (int k = 0; k < 4; ++k)
                    rgba[k] = type == FLOAT ? static_cast<u8>(std::clamp(static_cast<const float*>(pixels)[at + k], 0.0f, 1.0f) * 255.0f + 0.5f) : static_cast<const u8*>(pixels)[at + k];
                putTexel(t, x, y, rgba);
            }
        }
    }
    DCFlushRange(t.data, textureBytes(t));
    texturesChanged = true;
    ++t.version;
}

// ponytail: written where it is, though the frame before may still be drawing with it: at worst one frame shows a moving picture (water,
// fire) part old, part new. Waiting for the GPU here would do so at every step of every moving picture.
void subImage(Texture& t, GLint x0, GLint y0, GLsizei width, GLsizei height, const u8* src, int level = 0) {
    ++stateSerial;
    if (t.data == nullptr && (t.width == 0 || !(t.parkedAt >= 0 ? unpark(t) : allocate(t)))) return;
    t.parkedAt = -1;
    if (level > 0) {  // a mip level (only of a picture kept at its own size)
        if (level >= t.levels || t.shift != 0) return;
        u8* base = t.data + levelOffset(t, level);
        const int lw = std::max(t.width >> level, 1), lh = std::max(t.height >> level, 1);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                if (x0 + x < lw && y0 + y < lh) putTexel(texelAt(base, lw, x0 + x, y0 + y), src + (static_cast<std::size_t>(y) * width + x) * 4);
        t.filled |= 1u << level;
        DCFlushRange(t.data, textureBytes(t));
        texturesChanged = true;
        ++t.version;
        return;
    }
    const int step = 1 << t.shift;
    for (int y = 0; y < height; ++y) {
        if ((y0 + y) % step != 0) continue;
        for (int x = 0; x < width; ++x) {
            if ((x0 + x) % step != 0) continue;
            const int tx = (x0 + x) >> t.shift, ty = (y0 + y) >> t.shift;
            if (tx < t.width && ty < t.height) putTexel(t, tx, ty, src + (static_cast<std::size_t>(y) * width + x) * 4);
        }
    }
    // (only the rows of tiles that changed: a new icon is 64 KB of the atlas's 512)
    const int first = std::min(y0 >> t.shift, t.height - 1) / 4, last = std::min((y0 + std::max(height, 1) - 1) >> t.shift, t.height - 1) / 4;
    const std::size_t row = levelBytes(t.width, 4);
    DCFlushRange(t.data + row * first, static_cast<u32>(row * (last - first + 1)));
    texturesChanged = true;
    ++t.version;
    t.moved = t.block != nullptr;
}

// An array's mip levels (the game's own, from texSubImage3D) are kept after each layer's base level, as GX takes them: a level's
// texImage3D before any pixels makes the room (the layers' buffers are made when their first pixels come).
void unresolvePictures();
void APIENTRY texImage3D(GLenum target, GLint level, GLint, GLsizei width, GLsizei height, GLsizei depth, GLint, GLenum format, GLenum type, const void* pixels) {
    if (target != TEXTURE_2D_ARRAY) return;
    if (level > 0) {
        for (Texture& layer : textureArrays[boundArray[activeUnit]].layers) {
            if (layer.data == nullptr && layer.shift == 0 && level < 8 && std::max(layer.width >> level, 1) == width && std::max(layer.height >> level, 1) == height) {
                layer.levels = std::max(layer.levels, level + 1);
            }
        }
        return;
    }
    TextureArray& a = textureArrays[boundArray[activeUnit]];
    unresolvePictures();  // (the layers' buffers go: the world's quads hold their addresses)
    a.layers.resize(static_cast<std::size_t>(depth));
    const std::size_t layerBytes = static_cast<std::size_t>(width) * height * 4;
    for (GLsizei i = 0; i < depth; ++i)
        upload(a.layers[static_cast<std::size_t>(i)], width, height, format, type, pixels != nullptr ? static_cast<const u8*>(pixels) + layerBytes * i : nullptr, 1024);
}
void APIENTRY texSubImage3D(GLenum target, GLint level, GLint x0, GLint y0, GLint z0, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type,
                            const void* pixels) {
    if (target != TEXTURE_2D_ARRAY || level < 0 || format != RGBA || type != UNSIGNED_BYTE || pixels == nullptr) return;
    auto it = textureArrays.find(boundArray[activeUnit]);
    if (it == textureArrays.end()) return;
    const std::size_t layerBytes = static_cast<std::size_t>(width) * height * 4;
    for (GLsizei i = 0; i < depth; ++i) {
        const auto layer = static_cast<std::size_t>(z0 + i);
        if (layer < it->second.layers.size()) subImage(it->second.layers[layer], x0, y0, width, height, static_cast<const u8*>(pixels) + layerBytes * i, level);
    }
}

void APIENTRY texImage2D(GLenum target, GLint level, GLint, GLsizei width, GLsizei height, GLint, GLenum format, GLenum type, const void* pixels) {
    if (level != 0) return;  // (mipmap levels: not yet)
    if (target == TEXTURE_2D) upload(textures[bound[activeUnit]], width, height, format, type, pixels, 1024);
    if (target >= TEXTURE_CUBE_MAP_POSITIVE_X && target < TEXTURE_CUBE_MAP_POSITIVE_X + 6)
        upload(cubeMaps[boundCube[activeUnit]].faces[target - TEXTURE_CUBE_MAP_POSITIVE_X], width, height, format, type, pixels, 256);
}

void APIENTRY texSubImage2D(GLenum target, GLint level, GLint x0, GLint y0, GLsizei width, GLsizei height, GLenum format, GLenum type, const void* pixels) {
    if (target != TEXTURE_2D || level != 0 || format != RGBA || type != UNSIGNED_BYTE || pixels == nullptr) return;
    if (auto it = textures.find(bound[activeUnit]); it != textures.end()) subImage(it->second, x0, y0, width, height, static_cast<const u8*>(pixels));
}

void setParameter(Texture& t, GLenum name, GLint value) {
    ++stateSerial;
    if (name == TEXTURE_MAG_FILTER) t.linear = value == static_cast<GLint>(LINEAR);
    if (name == TEXTURE_WRAP_S) t.repeatS = value == static_cast<GLint>(REPEAT);
    if (name == TEXTURE_WRAP_T) t.repeatT = value == static_cast<GLint>(REPEAT);
    if (name == TEXTURE_MAX_LEVEL) t.maxLevel = value;
    if (name == TEXTURE_MAX_ANISOTROPY) t.anisotropy = value;
}
void APIENTRY texParameteri(GLenum target, GLenum name, GLint value) {
    if (target == TEXTURE_2D) setParameter(textures[bound[activeUnit]], name, value);
    if (target == TEXTURE_CUBE_MAP)
        for (Texture& face : cubeMaps[boundCube[activeUnit]].faces) setParameter(face, name, value);
    if (target == TEXTURE_2D_ARRAY)
        for (Texture& layer : textureArrays[boundArray[activeUnit]].layers) setParameter(layer, name, value);
}

void APIENTRY bindTexture(GLenum target, GLuint name) {
    ++stateSerial;
    if (target == TEXTURE_2D) bound[activeUnit] = name;
    if (target == TEXTURE_CUBE_MAP) boundCube[activeUnit] = name;
    if (target == TEXTURE_2D_ARRAY) boundArray[activeUnit] = name;
}
void APIENTRY activeTexture(GLenum unit) { activeUnit = std::min<unsigned>(unit - TEXTURE0, bound.size() - 1); }

void APIENTRY deleteTextures(GLsizei n, const GLuint* names) {
    ++stateSerial;
    GX_DrawDone();
    for (GLsizei i = 0; i < n; ++i) {
        if (auto it = textures.find(names[i]); it != textures.end()) {
            release(it->second);
            textures.erase(it);
        }
        if (auto it = cubeMaps.find(names[i]); it != cubeMaps.end()) {
            for (Texture& face : it->second.faces) std::free(face.data);
            cubeMaps.erase(it);
        }
        if (auto it = textureArrays.find(names[i]); it != textureArrays.end()) {
            unresolvePictures();  // (the world's quads hold the layers' addresses: the block pictures' array is made anew when it fills up)
            for (Texture& layer : it->second.layers) std::free(layer.data);
            textureArrays.erase(it);
        }
        for (GLuint& b : bound)
            if (b == names[i]) b = 0;
    }
}

// ---- buffers and vertex arrays: kept as bytes, read when drawn ----
// (32-byte aligned: the world's quads are called from them as GX display lists)
template <class T>
struct Align32 {
    using value_type = T;
    Align32() = default;
    template <class U>
    Align32(const Align32<U>&) {}
    T* allocate(std::size_t n) {
        void* p = memalign(32, n * sizeof(T));
        if (p == nullptr) throw std::bad_alloc();
        return static_cast<T*>(p);
    }
    void deallocate(T* p, std::size_t) { std::free(p); }
    template <class U>
    void construct(U* p) { ::new (static_cast<void*>(p)) U; }  // (resize leaves new bytes as they are: they are written over at once)
    template <class U, class V>
    void construct(U* p, V&& v) { ::new (static_cast<void*>(p)) U(std::forward<V>(v)); }
    bool operator==(const Align32&) const { return true; }
    bool operator!=(const Align32&) const { return false; }
};
using Bytes = std::vector<u8, Align32<u8>>;
std::unordered_map<GLuint, Bytes> buffers;
GLuint arrayBuffer = 0;
struct Attribute {
    bool on = false;
    GLint size = 4;
    GLenum type = FLOAT;
    bool normalized = false;
    GLsizei stride = 0;
    std::uintptr_t offset = 0;
    GLuint buffer = 0;
};
struct VertexArray {
    std::array<Attribute, 8> attributes;
    GLuint elements = 0;
};
std::unordered_map<GLuint, VertexArray> vertexArrays;
GLuint vertexArray = 0;

std::unordered_map<GLenum, GLuint> otherBuffers;  // (COPY_READ_BUFFER, COPY_WRITE_BUFFER, ...)

// The far terrain's tiles (render/far_terrain.hpp) as GX display lists, made from their buffer at the first draw after it was written.
struct FarList {
    void* list = nullptr;
    u32 size = 0;
    bool textured = false, resolved = false;
    // (textured) the quads in groups of one picture: where each group's picture address is set, and the picture (-2: the grass mosaic, the texture on unit 1)
    std::vector<std::pair<u32, s16>> groups;
    u32 split = 0;  // (textured) the bytes of the mosaic's groups, first in the list (drawn with a picture of their own size)
};
std::unordered_map<GLuint, FarList> farLists;
void dropFarList(GLuint buffer) {
    if (auto it = farLists.find(buffer); it != farLists.end()) {
        GX_DrawDone();  // (the GPU may still be reading it, from the frame before: freed under it, it hung the Wii)
        std::free(it->second.list);
        farLists.erase(it);
    }
}

// The world's meshes are drawn from their own buffers: a draw's quads (the arena's PackedVertex, 64 bytes a quad) are rewritten where
// they are, the first time, as a GX display list of the same 64 bytes, and the range is called. The quad's list: TX_SETIMAGE3_I0 (its
// picture's address, a BP write of 5 bytes), GX_QUADS in GX_VTXFMT2, and 4 corners of 14 bytes: position (s16, 1/1024ths), tint
// (RGB565), texture (s16, 1/1024ths), and the light as texture 1 (u8 sky + 2 and block + 2 in sixty-fourths: the light map's texel
// centres, so texture map 1 is the light map looked up per pixel, as GL does). No copy of the mesh is kept besides, and new light
// needs nothing made again. A write into a buffer marks its bytes (`unread`) to be looked at when next drawn; a rewritten quad is
// known by its bytes (isListQuad) and left as it is.
// ponytail: the tint at 5-6 bits a colour, and no carried light (dynamic lights) on the Wii: a list of its own would hold them.
std::unordered_set<GLuint> listBuffers;  // the buffers drawn so
std::unordered_map<GLuint, std::map<std::size_t, std::size_t>> unread;  // per buffer: from -> to, apart
void markUnread(GLuint buffer, std::size_t from, std::size_t to) {
    if (listBuffers.count(buffer) == 0) return;
    auto& m = unread[buffer];
    auto it = m.upper_bound(from);
    if (it != m.begin() && std::prev(it)->second >= from) --it;
    while (it != m.end() && it->first <= to) {
        from = std::min(from, it->first), to = std::max(to, it->second);
        it = m.erase(it);
    }
    m.emplace(from, to);
}
// Whether [from, to) has unread bytes: they are then taken off (the caller reads them).
bool takeUnread(GLuint buffer, std::size_t from, std::size_t to) {
    auto b = unread.find(buffer);
    if (b == unread.end()) return false;
    auto& m = b->second;
    auto it = m.upper_bound(from);
    if (it != m.begin() && std::prev(it)->second > from) --it;
    if (it == m.end() || it->first >= to) return false;
    std::pair<std::size_t, std::size_t> before{0, 0}, after{0, 0};
    for (; it != m.end() && it->first < to; it = m.erase(it)) {
        if (it->first < from) before = {it->first, from};
        if (it->second > to) after = {to, it->second};
    }
    if (before.second != 0) m.emplace(before);
    if (after.second != 0) m.emplace(after);
    return true;
}
// (a PackedVertex quad never has these: corner 0's z would be 130/1024ths past a 256th and its u 4/1024ths)
bool isListQuad(const u8* q) { return q[5] == (GX_QUADS | GX_VTXFMT2) && q[6] == 0 && q[7] == 4 && (q[0] == 0x61 || q[0] == 0); }
// The quad at q as its list, and its picture's address in it: false while its layer has no picture (q[0] is then 0, the layer's
// number after it, and the quad must not be called).
bool makeListQuad(u8* q, const std::vector<Texture>& layers) {
    if (!isListQuad(q)) {
        u8 out[64];
        u16 extra;
        std::memcpy(&extra, q + 10, 2);
        const u32 layer = extra & 4095u;  // (the same at every corner of a quad)
        out[0] = 0;
        std::memcpy(out + 1, &layer, 4);
        out[5] = GX_QUADS | GX_VTXFMT2, out[6] = 0, out[7] = 4;
        for (int k = 0; k < 4; ++k) {
            const u8* v = q + k * 16;
            u8* o = out + 8 + k * 14;
            std::memcpy(o, v, 6);  // x, y, z
            const u16 tint = static_cast<u16>((v[12] >> 3) << 11 | (v[13] >> 2) << 5 | v[14] >> 3);
            o[6] = static_cast<u8>(tint >> 8), o[7] = static_cast<u8>(tint);
            std::memcpy(o + 8, v + 6, 4);  // u, v
            u16 e;
            std::memcpy(&e, v + 10, 2);
            o[12] = static_cast<u8>(std::min((e >> 12) + (v[15] & 3u) * 16u, 60u) + 2), o[13] = static_cast<u8>(std::min(v[15] >> 2, 60) + 2);
        }
        std::memcpy(q, out, 64);
    }
    if (q[0] == 0x61) return true;
    u32 layer;
    std::memcpy(&layer, q + 1, 4);
    if (layer >= layers.size() || layers[layer].data == nullptr) return false;
    const u32 bp = 0x94u << 24 | static_cast<u32>(MEM_VIRTUAL_TO_PHYSICAL(layers[layer].data)) >> 5;
    std::memcpy(q + 1, &bp, 4);
    q[0] = 0x61;  // (GX_LOAD_BP_REG)
    return true;
}
// When a texture array's buffers go, every rewritten quad holding one of their addresses gets its layer's number back instead (found
// again when it is next drawn): the inventory's item icons add block pictures, and a full array is replaced by a bigger one.
void unresolvePictures() {
    for (auto& [name, list] : farLists) list.resolved = !list.textured;  // (the far terrain's quads: their addresses set again at their next draw)
    std::unordered_map<u32, u32> layerOf;
    for (auto& [name, a] : textureArrays)
        for (std::size_t i = 0; i < a.layers.size(); ++i)
            if (a.layers[i].data != nullptr) layerOf[0x94u << 24 | static_cast<u32>(MEM_VIRTUAL_TO_PHYSICAL(a.layers[i].data)) >> 5] = static_cast<u32>(i);
    GX_DrawDone();  // (the GPU may be reading them)
    for (GLuint name : listBuffers) {
        Bytes& b = buffers[name];
        bool touched = false;
        for (std::size_t at = 0; at + 64 <= b.size(); at += 64) {
            u8* q = b.data() + at;
            if (!isListQuad(q) || q[0] != 0x61) continue;
            u32 bp;
            std::memcpy(&bp, q + 1, 4);
            const auto layer = layerOf.find(bp);
            const u32 n = layer != layerOf.end() ? layer->second : 0;
            q[0] = 0;
            std::memcpy(q + 1, &n, 4);
            touched = true;
        }
        if (touched) markUnread(name, 0, b.size());
    }
}
GLuint boundName(GLenum target) {
    if (target == ELEMENT_ARRAY_BUFFER) return vertexArrays[vertexArray].elements;
    if (target == ARRAY_BUFFER) return arrayBuffer;
    return otherBuffers[target];
}

Bytes& boundBuffer(GLenum target) {
    if (target == ELEMENT_ARRAY_BUFFER) return buffers[vertexArrays[vertexArray].elements];
    if (target == ARRAY_BUFFER) return buffers[arrayBuffer];
    return buffers[otherBuffers[target]];
}
void APIENTRY bindBuffer(GLenum target, GLuint name) {
    if (target == ARRAY_BUFFER) arrayBuffer = name;
    else if (target == ELEMENT_ARRAY_BUFFER) vertexArrays[vertexArray].elements = name;
    else otherBuffers[target] = name;
}
void APIENTRY copyBufferSubData(GLenum from, GLenum to, GLintptr readAt, GLintptr writeAt, GLsizeiptr size) {
    Bytes& source = boundBuffer(from);
    Bytes& destination = boundBuffer(to);
    if (static_cast<std::size_t>(readAt + size) <= source.size() && static_cast<std::size_t>(writeAt + size) <= destination.size()) {
        if (listBuffers.count(boundName(to)) != 0) waitForGpu();
        std::memmove(destination.data() + writeAt, source.data() + readAt, static_cast<std::size_t>(size));
        markUnread(boundName(to), static_cast<std::size_t>(writeAt), static_cast<std::size_t>(writeAt + size));
    }
}
// Index lists that are the world's quad pattern (quad n: 4n, 4n+1, 4n+2, 4n, 4n+2, 4n+3, as 32-bit indices) are not kept: their length
// is, and a draw works each index out (1.2 MB saved).
std::unordered_map<GLuint, std::size_t> quadIndexBuffers;
constexpr u32 kQuadCorner[6] = {0, 1, 2, 0, 2, 3};
bool isQuadPattern(const void* data, std::size_t bytes) {
    if (data == nullptr || bytes < 64 * 1024 || bytes % 24 != 0) return false;
    const auto* v = static_cast<const u32*>(data);
    for (std::size_t i = 0; i < bytes / 4; ++i)
        if (v[i] != i / 6 * 4 + kQuadCorner[i % 6]) return false;
    return true;
}

// The world's mesh buffer (6 MB at render distance 2) is kept when its world is left, for the next world's: after a long play the heap
// seldom had that much in one piece again (the third world opened failed). ponytail: one spare, kept only when no other big buffer is
// live (a world left, not a buffer grown into a new one); a big buffer it cannot hold frees it first.
// A smaller buffer gets all of it (after the Nether, up to ~2 MB more than the Overworld asked for at render distance 3).
constexpr std::size_t kSpareFrom = 2u << 20;
Bytes spare;
void letGo(GLuint name, Bytes& b) {  // b's storage freed, or kept as the spare
    if (b.capacity() >= kSpareFrom && spare.capacity() == 0 &&
        std::none_of(buffers.begin(), buffers.end(), [&](const auto& e) { return e.first != name && e.second.capacity() >= kSpareFrom; }))
        spare.swap(b);
    Bytes().swap(b);
}

void APIENTRY bufferData(GLenum target, GLsizeiptr size, const void* data, GLenum) {
    dropFarList(boundName(target));
    if (listBuffers.count(boundName(target)) != 0) waitForGpu();
    Bytes& b = boundBuffer(target);
    unread.erase(boundName(target));
    const GLuint name = target == ELEMENT_ARRAY_BUFFER ? vertexArrays[vertexArray].elements : 0;
    quadIndexBuffers.erase(name);
    if (static_cast<std::size_t>(size) > b.capacity() || size == 0) letGo(boundName(target), b);  // (the old storage goes before the new is made: both at once may not fit)
    if (static_cast<std::size_t>(size) >= kSpareFrom && static_cast<std::size_t>(size) > b.capacity()) {
        if (spare.capacity() >= static_cast<std::size_t>(size)) b.swap(spare);
        Bytes().swap(spare);
    }
    if (target == ELEMENT_ARRAY_BUFFER && isQuadPattern(data, static_cast<std::size_t>(size))) {
        quadIndexBuffers[name] = static_cast<std::size_t>(size) / 4;
        Bytes().swap(b);
    } else if (data != nullptr) {
        b.resize(static_cast<std::size_t>(size));  // (assign made a new buffer a byte at a time)
        std::memcpy(b.data(), data, static_cast<std::size_t>(size));
        markUnread(boundName(target), 0, b.size());
    } else {
        b.assign(static_cast<std::size_t>(size), 0);
    }
}
void APIENTRY bufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void* data) {
    Bytes& b = boundBuffer(target);
    if (static_cast<std::size_t>(offset + size) <= b.size()) {
        if (listBuffers.count(boundName(target)) != 0) waitForGpu();
        std::memcpy(b.data() + offset, data, static_cast<std::size_t>(size));
        markUnread(boundName(target), static_cast<std::size_t>(offset), static_cast<std::size_t>(offset + size));
    }
}
void APIENTRY deleteBuffers(GLsizei n, const GLuint* names) {
    for (GLsizei i = 0; i < n; ++i) {
        dropFarList(names[i]);
        unread.erase(names[i]);
        if (listBuffers.erase(names[i]) != 0) waitForGpu();
        if (auto b = buffers.find(names[i]); b != buffers.end()) letGo(names[i], b->second), buffers.erase(b);
        for (auto& [target, name] : otherBuffers)
            if (name == names[i]) name = 0;
    }
}
void APIENTRY bindVertexArray(GLuint name) { vertexArray = name; }
void APIENTRY deleteVertexArrays(GLsizei n, const GLuint* names) {
    for (GLsizei i = 0; i < n; ++i) vertexArrays.erase(names[i]);
}
void APIENTRY enableVertexAttribArray(GLuint index) {
    if (index < 8) vertexArrays[vertexArray].attributes[index].on = true;
}
void APIENTRY vertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void* offset) {
    if (index >= 8) return;
    Attribute& a = vertexArrays[vertexArray].attributes[index];
    a.size = size;
    a.type = type;
    a.normalized = normalized != 0;
    a.stride = stride;
    a.offset = reinterpret_cast<std::uintptr_t>(offset);
    a.buffer = arrayBuffer;
}

int typeBytes(GLenum type) { return type == FLOAT ? 4 : type == SHORT || type == UNSIGNED_SHORT ? 2 : 1; }

// Vertex `index` of an attribute, as the shader would see it (missing components 0, 0, 0, 1).
void readAttribute(const Attribute& a, int index, float out[4]) {
    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    auto it = buffers.find(a.buffer);
    if (!a.on || it == buffers.end()) return;
    const int stride = a.stride != 0 ? a.stride : a.size * typeBytes(a.type);
    const std::size_t at = a.offset + static_cast<std::size_t>(index) * stride;
    if (at + a.size * typeBytes(a.type) > it->second.size()) return;
    const u8* p = it->second.data() + at;
    for (int i = 0; i < a.size && i < 4; ++i) {
        switch (a.type) {
            case FLOAT: std::memcpy(&out[i], p + i * 4, 4); break;
            case UNSIGNED_BYTE: out[i] = a.normalized ? p[i] / 255.0f : p[i]; break;
            case SHORT: { s16 v; std::memcpy(&v, p + i * 2, 2); out[i] = a.normalized ? std::max(v / 32767.0f, -1.0f) : v; break; }
            case UNSIGNED_SHORT: { u16 v; std::memcpy(&v, p + i * 2, 2); out[i] = a.normalized ? v / 65535.0f : v; break; }
            default: { const auto v = static_cast<s8>(p[i]); out[i] = a.normalized ? std::max(v / 127.0f, -1.0f) : v; break; }  // (BYTE)
        }
    }
}

// An attribute read for many vertices: its buffer found once, and plain floats copied straight (anything else through readAttribute).
struct AttributeReader {
    const Attribute& a;
    const u8* base = nullptr;
    std::size_t stride = 0, end = 0;
    explicit AttributeReader(const Attribute& attribute) : a(attribute) {
        auto it = buffers.find(a.buffer);
        if (!a.on || a.type != FLOAT || a.size > 4 || it == buffers.end()) return;
        stride = a.stride != 0 ? static_cast<std::size_t>(a.stride) : static_cast<std::size_t>(a.size) * 4;
        base = it->second.data() + a.offset;
        end = it->second.size() >= a.offset + static_cast<std::size_t>(a.size) * 4 ? (it->second.size() - a.offset - static_cast<std::size_t>(a.size) * 4) / stride + 1 : 0;
    }
    void read(int index, float out[4]) const {
        if (base == nullptr) return readAttribute(a, index, out);
        out[0] = out[1] = out[2] = 0.0f;
        out[3] = 1.0f;
        if (index < 0 || static_cast<std::size_t>(index) >= end) return;
        const u8* from = base + static_cast<std::size_t>(index) * stride;
        switch (a.size) {  // (fixed sizes: inline copies, not a call each)
            case 1: std::memcpy(out, from, 4); break;
            case 2: std::memcpy(out, from, 8); break;
            case 3: std::memcpy(out, from, 12); break;
            default: std::memcpy(out, from, 16); break;
        }
    }
};

// ---- shaders and programs: known by their "// vk:" name; uniforms kept by name ----
enum class Kind { Unknown, Gui, Panorama, World, Sky, Entity, Lines, Cracks, Blur, Far };
std::unordered_map<GLuint, std::string> shaderNames;
struct Program {
    Kind kind = Kind::Unknown;
    std::string name;
    std::vector<std::string> uniformNames;
    std::vector<std::array<float, 16>> values;
    mutable std::vector<std::pair<const char*, int>> asked;  // (what uniform() answered, by where the name is: they are literals, asked for at every draw)
    int uniform(const char* n) const {
        for (const auto& [name, at] : asked)
            if (name == n) return at;
        int found = -1;
        for (std::size_t i = 0; i < uniformNames.size() && found < 0; ++i)
            if (uniformNames[i] == n) found = static_cast<int>(i);
        asked.emplace_back(n, found);
        return found;
    }
};
std::unordered_map<GLuint, Program> programs;
std::unordered_map<GLuint, std::vector<GLuint>> attached;
GLuint currentProgram = 0;

void APIENTRY shaderSource(GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lengths) {
    std::string source;
    for (GLsizei i = 0; i < count; ++i) source += lengths != nullptr && lengths[i] >= 0 ? std::string(strings[i], lengths[i]) : std::string(strings[i]);
    std::string& name = shaderNames[shader];
    name.clear();
    if (const std::size_t at = source.find("// vk:"); at != std::string::npos) {
        std::size_t from = at + 6;
        while (from < source.size() && source[from] == ' ') ++from;
        std::size_t to = from;
        while (to < source.size() && source[to] != '\n' && source[to] != '\r' && source[to] != ' ') ++to;
        name = source.substr(from, to - from);
    }
}
void APIENTRY deleteShader(GLuint shader) { shaderNames.erase(shader); }
void APIENTRY attachShader(GLuint program, GLuint shader) { attached[program].push_back(shader); }
void APIENTRY linkProgram(GLuint program) {
    Program& p = programs[program];
    for (GLuint s : attached[program]) {
        const std::string& n = shaderNames[s];
        if (n.size() > 5 && n.compare(n.size() - 5, 5, ".vert") == 0) p.name = n.substr(0, n.size() - 5);
    }
    attached.erase(program);
    p.kind = p.name == "gui" ? Kind::Gui : p.name == "panorama" ? Kind::Panorama : p.name == "world" ? Kind::World : p.name == "sky" ? Kind::Sky
           : p.name == "entity" || p.name == "arm" ? Kind::Entity : p.name == "lines" ? Kind::Lines : p.name == "cracks" ? Kind::Cracks : p.name == "blur" ? Kind::Blur
           : p.name == "far" ? Kind::Far : Kind::Unknown;
}
void APIENTRY deleteProgram(GLuint program) { programs.erase(program); }
void APIENTRY useProgram(GLuint program) { currentProgram = program, ++stateSerial; }
GLint APIENTRY getUniformLocation(GLuint program, const GLchar* name) {
    Program& p = programs[program];
    if (const int at = p.uniform(name); at >= 0) return at;
    p.uniformNames.emplace_back(name);
    p.asked.clear();
    p.values.push_back({});
    ++stateSerial;
    worldOffset = nullptr;  // (the values may have moved)
    return static_cast<GLint>(p.values.size() - 1);
}
float* uniformSlot(GLint location) {
    auto it = programs.find(currentProgram);
    if (location < 0 || it == programs.end() || location >= static_cast<GLint>(it->second.values.size())) return nullptr;
    float* slot = it->second.values[static_cast<std::size_t>(location)].data();
    if (slot != worldOffset) ++stateSerial;
    return slot;
}
void APIENTRY uniform1i(GLint location, GLint v) {
    if (float* s = uniformSlot(location)) s[0] = static_cast<float>(v);
}
void APIENTRY uniform1f(GLint location, GLfloat v) {
    if (float* s = uniformSlot(location)) s[0] = v;
}
void APIENTRY uniform2f(GLint location, GLfloat a, GLfloat b) {
    if (float* s = uniformSlot(location)) s[0] = a, s[1] = b;
}
void APIENTRY uniform3f(GLint location, GLfloat a, GLfloat b, GLfloat c) {
    if (float* s = uniformSlot(location)) s[0] = a, s[1] = b, s[2] = c;
}
void APIENTRY uniform4f(GLint location, GLfloat a, GLfloat b, GLfloat c, GLfloat d) {
    if (float* s = uniformSlot(location)) s[0] = a, s[1] = b, s[2] = c, s[3] = d;
}
void APIENTRY uniformMatrix4fv(GLint location, GLsizei, GLboolean, const GLfloat* m) {
    if (float* s = uniformSlot(location)) std::memcpy(s, m, 16 * sizeof(float));
}

// ---- the rest of the state ----
int screenWidth = 640, screenHeight = 480;
struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
};
Rect viewport, scissor;
bool blend = false, scissorTest = false, depthTest = false, depthWrite = true, cullFace = false;
GLenum cullWhich = BACK, frontFace = CCW;
bool colorWrite = true;
GLenum blendSource = ONE, blendDestination = 0 /* ZERO */, depthFunction = LESS;
float clearColor[4] = {0, 0, 0, 0};
GLuint framebuffer = 0;
long skippedDraws = 0;
// A draw the Wii does not do: counted, and the first of each kind named in the log.
void skipDraw(const char* call, GLenum mode) {
    ++skippedDraws;
    static std::vector<std::string> seen;
    auto it = programs.find(currentProgram);
    std::string what = std::string(call) + " " + (it == programs.end() ? "(no program)" : it->second.name) + " mode " + std::to_string(mode) + (framebuffer != 0 ? " into a frame buffer" : "");
    if (std::find(seen.begin(), seen.end(), what) != seen.end()) return;
    seen.push_back(what);
    std::printf("[gx] skipped: %s\n", what.c_str());
}

void APIENTRY enable(GLenum what) {
    ++stateSerial;
    if (what == BLEND) blend = true;
    if (what == SCISSOR_TEST) scissorTest = true;
    if (what == DEPTH_TEST) depthTest = true;
    if (what == CULL_FACE) cullFace = true;
}
void APIENTRY disable(GLenum what) {
    ++stateSerial;
    if (what == BLEND) blend = false;
    if (what == SCISSOR_TEST) scissorTest = false;
    if (what == DEPTH_TEST) depthTest = false;
    if (what == CULL_FACE) cullFace = false;
}
void APIENTRY setViewport(GLint x, GLint y, GLsizei w, GLsizei h) { viewport = {x, y, w, h}, ++stateSerial; }
void APIENTRY setScissor(GLint x, GLint y, GLsizei w, GLsizei h) { scissor = {x, y, w, h}, ++stateSerial; }
// glBlendColor's alpha (the experience orbs blend at a constant 0.5): GX has no constant blend factor, so a draw that blends by it
// blends by the source's alpha instead, the constant put into its vertices' alpha (the loose quads: see drawWorld). The pictures it is
// used with are opaque or cut out, where the two are the same.
float blendConstantAlpha = 1.0f;
bool constantAlphaBlend() { return blendSource == CONSTANT_ALPHA && blendDestination == ONE_MINUS_CONSTANT_ALPHA; }
void APIENTRY blendColor(GLfloat, GLfloat, GLfloat, GLfloat a) { blendConstantAlpha = a, ++stateSerial; }
void APIENTRY blendFuncSeparate(GLenum source, GLenum destination, GLenum, GLenum) {
    ++stateSerial;
    blendSource = source;
    blendDestination = destination;
}
void APIENTRY depthFunc(GLenum f) { depthFunction = f, ++stateSerial; }
void APIENTRY setCullFace(GLenum which) { cullWhich = which, ++stateSerial; }
void APIENTRY setFrontFace(GLenum which) { frontFace = which, ++stateSerial; }
void APIENTRY depthMask(GLboolean on) { depthWrite = on != 0, ++stateSerial; }
void APIENTRY colorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean) { colorWrite = r || g || b, ++stateSerial; }
void APIENTRY setClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    clearColor[0] = r, clearColor[1] = g, clearColor[2] = b, clearColor[3] = a;
}
void APIENTRY bindFramebuffer(GLenum, GLuint name) { framebuffer = name; }
void APIENTRY getIntegerv(GLenum what, GLint* out) {
    if (what == VIEWPORT) {
        out[0] = viewport.x, out[1] = viewport.y, out[2] = viewport.w, out[3] = viewport.h;
    } else {
        out[0] = what == 0x0D33 ? 1024 : 0;  // (GL_MAX_TEXTURE_SIZE)
    }
}

u8 blendFactor(GLenum f, bool source) {
    switch (f) {
        case 0: return GX_BL_ZERO;
        case 1: return GX_BL_ONE;
        case SRC_ALPHA: return GX_BL_SRCALPHA;
        case ONE_MINUS_SRC_ALPHA: return GX_BL_INVSRCALPHA;
        case CONSTANT_ALPHA: return GX_BL_SRCALPHA;  // (see blendColor)
        case ONE_MINUS_CONSTANT_ALPHA: return GX_BL_INVSRCALPHA;
        case SRC_COLOR: return source ? GX_BL_ONE : GX_BL_SRCCLR;    // (GX has no source colour as the source's own factor)
        case DST_COLOR: return source ? GX_BL_DSTCLR : GX_BL_ONE;
        case ONE_MINUS_DST_COLOR: return source ? GX_BL_INVDSTCLR : GX_BL_ZERO;  // (the crosshair)
        case ONE_MINUS_SRC_COLOR: return source ? GX_BL_ZERO : GX_BL_INVSRCCLR;
        default: return source ? GX_BL_ONE : GX_BL_ZERO;
    }
}
u8 compare(GLenum f) {
    switch (f) {
        case LESS: return GX_LESS;
        case LEQUAL: return GX_LEQUAL;
        case EQUAL: return GX_EQUAL;
        case ALWAYS: return GX_ALWAYS;
        case 0x0204: return GX_GREATER;
        case 0x0206: return GX_GEQUAL;
        case 0x0205: return GX_NEQUAL;
        default: return GX_NEVER;
    }
}

// The GL rectangles (from the bottom left) as GX's (from the top left).
void applyRects() {
    GX_SetViewport(static_cast<f32>(viewport.x), static_cast<f32>(screenHeight - viewport.y - viewport.h), static_cast<f32>(viewport.w), static_cast<f32>(viewport.h), 0.0F, 1.0F);
    if (scissorTest) {
        const int x = std::clamp(scissor.x, 0, screenWidth), y = std::clamp(screenHeight - scissor.y - scissor.h, 0, screenHeight);
        const int w = std::clamp(scissor.w, 0, screenWidth - x), h = std::clamp(scissor.h, 0, screenHeight - y);
        GX_SetScissor(x, y, w, h);
    } else {
        GX_SetScissor(0, 0, screenWidth, screenHeight);
    }
}

// A picture for texture map 0; false without one (the draw is then its colours alone).
bool loadTexture(Texture& t) {
    if (t.data == nullptr && (t.parkedAt < 0 || !unpark(t))) return false;
    if (t.moved) {  // (see Texture::block)
        GX_DrawDone();  // (the GPU may still be reading it where it is)
        t.slide = (t.slide + 1) % kSlides;
        u8* to = t.block + t.slide * 32;
        std::memmove(to, t.data, textureBytes(t));
        t.data = to;
        DCFlushRange(t.data, textureBytes(t));
        t.moved = false;
        texturesChanged = true;
    }
    const auto pow2 = [](int v) { return (v & (v - 1)) == 0; };
    GXTexObj obj;
    const int mips = pow2(t.width) && pow2(t.height) ? usableLevels(t) : 1;
    GX_InitTexObj(&obj, t.data, t.width, t.height, t.grey ? GX_TF_IA8 : GX_TF_RGB5A3, t.repeatS && pow2(t.width) ? GX_REPEAT : GX_CLAMP, t.repeatT && pow2(t.height) ? GX_REPEAT : GX_CLAMP,
                  mips > 1 ? GX_TRUE : GX_FALSE);
    const u8 filter = t.linear ? GX_LINEAR : GX_NEAR;
    // With mip levels: the game's NEAREST_MIPMAP_LINEAR (texels nearest, the two levels blended).
    const bool slanted = mips > 1 && t.anisotropy > 1;  // (Texture Filtering Anisotropic: GX has 2x and 4x, with its smoothest filter only)
    GX_InitTexObjLOD(&obj, mips > 1 ? (t.linear || slanted ? GX_LIN_MIP_LIN : GX_NEAR_MIP_LIN) : filter, filter, 0, static_cast<f32>(mips - 1), 0, GX_FALSE, GX_FALSE,
                     !slanted ? GX_ANISO_1 : t.anisotropy > 2 ? GX_ANISO_4 : GX_ANISO_2);
    if (texturesChanged) {
        GX_InvalidateTexAll();
        texturesChanged = false;
    }
    GX_LoadTexObj(&obj, GX_TEXMAP0);
    return true;
}

// The gui's positions come already in clip space (x, y from -1 to 1): GX's projection is then one that keeps them as they are.
// The panorama's are a camera's: its uProjection and uView become GX's own (perspective) projection and position matrix.
bool cameraLoaded = true;
void loadClipSpace() {
    if (!cameraLoaded) return;
    cameraLoaded = false;
    Mtx identity;
    guMtxIdentity(identity);
    GX_LoadPosMtxImm(identity, GX_PNMTX0);
    Mtx44 projection;
    guOrtho(projection, 1, -1, -1, 1, 0, 1);  // (depth 0 to 1 from z 0 to -1)
    GX_LoadProjectionMtx(projection, GX_ORTHOGRAPHIC);
}
// A GL perspective matrix (column major, depth -1 to 1) as GX's (depth 0 to 1), and a GL view matrix as GX's 3 x 4.
float cameraNear = 0.05f, cameraFar = 1000.0f;
Mtx cameraView;
void loadCamera(const float* p, const float* v) {
    cameraLoaded = true;
    const float a = p[10], b = p[14];
    const float n = b / (a - 1.0f), f = b / (a + 1.0f);
    cameraNear = n, cameraFar = f;
    Mtx44 projection{};
    projection[0][0] = p[0];
    projection[0][2] = p[8];
    projection[1][1] = p[5];
    projection[1][2] = p[9];
    projection[2][2] = -n / (f - n);
    projection[2][3] = -(f * n) / (f - n);
    projection[3][2] = -1.0f;
    GX_LoadProjectionMtx(projection, GX_PERSPECTIVE);
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c) cameraView[r][c] = v[c * 4 + r];
    GX_LoadPosMtxImm(cameraView, GX_PNMTX0);
}
// The camera's view moved by `offset` (a world section's place from the camera: its display list holds the section's own positions).
void loadOffsetView(const float* offset) {
    Mtx m;
    std::memcpy(m, cameraView, sizeof(m));
    for (int r = 0; r < 3; ++r) m[r][3] += m[r][0] * offset[0] + m[r][1] * offset[1] + m[r][2] * offset[2];
    GX_LoadPosMtxImm(m, GX_PNMTX0);
}

// Positions come already in clip space (x, y from -1 to 1): GX's projection maps them as they are, at a depth from z.
void vertex(float x, float y, float z, u32 rgba, float u, float v) {
    GX_Position3f32(x, y, -z);
    GX_Color1u32(rgba);
    GX_TexCoord2f32(u, v);
}

u32 packColor(const float c[4]) {
    const auto b = [](float v) { return static_cast<u32>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
    return b(c[0]) << 24 | b(c[1]) << 16 | b(c[2]) << 8 | b(c[3]);
}

void colourOnly() {
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
}

// glClear: a rectangle over the viewport (within the scissor, as GL's clear is) in the clear colour, at the far depth.
void APIENTRY clear(GLbitfield mask) {
    if (framebuffer != 0 || (mask & (COLOR_BUFFER_BIT | DEPTH_BUFFER_BIT)) == 0) return;
    leaveWorld();
    loadClipSpace();
    applyRects();
    GX_SetViewport(0, 0, static_cast<f32>(screenWidth), static_cast<f32>(screenHeight), 0.0F, 1.0F);
    GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    GX_SetColorUpdate((mask & COLOR_BUFFER_BIT) ? GX_TRUE : GX_FALSE);
    GX_SetZMode(GX_TRUE, GX_ALWAYS, (mask & DEPTH_BUFFER_BIT) ? GX_TRUE : GX_FALSE);
    GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    colourOnly();
    const u32 c = packColor(clearColor);
    constexpr float kFar = 0.99999f;
    GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
    vertex(-1, 1, kFar, c, 0, 0);
    vertex(1, 1, kFar, c, 0, 0);
    vertex(1, -1, kFar, c, 0, 0);
    vertex(-1, -1, kFar, c, 0, 0);
    GX_End();
}

// The gui program: gl_Position = uProjection * (aPos, 0, 1); the colour is texture(uTexture, aUV) * aColor; alpha 0 or under uCutoff is dropped.
void drawGui(const Program& p, int first, int count) {
    const VertexArray& va = vertexArrays[vertexArray];
    const int projection = p.uniform("uProjection"), cutoffAt = p.uniform("uCutoff");
    static const std::array<float, 16> identity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const float* m = projection >= 0 ? p.values[static_cast<std::size_t>(projection)].data() : identity.data();
    const float cutoff = cutoffAt >= 0 ? p.values[static_cast<std::size_t>(cutoffAt)][0] : 0.0f;

    loadClipSpace();
    applyRects();
    GX_SetBlendMode(blend ? GX_BM_BLEND : GX_BM_NONE, blendFactor(blendSource, true), blendFactor(blendDestination, false), GX_LO_CLEAR);
    GX_SetColorUpdate(colorWrite ? GX_TRUE : GX_FALSE);
    GX_SetZMode(depthTest ? GX_TRUE : GX_FALSE, compare(depthFunction), depthTest && depthWrite ? GX_TRUE : GX_FALSE);
    const int ref = std::clamp(static_cast<int>(std::ceil(cutoff * 255.0f)) - 1, 0, 255);  // (alpha >= the cut-off and not 0)
    GX_SetAlphaCompare(GX_GREATER, static_cast<u8>(ref), GX_AOP_AND, GX_ALWAYS, 0);
    auto picture = textures.find(bound[0]);
    if (picture != textures.end() && loadTexture(picture->second)) {
        GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
        GX_SetTevOp(GX_TEVSTAGE0, GX_MODULATE);
    } else {
        colourOnly();
    }
    const AttributeReader positions(va.attributes[0]), uvs(va.attributes[1]), colours(va.attributes[2]);
    constexpr int kBatch = 65535 / 3 * 3;
    for (int start = 0; start < count; start += kBatch) {
        const int n = std::min(kBatch, count - start);
        GX_Begin(GX_TRIANGLES, GX_VTXFMT0, static_cast<u16>(n));
        float last[4] = {-1.0f, -1.0f, -1.0f, -1.0f};
        u32 packed = 0;
        // The renderer's own layout (x y u v, then the colour's 4 bytes: 20 bytes, gui_renderer.cpp): read in one piece, the range checked once. The bytes
        // are the colour as GX takes it. (A colour of bytes went through readAttribute: 15 % of the frame in a lobby full of writing, 2026-12-28.)
        const Attribute& tint = va.attributes[2];
        const bool plain = positions.base != nullptr && uvs.base == positions.base + 8 && positions.stride == 20 && uvs.stride == 20 && positions.a.size == 2 &&
                           uvs.a.size == 2 && tint.on && tint.type == UNSIGNED_BYTE && tint.normalized && tint.size == 4 && tint.stride == 20 &&
                           tint.buffer == positions.a.buffer && tint.offset == positions.a.offset + 16 && first + start >= 0 &&
                           static_cast<std::size_t>(first + start + n) <= std::min(positions.end, uvs.end);
        if (plain) {
            const u8* from = positions.base + static_cast<std::size_t>(first + start) * 20;
            for (int i = 0; i < n; ++i, from += 20) {
                float v[4];
                std::memcpy(v, from, 16);
                std::memcpy(&packed, from + 16, 4);
                vertex(m[0] * v[0] + m[4] * v[1] + m[12], m[1] * v[0] + m[5] * v[1] + m[13], std::clamp((m[2] * v[0] + m[6] * v[1] + m[14]) * 0.5f + 0.5f, 0.0f, 1.0f), packed,
                       v[2], v[3]);
            }
            GX_End();
            continue;
        }
        for (int i = first + start; i < first + start + n; ++i) {
            float pos[4], uv[4], color[4];
            positions.read(i, pos);
            uvs.read(i, uv);
            colours.read(i, color);
            if (std::memcmp(color, last, sizeof(color)) != 0) std::memcpy(last, color, sizeof(color)), packed = packColor(color);  // (a quad's corners share it)
            const float x = m[0] * pos[0] + m[4] * pos[1] + m[12], y = m[1] * pos[0] + m[5] * pos[1] + m[13];
            const float z = m[2] * pos[0] + m[6] * pos[1] + m[14];
            vertex(x, y, std::clamp(z * 0.5f + 0.5f, 0.0f, 1.0f), packed, uv[0], uv[1]);
        }
        GX_End();
    }
}

// The sky program (a triangle over the screen, coloured per pixel by the direction through it): here a grid over the screen, each corner
// coloured by the same sums for its direction (the gradient from the horizon to the zenith, the sunrise's glow), and the sun and the moon
// as squares of their pictures added on, and the stars as dots.
struct Vec3 {
    float x, y, z;
};
Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
// 1 / sqrt(x), x > 0: the CPU's estimate made exact to a few bits by two steps (it has no square root; the library's is a loop over the bits).
float inverseRoot(float x) {
    double estimate;
    asm("frsqrte %0,%1" : "=d"(estimate) : "d"(static_cast<double>(x)));
    float r = static_cast<float>(estimate);
    for (int i = 0; i < 2; ++i) r *= 1.5f - 0.5f * x * r * r;
    return r;
}
Vec3 normalize(Vec3 a) { return a * inverseRoot(dot(a, a)); }
// t^0.55, t from 0 to 1: a table over the root of t, along which it is nearly a line (within 0.001 of it).
float skyCurve(float t) {
    static const std::array<float, 34> table = [] {
        std::array<float, 34> v{};
        for (int i = 0; i < 34; ++i) v[static_cast<std::size_t>(i)] = std::pow(static_cast<float>(i) / 32.0f, 1.1f);
        return v;
    }();
    if (t < 1.0e-6f) return 0.0f;
    const float s = std::min(t * inverseRoot(t), 1.0f) * 32.0f;
    const auto i = static_cast<std::size_t>(s);
    return table[i] + (table[i + 1] - table[i]) * (s - static_cast<float>(i));
}

void drawSky(const Program& p) {
    const auto value = [&](const char* name) -> Vec3 {
        const int at = p.uniform(name);
        if (at < 0) return {0, 0, 0};
        const float* v = p.values[static_cast<std::size_t>(at)].data();
        return {v[0], v[1], v[2]};
    };
    const Vec3 forward = value("uForward"), right = value("uRight"), up = value("uUp"), tan = value("uTan"), horizon = value("uHorizon"), zenith = value("uZenith");
    const Vec3 sun = value("uSunDir");
    const int glowAt = p.uniform("uGlow"), moonAt = p.uniform("uMoon");
    const float* glow = glowAt >= 0 ? p.values[static_cast<std::size_t>(glowAt)].data() : nullptr;
    const float moonPhase = moonAt >= 0 ? p.values[static_cast<std::size_t>(moonAt)][0] : 0.0f;
    const bool sunUp = dot(sun, sun) > 0.25f;
    const Vec3 hs = {sun.x, 0.0f, sun.z}, s = dot(hs, hs) > 1.0e-8f ? normalize(hs) : hs;
    const auto colourOf = [&](Vec3 d) {
        const float t = std::clamp(d.y, 0.0f, 1.0f), k = skyCurve(t);
        float c[4] = {horizon.x + (zenith.x - horizon.x) * k, horizon.y + (zenith.y - horizon.y) * k, horizon.z + (zenith.z - horizon.z) * k, 1.0f};
        if (sunUp && glow != nullptr && glow[3] > 0.0f && dot(hs, hs) > 1.0e-8f) {
            const float ds = dot(d, s);
            if (ds > 0.05f) {
                const Vec3 across = cross({0, 1, 0}, s);
                const float qx = dot(d, across) * (100.0f / ds), qy = d.y * (100.0f / ds);
                const float q = qx * qx + qy * qy;
                const float f = q >= 14400.0f ? 0.0f : glow[3] * (q > 1.0e-6f ? 1.0f - q * inverseRoot(q) / 120.0f : 1.0f);
                for (int i = 0; i < 3; ++i) c[i] += (glow[i] - c[i]) * f;
            }
        }
        return packColor(c);
    };
    constexpr float kFar = 0.99999f;
    loadClipSpace();
    applyRects();
    GX_SetCullMode(GX_CULL_NONE);
    GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    GX_SetColorUpdate(GX_TRUE);
    GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    colourOnly();
    constexpr int kAcross = 16, kDown = 12;
    u32 colours[kDown + 1][kAcross + 1];  // (each corner of the grid once: the sums are dear on the Wii)
    for (int j = 0; j <= kDown; ++j) {
        for (int i = 0; i <= kAcross; ++i) {
            const float x = -1.0f + 2.0f * static_cast<float>(i) / kAcross, y = 1.0f - 2.0f * static_cast<float>(j) / kDown;
            colours[j][i] = colourOf(normalize(forward + right * (x * tan.x) + up * (y * tan.y)));
        }
    }
    GX_Begin(GX_QUADS, GX_VTXFMT0, kAcross * kDown * 4);
    for (int j = 0; j < kDown; ++j) {
        for (int i = 0; i < kAcross; ++i) {
            for (const auto [di, dj] : {std::pair{0, 0}, std::pair{1, 0}, std::pair{1, 1}, std::pair{0, 1}}) {
                const float x = -1.0f + 2.0f * static_cast<float>(i + di) / kAcross, y = 1.0f - 2.0f * static_cast<float>(j + dj) / kDown;
                vertex(x, y, kFar, colours[j + dj][i + di], 0, 0);
            }
        }
    }
    GX_End();

    // The End's sky picture (SkyRenderer.renderEndSky, the shader's cube): end_sky.png on the six faces of a cube 100 blocks out, one copy to
    // each 12.5-block tile of a face (16 by 16), times 0x282828, over the gradient. Each tile is projected like the sun's corners are.
    // ponytail: a tile with a corner behind the camera is skipped (only tiles near 90 degrees off the view, off screen at the usual FOV).
    const int endAt = p.uniform("uEnd");
    auto endPicture = textures.find(bound[1]);
    if (endAt >= 0 && p.values[static_cast<std::size_t>(endAt)][0] > 0.5f && endPicture != textures.end() && loadTexture(endPicture->second)) {
        // the cube's point for a tile corner (u, v) on a face, in the game's face coordinates (the shader's table)
        const auto onCube = [](int face, float u, float v) -> Vec3 {
            switch (face) {
                case 0: return {u, -100.0f, v};
                case 1: return {u, 100.0f, -v};
                case 2: return {u, -v, -100.0f};
                case 3: return {u, v, 100.0f};
                case 4: return {100.0f, u, v};
                default: return {-100.0f, -u, v};
            }
        };
        constexpr float kTile = 12.5f;
        const float shadeColour[4] = {40.0f / 255.0f, 40.0f / 255.0f, 40.0f / 255.0f, 1.0f};
        const u32 shade = packColor(shadeColour);
        GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
        GX_SetTevOp(GX_TEVSTAGE0, GX_MODULATE);
        const float tu[4] = {0.0f, 1.0f, 1.0f, 0.0f}, tv[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        for (int face = 0; face < 6; ++face) {
            for (int i = 0; i < 16; ++i) {
                for (int j = 0; j < 16; ++j) {
                    const float u0 = -100.0f + kTile * static_cast<float>(i), v0 = -100.0f + kTile * static_cast<float>(j);
                    const float us[4] = {u0, u0 + kTile, u0 + kTile, u0}, vs[4] = {v0, v0, v0 + kTile, v0 + kTile};
                    float xy[4][2];
                    bool whole = true;
                    for (int k = 0; k < 4 && whole; ++k) {
                        const Vec3 pt = onCube(face, us[k], vs[k]);
                        const float depth = dot(pt, forward);
                        whole = depth > 0.01f;
                        if (whole) {
                            xy[k][0] = dot(pt, right) / (depth * tan.x);
                            xy[k][1] = dot(pt, up) / (depth * tan.y);
                        }
                    }
                    if (!whole) continue;
                    bool off = false;  // all four corners past the same edge of the screen
                    for (int axis = 0; axis < 2; ++axis) {
                        for (const float side : {-1.0f, 1.0f}) {
                            bool past = true;
                            for (int k = 0; k < 4; ++k) past = past && side * xy[k][axis] > 1.2f;
                            off = off || past;
                        }
                    }
                    if (off) continue;
                    GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
                    for (int k = 0; k < 4; ++k) vertex(xy[k][0], xy[k][1], kFar, shade, tu[k], tv[k]);
                    GX_End();
                }
            }
        }
        colourOnly();  // (the stars and the sun draw with the colours alone)
    }

    // The stars (the shader lights cells of a hash; here 1500 fixed directions, as many as the game has, a dot of ~2 pixels each),
    // turning with the sun round the east-west line, added on.
    const int starsAt = p.uniform("uStars"), angleAt = p.uniform("uAngle");
    const float stars = starsAt >= 0 ? p.values[static_cast<std::size_t>(starsAt)][0] : 0.0f;
    if (stars > 0.0f && angleAt >= 0) {
        struct Star {
            Vec3 d;
            float bright;
        };
        static std::vector<Star> sky;
        if (sky.empty()) {
            u32 seed = 10842;  // (any fixed seed: the same stars every night)
            const auto next = [&] { return (seed = seed * 1664525u + 1013904223u) / 4294967296.0f; };
            while (sky.size() < 1500) {
                const Vec3 d = {next() * 2 - 1, next() * 2 - 1, next() * 2 - 1};
                const float l = dot(d, d);
                if (l < 0.01f || l > 1.0f) continue;
                sky.push_back({normalize(d), 0.7f + 0.3f * next()});
            }
        }
        const float s = p.values[static_cast<std::size_t>(angleAt)][0], c = p.values[static_cast<std::size_t>(angleAt)][1];
        constexpr float kHalf = 0.0025f;
        GX_SetBlendMode(GX_BM_BLEND, GX_BL_ONE, GX_BL_ONE, GX_LO_CLEAR);
        std::vector<std::array<float, 3>> corners;
        for (const Star& star : sky) {
            const Vec3 d = {star.d.x * c - star.d.y * s, star.d.x * s + star.d.y * c, star.d.z};  // (the shader's turn, undone)
            const float depth = dot(d, forward);
            if (d.y <= -0.02f || depth < 0.05f) continue;
            const float x = dot(d, right) / (depth * tan.x), y = dot(d, up) / (depth * tan.y);
            if (std::fabs(x) > 1.01f || std::fabs(y) > 1.01f) continue;
            const float hx = kHalf / (depth * tan.x), hy = kHalf / (depth * tan.y);
            corners.push_back({x, y, std::clamp(stars * 2.0f * star.bright, 0.0f, 1.0f)});
            corners.push_back({hx, hy, 0});
        }
        if (!corners.empty()) {
            GX_Begin(GX_QUADS, GX_VTXFMT0, static_cast<u16>(std::min<std::size_t>(corners.size() * 2, 65532)));
            for (std::size_t i = 0; i + 1 < corners.size() && i * 2 < 65532; i += 2) {
                const auto& [x, y, b] = corners[i];
                const float hx = corners[i + 1][0], hy = corners[i + 1][1];
                const float w[4] = {b, b, b, 1.0f};
                const u32 colour = packColor(w);
                vertex(x - hx, y + hy, kFar, colour, 0, 0);
                vertex(x + hx, y + hy, kFar, colour, 0, 0);
                vertex(x + hx, y - hy, kFar, colour, 0, 0);
                vertex(x - hx, y - hy, kFar, colour, 0, 0);
            }
            GX_End();
        }
        GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    }

    // The End's flash (the shader's uFlash): end_flash.png on a square 120 across, a hundred off, added by its alpha times its brightness.
    const int flashAt = p.uniform("uFlash");
    const float flash = flashAt >= 0 ? p.values[static_cast<std::size_t>(flashAt)][0] : 0.0f;
    auto flashPicture = textures.find(bound[3]);
    if (flash > 0.0f && flashPicture != textures.end() && loadTexture(flashPicture->second)) {
        const Vec3 fx = value("uFlashX"), fz = value("uFlashZ"), towards = cross(fz, fx);
        float xy[4][2];
        bool whole = true;
        const float tu[4] = {0.0f, 1.0f, 1.0f, 0.0f}, tv[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        for (int k = 0; k < 4 && whole; ++k) {
            const Vec3 d = towards * 100.0f + fx * ((tu[k] * 2.0f - 1.0f) * 60.0f) + fz * ((tv[k] * 2.0f - 1.0f) * 60.0f);
            const float depth = dot(d, forward);
            whole = depth > 0.01f;  // ponytail: a square partly behind the camera is left out, as the sun's is
            if (whole) {
                xy[k][0] = dot(d, right) / (depth * tan.x);
                xy[k][1] = dot(d, up) / (depth * tan.y);
            }
        }
        if (whole) {
            const float c[4] = {flash, flash, flash, 1.0f};
            const u32 colour = packColor(c);
            GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
            GX_SetTevOp(GX_TEVSTAGE0, GX_MODULATE);
            GX_SetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_ONE, GX_LO_CLEAR);
            GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
            for (int k = 0; k < 4; ++k) vertex(xy[k][0], xy[k][1], kFar, colour, tu[k], tv[k]);
            GX_End();
            GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
        }
        colourOnly();
    }

    // The sun (60 blocks across, a hundred off) and the moon (40, its face by phase), added by their alpha: corners where the shader's
    // square ends, put on the screen through the camera; a square partly behind the camera is left out.
    auto picture = textures.find(bound[0]);
    if (!sunUp || picture == textures.end() || !loadTexture(picture->second)) return;
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
    GX_SetTevOp(GX_TEVSTAGE0, GX_REPLACE);
    GX_SetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_ONE, GX_LO_CLEAR);
    const Vec3 across = {0, 0, 1};
    const auto square = [&](Vec3 towards, float half, bool moon) {
        const Vec3 side = cross(across, towards);
        float xy[4][2], uv[4][2];
        int k = 0;
        for (const auto [qx, qy] : {std::pair{-1.0f, -1.0f}, std::pair{1.0f, -1.0f}, std::pair{1.0f, 1.0f}, std::pair{-1.0f, 1.0f}}) {
            const Vec3 d = towards * 100.0f + across * (qx * half) + side * (qy * half);
            const float depth = dot(d, forward);
            if (depth <= 0.01f) return;
            xy[k][0] = dot(d, right) / (depth * tan.x);
            xy[k][1] = dot(d, up) / (depth * tan.y);
            uv[k][0] = moon ? 0.5f - qx * 0.5f : qx * 0.5f + 0.5f;
            uv[k][1] = moon ? (0.5f - qy * 0.5f + 1.0f + moonPhase) / 9.0f : (qy * 0.5f + 0.5f) / 9.0f;
            ++k;
        }
        GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
        for (int c = 0; c < 4; ++c) vertex(xy[c][0], xy[c][1], kFar, 0xFFFFFFFFu, uv[c][0], uv[c][1]);
        GX_End();
    };
    square(sun, 30.0f, false);
    square(sun * -1.0f, 20.0f, true);
}

// The menus' blurred panorama (the game's 3 x 2 box blur passes): the panorama is already on the screen (drawn there instead of into its
// frame buffer), so the screen is copied out at half size, that drawn back into the corner and copied at half size again (three times),
// and the eighth-size picture stretched over the screen with linear filtering.
// ponytail: one fixed strength (about the default Menu Background Blurriness); scale the steps by the option's radius if it matters.
void blurScreen() {
    constexpr int kLevels = 3;
    u16 w[kLevels], h[kLevels];
    static u8* level[kLevels] = {};
    for (int i = 0; i < kLevels; ++i) {
        w[i] = static_cast<u16>(((i == 0 ? screenWidth : w[i - 1]) / 2) & ~3);
        h[i] = static_cast<u16>(((i == 0 ? screenHeight : h[i - 1]) / 2) & ~3);
        if (level[i] == nullptr) level[i] = static_cast<u8*>(memalign(32, GX_GetTexBufferSize(w[i], h[i], GX_TF_RGB565, GX_FALSE, 0)));
        if (level[i] == nullptr) return;
    }
    const auto copy = [](u8* to, u16 w, u16 h) {
        GX_SetTexCopySrc(0, 0, static_cast<u16>(w * 2), static_cast<u16>(h * 2));
        GX_SetTexCopyDst(w, h, GX_TF_RGB565, GX_TRUE);  // (GX_TRUE: a 2 x 2 box filter, half the size)
        GX_CopyTex(to, GX_FALSE);
        GX_PixModeSync();
        GX_InvalidateTexAll();
    };
    const auto draw = [](u8* from, u16 w, u16 h, float right, float bottom) {
        GXTexObj obj;
        GX_InitTexObj(&obj, from, w, h, GX_TF_RGB565, GX_CLAMP, GX_CLAMP, GX_FALSE);
        GX_InitTexObjLOD(&obj, GX_LINEAR, GX_LINEAR, 0, 0, 0, GX_FALSE, GX_FALSE, GX_ANISO_1);
        GX_LoadTexObj(&obj, GX_TEXMAP0);
        GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
        vertex(-1, 1, 0.5f, 0xFFFFFFFFu, 0, 0);
        vertex(right, 1, 0.5f, 0xFFFFFFFFu, 1, 0);
        vertex(right, bottom, 0.5f, 0xFFFFFFFFu, 1, 1);
        vertex(-1, bottom, 0.5f, 0xFFFFFFFFu, 0, 1);
        GX_End();
    };
    loadClipSpace();
    GX_SetViewport(0, 0, static_cast<f32>(screenWidth), static_cast<f32>(screenHeight), 0.0F, 1.0F);
    GX_SetScissor(0, 0, screenWidth, screenHeight);
    GX_SetCullMode(GX_CULL_NONE);
    GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    GX_SetColorUpdate(GX_TRUE);
    GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
    GX_SetTevOp(GX_TEVSTAGE0, GX_REPLACE);
    for (int i = 0; i < kLevels; ++i) {
        copy(level[i], w[i], h[i]);
        if (i + 1 < kLevels) draw(level[i], w[i], h[i], -1.0f + 2.0f * w[i] / screenWidth, 1.0f - 2.0f * h[i] / screenHeight);  // (into the top-left corner, at its size)
    }
    draw(level[kLevels - 1], w[kLevels - 1], h[kLevels - 1], 1.0f, -1.0f);
    texturesChanged = true;  // (texture map 0 holds the copy now: the next picture is loaded again)
}

void drawEntity(const Program& p, int first, int count);
void drawLines(const Program& p, GLenum mode, int first, int count);
void drawCracks(const Program& p, int first, int count);
// The time the draws of each kind take on the CPU (by Kind; 9 the loose world quads, 10 the world's sections, 11 the wait for
// the TV at present), logged every 600 frames.
u64 spentTicks[13] = {};
struct Spend {
    int kind;
    u64 from = gettime();
    ~Spend() { spentTicks[kind] += gettime() - from; }
};
void APIENTRY drawArrays(GLenum mode, GLint first, GLsizei count) {
    leaveWorld();
    auto it = programs.find(currentProgram);
    Spend spend{it == programs.end() ? 0 : static_cast<int>(it->second.kind)};
    const Kind kind = it == programs.end() ? Kind::Unknown : it->second.kind;
    if (kind == Kind::Blur) {  // (the passes into the frame buffers are this one pass on the screen)
        if (framebuffer == 0) blurScreen();
        return;
    }
    if (framebuffer != 0 || (mode != TRIANGLES && !(mode == LINES && kind == Kind::Lines))) {
        skipDraw("draw", mode);
        return;
    }
    switch (kind) {
        case Kind::Sky: drawSky(it->second); break;
        case Kind::Gui: drawGui(it->second, first, count); break;
        case Kind::Entity: drawEntity(it->second, first, count); break;
        case Kind::Lines: drawLines(it->second, mode, first, count); break;
        case Kind::Cracks: drawCracks(it->second, first, count); break;
        default: skipDraw("drawArrays", mode); break;
    }
}
// The panorama program: a cube around the camera, coloured by the cube map in the direction of each point (its position). A face of a
// cube map is a flat picture, so each face of the cube is drawn with its own picture, at the texture coordinates GL's cube map
// lookup gives its corners (the major axis picks the face; sc, tc as the GL specification has them).
void cubeFaceCoordinates(int face, const float d[3], float& s, float& t) {
    const float ax = std::fabs(d[0]), ay = std::fabs(d[1]), az = std::fabs(d[2]);
    float sc = 0, tc = 0, ma = 1;
    switch (face) {
        case 0: sc = -d[2], tc = -d[1], ma = ax; break;  // +X
        case 1: sc = d[2], tc = -d[1], ma = ax; break;   // -X
        case 2: sc = d[0], tc = d[2], ma = ay; break;    // +Y
        case 3: sc = d[0], tc = -d[2], ma = ay; break;   // -Y
        case 4: sc = d[0], tc = -d[1], ma = az; break;   // +Z
        default: sc = -d[0], tc = -d[1], ma = az; break; // -Z
    }
    s = (sc / ma + 1.0f) * 0.5f;
    t = (tc / ma + 1.0f) * 0.5f;
}
int faceOf(const float d[3]) {
    const float ax = std::fabs(d[0]), ay = std::fabs(d[1]), az = std::fabs(d[2]);
    if (ax >= ay && ax >= az) return d[0] >= 0 ? 0 : 1;
    if (ay >= az) return d[1] >= 0 ? 2 : 3;
    return d[2] >= 0 ? 4 : 5;
}

void drawPanorama(const Program& p, GLsizei count, GLenum type, const void* offset) {
    const VertexArray& va = vertexArrays[vertexArray];
    auto elements = buffers.find(va.elements);
    auto cube = cubeMaps.find(boundCube[0]);
    const int projection = p.uniform("uProjection"), view = p.uniform("uView");
    if (elements == buffers.end() || cube == cubeMaps.end() || projection < 0 || view < 0 || type != UNSIGNED_SHORT) return;
    const auto first = reinterpret_cast<std::uintptr_t>(offset);
    if (first + static_cast<std::size_t>(count) * 2 > elements->second.size()) return;
    std::vector<u16> indices(static_cast<std::size_t>(count));
    std::memcpy(indices.data(), elements->second.data() + first, indices.size() * 2);

    loadCamera(p.values[static_cast<std::size_t>(projection)].data(), p.values[static_cast<std::size_t>(view)].data());
    applyRects();
    GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    GX_SetColorUpdate(GX_TRUE);
    GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
    GX_SetTevOp(GX_TEVSTAGE0, GX_REPLACE);
    for (int face = 0; face < 6; ++face) {
        std::vector<std::array<float, 3>> corners;
        for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
            float v[3][4];
            float centre[3] = {0, 0, 0};
            for (int k = 0; k < 3; ++k) {
                readAttribute(va.attributes[0], indices[i + k], v[k]);
                for (int c = 0; c < 3; ++c) centre[c] += v[k][c];
            }
            if (faceOf(centre) != face) continue;
            for (int k = 0; k < 3; ++k) corners.push_back({v[k][0], v[k][1], v[k][2]});
        }
        if (corners.empty() || !loadTexture(cube->second.faces[static_cast<std::size_t>(face)])) continue;
        GX_Begin(GX_TRIANGLES, GX_VTXFMT0, static_cast<u16>(corners.size()));
        for (const auto& c : corners) {
            float s = 0, t = 0;
            cubeFaceCoordinates(face, c.data(), s, t);
            GX_Position3f32(c[0], c[1], c[2]);
            GX_Color1u32(0xFFFFFFFFu);
            GX_TexCoord2f32(s, t);
        }
        GX_End();
    }
}

// A GL model-view-projection (column major) taken apart and loaded as GX's: a symmetric perspective times any affine map (a camera, or
// a camera times a model's pose, scale included). Row 3 of the product is minus the map's row 2 (the eye's depth), and row 2 is
// a * (map row 2) + (0, 0, 0, b): that gives the perspective's depth numbers a and b. Rows 0 and 1 go into GX's position matrix as
// they are (the perspective's x and y scale with them), so its projection's x and y are 1.
void loadViewProjection(const float* m) {
    const auto row = [&](int r, float out[4]) {
        for (int c = 0; c < 4; ++c) out[c] = m[c * 4 + r];
    };
    float r0[4], r1[4], r2[4], r3[4];
    row(0, r0), row(1, r1), row(2, r2), row(3, r3);
    if (r3[0] == 0.0f && r3[1] == 0.0f && r3[2] == 0.0f) {  // no perspective: a model in a screen, or the identity, for what comes already projected (the End portals)
        cameraLoaded = true;
        for (int c = 0; c < 4; ++c) cameraView[0][c] = r0[c], cameraView[1][c] = r1[c], cameraView[2][c] = r2[c];
        GX_LoadPosMtxImm(cameraView, GX_PNMTX0);
        Mtx44 projection{};
        projection[0][0] = projection[1][1] = projection[3][3] = 1.0f;
        projection[2][2] = 0.5f, projection[2][3] = -0.5f;  // (GL's depth, -1 to 1, as GX's, -1 to 0: the same depth as loadCamera's)
        GX_LoadProjectionMtx(projection, GX_ORTHOGRAPHIC);
        return;
    }
    const float a = -(r2[0] * r3[0] + r2[1] * r3[1] + r2[2] * r3[2]) / (r3[0] * r3[0] + r3[1] * r3[1] + r3[2] * r3[2]);
    const float b = r2[3] + a * r3[3];
    float p[16] = {}, v[16] = {};
    p[0] = 1.0f, p[5] = 1.0f, p[10] = a, p[11] = -1.0f, p[14] = b;
    for (int c = 0; c < 4; ++c) {
        v[c * 4 + 0] = r0[c];
        v[c * 4 + 1] = r1[c];
        v[c * 4 + 2] = -r3[c];
    }
    v[15] = 1.0f;
    loadCamera(p, v);
}

// GL's culling as GX's: GX counts the other way round, so GL's back faces of counter-clockwise quads are GX's front ones.
void applyCull() {
    if (!cullFace) {
        GX_SetCullMode(GX_CULL_NONE);
        return;
    }
    const bool back = (cullWhich == BACK) == (frontFace == CCW);
    GX_SetCullMode(back ? GX_CULL_FRONT : GX_CULL_BACK);
}

// The world's light map (texture unit 2, sky light across and block light down, 16 x 16, filtered) at every level the vertices carry
// (0..60 sixtieths): made again when the picture changes. A vertex's colour is then its tint times this; GL looks the light up per
// pixel from the interpolated levels, GX interpolates the colour (the same at the corners, a little different between).
std::array<u32, 61 * 61> lightTable{};
GLuint lightTableOf = 0;
unsigned lightTableVersion = ~0u;
void updateLightTable() {
    auto it = textures.find(bound[2]);
    if (it == textures.end() || it->second.data == nullptr || it->second.width < 16 || it->second.height < 16) {
        lightTable.fill(0xFFFFFFFFu);
        lightTableOf = 0;
        return;
    }
    if (lightTableOf == it->first && lightTableVersion == it->second.version) return;
    lightTableOf = it->first;
    lightTableVersion = it->second.version;
    const Texture& t = it->second;
    for (int blk = 0; blk <= 60; ++blk) {
        for (int sky = 0; sky <= 60; ++sky) {
            const float x = sky * 15.0f / 60.0f, y = blk * 15.0f / 60.0f;
            const int x0 = static_cast<int>(x), y0 = static_cast<int>(y), x1 = std::min(x0 + 1, 15), y1 = std::min(y0 + 1, 15);
            const float fx = x - x0, fy = y - y0;
            float c00[3], c10[3], c01[3], c11[3];
            getTexel(t, x0, y0, c00), getTexel(t, x1, y0, c10), getTexel(t, x0, y1, c01), getTexel(t, x1, y1, c11);
            float c[4] = {0, 0, 0, 1};
            for (int k = 0; k < 3; ++k) c[k] = (c00[k] * (1 - fx) + c10[k] * fx) * (1 - fy) + (c01[k] * (1 - fx) + c11[k] * fx) * fy;
            lightTable[static_cast<std::size_t>(blk * 61 + sky)] = packColor(c);
        }
    }
}

// The world program: one section's quads (the arena's PackedVertex: x, y, z, u, v as 1/1024ths, extra = layer | sky light's low bits << 12,
// r, g, b = tint, a = sky light's top bits | block light << 2), each texel times the tint and the light, fogged, with uAlphaCut's cut-off.
// The usual draw is its quads as display lists (makeListQuad); the rest (loose quads) as they come, the light from the light table.

// GX's fog (by depth) for GL's two by distance (the render distance's haze, the medium's: an end not past its start is none): the
// nearer-ending one stands for both.
void setFog(const float* color, float start, float end, float envStart, float envEnd) {
    const bool haze = end > start, medium = envEnd > envStart && (!haze || envEnd < end);
    if (!haze && !medium) {
        GX_SetFog(GX_FOG_NONE, 0, 0, 0, 0, GXColor{0, 0, 0, 0});
        return;
    }
    const float c[4] = {color[0], color[1], color[2], 1.0f};
    const u32 rgba = packColor(c);
    GX_SetFog(GX_FOG_LIN, medium ? envStart : start, medium ? envEnd : end, cameraNear, cameraFar,
              GXColor{static_cast<u8>(rgba >> 24), static_cast<u8>(rgba >> 16), static_cast<u8>(rgba >> 8), 255});
}

// The sections drawn one after another share all their state but their place: it is set up by the first (and again after any change:
// stateSerial) and undone by the next draw that is not one of them.
struct WorldRun {
    bool on = false;
    unsigned serial = 0;
    float at[3] = {};  // the section whose place the view matrix has
    bool placed = false;
} worldRun;
void leaveWorld() {
    if (!worldRun.on) return;
    worldRun.on = false;
    GX_SetVtxDesc(GX_VA_TEX1, GX_NONE);
    GX_SetNumTexGens(1);
    GX_SetNumTevStages(1);
    GX_SetTevOp(GX_TEVSTAGE0, GX_MODULATE);
    GX_SetZCompLoc(GX_FALSE);
    GX_SetFog(GX_FOG_NONE, 0, 0, 0, 0, GXColor{0, 0, 0, 0});
    GX_SetCullMode(GX_CULL_NONE);
}

void drawWorld(const Program& p, GLsizei count, GLenum type, const void* offset, GLint base, bool cacheable) {
    const VertexArray& va = vertexArrays[vertexArray];
    auto elements = buffers.find(va.elements);
    auto vertices = buffers.find(va.attributes[0].buffer);
    auto pictures = textureArrays.find(boundArray[0]);
    if (elements == buffers.end() || vertices == buffers.end() || pictures == textureArrays.end() || type != UNSIGNED_INT) return;
    Bytes& bytes = vertices->second;
    const std::size_t stride = va.attributes[0].stride != 0 ? static_cast<std::size_t>(va.attributes[0].stride) : 16;
    const auto first = reinterpret_cast<std::uintptr_t>(offset) / 4;
    const auto quads = quadIndexBuffers.find(va.elements);
    const std::size_t length = quads != quadIndexBuffers.end() ? quads->second : elements->second.size() / 4;
    if (first + static_cast<std::size_t>(count) > length) return;
    // Whole quads of the quad pattern, 16-byte vertices: called as display lists, where they are in the buffer.
    const std::size_t listStart = va.attributes[0].offset + (first / 6 * 4 + static_cast<std::size_t>(base)) * 16;
    const std::size_t listSize = static_cast<std::size_t>(count) / 6 * 64;
    const bool asLists = cacheable && quads != quadIndexBuffers.end() && first % 6 == 0 && count % 6 == 0 && stride == 16 && !pictures->second.layers.empty() &&
                         listStart % 32 == 0 && listStart + listSize <= bytes.size();
    const auto prepareLists = [&] {  // false while a picture of theirs is not there yet
        const GLuint name = va.attributes[0].buffer;
        u8* at = bytes.data() + listStart;
        bool ready = true;
        if (listBuffers.insert(name).second) markUnread(name, 0, bytes.size());  // (its first draw: all of it unread)
        if (takeUnread(name, listStart, listStart + listSize)) {
            for (std::size_t q = 0; q < listSize; q += 64) ready = makeListQuad(at + q, pictures->second.layers) && ready;
            DCFlushRange(at, static_cast<u32>(listSize));
            if (!ready) markUnread(name, listStart, listStart + listSize);  // (not drawn until every picture is there)
        }
        return ready && listSize != 0;
    };
    const auto callLists = [&] {
        if (!worldRun.placed || std::memcmp(worldRun.at, worldOffset, sizeof(worldRun.at)) != 0) {
            std::memcpy(worldRun.at, worldOffset, sizeof(worldRun.at));
            worldRun.placed = true;
            loadOffsetView(worldOffset);
        }
        GX_CallDispList(bytes.data() + listStart, static_cast<u32>(listSize));
    };
    if (asLists && worldRun.on && worldRun.serial == stateSerial && !texturesChanged) {
        if (prepareLists()) callLists();
        return;
    }
    leaveWorld();
    const auto value = [&](const char* name) -> const float* {
        const int at = p.uniform(name);
        return at >= 0 ? p.values[static_cast<std::size_t>(at)].data() : nullptr;
    };
    const float *viewProjection = value("uViewProj"), *where = value("uOffset"), *cut = value("uAlphaCut");
    const float *fogColor = value("uFogColor"), *fogRange = value("uFogRange"), *envFog = value("uEnvFog");
    if (viewProjection == nullptr || where == nullptr) return;
    const auto* stored = reinterpret_cast<const u32*>(elements->second.data());
    const auto index = [&](std::size_t i) { return quads != quadIndexBuffers.end() ? static_cast<u32>(i / 6 * 4 + kQuadCorner[i % 6]) : stored[i]; };

    loadViewProjection(viewProjection);
    applyRects();
    applyCull();
    GX_SetBlendMode(blend ? GX_BM_BLEND : GX_BM_NONE, blendFactor(blendSource, true), blendFactor(blendDestination, false), GX_LO_CLEAR);
    GX_SetColorUpdate(colorWrite ? GX_TRUE : GX_FALSE);
    GX_SetZMode(depthTest ? GX_TRUE : GX_FALSE, compare(depthFunction), depthTest && depthWrite ? GX_TRUE : GX_FALSE);
    const float cutoff = cut != nullptr ? cut[0] : 0.0f;
    const float alphaScale = blend && constantAlphaBlend() ? std::clamp(blendConstantAlpha, 0.0f, 1.0f) : 1.0f;  // (blendColor)
    if (cutoff > 0.0f) GX_SetAlphaCompare(GX_GEQUAL, static_cast<u8>(std::clamp(static_cast<int>(std::ceil(cutoff * alphaScale * 255.0f)), 1, 255)), GX_AOP_AND, GX_ALWAYS, 0);
    else GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
    GX_SetTevOp(GX_TEVSTAGE0, GX_MODULATE);
    // The fog: GX's own, by depth. GL's is the larger of two by distance (the render distance's, the medium's); the nearer-ending one stands for both.
    if (fogColor != nullptr && fogRange != nullptr) setFog(fogColor, fogRange[0], fogRange[1], envFog != nullptr ? envFog[0] : 0.0f, envFog != nullptr ? envFog[1] : 0.0f);
    updateLightTable();

    if (asLists) {
        Texture* sample = nullptr;  // (any layer: the lists change the picture's address only)
        for (Texture& layer : pictures->second.layers)
            if (layer.data != nullptr) {
                sample = &layer;
                break;
            }
        if (prepareLists() && sample != nullptr && loadTexture(*sample)) {
            // Nothing is dropped by its alpha in the opaque part: the depth test then goes before the picture is looked up, and a pixel
            // hidden behind one already drawn (the sections come nearest first) costs nothing more.
            GX_SetZCompLoc(cutoff > 0.0f ? GX_FALSE : GX_TRUE);
            GX_SetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA);  // (the corners carry no alpha)
            auto map = textures.find(bound[2]);
            const bool lit = map != textures.end() && map->second.data != nullptr && map->second.width == 16 && map->second.height == 16;
            if (lit) {  // texture map 1: the light map, filtered, clamped; times what stage 0 made
                GXTexObj obj;
                GX_InitTexObj(&obj, map->second.data, 16, 16, GX_TF_RGB5A3, GX_CLAMP, GX_CLAMP, GX_FALSE);
                GX_InitTexObjLOD(&obj, GX_LINEAR, GX_LINEAR, 0, 0, 0, GX_FALSE, GX_FALSE, GX_ANISO_1);
                GX_LoadTexObj(&obj, GX_TEXMAP1);
                GX_SetNumTexGens(2);
                GX_SetTexCoordGen(GX_TEXCOORD1, GX_TG_MTX2x4, GX_TG_TEX1, GX_IDENTITY);
                GX_SetNumTevStages(2);
                GX_SetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD1, GX_TEXMAP1, GX_COLORNULL);
                GX_SetTevColorIn(GX_TEVSTAGE1, GX_CC_ZERO, GX_CC_CPREV, GX_CC_TEXC, GX_CC_ZERO);
                GX_SetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
                GX_SetTevColorOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GX_SetTevAlphaOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
            }
            if (const float* fade = value("uFade"); fade != nullptr && fade[0] < 1.0f && fogColor != nullptr) {  // Chunk Fade: from the fog's colour to its own, in a stage of its own
                const u8 stage = lit ? GX_TEVSTAGE1 + 1 : GX_TEVSTAGE1, k = static_cast<u8>(std::clamp(fade[0], 0.0f, 1.0f) * 255.0f);
                const auto part = [&](int i) { return static_cast<u8>(std::clamp(fogColor[i], 0.0f, 1.0f) * 255.0f); };
                GX_SetNumTevStages(static_cast<u8>(lit ? 3 : 2));
                GX_SetTevOrder(stage, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL);
                GX_SetTevColor(GX_TEVREG0, GXColor{part(0), part(1), part(2), 255});
                GX_SetTevKColor(GX_KCOLOR0, GXColor{k, k, k, k});
                GX_SetTevKColorSel(stage, GX_TEV_KCSEL_K0);
                GX_SetTevColorIn(stage, GX_CC_C0, GX_CC_CPREV, GX_CC_KONST, GX_CC_ZERO);
                GX_SetTevAlphaIn(stage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
                GX_SetTevColorOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GX_SetTevAlphaOp(stage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
            }
            GX_SetVtxDesc(GX_VA_TEX1, GX_DIRECT);
            worldOffset = where;
            worldRun.on = true;
            worldRun.placed = false;
            worldRun.serial = stateSerial;
            callLists();
        } else {
            GX_SetFog(GX_FOG_NONE, 0, 0, 0, 0, GXColor{0, 0, 0, 0});
            GX_SetCullMode(GX_CULL_NONE);
        }
        return;
    }

    // (The arena's numbers as they are, in the lists' fixed-point format, the offset in the view: no int-to-float conversions a corner.)
    struct Corner {
        s16 x, y, z, u, v;
        u32 rgba;
    };
    loadOffsetView(where);
    const u32 alphaByte = static_cast<u32>(alphaScale * 255.0f + 0.5f);
    static std::vector<Corner> run;  // the triangles of one picture
    run.clear();
    std::size_t runLayer = ~std::size_t{0};
    const auto flush = [&] {
        if (run.empty()) return;
        if (runLayer < pictures->second.layers.size() && loadTexture(pictures->second.layers[runLayer])) {
            GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
            GX_SetTevOp(GX_TEVSTAGE0, GX_MODULATE);
        } else {
            colourOnly();
        }
        GX_Begin(GX_TRIANGLES, GX_VTXFMT1, static_cast<u16>(run.size()));
        for (const Corner& c : run) {
            GX_Position3s16(c.x, c.y, c.z);
            GX_Color1u32(c.rgba);
            GX_TexCoord2s16(c.u, c.v);
        }
        GX_End();
        run.clear();
    };
    constexpr std::size_t kBatch = 65535 / 3 * 3;
    for (GLsizei i = 0; i + 2 < count; i += 3) {
        Corner tri[3];
        std::size_t layer = 0;
        bool inside = true;
        for (int k = 0; k < 3; ++k) {
            const std::size_t at = va.attributes[0].offset + (static_cast<std::size_t>(index(first + static_cast<std::size_t>(i + k))) + static_cast<std::size_t>(base)) * stride;
            if (at + 16 > bytes.size()) {
                inside = false;
                break;
            }
            struct {
                s16 x, y, z, u, v;
                u16 extra;
                u8 r, g, b, a;
            } pv;
            std::memcpy(&pv, bytes.data() + at, 16);
            layer = pv.extra & 4095u;  // (the same at every corner of a quad)
            const unsigned sky = (pv.extra >> 12) + (pv.a & 3u) * 16u, block = pv.a >> 2;
            const u32 light = lightTable[std::min(block, 60u) * 61 + std::min(sky, 60u)];
            const auto tint = [&](u8 c, int shift) { return static_cast<u32>(c * ((light >> shift) & 255u) / 255u) << shift; };
            tri[k] = {pv.x, pv.y, pv.z, pv.u, pv.v, tint(pv.r, 24) | tint(pv.g, 16) | tint(pv.b, 8) | alphaByte};
        }
        if (!inside) continue;
        if (layer != runLayer || run.size() + 3 > kBatch) {
            flush();
            runLayer = layer;
        }
        run.insert(run.end(), tri, tri + 3);
    }
    flush();
    GX_SetFog(GX_FOG_NONE, 0, 0, 0, 0, GXColor{0, 0, 0, 0});
    GX_SetCullMode(GX_CULL_NONE);
}

// The GL state a draw in the world uses: blend, colour writes, depth, culling.
void applyDrawState() {
    applyRects();
    applyCull();
    GX_SetBlendMode(blend ? GX_BM_BLEND : GX_BM_NONE, blendFactor(blendSource, true), blendFactor(blendDestination, false), GX_LO_CLEAR);
    GX_SetColorUpdate(colorWrite ? GX_TRUE : GX_FALSE);
    GX_SetZMode(depthTest ? GX_TRUE : GX_FALSE, compare(depthFunction), depthTest && depthWrite ? GX_TRUE : GX_FALSE);
}
// Texture map 0 times the vertex colour, or the colour alone without a picture.
void textureOrColour() {
    auto picture = textures.find(bound[0]);
    if (picture != textures.end() && loadTexture(picture->second)) {
        GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
        GX_SetTevOp(GX_TEVSTAGE0, GX_MODULATE);
    } else {
        colourOnly();
    }
}

// The entity and arm programs (mobs, players, the hand, rain and snow, the world border, beams): the skin times shade * tint * light per
// vertex (or the shade as the alpha: uShadeIsAlpha), texels under 0.1 alpha dropped, fogged. The red of a hit is a second stage: the lit skin times 0.7 plus 0.3 of red times the light, as the shader has it.
void drawEntity(const Program& p, int first, int count) {
    const VertexArray& va = vertexArrays[vertexArray];
    const auto value = [&](const char* name, std::initializer_list<float> fallback) {
        std::array<float, 4> v{};
        std::copy(fallback.begin(), fallback.end(), v.begin());
        if (const int at = p.uniform(name); at >= 0) std::copy_n(p.values[static_cast<std::size_t>(at)].begin(), 4, v.begin());
        return v;
    };
    const int projection = p.uniform("uProj");
    if (projection < 0) return;
    const auto light = value("uLight", {1, 1, 1}), tint = p.name == "arm" ? std::array<float, 4>{1, 1, 1, 0} : value("uTint", {1, 1, 1});
    const float hurt = value("uHurt", {0})[0];
    const bool shadeIsAlpha = value("uShadeIsAlpha", {0})[0] > 0.5f;
    const auto offset = value("uOffset", {0, 0, 0});  // (the clouds: their kept buffer moved to the camera)
    const AttributeReader positions(va.attributes[0]), uvs(va.attributes[1]), shades(va.attributes[2]);
    loadViewProjection(p.values[static_cast<std::size_t>(projection)].data());
    applyDrawState();
    GX_SetAlphaCompare(GX_GREATER, shadeIsAlpha ? 0 : 25, GX_AOP_AND, GX_ALWAYS, 0);  // (a fade goes all the way to clear: the shader's cut is on the picture alone)
    textureOrColour();
    if (const int fogAt = p.uniform("uFog"), colourAt = p.uniform("uFogColor"); fogAt >= 0 && colourAt >= 0) {
        const float* f = p.values[static_cast<std::size_t>(fogAt)].data();
        setFog(p.values[static_cast<std::size_t>(colourAt)].data(), f[0], f[1], f[2], f[3]);
    }
    if (hurt > 0.0f) {  // the red of a hit, as the shader has it: the lit skin times 0.7, then 0.3 of red (times the light) added on
        GX_SetNumTevStages(2);
        GX_SetTevOrder(GX_TEVSTAGE1, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL);
        GX_SetTevKColor(GX_KCOLOR0, GXColor{static_cast<u8>(std::clamp(0.3f * light[0], 0.0f, 1.0f) * 255.0f + 0.5f), 0, 0, 0});
        GX_SetTevKColorSel(GX_TEVSTAGE1, GX_TEV_KCSEL_K0);
        GX_SetTevColorIn(GX_TEVSTAGE1, GX_CC_KONST, GX_CC_ZERO, GX_CC_ZERO, GX_CC_CPREV);  // (d + a: the stage before, plus the red)
        GX_SetTevColorOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GX_SetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
        GX_SetTevAlphaOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    }
    // Faces (entity_draw.hpp, kFaces: the corners 0 1 2, 0 2 3 of each) go as quads of their 4 corners, a third less to read and send.
    if (value("uFaces", {0})[0] > 0.5f && positions.base != nullptr && uvs.base == positions.base + 12 && shades.base == positions.base + 20 && positions.stride == 24 && uvs.stride == 24 &&
        shades.stride == 24 && positions.a.size == 3 && uvs.a.size == 2 && shades.a.size == 1 && first >= 0 && count % 6 == 0 && static_cast<std::size_t>(first + count) <= shades.end) {
        const u8* from = positions.base + static_cast<std::size_t>(first) * 24;
        constexpr int kMost = 65535 / 4;
        float lastShade = -1.0f;
        u32 colour = 0;
        for (int faces = count / 6; faces > 0; faces -= kMost) {
            const int n = std::min(faces, kMost);
            GX_Begin(GX_QUADS, GX_VTXFMT0, static_cast<u16>(n * 4));
            for (int i = 0; i < n; ++i, from += 6 * 24) {
                for (const int corner : {0, 1, 2, 5}) {
                    float v[6];
                    std::memcpy(v, from + corner * 24, 24);
                    if (v[5] != lastShade) {
                        lastShade = v[5];
                        const float s = shadeIsAlpha ? 1.0f : v[5], red = hurt > 0.0f ? 0.7f : 1.0f;
                        const float c[4] = {tint[0] * s * light[0] * red, tint[1] * s * light[1] * red, tint[2] * s * light[2] * red, shadeIsAlpha ? v[5] : 1.0f};
                        colour = packColor(c);
                    }
                    GX_Position3f32(v[0] + offset[0], v[1] + offset[1], v[2] + offset[2]);
                    GX_Color1u32(colour);
                    GX_TexCoord2f32(v[3], v[4]);
                }
            }
            GX_End();
        }
        count = 0;
    }
    constexpr int kBatch = 65535 / 3 * 3;
    for (int start = 0; start < count; start += kBatch) {
        const int n = std::min(kBatch, count - start);
        GX_Begin(GX_TRIANGLES, GX_VTXFMT0, static_cast<u16>(n));
        float lastShade = -1.0f;
        u32 colour = 0;
        // The usual layout (the models' x y z u v shade, 24 bytes): read in one piece, the range checked once.
        const bool packed = positions.base != nullptr && uvs.base == positions.base + 12 && shades.base == positions.base + 20 && positions.stride == 24 &&
                            uvs.stride == 24 && shades.stride == 24 && positions.a.size == 3 && uvs.a.size == 2 && shades.a.size == 1 && first + start >= 0 &&
                            static_cast<std::size_t>(first + start + n) <= shades.end;
        for (int i = first + start; i < first + start + n; ++i) {
            float pos[4], uv[4], shade[4];
            if (packed) {
                float v[6];
                std::memcpy(v, positions.base + static_cast<std::size_t>(i) * 24, 24);
                pos[0] = v[0], pos[1] = v[1], pos[2] = v[2], uv[0] = v[3], uv[1] = v[4], shade[0] = v[5];
            } else {
                positions.read(i, pos);
                uvs.read(i, uv);
                shades.read(i, shade);
            }
            if (shade[0] != lastShade) {  // (a face's corners share their shade: the colour is worked out once a face)
                lastShade = shade[0];
                const float s = shadeIsAlpha ? 1.0f : shade[0];
                float c[4] = {tint[0] * s * light[0], tint[1] * s * light[1], tint[2] * s * light[2], shadeIsAlpha ? shade[0] : 1.0f};
                if (hurt > 0.0f) c[0] *= 0.7f, c[1] *= 0.7f, c[2] *= 0.7f;  // (the red is added after the skin: see below)
                colour = packColor(c);
            }
            GX_Position3f32(pos[0] + offset[0], pos[1] + offset[1], pos[2] + offset[2]);
            GX_Color1u32(colour);
            GX_TexCoord2f32(uv[0], uv[1]);
        }
        GX_End();
    }
    GX_SetNumTevStages(1);
    GX_SetFog(GX_FOG_NONE, 0, 0, 0, 0, GXColor{0, 0, 0, 0});
    GX_SetCullMode(GX_CULL_NONE);
}

// The lines program (the block outline, debug lines and their strips): a colour per vertex. GX's lines are 2 pixels wide.
void drawLines(const Program& p, GLenum mode, int first, int count) {
    const VertexArray& va = vertexArrays[vertexArray];
    const int viewProjection = p.uniform("uViewProj");
    if (viewProjection < 0) return;
    loadViewProjection(p.values[static_cast<std::size_t>(viewProjection)].data());
    applyDrawState();
    GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    colourOnly();
    GX_SetLineWidth(12, GX_TO_ZERO);  // (sixths of a pixel)
    const int per = mode == LINES ? 2 : 3;
    const int batch = 65535 / per * per;
    for (int start = 0; start + per <= count; start += batch) {
        const int n = std::min(batch, (count - start) / per * per);
        GX_Begin(mode == LINES ? GX_LINES : GX_TRIANGLES, GX_VTXFMT0, static_cast<u16>(n));
        for (int i = first + start; i < first + start + n; ++i) {
            float pos[4], colour[4];
            readAttribute(va.attributes[0], i, pos);
            readAttribute(va.attributes[1], i, colour);
            GX_Position3f32(pos[0], pos[1], pos[2]);
            GX_Color1u32(packColor(colour));
            GX_TexCoord2f32(0, 0);
        }
        GX_End();
    }
    GX_SetCullMode(GX_CULL_NONE);
}

// The far program (render/far_terrain.cpp): quads, 16 bytes a vertex (x, y, z, layer, u, v as shorts in blocks, the place from uOffset;
// r, g, b, a), fogged by distance and times uLight. A tile of pictures (layer >= 0) is laid out as the world's quads are (makeListQuad):
// 64 bytes a quad, its picture's address and 4 corners of 14 bytes, the addresses set again when the picture array is replaced; a tile
// of colours is one GX_QUADS. Each tile is called as a display list of its own, made once; its buffer's bytes then go.
void drawFar(const Program& p, GLsizei count) {
    const VertexArray& va = vertexArrays[vertexArray];
    const GLuint name = va.attributes[0].buffer;
    auto vertices = buffers.find(name);
    auto pictures = textureArrays.find(boundArray[0]);
    const auto value = [&](const char* uniform) -> const float* {
        const int at = p.uniform(uniform);
        return at >= 0 ? p.values[static_cast<std::size_t>(at)].data() : nullptr;
    };
    const float *viewProjection = value("uViewProj"), *where = value("uOffset"), *fogColor = value("uFogColor"), *fogRange = value("uFogRange"), *light = value("uLight");
    if (vertices == buffers.end() || viewProjection == nullptr || where == nullptr) return;
    FarList& list = farLists[name];
    if (list.list == nullptr) {
        const std::size_t quads = std::min<std::size_t>(static_cast<std::size_t>(count) / 6, vertices->second.size() / 64);
        const u8* v = vertices->second.data();
        s16 firstLayer = -1;
        if (quads != 0) std::memcpy(&firstLayer, v + 6, 2);
        list.textured = firstLayer != -1;
        // A textured tile: its quads sorted by picture (the mosaic's first), each picture's run one group: the picture's address (a BP write, set at the first
        // draw), then its quads (GX_QUADS, 14 bytes a corner: x y z, r g b a, u v); 56 bytes a quad.
        std::vector<u32> order;
        const auto layerOf = [&](u32 k) {
            s16 l;
            std::memcpy(&l, v + static_cast<std::size_t>(k) * 64 + 6, 2);
            return l;
        };
        u32 room = (static_cast<u32>(quads) * 4 * 12 + 3 * (static_cast<u32>(quads) * 4 / 65532 + 1) + 63) & ~31u;
        if (list.textured) {
            order.resize(quads);
            for (std::size_t k = 0; k < quads; ++k) order[k] = static_cast<u32>(k);
            std::stable_sort(order.begin(), order.end(), [&](u32 a, u32 b) { return layerOf(a) < layerOf(b); });
            room = 0;
            for (std::size_t k = 0; k < quads;) {
                std::size_t n = 1;
                while (k + n < quads && n < 16383 && layerOf(order[k + n]) == layerOf(order[k])) ++n;
                list.groups.emplace_back(room, layerOf(order[k]));
                room += 8 + static_cast<u32>(n) * 56;
                k += n;
                if (layerOf(order[k - 1]) == -2 && (k == quads || layerOf(order[k]) != -2)) list.split = room = (room + 31) & ~31u;  // (the mosaic's part ends on 32 bytes)
            }
            room = (room + 31) & ~31u;
        }
        if (quads == 0 || (list.list = memalign(32, room)) == nullptr) {  // (nothing, or no memory: not drawn, asked again next frame)
            list.groups.clear();
            farLists.erase(name);
            return;
        }
        if (list.textured) {
            u8* base = static_cast<u8*>(list.list);
            std::memset(base, 0, room);  // (GX_NOP where it is padded)
            std::size_t k = 0;
            for (std::size_t g = 0; g < list.groups.size(); ++g) {
                u8* q = base + list.groups[g].first;
                const u32 end = g + 1 < list.groups.size() ? list.groups[g + 1].first : room;
                std::size_t n = 0;
                while (k + n < quads && n < 16383 && layerOf(order[k + n]) == list.groups[g].second && 8 + (n + 1) * 56 <= end - list.groups[g].first) ++n;
                q[0] = 0x61, q[5] = GX_QUADS | GX_VTXFMT4, q[6] = static_cast<u8>((n * 4) >> 8), q[7] = static_cast<u8>(n * 4);
                u8* o = q + 8;
                for (std::size_t m = 0; m < n; ++m) {
                    const u8* in = v + static_cast<std::size_t>(order[k + m]) * 64;
                    for (int c = 0; c < 4; ++c, o += 14) {
                        const u8* corner = in + c * 16;
                        std::memcpy(o, corner, 6);           // x, y, z
                        std::memcpy(o + 6, corner + 12, 4);  // r, g, b, a
                        std::memcpy(o + 10, corner + 8, 4);  // u, v
                    }
                }
                k += n;
            }
            list.size = room;
            list.resolved = false;
        } else {
            DCInvalidateRange(list.list, room);
            GX_BeginDispList(list.list, room);
            for (std::size_t start = 0; start < quads; start += 16383) {
                const std::size_t n = std::min<std::size_t>(16383, quads - start);
                GX_Begin(GX_QUADS, GX_VTXFMT3, static_cast<u16>(n * 4));
                for (std::size_t i = start * 4; i < (start + n) * 4; ++i) {
                    const u8* at = v + i * 16;
                    s16 x, y, z;
                    std::memcpy(&x, at, 2), std::memcpy(&y, at + 2, 2), std::memcpy(&z, at + 4, 2);
                    GX_Position3s16(x, y, z);
                    GX_Color4u8(at[12], at[13], at[14], at[15]);
                    GX_TexCoord2u8(0, 0);
                }
                GX_End();
            }
            list.size = GX_EndDispList();
            if (list.size == 0) {
                std::free(list.list);
                farLists.erase(name);
                return;
            }
            list.resolved = true;
        }
        Bytes().swap(vertices->second);  // (the list is all that is drawn: the bytes are not kept twice; a new bufferData makes the list again)
    }
    Texture* sample = nullptr;  // (any layer: the quads change the picture's address only)
    Texture* mosaic = nullptr;
    if (auto it = textures.find(bound[1]); it != textures.end() && it->second.data != nullptr) mosaic = &it->second;
    if (list.textured) {
        if (pictures == textureArrays.end()) return;
        for (Texture& layer : pictures->second.layers)
            if (layer.data != nullptr) {
                sample = &layer;
                break;
            }
        if (sample == nullptr) return;
        if (!list.resolved) {  // each group's picture's address (again, after the array was replaced)
            for (const auto& [offset, layer] : list.groups) {
                const auto l = static_cast<std::size_t>(layer);
                const u8* data = layer == -2 ? (mosaic != nullptr ? mosaic->data : nullptr) : l < pictures->second.layers.size() ? pictures->second.layers[l].data : nullptr;
                if (data == nullptr) return;  // (not drawn until every picture is there)
                const u32 bp = 0x94u << 24 | static_cast<u32>(MEM_VIRTUAL_TO_PHYSICAL(data)) >> 5;
                std::memcpy(static_cast<u8*>(list.list) + offset + 1, &bp, 4);
            }
            DCFlushRange(list.list, list.size);
            list.resolved = true;
        }
    }
    loadViewProjection(viewProjection);
    loadOffsetView(where);
    applyDrawState();
    GX_SetCullMode(GX_CULL_NONE);
    GX_SetAlphaCompare(GX_GREATER, 25, GX_AOP_AND, GX_ALWAYS, 0);  // (the far shader's discard: the cut-out pictures, a grass side's overlay and the plants)
    if (sample != nullptr && loadTexture(*sample)) {
        GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
        GX_SetTevOp(GX_TEVSTAGE0, GX_MODULATE);
    } else if (list.textured) {
        return;
    } else {
        colourOnly();
    }
    // Stage 1: times the light of the full sky (the night).
    const float l[4] = {light != nullptr ? light[0] : 1.0f, light != nullptr ? light[1] : 1.0f, light != nullptr ? light[2] : 1.0f, 1.0f};
    const u32 lc = packColor(l);
    GX_SetNumTevStages(2);
    GX_SetTevKColor(GX_KCOLOR0, GXColor{static_cast<u8>(lc >> 24), static_cast<u8>(lc >> 16), static_cast<u8>(lc >> 8), 255});
    GX_SetTevKColorSel(GX_TEVSTAGE1, GX_TEV_KCSEL_K0);
    GX_SetTevOrder(GX_TEVSTAGE1, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE1, GX_CC_ZERO, GX_CC_CPREV, GX_CC_KONST, GX_CC_ZERO);
    GX_SetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
    GX_SetTevColorOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_SetTevAlphaOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    if (fogColor != nullptr && fogRange != nullptr) setFog(fogColor, fogRange[0], fogRange[1], 0.0f, 0.0f);
    if (list.textured && list.split != 0) {  // (the mosaic's quads, then the rest with the block pictures' size again)
        const u32 split = list.split;
        if (mosaic != nullptr && loadTexture(*mosaic)) GX_CallDispList(list.list, split);
        if (split < list.size && loadTexture(*sample)) GX_CallDispList(static_cast<u8*>(list.list) + split, list.size - split);
    } else {
        GX_CallDispList(list.list, list.size);
    }
    GX_SetNumTevStages(1);
    GX_SetTevOp(GX_TEVSTAGE0, GX_MODULATE);
    GX_SetFog(GX_FOG_NONE, 0, 0, 0, 0, GXColor{0, 0, 0, 0});
}

// The cracks program: the destroy stage's picture alone (the blend multiplies it into what is there), texels under 0.01 alpha dropped.
void drawCracks(const Program& p, int first, int count) {
    const VertexArray& va = vertexArrays[vertexArray];
    const int viewProjection = p.uniform("uViewProj");
    if (viewProjection < 0) return;
    loadViewProjection(p.values[static_cast<std::size_t>(viewProjection)].data());
    applyDrawState();
    GX_SetAlphaCompare(GX_GREATER, 2, GX_AOP_AND, GX_ALWAYS, 0);
    textureOrColour();
    GX_Begin(GX_TRIANGLES, GX_VTXFMT0, static_cast<u16>(std::min(count, 65535 / 3 * 3)));
    for (int i = first; i < first + std::min(count, 65535 / 3 * 3); ++i) {
        float pos[4], uv[4];
        readAttribute(va.attributes[0], i, pos);
        readAttribute(va.attributes[1], i, uv);
        GX_Position3f32(pos[0], pos[1], pos[2]);
        GX_Color1u32(0xFFFFFFFFu);
        GX_TexCoord2f32(uv[0], uv[1]);
    }
    GX_End();
    GX_SetCullMode(GX_CULL_NONE);
}

// Into a frame buffer object only the panorama is drawn, and onto the screen: the menus' blurred panorama comes out sharp, for now
// (the blur passes are skipped). The world program without a base vertex is a draw of loose quads (particles, dropped items, what the
// hand holds): drawn straight, without a display list (its buffer is filled again for each).
void APIENTRY drawElements(GLenum mode, GLsizei count, GLenum type, const void* offset) {
    leaveWorld();
    auto it = programs.find(currentProgram);
    Spend spend{9};
    if (mode == TRIANGLES && framebuffer == 0 && it != programs.end() && it->second.kind == Kind::World) {
        drawWorld(it->second, count, type, offset, 0, false);
        return;
    }
    if (mode == TRIANGLES && framebuffer == 0 && it != programs.end() && it->second.kind == Kind::Far) {
        drawFar(it->second, count);
        return;
    }
    if (mode != TRIANGLES || it == programs.end() || it->second.kind != Kind::Panorama) {
        skipDraw("draw", mode);
        return;
    }
    const GLuint target = framebuffer;
    framebuffer = 0;
    const Rect wanted = viewport;
    viewport = {0, 0, screenWidth, screenHeight};
    drawPanorama(it->second, count, type, offset);
    viewport = wanted;
    framebuffer = target;
}
void APIENTRY drawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const void* offset, GLint base) {
    auto it = programs.find(currentProgram);
    Spend spend{10};
    if (framebuffer != 0 || mode != TRIANGLES || it == programs.end() || it->second.kind != Kind::World) {
        skipDraw("draw", mode);
        return;
    }
    drawWorld(it->second, count, type, offset, base, true);
}
void APIENTRY multiDrawElementsBaseVertex(GLenum mode, const GLsizei*, GLenum, const void* const*, GLsizei, const GLint*) { skipDraw("multiDraw", mode); }

// glReadPixels of the screen (the capture): from the frame as the GPU has it, bottom row first as GL gives it.
void APIENTRY readPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum, GLenum, void* out) {
    GX_DrawDone();
    u8* p = static_cast<u8*>(out);
    for (int row = 0; row < height; ++row) {
        const int efbY = screenHeight - 1 - (y + row);
        for (int col = 0; col < width; ++col, p += 4) {
            GXColor c{0, 0, 0, 255};
            if (efbY >= 0 && efbY < screenHeight && x + col < screenWidth) GX_PeekARGB(static_cast<u16>(x + col), static_cast<u16>(efbY), &c);
            p[0] = c.r, p[1] = c.g, p[2] = c.b, p[3] = 255;
        }
    }
}

// ---- the TV ----
GXRModeObj* mode = nullptr;
u32* xfb[3] = {nullptr, nullptr, nullptr};

}  // namespace

void* consoleFramebuffer = nullptr;  // (main's text console: it becomes the first of the game's three, 0.6 MB)
bool consoleHidden = false;  // (game.cpp's writeOut: the log still goes to the card, not to the screen)

static void showNext(u32);

// The game is over (it failed): its last picture goes, and the text console gets the screen.
void* takeScreenForText() {
    if (mode == nullptr || xfb[0] == nullptr) return nullptr;
    VIDEO_SetPreRetraceCallback(nullptr);
    VIDEO_ClearFrameBuffer(mode, xfb[0], COLOR_BLACK);
    VIDEO_SetNextFramebuffer(xfb[0]);
    VIDEO_Flush();
    return xfb[0];
}

void startVideo(int& width, int& height) {
    mode = VIDEO_GetPreferredMode(nullptr);
    xfb[0] = static_cast<u32*>(consoleFramebuffer != nullptr ? consoleFramebuffer : MEM_K0_TO_K1(SYS_AllocateFramebuffer(mode)));
    for (int i = 1; i < 3; ++i) {
        xfb[i] = static_cast<u32*>(MEM_K0_TO_K1(SYS_AllocateFramebuffer(mode)));
        VIDEO_ClearFrameBuffer(mode, xfb[i], COLOR_BLACK);
    }
    consoleFramebuffer = nullptr;  // (the game's now: the text console must not draw into it)
    consoleHidden = true;
    VIDEO_Configure(mode);
    VIDEO_SetNextFramebuffer(xfb[0]);
    VIDEO_SetBlack(false);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (mode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();

    constexpr u32 kFifoSize = 256 * 1024;
    void* fifo = MEM_K0_TO_K1(memalign(32, kFifoSize));  // (uncached: see viewer.cpp)
    std::memset(fifo, 0, kFifoSize);
    GX_Init(fifo, kFifoSize);
    screenWidth = mode->fbWidth;
    screenHeight = mode->efbHeight;
    GX_SetCopyClear(GXColor{0, 0, 0, 0xff}, GX_MAX_Z24);
    GX_SetDispCopyYScale(GX_GetYScaleFactor(mode->efbHeight, mode->xfbHeight));
    GX_SetDispCopySrc(0, 0, mode->fbWidth, mode->efbHeight);
    GX_SetDispCopyDst(mode->fbWidth, mode->xfbHeight);
    GX_SetCopyFilter(mode->aa, mode->sample_pattern, GX_TRUE, mode->vfilter);
    GX_SetFieldMode(mode->field_rendering, (mode->viHeight == 2 * mode->xfbHeight) ? GX_ENABLE : GX_DISABLE);
    GX_SetDispCopyGamma(GX_GM_1_0);
    GX_SetPixelFmt(GX_PF_RGB8_Z24, GX_ZC_LINEAR);
    GX_SetCullMode(GX_CULL_NONE);
    GX_SetZCompLoc(GX_FALSE);  // (the alpha test before the depth test: a dropped texel writes no depth, as a discard)
    viewport = scissor = {0, 0, screenWidth, screenHeight};

    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
    // The world's display lists: the arena's own numbers (1/1024ths) as they are.
    GX_SetVtxAttrFmt(GX_VTXFMT1, GX_VA_POS, GX_POS_XYZ, GX_S16, 10);
    GX_SetVtxAttrFmt(GX_VTXFMT1, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT1, GX_VA_TEX0, GX_TEX_ST, GX_S16, 10);
    // The world's quads as lists (makeListQuad): the same, the tint in RGB565, and the light levels as texture 1.
    GX_SetVtxAttrFmt(GX_VTXFMT2, GX_VA_POS, GX_POS_XYZ, GX_S16, 10);
    GX_SetVtxAttrFmt(GX_VTXFMT2, GX_VA_CLR0, GX_CLR_RGB, GX_RGB565, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT2, GX_VA_TEX0, GX_TEX_ST, GX_S16, 10);
    GX_SetVtxAttrFmt(GX_VTXFMT2, GX_VA_TEX1, GX_TEX_ST, GX_U8, 6);
    // The far terrain's lists: whole blocks, a colour, no picture.
    GX_SetVtxAttrFmt(GX_VTXFMT3, GX_VA_POS, GX_POS_XYZ, GX_S16, 3);  // (eighths of a block)
    GX_SetVtxAttrFmt(GX_VTXFMT3, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT3, GX_VA_TEX0, GX_TEX_ST, GX_U8, 0);
    // ... and with pictures: whole blocks, a colour, where on the picture (blocks: it repeats).
    GX_SetVtxAttrFmt(GX_VTXFMT4, GX_VA_POS, GX_POS_XYZ, GX_S16, 3);
    GX_SetVtxAttrFmt(GX_VTXFMT4, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT4, GX_VA_TEX0, GX_TEX_ST, GX_S16, 3);  // (eighths)
    GX_SetNumChans(1);
    GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
    GX_SetNumTexGens(1);
    GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
    GX_SetNumTevStages(1);

    loadClipSpace();
    width = screenWidth;
    height = screenHeight;
    GX_SetDrawSyncCallback([](u16 token) { framesDrawn = framesDrawn + static_cast<u16>(token - static_cast<u16>(framesDrawn)); });  // (its low 16 bits)
    VIDEO_SetPreRetraceCallback(showNext);
}

// LCE's Gamma between 0 and 100%: GX's own (a setting of the copy to the TV) has only 1.0, 1.7 and 2.2, so the picture is copied out a
// strip at a time and drawn back through c + g * 1.5 * c * (1 - c)^2, which is near c^(1 / (1 + 0.7 g)), the PC's.
// 100% is GX's 1.7 itself. ponytail: the darkest tenth is lifted less than by the PC's curve; a lookup texture would match it.
void applyGamma(float g) {
    if (g <= 0.0f || g >= 0.995f) return;  // (present does 100%)
    leaveWorld();
    constexpr int kStrip = 48;
    static u8* strip = nullptr;
    const u16 w = static_cast<u16>(screenWidth & ~3);
    if (strip == nullptr) strip = static_cast<u8*>(memalign(32, GX_GetTexBufferSize(w, kStrip, GX_TF_RGBA8, GX_FALSE, 0)));  // (120 KB, kept)
    if (strip == nullptr) return;
    loadClipSpace();
    GX_SetViewport(0, 0, static_cast<f32>(screenWidth), static_cast<f32>(screenHeight), 0.0F, 1.0F);
    GX_SetScissor(0, 0, screenWidth, screenHeight);
    GX_SetCullMode(GX_CULL_NONE);
    GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    GX_SetColorUpdate(GX_TRUE);
    GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    GX_SetFog(GX_FOG_NONE, 0, 0, 0, 0, GXColor{0, 0, 0, 0});
    const u8 k = static_cast<u8>(std::clamp(g, 0.0f, 1.0f) * 0.75f * 255.0f + 0.5f);
    GX_SetTevKColor(GX_KCOLOR0, GXColor{k, k, k, 255});
    // c(1 - c), then that (1 - c) twice over, then c + k of it.
    const u8 in[3][4] = {{GX_CC_TEXC, GX_CC_ZERO, GX_CC_TEXC, GX_CC_ZERO}, {GX_CC_CPREV, GX_CC_ZERO, GX_CC_TEXC, GX_CC_ZERO}, {GX_CC_ZERO, GX_CC_CPREV, GX_CC_KONST, GX_CC_TEXC}};
    GX_SetNumTevStages(3);
    for (u8 s = 0; s < 3; ++s) {
        GX_SetTevOrder(s, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
        GX_SetTevKColorSel(s, GX_TEV_KCSEL_K0);
        GX_SetTevColorIn(s, in[s][0], in[s][1], in[s][2], in[s][3]);
        GX_SetTevColorOp(s, GX_TEV_ADD, GX_TB_ZERO, s == 1 ? GX_CS_SCALE_2 : GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GX_SetTevAlphaIn(s, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA);
        GX_SetTevAlphaOp(s, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    }
    for (int y = 0; y < screenHeight; y += kStrip) {
        const u16 h = static_cast<u16>(std::min(kStrip, screenHeight - y));
        GX_SetTexCopySrc(0, static_cast<u16>(y), w, h);
        GX_SetTexCopyDst(w, h, GX_TF_RGBA8, GX_FALSE);
        GX_CopyTex(strip, GX_FALSE);
        GX_PixModeSync();
        GX_InvalidateTexAll();
        GXTexObj obj;
        GX_InitTexObj(&obj, strip, w, h, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
        GX_InitTexObjLOD(&obj, GX_NEAR, GX_NEAR, 0, 0, 0, GX_FALSE, GX_FALSE, GX_ANISO_1);
        GX_LoadTexObj(&obj, GX_TEXMAP0);
        const float top = 1.0f - 2.0f * static_cast<float>(y) / static_cast<float>(screenHeight), bottom = 1.0f - 2.0f * static_cast<float>(y + h) / static_cast<float>(screenHeight);
        const float right = -1.0f + 2.0f * static_cast<float>(w) / static_cast<float>(screenWidth);
        GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
        vertex(-1, top, 0.5f, 0xFFFFFFFFu, 0, 0);
        vertex(right, top, 0.5f, 0xFFFFFFFFu, 1, 0);
        vertex(right, bottom, 0.5f, 0xFFFFFFFFu, 1, 1);
        vertex(-1, bottom, 0.5f, 0xFFFFFFFFu, 0, 1);
        GX_End();
    }
    GX_SetNumTevStages(1);
    texturesChanged = true;  // (texture map 0 holds the strip now)
}

// The retrace interrupt, before the TV's registers are set: the next finished frame goes on. Counted for the log: how many retraces each
// frame stayed, and what a repeated one waited for.
static u32 heldFor = 0;
static FrameTimes times;
static void showNext(u32) {
    ++heldFor;
    if (framesDrawn == framesShown) {
        if (framesMade == framesShown) ++times.lateCpu;
        else ++times.lateGpu;
        return;
    }
    framesShown = framesShown + 1;
    ++times.held[std::min<u32>(heldFor, times.held.size()) - 1];
    heldFor = 0;
    VIDEO_SetNextFramebuffer(xfb[(framesShown - 1) % 3]);
    VIDEO_Flush();
}
FrameTimes takeFrameTimes() {
    const u32 level = IRQ_Disable();
    const FrameTimes out = times;
    times = {};
    IRQ_Restore(level);
    return out;
}

// The frame is handed to the GPU and the TV; the wait is only for a buffer to make the next one in: until the frame before this is shown.
void present() {
    leaveWorld();
    static int frames = 0;
    if (++frames == 600) {
        frames = 0;
        std::printf("[gx] ms a frame: gui %.2f sky %.2f entity %.2f lines %.2f cracks %.2f held %.2f world %.2f tv wait %.2f\n",
                    ticks_to_microsecs(spentTicks[1]) / 600000.0, ticks_to_microsecs(spentTicks[4]) / 600000.0, ticks_to_microsecs(spentTicks[5]) / 600000.0,
                    ticks_to_microsecs(spentTicks[6]) / 600000.0, ticks_to_microsecs(spentTicks[7]) / 600000.0, ticks_to_microsecs(spentTicks[9]) / 600000.0,
                    ticks_to_microsecs(spentTicks[10]) / 600000.0, ticks_to_microsecs(spentTicks[11]) / 600000.0);
        for (u64& t : spentTicks) t = 0;
    }
    GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GX_SetColorUpdate(GX_TRUE);
    GX_SetScissor(0, 0, screenWidth, screenHeight);
    GX_SetDispCopyGamma(falcon::gl::displayGamma >= 0.995f ? GX_GM_1_7 : GX_GM_1_0);  // (LCE's Gamma at 100%; below that: applyGamma)
    GX_CopyDisp(xfb[framesMade % 3], GX_TRUE);
    framesMade = framesMade + 1;
    GX_SetDrawSync(static_cast<u16>(framesMade));
    GX_Flush();
    Spend spend{11};
    while (framesMade - framesShown > 1) VIDEO_WaitVSync();
}

long takeSkippedDraws() {
    const long n = skippedDraws;
    skippedDraws = 0;
    return n;
}

// A world is about to be played: the panorama and the logo (1.3 MB) go to the card until they are drawn again. Written once a start; after that
// they are only let go. (The other 512 KB picture is the item icons' atlas, filled a part at a time: no picture that came whole is as big as the logo.)
void parkPictures() {
    GX_DrawDone();
    ++stateSerial;
    static long end = 0;
    std::FILE* file = nullptr;
    bool room = true;
    for (auto& [name, cube] : cubeMaps)
        for (Texture& face : cube.faces) room = room && park(face, file, end);
    for (auto& [name, t] : textures)
        if (t.whole && textureBytes(t) >= 512 * 1024) room = room && park(t, file, end);
    if (file != nullptr) std::fclose(file);
    if (!room) end = -1;
}

void memoryUse(double& textureMB, double& bufferMB) {
    std::size_t t = 0, b = 0;
    for (const auto& [name, texture] : textures) t += texture.data != nullptr ? textureBytes(texture) : 0;
    for (const auto& [name, cube] : cubeMaps)
        for (const Texture& face : cube.faces) t += face.data != nullptr ? textureBytes(face) : 0;
    for (const auto& [name, array] : textureArrays)
        for (const Texture& layer : array.layers) t += layer.data != nullptr ? textureBytes(layer) : 0;
    for (const auto& [name, bytes] : buffers) b += bytes.capacity();
    textureMB = static_cast<double>(t) / 1048576.0;
    bufferMB = static_cast<double>(b) / 1048576.0;
}

void install() {
    gl::applyGamma = applyGamma;
    gl::TexImage2D = texImage2D;
    gl::TexImage3D = texImage3D;
    gl::TexSubImage3D = texSubImage3D;
    gl::CopyBufferSubData = copyBufferSubData;
    gl::CullFace = setCullFace;
    gl::FrontFace = setFrontFace;
    gl::TexSubImage2D = texSubImage2D;
    gl::TexParameteri = texParameteri;
    gl::BindTexture = bindTexture;
    gl::ActiveTexture = activeTexture;
    gl::DeleteTextures = deleteTextures;
    gl::BindBuffer = bindBuffer;
    gl::BufferData = bufferData;
    gl::BufferSubData = bufferSubData;
    gl::DeleteBuffers = deleteBuffers;
    gl::BindVertexArray = bindVertexArray;
    gl::DeleteVertexArrays = deleteVertexArrays;
    gl::EnableVertexAttribArray = enableVertexAttribArray;
    gl::VertexAttribPointer = vertexAttribPointer;
    gl::ShaderSource = shaderSource;
    gl::DeleteShader = deleteShader;
    gl::AttachShader = attachShader;
    gl::LinkProgram = linkProgram;
    gl::DeleteProgram = deleteProgram;
    gl::UseProgram = useProgram;
    gl::GetUniformLocation = getUniformLocation;
    gl::Uniform1i = uniform1i;
    gl::Uniform1f = uniform1f;
    gl::Uniform2f = uniform2f;
    gl::Uniform3f = uniform3f;
    gl::Uniform4f = uniform4f;
    gl::UniformMatrix4fv = uniformMatrix4fv;
    gl::Enable = enable;
    gl::Disable = disable;
    gl::Viewport = setViewport;
    gl::Scissor = setScissor;
    gl::BlendFuncSeparate = blendFuncSeparate;
    gl::BlendColor = blendColor;
    gl::DepthFunc = depthFunc;
    gl::DepthMask = depthMask;
    gl::ColorMask = colorMask;
    gl::ClearColor = setClearColor;
    gl::Clear = clear;
    gl::BindFramebuffer = bindFramebuffer;
    gl::GetIntegerv = getIntegerv;
    gl::DrawArrays = drawArrays;
    gl::DrawElements = drawElements;
    gl::DrawElementsBaseVertex = drawElementsBaseVertex;
    gl::MultiDrawElementsBaseVertex = multiDrawElementsBaseVertex;
    gl::ReadPixels = readPixels;
}

}  // namespace falcon::wii
