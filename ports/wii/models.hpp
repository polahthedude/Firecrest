// The block models and textures the PC baked for the Wii (ports/wii/tools/bake_wii.cpp): every state's StateRender, the model quads and the
// pictures, already in the GPU's RGB5A3 format, plus the tint colours of each biome. What the mesher asks of a BlockRenderProvider.
#pragma once

#include "falcon/world/block_render.hpp"

#include <cstdint>
#include <string>
#include <vector>

class BakedModels final : public falcon::BlockRenderProvider {
public:
    ~BakedModels() override;
    // Reads the file (sd:/falcon/models.bin); false with `error` set when it cannot.
    bool load(const char* path, std::string& error);

    const falcon::StateRender& render(falcon::Block block) const override;
    std::uint32_t tintColor(const falcon::StateRender& state, int x, int y, int z) const override;
    bool fillTints(const std::shared_ptr<const falcon::BiomeGrid>* biomes, int originX, int originY, int originZ, falcon::TintGrid& out) const override;

    static constexpr int kTile = 16;                             // every picture is 16 x 16
    static constexpr std::uint32_t kTextureBytes = kTile * kTile * 2;  // RGB5A3
    // Picture `layer` (32-byte aligned, in the GPU's own layout), or the first one for a layer that does not exist.
    [[nodiscard]] const void* texture(int layer) const;
    [[nodiscard]] std::size_t textureCount() const { return textureCount_; }
    [[nodiscard]] std::size_t memoryBytes() const { return memory_; }

private:
    struct BiomeColor {
        std::uint32_t grass, foliage, dry, water;
        std::uint8_t grassModifier;
    };
    std::vector<falcon::StateRender> renders_;
    std::vector<std::uint16_t> stateRender_;  // state id -> renders_
    std::vector<BiomeColor> biomes_;
    std::uint8_t* textures_ = nullptr;
    std::size_t textureCount_ = 0;
    std::size_t memory_ = 0;
};
