#include "falcon/game/panorama.hpp"

#include "falcon/gfx/gl.hpp"
#include "falcon/util/math.hpp"

#include <exception>

namespace falcon {

void Panorama::render(GuiGraphics& graphics, float deltaTicks, int blurRadius) {
    if (shouldSpin_) spin_ = wrapDegrees(spin_ + deltaTicks * speed_ * 0.1f);

    // The panorama is a separate 3D pass drawn behind everything else.
    graphics.renderer().flush();
    if (!broken_) {
        try {
            renderer_.render(10.0f, -spin_, graphics.framebufferWidth(), graphics.framebufferHeight(), blurRadius);
        } catch (const std::exception&) {
            // Its six pictures did not decode (the Wii out of memory, first needed on the loading screen after a portal): a plain dark
            // background for the rest of the game instead of ending it. ponytail: not tried again.
            broken_ = true;
            gl::BindFramebuffer(gl::FRAMEBUFFER, 0);  // (it may have stopped while drawing off-screen: everything after went there and nothing showed)
        }
    }
    graphics.renderer().restoreState();
    if (broken_) graphics.fillScreen(0xFF101010u);

    // panorama_overlay.png is a single pixel stretched over the whole screen.
    const Texture2D& overlay = graphics.textures().get("gui/title/background/panorama_overlay.png");
    graphics.blit(overlay, -graphics.insetX(), -graphics.insetY(), 0.0f, 0.0f, graphics.screenWidth(), graphics.screenHeight(), 16, 128, 16,
                  128);
}

}  // namespace falcon
