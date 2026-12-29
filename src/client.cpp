#include "falcon/assets/file_bundle.hpp"
#include "falcon/client.hpp"
#include "falcon/util/frame_parts.hpp"
#include "falcon/util/log.hpp"
#include "client_internal.hpp"
#include "falcon/util/console.hpp"

#include "falcon/audio/audio_engine.hpp"
#include "falcon/audio/music_manager.hpp"
#include "falcon/audio/sound_system.hpp"
#include "falcon/assets/asset_locator.hpp"
#include "falcon/assets/image.hpp"
#include "falcon/assets/resource_manager.hpp"
#include "falcon/assets/resource_source.hpp"
#include "falcon/gfx/gl.hpp"
#include "falcon/gfx/shader.hpp"
#include "falcon/gfx/gui_renderer.hpp"
#include "falcon/gfx/panorama_renderer.hpp"
#include "falcon/gfx/texture_manager.hpp"
#include "falcon/platform/dialog.hpp"
#include "falcon/platform/dirs.hpp"
#include "falcon/platform/memory.hpp"
#include "falcon/platform/second_screen.hpp"
#include "falcon/platform/window.hpp"
#include "falcon/game/server_packs.hpp"
#include "falcon/platform/download.hpp"
#include "falcon/resource_reloader.hpp"
#include "falcon/game/pack_icons.hpp"
#include "falcon/game/pack_progress_screen.hpp"
#include "falcon/world/server_list.hpp"
#include "falcon/text/font.hpp"
#include "falcon/text/language.hpp"
#include "falcon/text/text_layout.hpp"
#include "falcon/ui/menu_colors.hpp"
#include "falcon/ui/gui_graphics.hpp"
#include "falcon/net/server_pinger.hpp"
#include "falcon/game/game_options.hpp"
#include "falcon/game/dialog_screen.hpp"
#include "falcon/game/lectern_screen.hpp"
#include "falcon/game/sign_edit_screen.hpp"
#include "falcon/game/book_edit_screen.hpp"
#include "falcon/ui/gui_scale.hpp"
#include "falcon/game/now_playing_toast.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/game/game_ui.hpp"
#include "falcon/game/death_screen.hpp"
#include "falcon/game/end_screen.hpp"
#include "falcon/game/disconnected_screen.hpp"
#include "falcon/game/join_multiplayer_screen.hpp"
#include "falcon/game/remote_container_screen.hpp"
#include "falcon/gfx/frame_queue.hpp"
#include "falcon/game/chat_screen.hpp"
#include "falcon/game/crafting_screen.hpp"
#include "falcon/game/home_menu_screen.hpp"
#include "falcon/game/in_game_screen.hpp"
#include "falcon/game/lighting_audit.hpp"
#include "falcon/game/master_block_screen.hpp"
#include "falcon/game/reference_compare.hpp"
#include "falcon/game/screen_services.hpp"
#include "falcon/util/options_file.hpp"
#include "falcon/util/task_pool.hpp"
#include "falcon/util/slow_part.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/game/edition_badge.hpp"
#include "falcon/game/panorama.hpp"
#include "falcon/game/splash_manager.hpp"
#include "falcon/ui/sprite_manager.hpp"
#include "falcon/game/title_screen.hpp"
#include "falcon/ui/confirm_screen.hpp"
#include "falcon/world/level_info.hpp"
#include "falcon/world/old_worlds.hpp"
#include "falcon/version.hpp"
#include "falcon/util/random_seed.hpp"

#include <algorithm>
#include <array>
#include <future>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <limits>
#include <memory>
#include <random>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <vector>

#ifdef __wii__
namespace falcon::wii {
void parkPictures();       // (ports/wii/gx_gl.cpp)
extern bool loadingWorld;  // (ports/wii/platform_wii.cpp: frames while a world loads)
}
void heapTraceDump(const char* when) __attribute__((weak));  // (ports/wii/heap_trace.cpp, in a -DFALCON_WII_HEAP_TRACE=ON build only)
#endif

namespace falcon {
namespace {

constexpr const char* kGameVersion = "26.4.1";

// FALCON_LOW_MEM: the frame read a row at a time and written as it is read, an uncompressed PNG (each row a stored deflate block in an
// IDAT of its own): a few KB instead of the whole frame and its compressed copy, which the Wii's heap often had no block for.
bool saveFrameByRows(const std::filesystem::path& file, int width, int height) {
    std::FILE* f = std::fopen(file.string().c_str(), "wb");
    if (f == nullptr) return false;
    static std::array<std::uint32_t, 256> crcTable = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t n = 0; n < 256; ++n) {
            std::uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[n] = c;
        }
        return t;
    }();
    const auto be32 = [](std::uint8_t* p, std::uint32_t v) { p[0] = static_cast<std::uint8_t>(v >> 24), p[1] = static_cast<std::uint8_t>(v >> 16), p[2] = static_cast<std::uint8_t>(v >> 8), p[3] = static_cast<std::uint8_t>(v); };
    bool ok = true;
    const auto chunk = [&](const char* type, const std::uint8_t* data, std::size_t n) {
        std::uint8_t head[8];
        be32(head, static_cast<std::uint32_t>(n));
        std::memcpy(head + 4, type, 4);
        std::uint32_t crc = 0xFFFFFFFFu;
        for (std::size_t i = 4; i < 8; ++i) crc = crcTable[(crc ^ head[i]) & 0xFF] ^ (crc >> 8);
        for (std::size_t i = 0; i < n; ++i) crc = crcTable[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
        std::uint8_t tail[4];
        be32(tail, crc ^ 0xFFFFFFFFu);
        ok = ok && std::fwrite(head, 1, 8, f) == 8 && std::fwrite(data, 1, n, f) == n && std::fwrite(tail, 1, 4, f) == 4;
    };
    static const std::uint8_t signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    ok = std::fwrite(signature, 1, 8, f) == 8;
    std::uint8_t ihdr[13] = {};
    be32(ihdr, static_cast<std::uint32_t>(width));
    be32(ihdr + 4, static_cast<std::uint32_t>(height));
    ihdr[8] = 8;  // 8 bits a channel
    ihdr[9] = 2;  // RGB
    chunk("IHDR", ihdr, sizeof(ihdr));
    const std::size_t rowBytes = 1 + static_cast<std::size_t>(width) * 3;  // (filter byte "none", then the pixels; a stored block holds 65535)
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(width) * 4), idat(2 + 5 + rowBytes + 4);
    std::uint32_t a = 1, b = 0;  // the zlib stream's Adler-32
    gl::PixelStorei(gl::PACK_ALIGNMENT, 1);
    for (int y = 0; y < height && ok; ++y) {
        gl::ReadPixels(0, height - 1 - y, width, 1, gl::RGBA, gl::UNSIGNED_BYTE, rgba.data());  // (GL's rows run bottom to top)
        std::size_t n = 0;
        if (y == 0) idat[n++] = 0x78, idat[n++] = 0x01;  // zlib: deflate, no dictionary
        idat[n++] = y == height - 1 ? 1 : 0;              // a stored block, the last one on the last row
        idat[n++] = static_cast<std::uint8_t>(rowBytes), idat[n++] = static_cast<std::uint8_t>(rowBytes >> 8);
        idat[n++] = static_cast<std::uint8_t>(~rowBytes), idat[n++] = static_cast<std::uint8_t>(~rowBytes >> 8);
        const std::size_t rowAt = n;
        idat[n++] = 0;
        for (int x = 0; x < width; ++x)
            for (int c = 0; c < 3; ++c) idat[n++] = rgba[static_cast<std::size_t>(x) * 4 + static_cast<std::size_t>(c)];
        for (std::size_t i = rowAt; i < n; ++i) {
            a = (a + idat[i]) % 65521u;
            b = (b + a) % 65521u;
        }
        if (y == height - 1) be32(idat.data() + n, (b << 16) | a), n += 4;
        chunk("IDAT", idat.data(), n);
    }
    chunk("IEND", nullptr, 0);
    ok = std::fclose(f) == 0 && ok;
    return ok;
}

bool saveFrameOrThrow(const std::filesystem::path& file, int width, int height) {
    if (std::getenv("FALCON_LOW_MEM") != nullptr) return saveFrameByRows(file, width, height);
    std::vector<unsigned char> pixels(static_cast<std::size_t>(width) *
                                      static_cast<std::size_t>(height) * 4);
    gl::PixelStorei(gl::PACK_ALIGNMENT, 1);
    gl::ReadPixels(0, 0, width, height, gl::RGBA, gl::UNSIGNED_BYTE, pixels.data());

    // OpenGL rows run bottom to top.
    const std::size_t stride = static_cast<std::size_t>(width) * 4;
    for (int y = 0; y < height / 2; ++y) {
        auto* top = pixels.data() + static_cast<std::size_t>(y) * stride;
        auto* bottom = pixels.data() + static_cast<std::size_t>(height - 1 - y) * stride;
        std::swap_ranges(top, top + stride, bottom);
    }
    // The framebuffer has no meaningful alpha.
    for (std::size_t i = 3; i < pixels.size(); i += 4) pixels[i] = 255;
    return writePng(file, width, height, pixels.data());
}

// A frame that cannot be saved for want of memory (the Wii, near its limit: 1.2 MB for the pixels) is a failed screenshot, not the end of the game.
bool saveFrame(const std::filesystem::path& file, int width, int height) {
    try {
        return saveFrameOrThrow(file, width, height);
    } catch (const std::bad_alloc&) {
        return false;
    }
}

// Screen changes requested by buttons are applied between frames.
class ClientNavigator final : public ScreenNavigator {
public:
    ClientNavigator(Window& window, std::function<void()> buttonClick)
        : window_(window), buttonClick_(std::move(buttonClick)) {}

    void push(std::unique_ptr<Screen> screen) override { pendingPush_ = std::move(screen); }
    void pop() override { pendingPops_ = std::max(pendingPops_, popsAbove_ + 1); }
    void popBeneath() override { popsAbove_ = pendingPops_; }
    void quit() override { window_.requestClose(); }
    [[nodiscard]] Screen* beneath(const Screen& screen) const override {
        if (stack_ != nullptr) {
            for (std::size_t i = 1; i < stack_->size(); ++i)
                if ((*stack_)[i].get() == &screen) return (*stack_)[i - 1].get();
        }
        return nullptr;
    }
    void playButtonClick() override {
        if (buttonClick_) buttonClick_();
    }
    void playMenuSound(const char* event) override {
        if (menuSound_) menuSound_(event);
    }
    std::function<void(const char*)> menuSound_;
    [[nodiscard]] bool isShiftDown() const override { return holdShift_ || window_.shiftDown(); }
    [[nodiscard]] bool isControlDown() const override { return window_.keyDown(341) || window_.keyDown(345); }  // GLFW left / right control
    void setHoldShift(bool hold) { holdShift_ = hold; }  // --shift
    [[nodiscard]] UiContext& ui() override { return *ui_; }
    void setUi(UiContext& context) { ui_ = &context; }  // set before the first screen is built
    void setButtonClick(std::function<void()> callback) { buttonClick_ = std::move(callback); }
    void pointerPosition(double& x, double& y) const override {
        if (pointer_) pointer_(x, y);
    }
    void pointAt(double x, double y) override {
        if (pointAt_) pointAt_(x, y);
    }
    std::function<void(double&, double&)> pointer_;  // (the GUI's mouse, set once it is known)
    std::function<void(double, double)> pointAt_;
    [[nodiscard]] bool pointerStepped() const override { return stepped_ && stepped_(); }
    std::function<bool()> stepped_;

    [[nodiscard]] bool pending() const { return pendingPops_ > 0 || pendingPush_ != nullptr; }  // (a change was asked for)
    // Applies pending changes to `stack` (root screen at index 0). Returns true if the top
    // screen changed and therefore needs its widgets rebuilt.
    bool apply(std::vector<std::unique_ptr<Screen>>& stack) {
        bool changed = false;
        stack_ = &stack;
        for (; pendingPops_ > 0 && stack.size() > 1; --pendingPops_) {
            stack.pop_back();
            changed = true;
        }
        pendingPops_ = popsAbove_ = 0;
        if (pendingPush_) {
            stack.push_back(std::move(pendingPush_));
            changed = true;
        }
        return changed;
    }

private:
    Window& window_;
    std::function<void()> buttonClick_;
    UiContext* ui_ = nullptr;
    const std::vector<std::unique_ptr<Screen>>* stack_ = nullptr;
    std::unique_ptr<Screen> pendingPush_;
    int pendingPops_ = 0, popsAbove_ = 0;
    bool holdShift_ = false;
};

