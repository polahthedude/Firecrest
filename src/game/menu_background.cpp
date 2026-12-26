#include "falcon/game/menu_background.hpp"

#include "falcon/ui/widgets.hpp"

namespace falcon {

void renderMenuBackground(GuiGraphics& graphics, Panorama& panorama, const GameOptions& options,
                          int /*guiWidth*/, int /*guiHeight*/, float deltaTicks, int tintTop) {
    if (consoleStyle) return panorama.render(graphics, deltaTicks);  // (LCE's stays as it is on the title: PanoramaRenderer::soft)
    panorama.render(graphics, deltaTicks, options.menuBackgroundBlurriness);
    graphics.fillScreen(0x40000000u, tintTop);
}

}  // namespace falcon
