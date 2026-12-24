#include "models.hpp"

#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/worldgen/biome.hpp"
#include "falcon/worldgen/legacy_noise.hpp"

#include <gccore.h>
#include <malloc.h>

#include <cstdio>
#include <cstring>
#include <memory>

namespace {

// Reads the big-endian file through a buffer of its own (one fread per number would crawl on the SD card).
class Reader {
public:
    explicit Reader(std::FILE* f) : f_(f), buffer_(64 * 1024) {}
    bool ok() const { return ok_; }
    void bytes(void* out, std::size_t n) {
        auto* p = static_cast<std::uint8_t*>(out);
        while (n > 0 && ok_) {
            if (at_ == size_) {
                size_ = std::fread(buffer_.data(), 1, buffer_.size(), f_);
                at_ = 0;
                if (size_ == 0) {
                    ok_ = false;
                    return;
                }
            }
            const std::size_t take = std::min(n, size_ - at_);
            std::memcpy(p, &buffer_[at_], take);
            at_ += take;
            p += take;
            n -= take;
        }
    }
    std::uint8_t u8() {
        std::uint8_t v = 0;
        bytes(&v, 1);
        return v;
    }
    std::uint16_t u16() {
        std::uint16_t v = 0;
        bytes(&v, 2);  // (the Wii is big-endian, as the file)
        return v;
    }
    std::uint32_t u32() {
        std::uint32_t v = 0;
        bytes(&v, 4);
        return v;
    }
    float f32() {
        float v = 0;
        bytes(&v, 4);
        return v;
    }

private:
    std::FILE* f_;
    std::vector<std::uint8_t> buffer_;
    std::size_t at_ = 0, size_ = 0;
    bool ok_ = true;
};

}  // namespace

BakedModels::~BakedModels() { std::free(textures_); }

bool BakedModels::load(const char* path, std::string& error) {
    std::FILE* f = std::fopen(path, "rb");
    if (!f) {
        error = std::string("no ") + path + " (falcon_bake_wii makes it)";
        return false;
    }
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> closer(f, std::fclose);
    Reader in(f);
    char magic[4] = {};
    in.bytes(magic, 4);
    if (std::memcmp(magic, "FWM1", 4) != 0) {
        error = std::string(path) + " is not a baked model file";
        return false;
    }

    textureCount_ = in.u32();
    if (in.u32() != kTile) {
        error = "the baked pictures are not 16 x 16";
        return false;
    }
    textures_ = static_cast<std::uint8_t*>(memalign(32, textureCount_ * kTextureBytes));
    std::vector<falcon::RenderType> layerTypes(textureCount_);
    for (std::size_t i = 0; i < textureCount_; ++i) {
        layerTypes[i] = static_cast<falcon::RenderType>(in.u8());
        in.bytes(textures_ + i * kTextureBytes, kTextureBytes);
    }
    DCFlushRange(textures_, static_cast<u32>(textureCount_ * kTextureBytes));
    memory_ = textureCount_ * kTextureBytes;

    std::vector<falcon::QuadList> lists(in.u32());
    for (falcon::QuadList& list : lists) {
        auto quads = std::make_shared<std::vector<falcon::ModelQuad>>(in.u32());
        for (falcon::ModelQuad& q : *quads) {
            for (auto& p : q.pos) {
                for (float& v : p) v = in.f32();
            }
            for (auto& uv : q.uv) {
                for (float& v : uv) v = in.f32();
            }
            q.layer = in.u16();
            q.cullFace = static_cast<std::int8_t>(in.u8());
            q.tint = static_cast<std::int8_t>(in.u8());
            q.face = in.u8();
            q.shade = in.u8() != 0;
            q.shadeFace = static_cast<std::int8_t>(in.u8());
            q.axial = in.u8() != 0;
            q.ao = in.u8() != 0;
            q.type = static_cast<falcon::RenderType>(in.u8());
        }
        memory_ += quads->size() * sizeof(falcon::ModelQuad);
        list = std::move(quads);
    }

    renders_.resize(in.u32());
    for (falcon::StateRender& s : renders_) {
        s.kind = static_cast<falcon::RenderKind>(in.u8());
        for (auto& l : s.faceLayer) l = in.u16();
        for (auto& t : s.faceTint) t = static_cast<std::int8_t>(in.u8());
        s.type = static_cast<falcon::RenderType>(in.u8());
        s.fluidStill = in.u16();
        s.fluidFlow = in.u16();
        s.fluidTint = static_cast<std::int8_t>(in.u8());
        s.isLava = in.u8() != 0;
        s.tintSource = in.u8();
        s.tintConstant = in.u32();
        s.cullSame = in.u8() != 0;
        s.leaves = in.u8() != 0;
        s.parts.resize(in.u32());
        for (falcon::ModelPart& part : s.parts) {
            part.totalWeight = static_cast<int>(in.u32());
            part.variants.resize(in.u32());
            for (falcon::ModelVariant& v : part.variants) {
                const std::uint32_t list = in.u32();
                v.quads = list < lists.size() ? lists[list] : nullptr;
                v.weight = static_cast<int>(in.u32());
            }
        }
        memory_ += sizeof(falcon::StateRender) + s.parts.size() * sizeof(falcon::ModelPart);
    }
    stateRender_.resize(in.u32());
    for (std::uint16_t& r : stateRender_) r = static_cast<std::uint16_t>(in.u32());
    biomes_.resize(in.u32());
    for (BiomeColor& c : biomes_) {
        c.grass = in.u32();
        c.foliage = in.u32();
        c.dry = in.u32();
        c.water = in.u32();
        c.grassModifier = in.u8();
    }
    memory_ += stateRender_.size() * 2 + biomes_.size() * sizeof(BiomeColor);
    if (!in.ok() || renders_.empty()) {
        error = std::string(path) + " is cut short";
        return false;
    }
    return true;
}