// LCE's Gamma on the PC's OpenGL: the finished picture copied into a texture and drawn back over itself through c^(1 / (1 + 0.7 g))
// (g 1: a gamma of 1.7, the Wii copy's own step; 2.2 washed the picture out). Nothing when it is 0, or where the copy is missing (Vulkan).
void applyDisplayGamma(int width, int height) {
    const float g = gl::displayGamma;
    if (gl::applyGamma != nullptr) return gl::applyGamma(g);
    if (g <= 0.0f || gl::CopyTexSubImage2D == nullptr || width <= 0 || height <= 0) return;
    static ShaderProgram shader;
    static gl::GLuint texture = 0, vao = 0;
    static gl::GLint uExponent = -1;
    static int texW = 0, texH = 0;
    if (vao == 0) {
        shader = ShaderProgram("legacy_gamma", R"(// vk: legacy_gamma.vert
#version 330 core
out vec2 vUv;
void main() {
    vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);
    vUv = p * 0.5 + 0.5;
    gl_Position = vec4(p, 0.0, 1.0);
}
)",
                               R"(// vk: legacy_gamma.frag
#version 330 core
in vec2 vUv;
uniform sampler2D uFrame;
uniform float uExponent;
out vec4 frag;
void main() { frag = vec4(pow(texture(uFrame, vUv).rgb, vec3(uExponent)), 1.0); }
)");
        uExponent = shader.uniform("uExponent");
        gl::GenVertexArrays(1, &vao);
        gl::GenTextures(1, &texture);
    }
    gl::ActiveTexture(gl::TEXTURE0);
    gl::BindTexture(gl::TEXTURE_2D, texture);
    if (texW != width || texH != height) {
        texW = width;
        texH = height;
        gl::TexImage2D(gl::TEXTURE_2D, 0, static_cast<gl::GLint>(gl::RGBA8), width, height, 0, gl::RGBA, gl::UNSIGNED_BYTE, nullptr);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(gl::NEAREST));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(gl::NEAREST));
    }
    gl::CopyTexSubImage2D(gl::TEXTURE_2D, 0, 0, 0, 0, 0, width, height);
    gl::Viewport(0, 0, width, height);
    gl::Disable(gl::DEPTH_TEST);
    gl::Disable(gl::BLEND);
    gl::Disable(gl::SCISSOR_TEST);
    gl::Disable(gl::CULL_FACE);
    shader.use();
    gl::Uniform1i(shader.uniform("uFrame"), 0);
    gl::Uniform1f(uExponent, 1.0f / (1.0f + 0.7f * g));
    gl::BindVertexArray(vao);
    gl::DrawArrays(gl::TRIANGLES, 0, 3);
    gl::BindVertexArray(0);
}

}  // namespace

Client::Client(ClientOptions options) : options_(std::move(options)) {}

std::string_view Client::name() const noexcept { return "Firecrest"; }
std::string_view Client::version() const noexcept { return FALCON_VERSION_STRING; }

int Client::run() {
    std::printf("%s v%s (targeting game %s)\n", name().data(), version().data(),
                kGameVersion);

    // ---- find the game assets -------------------------------------------------------------
    const AssetSearchResult search = locateAssets(options_.assetsDir);
    if (!search.location) {
        std::string message = std::string("Could not find the game ") + kGameVersion +
                              " assets.\n\n";
        for (const std::string& note : search.notes) message += "- " + note + "\n";
        message +=
            "\nPass --assets <dir> (or set FALCON_ASSETS_DIR) pointing at an unpacked 'assets' "
            "folder.";
        if (options_.capturePath || options_.background) {  // scripted runs never open a dialog
            std::fprintf(stderr, "[falcon] fatal: %s\n", message.c_str());
        } else {
            showErrorDialog("Firecrest - assets not found", message);
        }
        return 2;
    }
    falcon::log::line("assets: %s (%s)\n", search.location->root.generic_string().c_str(),
                search.location->source.c_str());
    if (options_.audioDevices) return runAudioDevices();
    if (options_.audioTest) return runAudioTest(ResourceManager(search.location->root));
    if (options_.auditLighting) {
        const std::filesystem::path auditGameDir = options_.gameDir ? *options_.gameDir : minecraftDir().value_or(".minecraft");
        return runLightingAudit(ResourceManager(search.location->root), search.location->root.parent_path(), auditGameDir / "falcon_cache");
    }

    if (options_.compareReference) {
        const std::filesystem::path compareGameDir = options_.gameDir ? *options_.gameDir : minecraftDir().value_or(".minecraft");
        return runReferenceCompare(ResourceManager(search.location->root), search.location->root.parent_path(), compareGameDir / "falcon_cache", *options_.compareReference);
    }
    // --mem-report: RAM after each loading step, to see what costs what.
    std::size_t lastMem = processWorkingSetBytes();
    const auto processStart = std::chrono::steady_clock::now() - std::chrono::duration_cast<std::chrono::steady_clock::duration>(
        std::chrono::duration<double, std::milli>(millisSinceProcessStart()));  // the OS-side start, not main()
    auto lastStageTime = processStart;
    const auto memStage = [&](const char* what) {
        if (!options_.memReport) return;
        const std::size_t now = processWorkingSetBytes();
        const auto stageNow = std::chrono::steady_clock::now();
        std::printf("[mem] %-26s heap %6.1f MB  %7.1f MB  (%+.1f)   t=%5.0f ms  (+%.0f)\n", what, static_cast<double>(heapBytes()) / 1048576.0, static_cast<double>(now) / 1048576.0,
                    (static_cast<double>(now) - static_cast<double>(lastMem)) / 1048576.0,
                    std::chrono::duration<double, std::milli>(stageNow - processStart).count(),
                    std::chrono::duration<double, std::milli>(stageNow - lastStageTime).count());
        lastStageTime = stageNow;
        lastMem = now;
    };
    memStage("process start");

    // ---- settings and resources ------------------------------------------------------------
    // The game folder and the settings saved in it (read first: they include the language).
    // Settings go to falcon_options.txt (never the real options.txt) whenever a screen is left and
    // when the game closes; automated captures only save when given their own --game-dir, so
    // they never touch the real folder.
    const std::filesystem::path gameDir = options_.gameDir ? *options_.gameDir : minecraftDir().value_or(".minecraft");
    const std::filesystem::path optionsPath = gameDir / "falcon_options.txt";
    const bool persistOptions = !options_.capturePath || options_.gameDir.has_value();
    OptionsFile optionsFile = OptionsFile::load(optionsPath);
    GameOptions gameOptions;
    gameOptions.load(optionsFile);
    if (options_.language) gameOptions.language = *options_.language;
    std::string savedOptionsText = optionsFile.toString();
    const auto saveOptions = [&] {
        if (!persistOptions) return;
        gameOptions.save(optionsFile);
        const std::string text = optionsFile.toString();
        if (text == savedOptionsText) return;  // nothing changed since the last save
        if (optionsFile.save(optionsPath)) {
            savedOptionsText = text;
        } else {
            falcon::log::line("could not save %s\n", optionsPath.string().c_str());
        }
    };

    // Resource packs change what the loaded resources hold while the game runs (see
    // ResourceReloader), so none of them is const; everything else only ever reads them through
    // const references.
    ResourceManager resources(search.location->root);
    if (options_.dataDir) resources.setDataRoot(*options_.dataDir);

    // ---- start-up loading that needs no OpenGL, on other threads ---------------------------
    // Creating the window and the GL context is the slowest single step (mostly the graphics
    // driver starting up), so everything that only reads and decodes files runs beside it.
    struct LoadedLanguage {
        Language language;
        std::string code;
        std::string warning;  // set when the chosen language could not be loaded and English was used
    };
    TaskPool loader(std::clamp(std::thread::hardware_concurrency() / 3, 2u, 4u));  // leaves the cores the main thread needs
    // The six panorama pictures are the longest jobs, so they go first.
    std::array<std::future<std::optional<Image>>, 6> faceLoad;
    for (unsigned face = 0; face < faceLoad.size(); ++face) {
#ifdef FALCON_CONSOLE
        // (one after the other, when each is asked for: decoded ahead they were 4 MB each, all six at once, and at render distance 6 the game ended at the title)
        faceLoad[face] = std::async(std::launch::deferred, [&resources, &gameDir, face] { return PanoramaRenderer::smallFace(resources, gameDir / "falcon_cache", face); });
#else
        faceLoad[face] = loader.submit([&resources, face] { return PanoramaRenderer::decodeFace(resources, face); });
#endif
    }
    auto languageLoad = loader.submit([&]() -> LoadedLanguage {
        try {
            return {Language::load(resources, gameOptions.language), gameOptions.language, {}};
        } catch (const std::exception& e) {  // a missing translation falls back to English
            return {Language::load(resources, "en_us"), "en_us", e.what()};
        }
    });
    auto fontLoad = loader.submit([&] { return Font::prepare(resources, "default"); });
    auto soundsLoad = loader.submit([&] { return SoundRegistry::load(resources); });
    auto splashLoad = loader.submit([&] { return SplashManager(resources); });
    // This is the C++ edition: the "STANDARD EDITION" badge under the logo is regenerated from the
    // game's own lettering (the original texture is never modified on disk).
    if (const char* style = std::getenv("FALCON_CONSOLE_UI")) consoleStyle = style[0] == '1';
    PanoramaRenderer::soft = consoleStyle;
#ifndef FALCON_CONSOLE
    // FALCON_SECOND_SCREEN=1: the 3DS's menus on a PC, for a picture of them (--size 800x480): the second screen is drawn off-screen, and
    // --capture saves it as <file>_below.png. A scripted click is in the window's own pixels, over all of whichever screen the menu is on.
    if (std::getenv("FALCON_SECOND_SCREEN") != nullptr) {
        consoleStyle = handheld = true;
        secondScreen.drawOn = [](bool second) {
            static RenderTarget below;
            static gl::GLint first[4] = {};
            if (second) {
                gl::GetIntegerv(gl::VIEWPORT, first);
                below.resize(320, 240);
                below.bindForDrawing();
            } else {
                gl::BindFramebuffer(gl::FRAMEBUFFER, 0);
                gl::Viewport(first[0], first[1], first[2], first[3]);
            }
            gl::Disable(gl::SCISSOR_TEST);
        };
    }
#endif
    auto badgeLoad = loader.submit([&]() -> std::optional<Image> {
        return options_.keepOriginalBadge ? std::nullopt : buildEditionBadge(resources);
    });

    // ---- window and GL (declared first, so it is destroyed last) --------------------------
    // Captures are automated runs: keep their window hidden and unfocused so they never appear over
    // whatever the person is doing. --background does the same for any other run. A normal run starts
    // hidden too and is shown with its first finished frame, so nothing blank is ever on screen.
    const bool background = options_.background || options_.capturePath.has_value();
    Window window(options_.width, options_.height, "Firecrest", background, /*startHidden=*/true, options_.borderless, options_.graphicsApi.value_or(gameOptions.graphicsApi));
    memStage("window + GL context");
    window.setIconFromExecutable();  // the Falcon icon linked into the exe
    memStage("window icon");
    // The Graphics API setting: what was chosen, and what the game really draws with (only OpenGL can draw it so far).
    {
        const std::string& apiNote = window.graphicsApiNote();
        falcon::log::line("graphics API: %s%s%s\n", std::string(graphicsApiId(window.graphicsApi())).c_str(), apiNote.empty() ? "" : " - ", apiNote.c_str());
    }
    falcon::log::line("%s%s on %s\n", window.graphicsApi() == GraphicsApi::Vulkan ? "" : "OpenGL ", reinterpret_cast<const char*>(gl::GetString(gl::VERSION)),
                reinterpret_cast<const char*>(gl::GetString(gl::RENDERER)));

    {
        int ww = 0;
        int wh = 0;
        int fw = 0;
        int fh = 0;
        window.windowSize(ww, wh);
        window.framebufferSize(fw, fh);
        falcon::log::line("window %dx%d, framebuffer %dx%d\n", ww, wh, fw, fh);
        const auto glText = [](gl::GLenum name) {
            const auto* text = reinterpret_cast<const char*>(gl::GetString(name));
            return text != nullptr ? std::string(text) : std::string("unknown");
        };
        falcon::log::info("gpu", "vendor %s; renderer %s; version %s; shading language %s", glText(gl::VENDOR).c_str(), glText(gl::RENDERER).c_str(), glText(gl::VERSION).c_str(),
                          glText(0x8B8C).c_str());  // (GL_SHADING_LANGUAGE_VERSION)
        falcon::log::info("options", "render distance %d, vsync %s, max framerate %d, GUI scale %d, language %s", gameOptions.renderDistance,
                          gameOptions.enableVsync ? "on" : "off",
                          gameOptions.framerateLimit, gameOptions.guiScale, gameOptions.language.c_str());
    }

    // ---- turn the loaded data into GL objects and screens ---------------------------------
    LoadedLanguage loadedLanguage = languageLoad.get();
    if (!loadedLanguage.warning.empty()) {
        falcon::log::line("language %s: %s; using English\n", gameOptions.language.c_str(), loadedLanguage.warning.c_str());
        gameOptions.language = loadedLanguage.code;
    }
    Language language = std::move(loadedLanguage.language);
    memStage("language");
    Font font = Font::fromData(fontLoad.get());
    memStage("font");
    for (const std::string& w : font.warnings()) falcon::log::line("font: %s\n", w.c_str());
    falcon::log::line("loaded %zu language strings\n", language.size());

    TextureManager textures(resources);
    menuColors = menuColorsFrom(resources);
    if (!options_.keepOriginalBadge) {
        const std::optional<Image> badge = badgeLoad.get();
        if (badge) textures.add(kEditionTexturePath, *badge);
        falcon::log::line("title badge: %s\n",
                    badge ? (consoleStyle ? "the console's" : "C++ EDITION") : "kept the original (unexpected edition.png layout)");
    }
    memStage("textures + badge");
    SpriteManager sprites(resources);
    memStage("sprites");
    GuiRenderer guiRenderer;
    memStage("gui renderer");
    PanoramaRenderer panoramaRenderer([&faceLoad](unsigned face) -> Image {
        auto image = faceLoad[face].get();
        if (!image) throw std::runtime_error("missing or broken panorama face " + PanoramaRenderer::faceLocation(face).toString());
        return std::move(*image);
    });
    memStage("panorama renderer");
    GuiGraphics graphics(guiRenderer, sprites, textures, font);
    std::optional<Font> altFont;  // (the enchanting table's galactic words)
    try {
        altFont.emplace(Font::load(resources, "alt"));
        graphics.setAltFont(&*altFont);
    } catch (const std::exception& e) {
        falcon::log::line("font alt: %s\n", e.what());
    }
    Panorama panorama(panoramaRenderer);
    // FALCON_LOW_MEM lets the title's cube map go once a world has loaded, and reads its faces again on the way back. Not the Wii: a
    // face read needs two 4 MB blocks at once, which a heap after a long play seldom has (the title came back without its panorama),
    // so there it goes to the card as it is, with the logo.
    const auto releasePanorama = [&] {
#ifdef __wii__
        falcon::wii::parkPictures();
        return;
#endif
        if (std::getenv("FALCON_LOW_MEM") == nullptr || secondScreen.there()) return;  // (the second screen's menus have it behind them in a world too)
        panoramaRenderer.release([&resources, &gameDir](unsigned face) {
#ifdef FALCON_CONSOLE
            auto image = PanoramaRenderer::smallFace(resources, gameDir / "falcon_cache", face);
#else
            auto image = PanoramaRenderer::decodeFace(resources, face);
#endif
            if (!image) throw std::runtime_error("missing or broken panorama face " + PanoramaRenderer::faceLocation(face).toString());
            return std::move(*image);
        });
    };
    bool wasPlaying = false;
    SplashManager splashes = splashLoad.get();
    memStage("splashes");

    // ---- title screen ---------------------------------------------------------------------
    std::mt19937 rng(options_.seed ? *options_.seed : static_cast<unsigned>(randomSeed()));
    const std::time_t nowTime = std::time(nullptr);
    const std::tm* today = std::localtime(&nowTime);

    TitleScreenOptions titleOptions;
    titleOptions.splash = splashes.pick(today->tm_mon + 1, today->tm_mday, rng);
    titleOptions.fadeIn = true;
    titleOptions.easterEggLogo = std::uniform_real_distribution<float>(0.0f, 1.0f)(rng) < 1.0e-4f;
    titleOptions.versionText = std::string("Firecrest " FALCON_VERSION_STRING " (impl. ") + kGameVersion + ")";

    // ---- sound -----------------------------------------------------------------------------
    // Captures are silent by default so automated runs never play through your speakers. The output
    // device is opened on a background thread (the saved device, else the system default), so
    // start-up never waits for the OS audio stack; sounds are no-ops until it is ready.
    const bool silent = options_.mute || (options_.capturePath && !options_.forceAudio);
    AudioEngine audio(silent ? AudioEngine::Mode::Offline : AudioEngine::Mode::Deferred);
    if (silent) {
        falcon::log::line("audio: muted\n");
    } else {
        audio.selectDevice(gameOptions.audioDevice);
        audio.refreshDevices();  // so the Device button already knows the outputs when it is opened
    }
    memStage("audio (opening)");
    const unsigned soundSeed = options_.seed ? *options_.seed : static_cast<unsigned>(randomSeed());
    SoundSystem sounds(resources, audio, gameOptions, soundSeed, soundsLoad.get());
    MusicManager music(sounds, gameOptions, soundSeed + 1);
    falcon::log::line("sounds.json: %zu events\n", sounds.registry().size());
    memStage("sounds.json");

    ClientNavigator navigator(window, [&sounds] { sounds.playButtonClick(); });
    navigator.menuSound_ = [&sounds](const char* event) { sounds.playMenuSound(event); };

    // "Now playing" toast: shown when a menu track starts, if the Music Toast option allows it.
    if (options_.musicToast) gameOptions.musicToast = MusicToast::PauseAndToast;
    NowPlayingToast nowPlayingToast;
    double nowMillis = 0.0;  // the loop's clock, for callbacks that fire inside music.update()
    music.onTrackStarted = [&](const std::string& track) {
        if (gameOptions.musicToast != MusicToast::PauseAndToast) return;
        std::string key = track;
        std::replace(key.begin(), key.end(), '/', '.');  // music/game/ebb -> music.game.ebb
        nowPlayingToast.show(language.get(key), nowMillis);
    };
    // The resource packs the Resource Packs screen can list: the built-ins plus whatever is in
    // <game folder>/resourcepacks.
    // (and in Falcon's own folder, %LOCALAPPDATA%\\Falcon\\resourcepacks, which is made here like the game makes its own at startup so that there is a place to put them)
    std::vector<std::filesystem::path> extraPackFolders;
    if (const auto falconDir = falconDataDir(); falconDir && !options_.gameDir) {
        extraPackFolders.push_back(*falconDir / "resourcepacks");
        std::error_code ignored;
        std::filesystem::create_directories(extraPackFolders.back(), ignored);
    }
    if (!options_.gameDir) {
        std::error_code ignored;
        std::filesystem::create_directories(gameDir / "resourcepacks", ignored);
    }
    PackRepository packs = PackRepository::load(language, search.location->root, gameDir, std::move(extraPackFolders));
    falcon::log::line("resource packs: %zu available\n", packs.packs().size());
    memStage("resource pack list");

    // Applies a new pack selection in the background; update() below swaps it in between frames.
    ResourceReloader reloader(ReloadTargets{resources, packs, language, font, textures, sprites,
                                            panoramaRenderer, splashes, sounds, !options_.keepOriginalBadge,
                                            gameOptions.language});
    // The item pictures of the packs that are on, made behind the game (and the screen that shows it).
    std::function<void(const ResourceManager&)> loadRegistries;  // (set below, once there are screen services)
    PackIcons packIconMaker(gameDir / "falcon_cache" / "icons", FALCON_VERSION_STRING " " + std::string(kGameVersion) + "/1",
                            [&loadRegistries](const ResourceManager& r) { loadRegistries(r); },
#ifdef FALCON_CONSOLE
                            true);
#else
                            std::getenv("FALCON_READY_ICONS") != nullptr);  // (a console's way, to look at on a PC)
