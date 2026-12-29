#pragma once

#include "falcon/game/screen_services.hpp"
#include "falcon/gfx/texture.hpp"
#include "falcon/ui/gui_graphics.hpp"

#include <optional>
#include <string>
#include <unordered_map>

namespace falcon {

// The resource packs' own pictures, for a screen that shows them: read when first drawn, one a frame (each is read off the card), and let go with
// the screen. The unknown pack's picture where there is none, or not yet.
class PackTextures {
public:
    const Texture2D& get(ScreenServices& services, const std::string& id, GuiGraphics& graphics) {
        auto it = read_.find(id);
        if (it == read_.end() && graphics.timeMillis() != readAt_) {
            readAt_ = graphics.timeMillis();
            const auto image = services.packs.picture(id, {services.gameDir / "falcon_cache" / "icons", services.dataRoot / "pack_icons"});
            it = read_.emplace(id, std::nullopt).first;
            if (image && !image->empty()) it->second.emplace(*image, FilterMode::Nearest);
        }
        return it != read_.end() && it->second ? *it->second : graphics.textures().get("misc/unknown_pack.png");
    }

private:
    std::unordered_map<std::string, std::optional<Texture2D>> read_;  // (none: the pack has no picture)
    double readAt_ = -1.0;
};

}  // namespace falcon
