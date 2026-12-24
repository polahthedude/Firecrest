// Bakes what the Wii needs to draw blocks into one file: the game's own BlockModels run for every block state on the PC, so the Wii never
// reads models, blockstates or PNGs. Written big-endian, as the Wii reads it.
//
//   falcon_bake_wii <out file>          (finds the game's assets the way the tests do)
//
// The file (ports/wii/models.hpp reads it):
//   "FWM1"
//   textures: u32 count, u32 tile (16); each: u8 render type, then tile*tile texels of RGB5A3 in the GPU's 4x4 tiles (big-endian u16)
//   quad lists: u32 count; each: u32 quads; each quad: 12 f32 corners, 8 f32 uv, u16 layer, i8 cull face, i8 tint, u8 face, u8 shade,
//               i8 shade face, u8 axial, u8 ao, u8 render type
//   renders: u32 count; each: u8 kind, 6 u16 face layers, 6 i8 face tints, u8 render type, u16 fluid still, u16 fluid flow, i8 fluid tint,
//            u8 lava, u8 tint source, u32 tint constant, u8 cull same, u8 leaves, u32 parts; each part: u32 total weight, u32 variants;
//            each variant: u32 quad list, u32 weight
//   states: u32 count; each: u32 render
//   biomes: u32 count; each: u32 grass, u32 foliage, u32 dry foliage, u32 water, u8 grass modifier
#include "falcon/assets/asset_locator.hpp"
#include "falcon/assets/resource_manager.hpp"
#include "falcon/render/block_models.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace {

struct Out {
    std::vector<unsigned char> bytes;
    void u8(unsigned v) { bytes.push_back(static_cast<unsigned char>(v)); }
    void u16(unsigned v) {
        u8(v >> 8);
        u8(v);
    }
    void u32(std::uint32_t v) {
        u16(v >> 16);
        u16(v & 0xFFFF);
    }
    void f32(float f) {
        std::uint32_t v;
        std::memcpy(&v, &f, 4);
        u32(v);
    }
};