#endif
    enum class Ask { None, Player, Server, Start } packScreen = Ask::None;  // who the progress screen is to be opened for
    bool packWork = false;  // pictures were being made last frame
    int framebufferNowW = options_.width;  // the window's current size, for the GUI Scale button's range
    int framebufferNowH = options_.height;
    ScreenServices services{language, font, panorama, gameOptions, sounds, music, packs, {}, gameDir, {},
                            loadLanguageList(resources), nullptr, {}, {}, "Player", {}, {}, {}, {}, {}, {}, &resources};
    if (options_.username && !options_.username->empty()) services.playerName = *options_.username;
    if (options_.uuid) services.playerUuid = *options_.uuid;
    services.accessToken = options_.accessToken;
    services.accounts = std::make_shared<net::Accounts>(gameDir / "accounts");
    if (services.accounts->current()) useAccount(services);  // (before what the program was started with)
    services.maxGuiScale = [&] { return calculateGuiScale(framebufferNowW, framebufferNowH, /*requested=*/0, false); };
    GameUiContext gameUi(services);  // what the UI library needs from the game
    navigator.setUi(gameUi);
    loadRegistries = [&services](const ResourceManager& r) { loadGameRegistries(services, r); };
    services.packsChanged = [&] {
        reloader.request(gameOptions.resourcePacks, gameOptions.language);
        packScreen = Ask::Player;
    };
    if (!gameOptions.resourcePacks.empty()) {  // the saved selection
        reloader.request(gameOptions.resourcePacks, gameOptions.language);
        packScreen = Ask::Start;
    }
    // The world being played (null in the menus). Declared before the screens: they hold a pointer to it, so they
    // must be destroyed first. The renderer inside owns GL objects, so it also has to go before the window.
    std::unique_ptr<GameSession> session;
    std::optional<std::string> worldToStart = options_.play;
    std::optional<std::string> serverToJoin = options_.connect;
    std::optional<std::map<std::string, net::Bytes>> cookies;  // what the last server asked to be kept for the one it sends the player to
    bool quitWorldRequested = false;
    bool savingShown = false;              // the console look: the frame that says the world is being saved is up, the next one leaves it
    std::optional<double> iconDue;         // when the world's picture is taken (icon.png), for one that has none
    const int reopenSeconds = std::getenv("FALCON_TEST_REOPEN") ? std::atoi(std::getenv("FALCON_TEST_REOPEN")) : 0;
    std::optional<std::chrono::steady_clock::time_point> readySince;
    std::vector<std::string> pendingEdits = options_.edits;
    std::vector<std::string> pendingGives = options_.give;
    std::optional<std::array<float, 4>> pendingVitals = options_.vitals;
    std::optional<long long> pendingTime = options_.dayTime;
    std::optional<int> pendingGameType = options_.gameType;
    std::optional<double> pendingDropFrom = options_.dropFrom;
    navigator.setHoldShift(options_.holdShift);
    // A world being opened: what takes seconds to read is made on a thread (GameSession::prepare) while the loading screen draws.
    std::future<GameSession::Prepared> preparing;
    std::future<void> early;  // consoles: the blocks and items, the same for every world, read while the title is up (6 s of a 3DS's loading)
    int titleFrames = 0;
    std::optional<LevelInfo> preparingInfo;
    struct Joining {
        std::string address;
        int port;
        ServerAddress at;  // (hypixel.net: its SRV record says mc.hypixel.net)
    };
    std::shared_ptr<Joining> joining;  // what is prepared is for this server
    bool leftWorld = false;  // a world was played and then quit (a --capture run then no longer waits for one)
    services.startWorld = [&worldToStart](const std::string& folder) { worldToStart = folder; };
    services.quitWorld = [&quitWorldRequested] { quitWorldRequested = true; };
    // The resource packs of the server the player is on: over the player's own while they are there.
    ServerPacks serverPacks(gameDir / "downloads");
    serverPacks.apply = [&](ServerPacks::Sources sources) {
        reloader.setServerPacks(std::move(sources));
        reloader.request(gameOptions.resourcePacks, gameOptions.language);
        if (reloader.busy()) packScreen = Ask::Server;
    };
    serverPacks.loading = [&] { return reloader.busy(); };
    serverPacks.answer = [&session](const PackId& id, PackAnswer what) {
        static constexpr const char* kSaid[] = {"loaded", "declined", "download failed", "accepted", "downloaded", "bad address", "could not be loaded", "taken off"};
        falcon::log::line("server resource pack: %s\n", kSaid[static_cast<std::size_t>(what)]);
        if (session) session->answerPack(id, what);
    };
    std::vector<ServerPackOffer> packOffers;  // the player is being asked about these
    ServerPackStatus packStatus = ServerPackStatus::Prompt;  // what was answered before, for this server (servers.dat)
    std::string packServer;
    services.dataRoot = resources.dataRoot();
    services.joinServer = [&serverToJoin](const std::string& address) { serverToJoin = address; };
    std::optional<std::pair<std::string, std::string>> disconnected;  // a server session that ended: the title (a language key) and the reason, shown once the world is gone
    std::vector<std::unique_ptr<Screen>> screens;  // [0] is the main menu; others open on top
    screens.push_back(std::make_unique<TitleScreen>(navigator, services, titleOptions));
    // What a crash report says the client was doing (asked when the program crashes, so they only read): the screen, the window and the world. The guard takes them out again before what
    // they look at is gone.
    struct ContextGuard {
        ~ContextGuard() {
            for (const char* name : {"screen", "window", "options", "world"}) falcon::log::removeContext(name);
        }
    } contextGuard;
    falcon::log::addContext("screen", [&screens] { return screens.empty() ? std::string("(none)") : falcon::log::typeName(typeid(*screens.back())); });
    falcon::log::addContext("window", [&window] {
        int w = 0, h = 0;
        window.framebufferSize(w, h);
        return std::to_string(w) + "x" + std::to_string(h) + " framebuffer, " + std::string(graphicsApiId(window.graphicsApi())) + (window.focused() ? ", focused" : ", not focused");
    });
    falcon::log::addContext("options", [&gameOptions] {
        return "render distance " + std::to_string(gameOptions.renderDistance) + ", language " + gameOptions.language;
    });
    falcon::log::addContext("world", [&session] { return session ? session->describe() : std::string("no world is open"); });

    // ---- input ----------------------------------------------------------------------------
    int guiScale = 1;
    int guiWidth = 0;  // (what the menus may use: the screen size option leaves guiInsetX and guiInsetY at each edge)
    int guiHeight = 0;
    int guiInsetX = 0, guiInsetY = 0;
    int firstWidth = 0, firstHeight = 0, firstInsetX = 0, firstInsetY = 0;  // (the same of the first screen, wherever the menus are)
    // The front screen laid out for the screen it is shown on. On a second one its prompt row is on the first, and leaves it the whole height.
    const auto fitScreen = [&] {
        Screen& front = *screens.back();
        secondScreen.menu = secondScreen.there() && !front.staysOnFirst();
        secondScreen.scale = secondScreen.menu ? front.scaleBelow() : 1;
        guiWidth = secondScreen.menu ? secondScreen.width / secondScreen.scale : firstWidth, guiHeight = secondScreen.menu ? secondScreen.height / secondScreen.scale : firstHeight;
        guiInsetX = secondScreen.menu ? 0 : firstInsetX, guiInsetY = secondScreen.menu ? 0 : firstInsetY;
        front.resize(guiWidth, guiHeight + (secondScreen.menu && consoleStyle && *front.prompts() != '\0' ? kConsolePromptRow : 0));
    };
    bool soundMissing = false;  // (a 3DS without the sound chip's firmware)
    bool panelFresh = true;  // the second screen held something else than the playing player's panel
    std::optional<std::pair<double, double>> fakeMouse = options_.mouse;  // debug override
    const auto guiMouse = [&](double& x, double& y) {
        double cx = 0.0;
        double cy = 0.0;
        int ww = 1;
        int wh = 1;
        window.cursorPosition(cx, cy);
        if (fakeMouse) {
            cx = fakeMouse->first;
            cy = fakeMouse->second;
        }
        window.windowSize(ww, wh);
        x = cx * static_cast<double>(guiWidth + 2 * guiInsetX) / static_cast<double>(std::max(ww, 1)) - guiInsetX;
        y = cy * static_cast<double>(guiHeight + 2 * guiInsetY) / static_cast<double>(std::max(wh, 1)) - guiInsetY;
    };
    navigator.pointer_ = guiMouse;
    double steppedX = -1.0e9, steppedY = -1.0e9;  // where the d-pad last put the pointer, in the window's units
    navigator.pointAt_ = [&](double x, double y) {  // (GUI units to the window's)
        int ww = 1, wh = 1;
        window.windowSize(ww, wh);
        fakeMouse.reset();  // (a scripted click's place gives way to it)
        steppedX = (x + guiInsetX) * ww / std::max(guiWidth + 2 * guiInsetX, 1), steppedY = (y + guiInsetY) * wh / std::max(guiHeight + 2 * guiInsetY, 1);
        window.setCursorPosition(steppedX, steppedY);
    };
    navigator.stepped_ = [&] {
        double cx = 0.0, cy = 0.0;
        window.cursorPosition(cx, cy);
        return !fakeMouse && std::abs(cx - steppedX) <= 1.0 && std::abs(cy - steppedY) <= 1.0;
    };
    bool stickWasPushed = false;
    std::optional<std::pair<double, double>> settling;  // where the pointer slides to, in GUI units
    std::pair<double, double> settledAt;
    bool firstFocused = false;  // (the first screen's first button gets the pointer too)
    bool leftDown = false;  // drives slider dragging
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    auto lastInput = start;  // (Reduce FPS When: AFK)
    double lastCursorX = 0.0, lastCursorY = 0.0;
    window.onMouseButton = [&](int button, int action) {
        lastInput = std::chrono::steady_clock::now();
        constexpr int kRelease = 0;  // GLFW_RELEASE
        constexpr int kPress = 1;    // GLFW_PRESS
        double x = 0.0;
        double y = 0.0;
        guiMouse(x, y);
        if (action == kPress) {
            if (button == 0) leftDown = true;
            screens.back()->mouseClicked(x, y, button);
        } else if (action == kRelease) {
            if (button == 0) leftDown = false;
            screens.back()->mouseReleased(x, y, button);
        }
    };
    // F2: a screenshot is taken at the end of the frame; a line at the bottom left says where it went (there is no chat yet).
    bool screenshotRequested = false;
    std::string overlayMessage;
    double overlayUntilMillis = 0.0;
    window.onKey = [&](int key, int action, int mods) {
        lastInput = std::chrono::steady_clock::now();
        constexpr int kEscape = 256;  // GLFW_KEY_ESCAPE
        constexpr int kPress = 1;     // GLFW_PRESS
        constexpr int kRepeat = 2;    // GLFW_REPEAT
        if (action == 0) {            // GLFW_RELEASE: the top screen hears it (the game mode switcher acts when F3 is let go), and so does the world
            screens.back()->keyReleased(key, mods);
            if (session != nullptr) session->onKeyReleased(key);
            return;
        }
        if (action != kPress && action != kRepeat) return;
        // The Wii's HOME button (the keyboard's Home, GLFW_KEY_HOME): the HOME Menu over whatever is open, and off again. Not while a world is
        // being read (its loading screen has to be the top one).
        if (consoleStyle && key == 268) {
            if (action != kPress || preparing.valid()) return;
            if (auto* home = dynamic_cast<HomeMenuScreen*>(screens.back().get())) return home->close();
            HomeMenuScreen::Actions actions;
            actions.inWorld = session != nullptr;
            actions.onServer = session != nullptr && session->isRemote();
            actions.save = [&session] {
                if (session == nullptr || session->isRemote()) return true;
                const bool saved = session->save();
                if (saved) session->setSavingEnabled(false);  // (leaving it now would write the same again)
                return saved;
            };
            actions.toTitle = services.quitWorld;
            actions.toSystemMenu = [&window] {
                exitToSystemMenu = true;
                window.requestClose();
            };
            navigator.push(std::make_unique<HomeMenuScreen>(navigator, *screens.back(), gameOptions.controls, std::move(actions)));
            return;
        }
        // Ctrl+B (KeyboardHandler, the Narrator Hotkey option): the narrator's next setting. ponytail: nothing here can speak, which is what the game says as well then.
        if (action == kPress && key == 66 && (mods & 2) != 0 && gameOptions.narratorHotkey && !screens.back()->bindingKey() && !screens.back()->wantsAllKeys()) {
            gameOptions.narrator = static_cast<NarratorMode>((static_cast<int>(gameOptions.narrator) + 1) % 4);
            saveOptions();
            overlayMessage = language.get("narrator.toast.disabled") + ": " + language.get("options.narrator.notavailable");
            overlayUntilMillis = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() + 5000.0;
            return;
        }
        // Keys that work on every screen, through whatever key they are bound to (a screen that is waiting for a key to
        // bind gets the key itself, so F11 can be rebound; the chat box gets every key but these two).
        if (action == kPress && !screens.back()->bindingKey()) {
            const auto bound = [&](const char* name) {
                const std::size_t index = keyMappingIndex(name);
                return index < kKeyMappingCount && gameOptions.keyBindings.key(index) == KeyId::keyboard(key);
            };
            if (bound("key.fullscreen")) {
                gameOptions.fullscreen = !window.isFullscreen();  // the main loop applies it
                saveOptions();
                return;
            }
            if (bound("key.screenshot")) {
                screenshotRequested = true;  // taken once the frame is drawn
                return;
            }
            if (bound("key.toggleGui") && !screens.back()->wantsAllKeys()) {
                if (session != nullptr) session->toggleHud();
                return;
            }
        }
        if (key == kEscape) {
            // Escape leaves the screen (Done does the same); the main menu ignores it. A screen that does
            // not close on Escape gets the key itself (Key Binds uses it to unbind the waiting action).
            if (action == kPress) {
                if (screens.back()->shouldCloseOnEsc()) {
                    sounds.playMenuSound("falcon:ui.back");
                    screens.back()->onClose();
                } else {
                    screens.back()->keyPressed(key, mods);
                }
            }
            return;
        }
        screens.back()->keyPressed(key, mods);
    };
    window.onChar = [&](unsigned int codePoint) { screens.back()->charTyped(codePoint); };
    window.onScroll = [&](double, double yOffset) {
        lastInput = std::chrono::steady_clock::now();
        double x = 0.0;
        double y = 0.0;
        guiMouse(x, y);
        screens.back()->mouseScrolled(x, y, yOffset);
    };

    // ---- main loop ------------------------------------------------------------------------
    std::vector<ScriptedClick> scriptedClicks = options_.clicks;
    std::vector<ScriptedMouse> scriptedMouse = options_.mouseEvents;
    std::vector<ScriptedScroll> scriptedScrolls = options_.scrolls;
    std::vector<ScriptedText> scriptedText = options_.typed;
    std::vector<ScriptedKey> scriptedKeys = options_.keys;
    std::vector<ScriptedPacks> scriptedPacks = options_.packs;
    std::vector<std::pair<int, double>> scriptedDistances = options_.renderDistances;
    auto last = start;
    bool lastVsync = true;
    int lastGuiScaleOption = gameOptions.guiScale;
    int lastScreenSize = gameOptions.screenSize;
    double screenMarksUntil = 0.0;  // (the corners of the new screen size, shown while it is being changed)
    int lastFbW = -1;
    int lastFbH = -1;
    bool memFirstFrame = false;
    bool windowShown = false;       // the window opens with the first finished frame
    bool trimAfterShow = false;     // hand back start-up memory once the window is up
    bool audioReported = false;     // the output device opens in the background: say when it is ready
    bool memSteady = false;
    FrameQueue frameQueue;          // keeps an uncapped window from queueing frames far ahead of the graphics card

    SlowSteps steps;  // (the main loop from end to end: what stood still in no marked part)
    while (!window.shouldClose()) {
        steps.done("frame: swap");
        // A screen that closed itself while it was drawn is gone before the next press: that press opened a screen over it which then called one that was no more.
        bool appliedEarly = navigator.pending() && navigator.apply(screens);
        if (appliedEarly) fitScreen();
        controlSettings = gameOptions.controls;
        sneakKeyToggles = gameOptions.toggleCrouch;
        try {
            { const SlowPart slow("events"); window.pollEvents(); }
            steps.done("frame: events");
        } catch (const std::bad_alloc&) {  // (the Wii's heap full: this frame's other presses are lost; opening or closing a screen ended the game)
            static unsigned lost = 0;
            if (lost++ % 60 == 0) falcon::log::line("out of memory at a button press: it did nothing (%u so far)\n", lost);
        }

        const auto now = Clock::now();
        const double millis = std::chrono::duration<double, std::milli>(now - start).count();
        const auto deltaTicks = static_cast<float>(
            std::chrono::duration<double, std::milli>(now - last).count() / 50.0);
        const double frameMillis = deltaTicks * 50.0;
        last = now;
        // A frame that took more than a quarter of a second while a world is open (not one that waited for the window to come back): the log says what the game was doing.
        if (session != nullptr && session->ready() && frameMillis > 250.0 && frameMillis < 5000.0 && !window.background()) {
            static double lastHitch = -1.0e9;
            if (millis - lastHitch > 2000.0) {
                lastHitch = millis;
                falcon::log::warn("perf", "a frame took %.0f ms (%s)", frameMillis, session->describe().c_str());
            }
        }

        nowMillis = millis;
        // (A test aid for slow frames, as a console has: FALCON_TEST_HITCH=<ms>,<every> makes every so-manyth frame of a world that much longer.)
        if (static const char* const hitch = std::getenv("FALCON_TEST_HITCH"); hitch != nullptr && session != nullptr && session->ready()) {
            static unsigned frame = 0;
            int ms = 0, every = 1;
            if (std::sscanf(hitch, "%d,%d", &ms, &every) >= 1 && ++frame % static_cast<unsigned>(std::max(1, every)) == 0) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        }
        // (FALCON_TEST_CARD=<ms>: from when a world is ready, each file the main thread reads takes that much longer and is named in the log: a console's card.)
        if (static const char* const card = std::getenv("FALCON_TEST_CARD"); card != nullptr) slowReadsOfThisThread(session != nullptr && session->ready() ? std::atoi(card) : 0);
        // (A test aid for the crash report: FALCON_TEST_CRASH=null|abort|throw|thread makes the client fail four seconds after it starts, the way the kind says.)
        if (static const char* const crashKind = std::getenv("FALCON_TEST_CRASH"); crashKind != nullptr && millis > 4000.0) {
            falcon::log::warn("test", "FALCON_TEST_CRASH=%s: failing now", crashKind);
            const std::string kind = crashKind;
            if (kind == "null") *static_cast<volatile int*>(nullptr) = 1;
            if (kind == "abort") std::abort();
            if (kind == "throw") throw std::runtime_error("a test error (FALCON_TEST_CRASH=throw)");
            if (kind == "thread") std::thread([] { throw std::logic_error("a test exception on a worker thread"); }).join();
        }
        if (session != nullptr && session->ready()) {
            const GameSession::BackgroundMusic m = session->backgroundMusic();
            if (dynamic_cast<EndScreen*>(screens.back().get()) != nullptr) music.setWorldMusic("music.credits", 0, 0, true);
            else music.setWorldMusic(m.sound, m.minDelay, m.maxDelay, m.replaceCurrent);
        }
        steps.done("frame: before music");
        music.update(deltaTicks);
        steps.done("frame: music");
        if (!silent && !audioReported && (audio.available() || !audio.error().empty())) {
            audioReported = true;
            if (audio.available()) {
                falcon::log::line("audio: '%s' at %d Hz (ready %.0f ms after launch)\n", audio.deviceName().c_str(),
                            audio.sampleRate(), millisSinceProcessStart());
            } else {
                falcon::log::line("audio: unavailable (%s); continuing without sound\n", audio.error().c_str());
            }
        }
#ifdef __3DS__
        // No sound for want of the chip's firmware, which only the player can put there: the title screen says how, and it plays as soon as it is there.
        if (soundMissing && audio.available()) audioReported = false;  // (say so in the log)
        soundMissing = !silent && !audio.available() && !audio.error().empty();
        if (static double nextLook = 0.0; soundMissing && millis >= nextLook) {
            nextLook = millis + 2000.0;
            if (std::FILE* f = std::fopen("sdmc:/3ds/dspfirm.cdc", "rb")) {
                std::fclose(f);
                audio.selectDevice("");
            }
        }
#endif

        int fbW = 0;
        int fbH = 0;
        window.framebufferSize(fbW, fbH);
        if (fbW <= 0 || fbH <= 0) {  // minimised
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        framebufferNowW = fbW;
        framebufferNowH = fbH;
        // Display options act on the window as soon as they change.
        if (gameOptions.enableVsync != lastVsync) {
            lastVsync = gameOptions.enableVsync;
            window.setVsync(lastVsync);
        }
        if (gameOptions.fullscreen != window.isFullscreen()) window.setFullscreen(gameOptions.fullscreen);
        const bool guiScaleChanged = gameOptions.guiScale != lastGuiScaleOption;
        lastGuiScaleOption = gameOptions.guiScale;
        const bool screenSizeChanged = consoleStyle && gameOptions.screenSize != lastScreenSize;
        lastScreenSize = gameOptions.screenSize;
        const bool windowResized = fbW != lastFbW || fbH != lastFbH || guiScaleChanged || screenSizeChanged;
        const int pointed = screenSizeChanged ? screens.back()->pointedTarget() : -1;  // (asked while the old size still places things)
        if (windowResized) {
            guiScale = calculateGuiScale(fbW, fbH, gameOptions.guiScale, /*forceUnicode=*/false);
            guiWidth = scaledSize(fbW, guiScale);
            guiHeight = scaledSize(fbH, guiScale);
            guiInsetX = consoleStyle ? guiWidth * (100 - gameOptions.screenSize) / 200 : 0;
            guiInsetY = consoleStyle ? guiHeight * (100 - gameOptions.screenSize) / 200 : 0;
            guiWidth -= 2 * guiInsetX, guiHeight -= 2 * guiInsetY;
            firstWidth = guiWidth, firstHeight = guiHeight, firstInsetX = guiInsetX, firstInsetY = guiInsetY;
            lastFbW = fbW;
            lastFbH = fbH;
        }
        // Resource packs that finished loading in the background go live here, between frames.
        // Screens are rebuilt so they pick up new text, and memory the old resources used is returned.
#ifdef FALCON_CONSOLE
        if (static bool wasBusy = false; reloader.busy() != wasBusy) {
            wasBusy = !wasBusy;
            if (wasBusy && session) session->makeRoomForPacks();
        }
#endif
        const bool resourcesReloaded = reloader.update();
#ifdef FALCON_CONSOLE
        packIconMaker.update(resources, ItemIcons::kMaxSize, session != nullptr || preparing.valid());
#else
        packIconMaker.update(resources, std::clamp(16 * (secondScreen.there() ? 2 : guiScale), 16, ItemIcons::kMaxSize), session != nullptr || preparing.valid());
#endif
        if (resourcesReloaded) {
            if (session) session->resourcesReloaded();
            trimWorkingSet();
        }
        if (session) session->finishPackChange();
        else if (!preparing.valid()) reloader.askOwed();
        serverPacks.update();

        // Leaving a world: close every screen above the title, then let the world go (its GL objects with it).
        if (quitWorldRequested && consoleStyle && session != nullptr && session->ready() && !session->isRemote() && !savingShown && (session->savingEnabled() || std::getenv("FALCON_TEST_SAVING") != nullptr)) {
            savingShown = true;
        } else if (static const bool held = std::getenv("FALCON_TEST_SAVING") != nullptr; quitWorldRequested && !(held && savingShown)) {  // (held: that frame stays, for a picture of it)
            quitWorldRequested = savingShown = false;
            iconDue.reset();
            leftWorld = !cookies;  // (sent on to another server, a --capture run goes on)
            (void)navigator.apply(screens);  // (a question whose answer was to leave closes now, not the screen that comes next)
            while (screens.size() > 1) screens.pop_back();
            services.session = nullptr;
            serverPacks.clear();
            packOffers.clear();
            falcon::log::line("[heap] leaving the world: %.1f MB in use (peak %.1f)\n", static_cast<double>(heapBytes()) / 1048576.0, static_cast<double>(heapPeakBytes()) / 1048576.0);
            if (consoleStyle)
                session->onWritingBack = [&, shown = Clock::now()](float progress) mutable {  // (a Minecraft world takes a while to write on a console)
                    if (Clock::now() - shown < std::chrono::milliseconds(250)) return;
                    shown = Clock::now();
                    gl::Viewport(0, 0, fbW, fbH);
                    gl::ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
                    gl::Clear(gl::COLOR_BUFFER_BIT | gl::DEPTH_BUFFER_BIT);
                    guiRenderer.begin(fbW, fbH, guiScale);
                    graphics.beginFrame(firstWidth, firstHeight, fbW, fbH, firstInsetX, firstInsetY);
                    drawConsoleLoading(graphics, firstWidth, firstHeight, "Preparing to Save Level", "Saving for Minecraft", progress);
                    guiRenderer.end();
                    window.swapBuffers();
                };
            session.reset();
            falcon::log::line("[heap] left the world: %.1f MB in use, %.1f free in one piece\n", static_cast<double>(heapBytes()) / 1048576.0, static_cast<double>(largestFreeBytes()) / 1048576.0);
#ifdef __wii__
            if (heapTraceDump != nullptr) heapTraceDump("left the world");
#endif
            music.setSituation(MusicManager::Situation::Menu);
            window.setCursorCaptured(false);
            trimWorkingSet();
            if (disconnected) {  // back to the server list, with the reason on top
                screens.push_back(std::make_unique<JoinMultiplayerScreen>(navigator, services));
                fitScreen();
                screens.push_back(std::make_unique<DisconnectedScreen>(navigator, services, disconnected->first, disconnected->second));
                disconnected.reset();
            }
            fitScreen();
            if (reopenSeconds > 0 && options_.play) worldToStart = options_.play;  // FALCON_TEST_REOPEN: straight back in (less than 0: once, to the title)
        }
        // Joining a server (--connect, or Join Server in the list): a session that plays on a server.
        if (serverToJoin && session == nullptr && !preparing.valid()) {
            std::string address = *serverToJoin;
            serverToJoin.reset();
            {
                ServerList saved(gameDir);
                saved.load();
                const auto entry = saved.find(packServer = address);
                packStatus = entry ? entry->packStatus : ServerPackStatus::Prompt;
            }
            int port = 25565;
            if (const auto colon = address.rfind(':'); colon != std::string::npos) {
                port = std::atoi(address.c_str() + colon + 1);
                address.erase(colon);
            }
            LevelInfo info;
            info.name = address;
            info.style = TerrainStyle::Flat;
            info.remote = true;
            joining = std::make_shared<Joining>(Joining{address, port, {}});
            preparingInfo = info;
            nextThreadMakesChunks(0);  // (as for a world of one's own, below)
            preparing = std::async(std::launch::async, [&services, &resources, info, to = joining] {
                to->at = resolveServerAddress(to->address, to->port);
                return GameSession::prepare(services, resources, info);
            });
            screens.push_back(std::make_unique<InGameScreen>(navigator, services));  // (its loading screen, until there is a session)
            fitScreen();
        }
        // Opening a world (Play, or --play): the session starts loading and the in-game screen goes on top.
        // A screen that asked to be closed and to start a world at once (Create New World) has a pop waiting: it is done before the world's screen goes on, or it would take that one off.
        if (worldToStart) {
            const std::string folder = *worldToStart;
            worldToStart.reset();
            appliedEarly |= navigator.apply(screens);
            auto levelInfo = readLevelInfo(gameDir / "saves" / pathFromUtf8(folder));
            if (levelInfo && !levelInfo->oldVersion.empty()) {  // (the world list has asked: SelectWorldScreen::joinSelected)
                // ponytail: the screen stands still meanwhile; it is folders renamed and some small files, a chunk is upgraded when it is read
                const std::string error = upgradeGameFolder(gameDir / "saves" / pathFromUtf8(folder));
                levelInfo = readLevelInfo(gameDir / "saves" / pathFromUtf8(folder));
                if (levelInfo && !error.empty()) levelInfo->fromGame = false, levelInfo->unreadable = error;
            }
            if (levelInfo && options_.gameType) levelInfo->gameType = *options_.gameType;  // --gamemode
            if (levelInfo && options_.cheats) levelInfo->allowCommands = true;               // --cheats
            if (!levelInfo) {
                falcon::log::line("cannot open world '%s': no readable level.dat\n", folder.c_str());
            } else if (!levelInfo->keepsSave()) {
                falcon::log::line("cannot open world '%s': %s\n", folder.c_str(), levelInfo->unreadable.c_str());
                leftWorld = true;  // (a --capture run does not wait for it)
                navigator.push(std::make_unique<ConfirmScreen>(navigator, "This Minecraft world cannot be opened", levelInfo->unreadable, language.get("gui.done"),
                                                                language.get("gui.cancel"), [](bool) {}));
            } else if (session == nullptr && !preparing.valid()) {
                preparingInfo = *levelInfo;
                falcon::log::line("[heap] opening the world: %.1f MB in use, %.1f free in one piece\n", static_cast<double>(heapBytes()) / 1048576.0, static_cast<double>(largestFreeBytes()) / 1048576.0);
#ifdef __wii__
                if (heapTraceDump != nullptr) heapTraceDump("opening the world");
#endif
                nextThreadMakesChunks(0);  // (a New 3DS: on the chunk workers' own core, which has nothing to do yet)
                preparing = std::async(std::launch::async, [&services, &resources, info = *levelInfo] { return GameSession::prepare(services, resources, info); });
                screens.push_back(std::make_unique<InGameScreen>(navigator, services));  // (its loading screen, until there is a session)
                fitScreen();
            }
        }
#ifdef FALCON_CONSOLE
        if (session == nullptr && !preparing.valid() && !early.valid() && !reloader.busy() && ++titleFrames > 60) {
            nextThreadMakesChunks(0);
            early = std::async(std::launch::async, [&services, &resources] {
                const auto started = std::chrono::steady_clock::now();
                try {
                    loadGameRegistries(services, resources);
                } catch (const std::exception& e) {
                    falcon::log::line("the blocks and items could not be read yet: %s\n", e.what());  // (a world being opened tries again, and says so)
                    return;
                }
                falcon::log::line("the blocks and items read in %.1f s, before a world is chosen\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
            });
        }
#endif
        if (preparing.valid() && preparing.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            const std::optional<LevelInfo> levelInfo = std::move(preparingInfo);
            preparingInfo.reset();
            if (const std::shared_ptr<Joining> to = std::exchange(joining, nullptr)) {
                std::string error;
                try {
                    session = std::make_unique<GameSession>(services, resources, window, *levelInfo, preparing.get());
                    if (to->at.host != to->address) falcon::log::line("%s is served at %s:%d\n", to->address.c_str(), to->at.host.c_str(), to->at.port);
                    if (session->connectRemote(to->at.host, to->at.port, services.playerName, error, std::exchange(cookies, std::nullopt))) {
                        services.session = session.get();
                        session->setSavingEnabled(false);
                    } else {
                        falcon::log::line("cannot join %s:%d: %s\n", to->address.c_str(), to->port, error.c_str());
                    }
                } catch (const std::exception& e) {
                    falcon::log::line("could not start the session: %s\n", e.what());
                    error = e.what();
                }
                if (services.session == nullptr) {
                    session.reset();
                    leftWorld = true;  // (a --capture run does not wait for a world that is not coming)
                    if (dynamic_cast<InGameScreen*>(screens.back().get()) != nullptr) screens.pop_back();  // (the loading screen that waited for it)
                    screens.push_back(std::make_unique<DisconnectedScreen>(navigator, services, "connect.failed", error));
                    fitScreen();
                }
            } else {
                try {
                    const auto made = std::chrono::steady_clock::now();
                    falcon::log::line("[heap] world prepared: %.1f MB in use\n", static_cast<double>(heapBytes()) / 1048576.0);
                    session = std::make_unique<GameSession>(services, resources, window, *levelInfo, preparing.get());
                    falcon::log::line("the world's session made in %.0f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - made).count());  // (a frame that long)
                    services.session = session.get();
                    session->setSavingEnabled((!options_.capturePath && !options_.benchmark) || std::getenv("FALCON_SAVE") != nullptr);  // (a test run leaves the world as it found it)
                    music.setSituation(levelInfo->gameType == 1 ? MusicManager::Situation::Creative : MusicManager::Situation::Survival);
                    if (options_.camera) {
                        const auto& c = *options_.camera;
                        session->teleport(c[0], c[1], c[2], static_cast<float>(c[3]), static_cast<float>(c[4]));
                    }
                    if (options_.benchmark) session->startBenchmark(*options_.benchmark);
                    if (options_.holdLoading) session->setMinLoadSeconds(*options_.holdLoading);
                    falcon::log::line("playing world '%s' (%s, seed %lld)\n", levelInfo->name.c_str(),
                                levelInfo->style == TerrainStyle::Flat ? "flat" : "hills", static_cast<long long>(levelInfo->seed));
                } catch (const std::exception& e) {
                    falcon::log::line("could not start the world: %s\n", e.what());
                    services.session = nullptr;
                    session.reset();
                    if (dynamic_cast<InGameScreen*>(screens.back().get()) != nullptr) screens.pop_back();  // (the loading screen that waited for it)
                    // (Not only on the console: someone who started Falcon from the launcher has none.)
                    std::string why = e.what();
                    if (!why.empty() && why[0] >= 'a' && why[0] <= 'z') why[0] = static_cast<char>(why[0] - 'a' + 'A');
                    navigator.push(std::make_unique<ConfirmScreen>(navigator, "Could not open the world", why, language.get("gui.done"),
                                                                    language.get("gui.cancel"), [](bool) {}));
                }
            }
        }
        // The mouse belongs to the game while a world is open and no menu is: it steers. Losing the keyboard focus
        // opens the pause menu, so a game running next to this one is never fought over.
        const bool steering = session != nullptr && dynamic_cast<InGameScreen*>(screens.back().get()) != nullptr;
        if (steering && !window.background() && !window.focused()) screens.back()->keyPressed(256, 0);

        // The progress screen for packs just picked, once it is known that pictures have to be made (or, for a player's own choice,
        // while their textures load). Not over a world that is still being read: its loading screen stays on top.
        if (packScreen != Ask::None && !preparing.valid() && (session == nullptr || session->ready())) {
            const PackIcons::Stage stage = packIconMaker.progress().stage;
            const bool making = stage == PackIcons::Stage::Reading || stage == PackIcons::Stage::Making;
            const bool loading = reloader.busy();
            if (making || (loading && packScreen == Ask::Player)) {
                if (dynamic_cast<PackProgressScreen*>(screens.back().get()) == nullptr) {
                    screens.push_back(std::make_unique<PackProgressScreen>(navigator, packIconMaker, [&reloader] { return reloader.busy(); },
                                                                           session != nullptr && session->isRemote(), packScreen != Ask::Player));
                    fitScreen();
                    appliedEarly = true;
                }
                packScreen = Ask::None;
            } else if (!loading && !packIconMaker.working()) {
                packScreen = Ask::None;  // (nothing to make: the default look, or pictures kept from before)
            }
        }
        if (const bool working = packIconMaker.working(); packWork != working) {
            packWork = working;
            if (!working && dynamic_cast<PackProgressScreen*>(screens.back().get()) == nullptr && packIconMaker.progress().stage == PackIcons::Stage::Done && !packIconMaker.progress().cached) {
                overlayMessage = "Item icons are ready";  // (the screen was put away)
                overlayUntilMillis = millis + 4000.0;
            }
        }

        // Screen changes requested by buttons / Escape; a new top screen is laid out first.
        steps.done("frame: before screens");
        static const Screen* shownBefore = nullptr;
        const bool screenChanged = navigator.apply(screens) || appliedEarly || screens.back().get() != shownBefore;  // (the world opens some by itself: a chest, a sign)
        shownBefore = screens.back().get();
        steps.done("frame: screens");
        if (screenChanged) {
            saveOptions();  // leaving a settings screen saves the settings
            steps.done("frame: options");
            falcon::log::debug("ui", "screen: %s (%d open)", falcon::log::typeName(typeid(*screens.back())).c_str(), static_cast<int>(screens.size()));
        }
        panorama.setSpeed(static_cast<float>(gameOptions.panoramaSpeed));
        const bool playing = session != nullptr && session->ready();
        if (playing && !wasPlaying) releasePanorama();  // (the loading screen still draws it)
        wasPlaying = playing;
#ifdef __wii__
        falcon::wii::loadingWorld = preparing.valid() || (session != nullptr && !session->ready());
#endif
        if (windowResized || screenChanged || resourcesReloaded) {
            fitScreen();
        } else if (secondScreen.menu && screens.back()->scaleBelow() != secondScreen.scale) {  // (one of its pages has another scale)
            fitScreen();
            screens.back()->focusFirst();
        }
        if (screenSizeChanged) {  // the pointer stays on the option that did it
            screens.back()->pointAtTarget(pointed);
            screenMarksUntil = millis + 3000.0;
        }
        if (consoleStyle && (screenChanged || !firstFocused)) firstFocused = screens.back()->focusFirst() || firstFocused;

        for (auto& d : scriptedDistances) {  // --render-distance
            if (d.second >= 0.0 && millis >= d.second * 1000.0) {
                d.second = -1.0;
                gameOptions.renderDistance = d.first;
            }
        }
        for (ScriptedPacks& selection : scriptedPacks) {  // --packs: like closing the packs screen
            if (selection.seconds >= 0.0 && millis >= selection.seconds * 1000.0) {
                selection.seconds = -1.0;
                gameOptions.resourcePacks = selection.ids;
                reloader.request(gameOptions.resourcePacks, gameOptions.language);
                packScreen = Ask::Player;
            }
        }

        // Scripted clicks go through the same handler a real GLFW mouse press does.
        for (ScriptedClick& click : scriptedClicks) {
            if (click.seconds >= 0.0 && millis >= click.seconds * 1000.0) {
                click.seconds = -1.0;  // fired
                fakeMouse = std::make_pair(click.x, click.y);
                window.onMouseButton(0, 1);
            }
        }
        for (ScriptedMouse& e : scriptedMouse) {  // --press / --release / --move
            if (e.seconds >= 0.0 && millis >= e.seconds * 1000.0) {
                e.seconds = -1.0;
                fakeMouse = std::make_pair(e.x, e.y);
                if (e.button >= 0) {
                    window.setSimulatedButton(e.button, e.press);
                    window.onMouseButton(e.button, e.press ? 1 : 0);
                }
            }
        }
        for (ScriptedScroll& s : scriptedScrolls) {
            if (s.seconds >= 0.0 && millis >= s.seconds * 1000.0) {
                s.seconds = -1.0;
                fakeMouse = std::make_pair(s.x, s.y);
                window.onScroll(0.0, s.dy);
            }
        }
        for (ScriptedText& t : scriptedText) {
            if (t.seconds >= 0.0 && millis >= t.seconds * 1000.0) {
                t.seconds = -1.0;
                for (const char32_t cp : decodeUtf8(t.text)) window.onChar(static_cast<unsigned int>(cp));
            }
        }
        for (ScriptedKey& k : scriptedKeys) {
            if (k.seconds >= 0.0 && millis >= k.seconds * 1000.0) {
                k.seconds = -1.0;
                if (k.press) {
                    window.setSimulatedKey(k.key, !k.release);  // (a held key stays down until its release)
                    window.onKey(k.key, 1, 0);
                }
                if (k.release) {
                    window.setSimulatedKey(k.key, false);
                    window.onKey(k.key, 0, 0);
                }
            }
        }

        double mouseX = 0.0;
        double mouseY = 0.0;
        guiMouse(mouseX, mouseY);
        // A stick moves an item window's pointer freely; let go, it slides onto the slot it is at.
        stickGlides = consoleStyle && !steering && !handheld && screens.back()->alwaysShowsPointer();
        if (!stickGlides || stickPushed || screenChanged) {
            settling.reset();
        } else if (stickWasPushed) {
            settling = screens.back()->settlesOn(mouseX, mouseY);
            settledAt = {mouseX, mouseY};
        }
        stickWasPushed = stickGlides && stickPushed;
        if (settling && std::hypot(mouseX - settledAt.first, mouseY - settledAt.second) > 1.5) settling.reset();  // (something else moved it)
        if (settling) {
            const double part = 1.0 - std::exp(-frameMillis / 35.0), left = std::hypot(settling->first - mouseX, settling->second - mouseY);
            const bool there = left < 0.75;
            navigator.pointAt(there ? settling->first : mouseX + (settling->first - mouseX) * part, there ? settling->second : mouseY + (settling->second - mouseY) * part);
            guiMouse(mouseX, mouseY);
            settledAt = {mouseX, mouseY};
            if (there) settling.reset();
        }
        if (static const bool audit = std::getenv("FALCON_TEST_NAV") != nullptr; audit) {  // (a moment after a screen opened, once)
            static double openedAt = 0.0;
            if (screenChanged) openedAt = millis;
            if (openedAt >= 0.0 && millis - openedAt > 250.0 && !steering) {
                openedAt = -1.0;
                falcon::log::line("[nav] %s: %s\n", falcon::log::typeName(typeid(*screens.back())).c_str(), screens.back()->navReport().c_str());
            }
        }
        if (leftDown) screens.back()->mouseDragged(mouseX, mouseY);

        steps.done("frame: laying out");
        // The world first (3D, with depth), then everything else on top of it as 2D.
        window.setCursorCaptured(steering && session->ready());  // (not on the loading screen, as in the game; the Wii gives the loading its frames)
        if (session != nullptr) {
            // The inventory leaves the world running behind it (singleplayer does not pause for it): only the player cannot steer.
            const bool keepTicking = !steering && (screens.back()->keepsWorldTicking() || session->isRemote());  // (a server's world never stops, the pause menu up or not)
            try {
                { const SlowPart slow("session update"); session->update(static_cast<double>(deltaTicks) * 0.05, steering, fbW, fbH, keepTicking); }
            } catch (const std::bad_alloc&) {  // (the Wii's heap full: the rest of this tick is left out; it ended the game)
                session->endOpenBatches();
                static unsigned cut = 0;
                if (cut++ % 60 == 0) falcon::log::line("out of memory in a game tick: the rest of it skipped (%u so far)\n", cut);
            }
            try {  // (out of memory opening one of these screens: it does not open; it ended the game)
            if (const int key = session->consumeSecondKey(); key != 0 && steering) screens.back()->keyPressed(key, 0);  // (splitscreen)
            const bool asked = session->consumeDeathRequest();
            if (asked && session->gameRule("immediate_respawn")) session->respawn();
            else if (asked) navigator.push(std::make_unique<DeathScreen>(navigator, services));  // "You Died!"
            if (session->consumeCreditsRequest()) {  // out of the End: the poem and the credits (WinScreen)
                screens.push_back(std::make_unique<EndScreen>(navigator, services, resources, [&session] {
                    if (session) session->creditsSeen();
                }));
                fitScreen();
            }
            if (session->sleeping() && dynamic_cast<InGameScreen*>(screens.back().get()) != nullptr) navigator.push(std::make_unique<ChatScreen>(navigator, services, "", true));  // (Gui.tick: InBedChatScreen)
            RemoteMenu* opened = session->consumeContainerOpen() ? session->remoteMenu() : nullptr;
            if (opened != nullptr && consoleStyle && opened->kind() == RemoteMenuKind::Crafting && opened->localCrafting()) {
                // the console look: a crafting table is LCE's crafting (3x3), made from the inventory
                screens.push_back(std::make_unique<CraftingScreen>(navigator, services, 3, [opened] { opened->removed(); }));
                fitScreen();
            } else if (opened != nullptr) {  // a chest, a furnace ... that the server opened
                auto containerScreen = std::make_unique<RemoteContainerScreen>(navigator, services, *session->remoteMenu(), session->remoteMenuTitle());
                containerScreen->enchantmentName = [&session](int id, int level) { return session ? session->enchantmentName(id, level) : std::string(); };
                screens.push_back(std::move(containerScreen));
                fitScreen();
            }
            if (session->consumeContainerClose() && (dynamic_cast<RemoteContainerScreen*>(screens.back().get()) != nullptr || dynamic_cast<LecternScreen*>(screens.back().get()) != nullptr)) navigator.pop();  // the server closed it
            if (auto edit = session->consumeSignEdit()) {  // a sign put down or clicked: its editor
                const std::array<int, 3> pos = edit->pos;
                const bool front = edit->front;
                screens.push_back(std::make_unique<SignEditScreen>(navigator, edit->text, edit->hanging, edit->wall, edit->wood, [&session, pos, front](const std::array<std::string, 4>& lines) {
                    if (session) session->setSignText(pos, front, lines);
                }));
                fitScreen();
            }
            if (auto edit = session->consumeMasterEdit()) {  // a command, structure or jigsaw block clicked
                const std::array<int, 3> pos = edit->pos;
                navigator.push(std::make_unique<MasterBlockScreen>(navigator, std::move(*edit), [&session, pos](const NbtTag& data, const std::string& block, bool conditional, const std::string& action) {
                    if (session) session->setMasterBlock(pos, data, block, conditional, action);
                }));
            }
            const bool dialogShown = dynamic_cast<DialogScreen*>(screens.back().get()) != nullptr;
            if (session->consumeDialogClear() && dialogShown) navigator.pop();  // (/dialog clear)
            if (auto dialog = session->consumeDialog()) {  // (/dialog show: in place of the one that is up)
                if (dialogShown) navigator.pop();
                navigator.push(std::make_unique<DialogScreen>(navigator, services, std::move(dialog)));
            }
            if (auto reader = session->consumeLectern()) {  // a lectern with a book right clicked: its reader
                const std::array<int, 3> pos = reader->pos;
                auto lectern = std::make_unique<LecternScreen>(navigator, session->lecternText(pos), session->lecternPage(pos), [&session, pos](int delta) {
                    return session ? session->turnLecternPage(pos, delta) : 0;
                }, [&session, pos] {
                    if (session) session->takeLecternBook(pos);
                });
                lectern->onClosed = [&session] {
                    if (session) session->closeLectern();
                };
                screens.push_back(std::move(lectern));
                fitScreen();
            }
            for (GameSession::PackEvent& event : session->takePackEvents()) {
                WebUrl ignored;
                if (!event.offer) {
                    std::erase_if(packOffers, [&](const ServerPackOffer& o) { return !event.gone || o.id == *event.gone; });
                    serverPacks.pop(event.gone);
                } else if (!parseWebUrl(event.offer->url, ignored)) {
                    session->answerPack(event.offer->id, PackAnswer::InvalidUrl);
                } else if (packStatus == ServerPackStatus::Enabled) {
                    serverPacks.push(*event.offer);
                } else if (packStatus == ServerPackStatus::Disabled && !event.offer->required) {
                    session->answerPack(event.offer->id, PackAnswer::Declined);
                } else {
                    packOffers.push_back(std::move(*event.offer));
                    if (packOffers.size() > 1) continue;  // (the question that is up is about all of them)
                    const bool required = packOffers[0].required;
                    const std::string words = required ? "multiplayer.requiredTexturePrompt." : "multiplayer.texturePrompt.";
                    std::string message = services.language.get(words + "line2");
                    if (!packOffers[0].prompt.empty()) {
                        std::string both = services.language.get("multiplayer.texturePrompt.serverPrompt");  // ("%s ... %s": this and the server's words)
                        if (const auto at = both.rfind("%s"); at != std::string::npos) both.replace(at, 2, packOffers[0].prompt);
                        if (const auto at = both.find("%s"); at != std::string::npos) both.replace(at, 2, message);
                        message = both;
                    }
                    screens.push_back(std::make_unique<ConfirmScreen>(navigator, services.language.get(words + "line1"), message, services.language.get(required ? "gui.proceed" : "gui.yes"),
                                                                      services.language.get(required ? "menu.disconnect" : "gui.no"),
                                                                      [&](bool yes) {
                        const std::vector<ServerPackOffer> offers = std::exchange(packOffers, {});
                        if (!session) return;
                        const bool needed = std::any_of(offers.begin(), offers.end(), [](const ServerPackOffer& o) { return o.required; });
                        if (!yes && needed) {
                            disconnected = std::make_pair(std::string("disconnect.lost"), services.language.get("multiplayer.requiredTexturePrompt.disconnect"));
                            quitWorldRequested = true;
                            return;
                        }
                        packStatus = yes ? ServerPackStatus::Enabled : ServerPackStatus::Disabled;
                        for (const ServerPackOffer& o : offers) {
                            if (yes) serverPacks.push(o);
                            else session->answerPack(o.id, PackAnswer::Declined);
                        }
                        ServerList saved(gameDir);  // (it is not asked again)
                        saved.load();
                        if (const auto entry = saved.find(packServer)) entry->packStatus = packStatus, (void)saved.save();
                    }));
                    fitScreen();
                }
            }
            session->loadingNote.clear();
            if (serverPacks.busy()) {
                session->loadingNote = services.language.get("resourcepack.progress");
                char megabytes[24];
                std::snprintf(megabytes, sizeof megabytes, "%.2f", static_cast<double>(serverPacks.bytesDone()) / 1000000.0);
                if (const auto at = session->loadingNote.find("%s"); at != std::string::npos) session->loadingNote.replace(at, 2, megabytes);
            }
            if (const auto conduct = session->consumeConduct()) {  // (CodeOfConductScreen)
                screens.push_back(std::make_unique<ConfirmScreen>(navigator, services.language.get("multiplayer.codeOfConduct.title"), *conduct, services.language.get("gui.acknowledge"),
                                                                  services.language.get("menu.disconnect"), [&session, &quitWorldRequested](bool yes) {
                    if (yes && session) session->acceptConduct();
                    else quitWorldRequested = true;
                }));
                fitScreen();
            }
            if (auto pages = session->consumeBookRead()) {  // a written book read in the hand
                const int last = std::max(0, static_cast<int>(pages->size()) - 1);
                screens.push_back(std::make_unique<LecternScreen>(navigator, std::move(*pages), 0, [page = 0, last](int delta) mutable { return page = std::clamp(page + delta, 0, last); }, nullptr));
                fitScreen();
            }
            if (auto book = session->consumeBookEdit()) {  // a writable book used on the air: its editor
                screens.push_back(std::make_unique<BookEditScreen>(navigator, book->pages, services.playerName, [&session](const std::vector<std::string>& pages, std::optional<std::string> title) {
                    if (session) session->finishBook(pages, title);
                }));
                fitScreen();
            }
            } catch (const std::bad_alloc&) {
                falcon::log::line("out of memory: a screen did not open\n");
            }
            // FALCON_TEST_REOPEN=<s>: leave the world that long after it is ready, and (with --play) open it again; a long play's heap.
            if (reopenSeconds != 0 && session->ready() && !quitWorldRequested) {
                if (!readySince) readySince = std::chrono::steady_clock::now();
                else if (std::chrono::steady_clock::now() - *readySince > std::chrono::seconds(std::abs(reopenSeconds))) quitWorldRequested = true, readySince.reset();
            }
            if (session->isRemote() && !session->transferTo().empty() && !quitWorldRequested) {  // sent on to another server: that one is joined as soon as this one is left
                cookies = session->takeCookies();
                serverToJoin = session->transferTo();
                quitWorldRequested = true;
            } else if (session->isRemote() && !session->remoteLost().empty() && !quitWorldRequested) {  // the server is gone (or never let the player in)
                disconnected = std::make_pair(std::string(session->ready() ? "disconnect.lost" : "connect.failed"), session->remoteLost());
                quitWorldRequested = true;
            }
        }
        if (session != nullptr && session->ready() && !pendingGives.empty()) {  // --give
            for (const std::string& spec : pendingGives) {
                if (!session->giveItem(spec)) falcon::log::line("--give: no item called '%s'\n", spec.c_str());
            }
            pendingGives.clear();
        }
        if (session != nullptr && session->ready() && pendingDropFrom) {  // --drop-from
            Player& p = session->player();
            p.setPosition(p.x, p.y + *pendingDropFrom, p.z);
            p.fallDistance = 0.0;
            pendingDropFrom.reset();
        }
        if (session != nullptr && session->ready() && pendingVitals) {  // --vitals
            Vitals vitals;
            vitals.health = (*pendingVitals)[0];
            vitals.food = static_cast<int>((*pendingVitals)[1]);
            vitals.level = static_cast<int>((*pendingVitals)[2]);
            vitals.progress = (*pendingVitals)[3];
            session->setVitals(vitals);
            pendingVitals.reset();
        }
        if (session != nullptr && session->ready() && pendingGameType) {  // --gamemode (a saved player's own mode has replaced the level's by now)
            session->setGameType(*pendingGameType);
            pendingGameType.reset();
        }
        if (session != nullptr && session->ready() && !session->isRemote()) {  // (what Load Save changed: once the save's own has been read)
            const WorldChanges changes = std::exchange(services.worldChanges, {});
            if (changes.commands) session->setAllowCommands(*changes.commands);
            if (changes.difficulty) session->setDifficulty(*changes.difficulty);
            if (changes.gameType) session->setGameType(*changes.gameType);
            for (const auto& [rule, value] : changes.rules) session->setGameRule(rule, value);
        }
        if (session != nullptr && session->ready() && pendingTime) {  // --time
            session->setDayTime(*pendingTime, true);
            pendingTime.reset();
        }
        if (session != nullptr && session->ready() && !pendingEdits.empty()) {  // --edit
            for (const std::string& edit : pendingEdits) {
                int x = 0, y = 0, z = 0;
                char name[64] = {};
                if (std::sscanf(edit.c_str(), "%d,%d,%d,%63s", &x, &y, &z, name) == 4) {
                    if (const auto block = blockRegistry().parse(name)) session->setBlock(x, y, z, *block);
                }
            }
            pendingEdits.clear();
        }
        if (secondScreen.there()) gl::Viewport(0, 0, fbW, fbH), gl::Disable(gl::SCISSOR_TEST);  // (the second one's were the last set)
        gl::ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        gl::Clear(gl::COLOR_BUFFER_BIT | gl::DEPTH_BUFFER_BIT);
        // (the Wii: mobs, block entities, particles, ... build their vertices here every frame. Out of memory, the rest of this frame's world is
        // left out; it ended the game)
        if (session != nullptr) try {
            { const SlowPart slow("render world"); session->renderWorld(fbW, fbH); }
        } catch (const std::bad_alloc&) {
            gl::BindVertexArray(0);
            gl::DepthRange(0.0, 1.0);
            gl::ColorMask(1, 1, 1, 1);
            gl::DepthMask(1);
            static unsigned skipped = 0;
            if (skipped++ % 60 == 0) falcon::log::line("out of memory while drawing the world: frame skipped (%u so far)\n", skipped);
        }
        // GameRenderer.takeAutoScreenshot: a world that has no picture gets one, of the view alone, once some of it is there to see; or as it is left.
        if (session != nullptr && session->ready()) {
            if (!iconDue) iconDue = millis + 20000.0;
            if (millis >= *iconDue || savingShown) {
                iconDue = std::numeric_limits<double>::infinity();
                const std::filesystem::path file = session->iconPath();
                std::error_code ignored;
                if (!file.empty() && !std::filesystem::exists(file, ignored)) try {
                    const auto began = std::chrono::steady_clock::now();
                    gl::PixelStorei(gl::PACK_ALIGNMENT, 1);
                    const auto icon = worldIcon(fbW, fbH, [](int x, int y, int w, int h, unsigned char* out) { gl::ReadPixels(x, y, w, h, gl::RGBA, gl::UNSIGNED_BYTE, out); });
                    const bool saved = writePng(file, 64, 64, icon.data());
                    falcon::log::line("the world's picture %s (%d ms)\n", saved ? "taken" : "could not be written", static_cast<int>(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count()));
                } catch (const std::bad_alloc&) {
                    falcon::log::line("no memory for the world's picture\n");  // (tried again the next time the world is opened)
                }
            }
        }
        std::optional<FramePart> guiPart(std::in_place, FramePart::kGui);
        guiRenderer.begin(fbW, fbH, guiScale);
        graphics.wantsSmallText = gameOptions.smallText;
        graphics.beginFrame(firstWidth, firstHeight, fbW, fbH, firstInsetX, firstInsetY);
        try {  // (as the world above: out of memory, the rest of this frame's screen is left out)
        graphics.glintSpeed = static_cast<float>(gameOptions.glintSpeed);
        graphics.glintStrength = static_cast<float>(gameOptions.glintStrength);
        graphics.setTimeMillis(millis);  // (the HUD's screen draws no widgets and never set it: the hotbar's glint stood still)
        const FrameTime frameTime{millis, deltaTicks};
        // What stays on the first screen whatever the front one is on: the button prompts, the toasts, the screenshot message.
        const auto drawPrompts = [&] {
            if (!consoleStyle) return;
            std::string prompts = screens.back()->prompts();
            if (prompts.starts_with("A Select")) {  // (what is pointed at says it by its cursor)
                if (graphics.requestedCursor() == CursorType::ResizeHorizontal) prompts.replace(0, 8, "Sides Change");
                if (graphics.requestedCursor() == CursorType::Text) prompts.replace(0, 8, "A Type");
            }
            drawConsolePrompts(graphics, controlPrompts(prompts), firstWidth, firstHeight, promptsAreClassic());
        };
        const auto drawToasts = [&] {
            nowPlayingToast.render(graphics, millis);  // toasts draw above every screen
            if (session != nullptr) { const SlowPart slow("toasts"); session->renderToasts(graphics, firstWidth, millis); }
        };
        const auto drawMessage = [&] {
            if (overlayMessage.empty() || millis >= overlayUntilMillis) return;  // the screenshot message (a stand-in for the chat line)
            const int w = graphics.textWidth(overlayMessage);
            const double left = overlayUntilMillis - millis;
            const std::uint32_t fade = left < 1000.0 ? static_cast<std::uint32_t>(left / 1000.0 * 255.0) : 255u;
            graphics.fill(1, firstHeight - 49, 2 + w + 1, firstHeight - 38, (fade * 128u / 255u) << 24);
            graphics.text(overlayMessage, 2.0f, static_cast<float>(firstHeight - 47), (fade << 24) | 0xFFFFFFu);
        };
        // ponytail: the first screen's panorama, darkened; a picture of its own can take its place here.
        const auto groundBelow = [&](float turn) {
            panorama.render(graphics, turn);
            graphics.fillScreen(0x80000000u);
        };
        if (savingShown) {
            graphics.fillScreen(0x80000000u);
            drawConsoleLoading(graphics, firstWidth, firstHeight, "Preparing to Save Level", "", 0.0f);
            guiRenderer.end();
            panelFresh = true;
        } else {
        const bool below = secondScreen.menu;
        if (below) {  // the first screen is done with before the menu is drawn on the second
            if (session != nullptr) {
                if (session->ready()) session->renderHud(graphics, firstWidth, firstHeight);
            } else {
                panorama.render(graphics, deltaTicks);
                drawConsoleLogoAbove(graphics, firstWidth, firstHeight);
                if (soundMissing) {
                    const std::vector<std::string> lines = wrapText(font, "No sound: the 3DS's sound firmware is not on the SD card. Close the game; in the HOME Menu hold L + Down + Select and choose Miscellaneous options > Dump DSP firmware.", firstWidth - 24);
                    int y = firstHeight - kConsolePromptRow - 6 - 10 * static_cast<int>(lines.size());
                    graphics.fill(0, y - 4, firstWidth, firstHeight - kConsolePromptRow, 0x90000000u);
                    for (const std::string& line : lines) graphics.text(line, static_cast<float>((firstWidth - graphics.textWidth(line)) / 2), static_cast<float>(y), 0xFFFFFF55u), y += 10;
                }
            }
            screens.back()->renderAbove(graphics, firstWidth, firstHeight, frameTime);
            graphics.beginWholeScreen();
            graphics.fill(0, graphics.screenHeight() - kConsolePromptRow - 2, graphics.screenWidth(), graphics.screenHeight(), 0x90000000u);  // (the prompts' strip along the foot)
            graphics.endWholeScreen();
            drawPrompts(), drawToasts(), drawMessage();
            guiRenderer.end();
            secondScreen.drawOn(true);
            gl::ClearColor(0.23f, 0.23f, 0.23f, 1.0f);
            gl::Clear(gl::COLOR_BUFFER_BIT | gl::DEPTH_BUFFER_BIT);
            guiRenderer.begin(secondScreen.width, secondScreen.height, secondScreen.scale);
            graphics.beginFrame(guiWidth, guiHeight, secondScreen.width, secondScreen.height);
            graphics.setTimeMillis(millis);
            if (secondScreen.scale == 1) groundBelow(session != nullptr ? deltaTicks : 0.0f);  // (at two pixels a unit a screen covers all of it)
            panelFresh = true;
        }
        { const SlowPart slow("screen render"); screens.back()->render(graphics, static_cast<int>(std::floor(mouseX)),
                               static_cast<int>(std::floor(mouseY)),
                               frameTime); }
        if (!below) drawPrompts(), drawToasts();
        if (millis < screenMarksUntil) {
            for (const int x : {0, guiWidth - 20}) for (const int y : {0, guiHeight - 2}) graphics.fill(x, y, x + 20, y + 2, 0xFFFFFF40u);
            for (const int x : {0, guiWidth - 2}) for (const int y : {0, guiHeight - 20}) graphics.fill(x, y, x + 2, y + 20, 0xFFFFFF40u);
        }
        if (consoleStyle && !steering && !handheld) {  // the menus' own pointer (a 3DS has the finger, and what is chosen lights up); not while the d-pad has put it on a button, whose highlight says where it is (the game has its crosshair)
            if (screens.back()->alwaysShowsPointer() || !navigator.pointerStepped()) {
                steppedX = steppedY = -1.0e9;  // (it was pointed with: it stays until the next step)
                consoleCursor(graphics, static_cast<float>(mouseX), static_cast<float>(mouseY));
            }
        }
        if (!below) drawMessage();
        guiRenderer.end();
        if (below) {
            secondScreen.drawOn(false);
        } else if (secondScreen.there()) {
            const bool panel = session != nullptr && session->ready();
            if (panel) {
                if (session->renderTouchPanel(graphics, millis, panelFresh)) panelFresh = false;
            } else {  // (a world is being loaded)
                secondScreen.drawOn(true);
                gl::ClearColor(0.23f, 0.23f, 0.23f, 1.0f);
                gl::Clear(gl::COLOR_BUFFER_BIT | gl::DEPTH_BUFFER_BIT);
                guiRenderer.begin(secondScreen.width, secondScreen.height, 1);
                graphics.beginFrame(secondScreen.width, secondScreen.height, secondScreen.width, secondScreen.height);
                groundBelow(0.0f);
                guiRenderer.end();
                secondScreen.drawOn(false);
                panelFresh = true;
            }
        }
        }
        } catch (const std::bad_alloc&) {
            if (secondScreen.there()) secondScreen.drawOn(false), panelFresh = true;
            guiRenderer.begin(fbW, fbH, guiScale);  // (its state as at the start of a frame)
            static unsigned skipped = 0;
            if (skipped++ % 60 == 0) falcon::log::line("out of memory while drawing the screen: the rest of it skipped (%u so far)\n", skipped);
        }
        guiPart.reset();
        steps.done("frame: update and drawing");
        if (screenshotRequested) {
            screenshotRequested = false;
            const std::filesystem::path folder = gameDir / "screenshots";
            std::error_code ignoredError;
            std::filesystem::create_directories(folder, ignoredError);
            const std::time_t stamp = std::time(nullptr);
            char name[48] = {};
            std::strftime(name, sizeof(name), "%Y-%m-%d_%H.%M.%S", std::localtime(&stamp));  // the game's own file names
            std::filesystem::path file = folder / (std::string(name) + ".png");
            for (int n = 1; std::filesystem::exists(file, ignoredError); ++n) file = folder / (std::string(name) + "_" + std::to_string(n) + ".png");
            const bool saved = saveFrame(file, fbW, fbH);
            std::string pattern = language.get(saved ? "screenshot.success" : "screenshot.failure");
            if (pattern.empty() || pattern == "screenshot.success" || pattern == "screenshot.failure") pattern = saved ? "Saved screenshot as %s" : "Couldn't save screenshot: %s";
            const std::string shown = saved ? file.filename().string() : std::string("could not write the file");
            if (const std::size_t at = pattern.find("%s"); at != std::string::npos) pattern.replace(at, 2, shown);
            overlayMessage = pattern;
            overlayUntilMillis = millis + 5000.0;
            falcon::log::line("%s\n", pattern.c_str());
        }
        window.systemCursor = !consoleStyle;
        window.setCursor(graphics.requestedCursor());

        if (!memFirstFrame) {
            // Loading is over: return everything it used up and no longer needs.
            memFirstFrame = true;
            memStage("first frame");
            trimAfterShow = true;
        } else if (!memSteady && millis > 3000.0) {
            memSteady = true;
            memStage("after 3 s");
        }

        gl::displayGamma = static_cast<float>(gameOptions.legacyGamma);
        applyDisplayGamma(fbW, fbH);
        const bool worldReadyForCapture = (!options_.play && !options_.connect) || leftWorld || options_.captureLoading ||
                                          (session != nullptr && session->ready() && !options_.benchmark);
        if (options_.capturePath && millis >= options_.captureAfterSeconds * 1000.0 && worldReadyForCapture) {
            if (!silent && audio.available()) {
                falcon::log::line("audio summary: %llu sounds started, music playing: %s, peak %.3f\n",
                            static_cast<unsigned long long>(audio.stats().soundsStarted),
                            audio.musicPlaying() ? "yes" : "no", static_cast<double>(audio.takePeak()));
            }
            const bool ok = saveFrame(*options_.capturePath, fbW, fbH);
            if (secondScreen.there()) {
                secondScreen.drawOn(true);
                (void)saveFrame(options_.capturePath->string() + "_below.png", secondScreen.width, secondScreen.height);
                secondScreen.drawOn(false);
            }
            falcon::log::line("%s %dx%d frame %s %s\n", ok ? "saved" : "FAILED to save", fbW, fbH,
                        ok ? "to" : "at", options_.capturePath->generic_string().c_str());
            saveOptions();
            return ok ? 0 : 3;
        }
        if (session != nullptr) {  // what this frame cost the CPU (before the swap, which may wait for vsync)
            session->noteCpuMillis(std::chrono::duration<double, std::milli>(Clock::now() - now).count());
        }
        window.swapBuffers();
        {   // Without vsync and without a frame cap the CPU would queue frames far ahead of the graphics card: allow two (see FrameQueue).
            static const char* forcedAhead = std::getenv("FALCON_FRAME_AHEAD");  // (for tests: a number of frames, 0 = no limit, even in a hidden window)
            const bool uncapped = !window.background() && window.focused() && !gameOptions.enableVsync && gameOptions.framerateLimit >= 260;
            frameQueue.limit(forcedAhead != nullptr ? std::atoi(forcedAhead) : (uncapped ? 2 : 0));
        }
        if (!windowShown) {  // the first frame is on screen: now the window can appear
            windowShown = true;
            window.show();
        }
        if (trimAfterShow) {
            trimAfterShow = false;
            trimWorkingSet();
            memStage("after trimming");
        }
        // The benchmark: report and leave once the flight is over.
        if (session != nullptr && session->benchmarkDone()) {
            for (const std::string& line : session->benchmarkReport()) falcon::log::line("%s\n", line.c_str());
            std::fflush(stdout);
            return 0;
        }
        // A background window's swaps do not wait for vsync: pace it ourselves (~60 fps) rather
        // than spinning a core while someone is busy doing something else. A window that is not the one being
        // used (another program has the focus) is held to 20 fps, so a game running next to it keeps the machine.
        static const bool noPacing = std::getenv("FALCON_NO_PACING") != nullptr;  // (to measure a hidden window running flat out, as an uncapped one does)
        // FramerateLimitTracker: 30 fps after a minute without any input, 10 after nine more. (Not on the Wii: its remotes are read elsewhere.)
        int idleLimit = 260;
        if (!consoleStyle && gameOptions.inactivityFpsLimit == InactivityFpsLimit::Afk) {
            double cx = 0.0, cy = 0.0;
            window.cursorPosition(cx, cy);
            if (cx != lastCursorX || cy != lastCursorY) lastCursorX = cx, lastCursorY = cy, lastInput = Clock::now();
            static const double hurry = std::getenv("FALCON_TEST_AFK") != nullptr ? 60.0 : 1.0;  // (for tests: a second is a minute)
            const double idle = std::chrono::duration<double>(Clock::now() - lastInput).count() * hurry;
            idleLimit = idle > 600.0 ? 10 : idle > 60.0 ? 30 : 260;
        }
        if (window.background()) {
            if (!noPacing) std::this_thread::sleep_for(std::chrono::milliseconds(16));
        } else if (!window.focused()) {
            const auto spent = Clock::now() - now;
            const auto budget = std::chrono::milliseconds(window.minimized() ? 100 : 50);  // (minimized: 10 fps, both of the option's settings)
            if (spent < budget) std::this_thread::sleep_for(budget - spent);
        } else if (const int most = std::min(gameOptions.framerateLimit, idleLimit); most < 260) {  // Max Framerate (260 means unlimited)
            const auto frameBudget = std::chrono::duration<double, std::milli>(1000.0 / most);
            const auto spent = Clock::now() - now;
            if (spent < frameBudget) std::this_thread::sleep_for(frameBudget - spent);
        }
    }
    saveOptions();  // the window was closed: keep whatever was changed
    return 0;
}

}  // namespace falcon