const falcon::StateRender& BakedModels::render(falcon::Block block) const {
    const std::size_t id = falcon::stateId(block);
    return renders_[id < stateRender_.size() ? stateRender_[id] : 0];
}

const void* BakedModels::texture(int layer) const {
    return textures_ + (static_cast<std::size_t>(layer) < textureCount_ ? static_cast<std::size_t>(layer) : 0) * kTextureBytes;
}

// Only where a chunk has no biomes: the plains colours, as BlockModels::tintColor gives them.
std::uint32_t BakedModels::tintColor(const falcon::StateRender& state, int, int, int) const {
    switch (static_cast<falcon::TintSource>(state.tintSource)) {
        case falcon::TintSource::Grass: return 0x91BD59;
        case falcon::TintSource::Foliage: return 0x77AB2F;
        case falcon::TintSource::DryFoliage: return 0xAE9F57;
        case falcon::TintSource::Water: return 0x3F76E4;
        case falcon::TintSource::Constant: return state.tintConstant;
        case falcon::TintSource::None: break;
    }
    return 0xFFFFFF;
}

// The game's biome blend, as BlockModels::fillTints does it. ponytail: a copy of that function (it lives in the PC renderer, which
// the Wii does not build); move it beside BiomeGrid if it ever changes.
bool BakedModels::fillTints(const std::shared_ptr<const falcon::BiomeGrid>* biomes, int originX, int originY, int originZ, falcon::TintGrid& out) const {
    if (biomes_.empty() || biomes == nullptr || !biomes[4]) return false;
    constexpr int kRadius = 2;  // a 5 x 5 average
    const int y = originY + 8;
    const falcon::worldgen::BiomeTemperatureNoise& noise = falcon::worldgen::BiomeTemperatureNoise::instance();
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            unsigned grass[3] = {}, foliage[3] = {}, dry[3] = {}, water[3] = {};
            int count = 0;
            for (int dz = -kRadius; dz <= kRadius; ++dz) {
                for (int dx = -kRadius; dx <= kRadius; ++dx) {
                    const int bx = x + dx, bz = z + dz;
                    const auto& near = biomes[((bx >> 4) + 1) + 3 * ((bz >> 4) + 1)];
                    const std::shared_ptr<const falcon::BiomeGrid>& grid = near ? near : biomes[4];
                    const std::size_t id = grid->at(bx & 15, y, bz & 15);
                    const BiomeColor& c = id < biomes_.size() ? biomes_[id] : biomes_[0];
                    std::uint32_t g = c.grass;
                    if (c.grassModifier == static_cast<std::uint8_t>(falcon::worldgen::GrassColorModifier::DarkForest)) {
                        g = ((g & 0xFEFEFE) + 0x28340A) >> 1;
                    } else if (c.grassModifier == static_cast<std::uint8_t>(falcon::worldgen::GrassColorModifier::Swamp)) {
                        const double n = noise.biomeInfo((originX + bx) * 0.0225, (originZ + bz) * 0.0225);
                        g = n < -0.1 ? 0x4C3A0Au : 0x6A7039u;
                    }
                    for (int k = 0; k < 3; ++k) {
                        const int shift = 16 - 8 * k;
                        grass[k] += (g >> shift) & 0xFF;
                        foliage[k] += (c.foliage >> shift) & 0xFF;
                        dry[k] += (c.dry >> shift) & 0xFF;
                        water[k] += (c.water >> shift) & 0xFF;
                    }
                    ++count;
                }
            }
            const auto pack = [count](const unsigned (&s)[3]) {
                return ((s[0] / static_cast<unsigned>(count)) << 16) | ((s[1] / static_cast<unsigned>(count)) << 8) | (s[2] / static_cast<unsigned>(count));
            };
            const std::size_t i = static_cast<std::size_t>(z * 16 + x);
            out.grass[i] = pack(grass);
            out.foliage[i] = pack(foliage);
            out.dryFoliage[i] = pack(dry);
            out.water[i] = pack(water);
        }
    }
    return true;
}
