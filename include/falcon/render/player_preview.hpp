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

class ResourceManager;

// The player drawn in the inventory screens (the game's InventoryScreen.extractEntityInInventoryFollowsMouse): the real player model
// (`entity-models.json`) wearing the default skin, standing in a box with its body and head turned towards the mouse, drawn by the CPU
// at the exact pixel size of the box (no smoothing, as the game draws it) and handed back as an image.
class PlayerPreview {
public:
    struct View {
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // the box in GUI units
        int guiScale = 1;                     // pixels per GUI unit
        float scale = 30.0f;                  // GUI units per block (30 in the survival inventory, 20 in the creative one)
        float offsetY = 0.0625f;              // the model sits this much (blocks) below the middle of the box
        float mouseX = 0.0f, mouseY = 0.0f;   // the mouse, in GUI units
        double ageTicks = 0.0;                // the player's age: the arms sway a little as they do in the game
        // The armour worn (helmet, chestplate, leggings, boots): item names, trims (armorTrim) and leather dyes (or -1).
        std::array<std::string, 4> armor, trim;
        std::array<int, 4> dye{-1, -1, -1, -1};
        // Cape, Jacket, Left Sleeve, Right Sleeve, Left Pant Leg, Right Pant Leg, Hat: the Skin Customization options.
        std::array<bool, 7> parts = {true, true, true, true, true, true, true};
    };

    // Null (and `error`) when the model or the skin cannot be read.
    [[nodiscard]] static std::unique_ptr<PlayerPreview> create(const ResourceManager& resources, const std::filesystem::path& gameDataDir, std::string& error);

    // The picture of the box: (x1 - x0) * guiScale by (y1 - y0) * guiScale pixels, transparent round the figure.
    [[nodiscard]] Image render(const View& view);

    // Any model the same way (a horse in its window): each layer a model with its picture and a tint (0xRRGGBB), drawn in order over the
    // ones before; `height` the mob's (the figure is raised by half of it), `entityScale` its renderer's scale.
    struct Layer {
        const EntityPart* model = nullptr;
        const Image* texture = nullptr;
        std::uint32_t tint = 0xFFFFFF;
    };
    [[nodiscard]] static Image renderModel(const std::vector<Layer>& layers, const View& view, float height, float entityScale);

private:
    EntityPart model_;
    Image skin_;
    std::array<std::optional<EntityPart>, 4> armorModels_;
    std::map<std::string, std::optional<Image>> pictures_;  // the armour's, read when first worn (none for one that cannot be)
    const ResourceManager* resources_ = nullptr;
};

}  // namespace falcon