// A texel as RGB5A3: opaque ones 1RRRRRGGGGGBBBBB, the rest 0AAARRRRGGGGBBBB.
std::uint16_t rgb5a3(const unsigned char* p) {
    if (p[3] >= 0xE0) return static_cast<std::uint16_t>(0x8000 | (p[0] >> 3) << 10 | (p[1] >> 3) << 5 | p[2] >> 3);
    return static_cast<std::uint16_t>((p[3] >> 5) << 12 | (p[0] >> 4) << 8 | (p[1] >> 4) << 4 | p[2] >> 4);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fputs("usage: falcon_bake_wii <out file>\n", stderr);
        return 2;
    }
    const falcon::AssetSearchResult assets = falcon::locateAssets(std::nullopt);
    if (!assets.location) {
        std::fputs("the game's assets were not found\n", stderr);
        return 1;
    }
    const std::filesystem::path root = assets.location->root.parent_path();
    std::string error;
    const auto registry = falcon::BlockRegistry::loadFromGameData(root, std::filesystem::temp_directory_path() / "falcon_bake_wii", error);
    if (!registry) {
        std::fprintf(stderr, "block registry: %s\n", error.c_str());
        return 1;
    }
    falcon::installBlockRegistry(registry);
    auto generator = falcon::worldgen::OverworldGenerator::create(root, *registry, 12345, error);
    if (!generator) {
        std::fprintf(stderr, "generator: %s\n", error.c_str());
        return 1;
    }
    falcon::ResourceManager resources(assets.location->root);
    resources.setDataRoot(root);  // (entity-models.json: chests are drawn from the game's entity models)
    falcon::BlockModels models(resources, *registry);
    models.setBiomes(&generator->biomes());

    // Every state, so every picture it uses gets its layer.
    std::vector<const falcon::StateRender*> states(registry->stateCount());
    for (std::size_t id = 0; id < states.size(); ++id) states[id] = &models.render(static_cast<falcon::Block>(id));

    // Quad lists and renders, each kept once.
    std::map<const void*, std::uint32_t> listIndex;
    std::vector<falcon::QuadList> lists;
    std::map<std::vector<unsigned char>, std::uint32_t> renderIndex;
    std::vector<std::vector<unsigned char>> renders;
    std::vector<std::uint32_t> stateRender(states.size());
    for (std::size_t id = 0; id < states.size(); ++id) {
        const falcon::StateRender& s = *states[id];
        Out r;
        r.u8(static_cast<unsigned>(s.kind));
        for (const auto l : s.faceLayer) r.u16(l);
        for (const auto t : s.faceTint) r.u8(static_cast<unsigned char>(t));
        r.u8(static_cast<unsigned>(s.type));
        r.u16(s.fluidStill);
        r.u16(s.fluidFlow);
        r.u8(static_cast<unsigned char>(s.fluidTint));
        r.u8(s.isLava);
        r.u8(s.tintSource);
        r.u32(s.tintConstant);
        r.u8(s.cullSame);
        r.u8(s.leaves);
        r.u32(static_cast<std::uint32_t>(s.parts.size()));
        for (const falcon::ModelPart& part : s.parts) {
            r.u32(static_cast<std::uint32_t>(part.totalWeight));
            r.u32(static_cast<std::uint32_t>(part.variants.size()));
            for (const falcon::ModelVariant& v : part.variants) {
                const auto [it, added] = listIndex.try_emplace(v.quads.get(), static_cast<std::uint32_t>(lists.size()));
                if (added) lists.push_back(v.quads);
                r.u32(it->second);
                r.u32(static_cast<std::uint32_t>(v.weight));
            }
        }
        const auto [it, added] = renderIndex.try_emplace(r.bytes, static_cast<std::uint32_t>(renders.size()));
        if (added) renders.push_back(r.bytes);
        stateRender[id] = it->second;
    }

    Out out;
    for (const char c : {'F', 'W', 'M', '1'}) out.u8(static_cast<unsigned char>(c));
    // Textures: every layer at 16 x 16 (an animation strip or a bigger picture gives its first frame, every n-th texel).
    constexpr int kTile = 16;
    const std::size_t layers = models.layerCount();
    out.u32(static_cast<std::uint32_t>(layers));
    out.u32(kTile);
    for (std::size_t i = 0; i < layers; ++i) {
        const falcon::Image image = models.layerImage(static_cast<std::uint16_t>(i));
        out.u8(static_cast<unsigned>(models.layerType(static_cast<std::uint16_t>(i))));
        const int step = std::max(1, image.width / kTile);
        for (int by = 0; by < kTile; by += 4) {
            for (int bx = 0; bx < kTile; bx += 4) {
                for (int y = by; y < by + 4; ++y) {
                    for (int x = bx; x < bx + 4; ++x) {
                        const unsigned char magenta[4] = {255, 0, 255, 255};
                        const bool inside = (x * step) < image.width && (y * step) < image.height;
                        out.u16(rgb5a3(inside ? &image.rgba[(static_cast<std::size_t>(y * step) * static_cast<std::size_t>(image.width) + static_cast<std::size_t>(x * step)) * 4] : magenta));
                    }
                }
            }
        }
    }
    out.u32(static_cast<std::uint32_t>(lists.size()));
    for (const falcon::QuadList& list : lists) {
        out.u32(list ? static_cast<std::uint32_t>(list->size()) : 0u);
        if (!list) continue;
        for (const falcon::ModelQuad& q : *list) {
            for (const auto& p : q.pos) {
                for (const float f : p) out.f32(f);
            }
            for (const auto& uv : q.uv) {
                for (const float f : uv) out.f32(f);
            }
            out.u16(q.layer);
            out.u8(static_cast<unsigned char>(q.cullFace));
            out.u8(static_cast<unsigned char>(q.tint));
            out.u8(q.face);
            out.u8(q.shade);
            out.u8(static_cast<unsigned char>(q.shadeFace));
            out.u8(q.axial);
            out.u8(q.ao);
            out.u8(static_cast<unsigned>(q.type));
        }
    }
    out.u32(static_cast<std::uint32_t>(renders.size()));
    for (const auto& r : renders) out.bytes.insert(out.bytes.end(), r.begin(), r.end());
    out.u32(static_cast<std::uint32_t>(stateRender.size()));
    for (const std::uint32_t r : stateRender) out.u32(r);
    // The tint colours of each biome (BlockModels::setBiomes worked them out).
    const auto& biomes = models.biomeColors();
    out.u32(static_cast<std::uint32_t>(biomes.size()));
    for (const falcon::BlockModels::BiomeColor& c : biomes) {
        out.u32(c.grass);
        out.u32(c.foliage);
        out.u32(c.dry);
        out.u32(c.water);
        out.u8(c.grassModifier);
    }

    std::FILE* f = std::fopen(argv[1], "wb");
    if (!f || std::fwrite(out.bytes.data(), 1, out.bytes.size(), f) != out.bytes.size()) {
        std::fprintf(stderr, "could not write %s\n", argv[1]);
        return 1;
    }
    std::fclose(f);
    std::printf("%zu states, %zu kinds of render, %zu quad lists, %zu textures, %zu biomes: %zu bytes\n", states.size(), renders.size(), lists.size(), layers, biomes.size(),
                out.bytes.size());
    return 0;
}
