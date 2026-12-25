#pragma once

#include "falcon/assets/image.hpp"
#include "falcon/render/entity_model.hpp"

#include <array>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <cstdint>
#include <string>
#include <vector>

namespace falcon {

// A mount in its window (InventoryScreen.extractEntityInInventoryFollowsMouse): its model standing in a box, turned towards the mouse, drawn by the
// CPU at the exact pixel size of the box and handed back as an image. (The player is drawn by GameSession::drawPlayerPreview.)
class PlayerPreview {
public:
    struct View {
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // the box in GUI units
        int guiScale = 1;                     // pixels per GUI unit
        float scale = 30.0f;                  // GUI units per block (30 in the survival inventory, 20 in the creative one)
        float offsetY = 0.0625f;              // the model sits this much (blocks) below the middle of the box
        float mouseX = 0.0f, mouseY = 0.0f;   // the mouse, in GUI units
        // Cape, Jacket, Left Sleeve, Right Sleeve, Left Pant Leg, Right Pant Leg, Hat: the Skin Customization options.
        std::array<bool, 7> parts = {true, true, true, true, true, true, true};
    };

    // Each layer a model with its picture and a tint (0xRRGGBB), drawn in order over the
    // ones before; `height` the mob's (the figure is raised by half of it), `entityScale` its renderer's scale.
    struct Layer {
        const EntityPart* model = nullptr;
        const Image* texture = nullptr;
        std::uint32_t tint = 0xFFFFFF;
    };
    [[nodiscard]] static Image renderModel(const std::vector<Layer>& layers, const View& view, float height, float entityScale);
};

}  // namespace falcon
