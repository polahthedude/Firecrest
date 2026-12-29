#include "falcon/game/title_screen.hpp"
#include "falcon/game/create_world_screen.hpp"
#include "falcon/game/world_setup_screens.hpp"
#include "falcon/net/multiplayer_client.hpp"
#include "falcon/net/session_auth.hpp"
#include "falcon/render/player_body.hpp"
#include "falcon/game/control_scheme_screen.hpp"
#include "falcon/game/end_screen.hpp"
#include "falcon/game/how_to_play_screen.hpp"

#include "falcon/game/join_multiplayer_screen.hpp"
#include "falcon/game/language_screen.hpp"
#include "falcon/game/options_video_screens.hpp"
#include "falcon/game/sound_options_screen.hpp"
#include "falcon/ui/confirm_screen.hpp"
#include "falcon/game/options_screen.hpp"
#include "falcon/game/options_screens.hpp"
#include "falcon/game/pack_selection_screen.hpp"
#include "falcon/game/safety_screen.hpp"
#include "falcon/game/select_world_screen.hpp"
#include "falcon/text/text_layout.hpp"
#include "falcon/util/console.hpp"
#include "falcon/util/math.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <sstream>

namespace falcon {
namespace {

constexpr int kButtonHeight = 20;
constexpr int kRowSpacing = 24;

void drawLogo(GuiGraphics& graphics, int width, int height, std::uint32_t color, bool easterEgg, bool badge = true) {
    if (secondScreen.holds(width)) return;  // (it is on the first screen)
    const Texture2D& logo = graphics.textures().get(easterEgg ? "gui/title/minceraft.png" : "gui/title/minecraft.png");
    if (consoleStyle) {  // (as large as the screen has room for)
        const ConsoleLogo l = consoleLogo(width, height);
        const auto scaled = [&l](int v) { return static_cast<int>(std::lround(static_cast<float>(v) * l.scale)); };
        graphics.blit(logo, l.x, l.y, 0.0f, 0.0f, l.w, l.h, 256, 44, 256, 64, color);
        if (badge) graphics.blit(graphics.textures().get("gui/title/edition.png"), width / 2 - scaled(64), l.y + scaled(37), 0.0f, 0.0f, scaled(128), scaled(14), 128, 14, 128, 16, color);
        return;
    }
    // logo.png is 1024x256 but is addressed as a 256x64 texture, of which 256x44 is drawn.
    graphics.blit(logo, width / 2 - 128, 30, 0.0f, 0.0f, 256, 44, 256, 64, color);

    const Texture2D& edition = graphics.textures().get("gui/title/edition.png");
    graphics.blit(edition, width / 2 - 64, 30 + 44 - 7, 0.0f, 0.0f, 128, 14, 128, 16, color);
}

// A wide button with a small picture at its left.
class PictureButton final : public Button {
public:
    PictureButton(std::string label, const Rect& r, std::string icon, std::string skin = {})
        : Button(std::move(label), r.x, r.y, r.width, r.height), icon_(std::move(icon)), skin_(std::move(skin)) {}

protected:
    void renderContents(GuiGraphics& g) override {
        drawBackground(g);
        const int size = height >= 36 ? 32 : 16, left = size + 11;  // (whole pixels: 24 would be uneven)
        labelIn(g, message_, x + left, y + height / 2, width - left - 6, isHovered() ? 0xFFFFFF40u : 0xFFFFFFFFu, isHovered(), true, true);
        const int left0 = x + 6, top = y + (height - size) / 2;
        if (icon_.ends_with(".png")) return g.blit(g.textures().get(icon_), left0, top, 0.0f, 0.0f, size, size, 16, 16, 16, 16);
        if (icon_ == "face") {  // (the player's own, in a dark frame)
            const int in = size / 16 + 1, face = size / 8 * 8 - (size > 16 ? 8 : 0), at = (size - face) / 2;
            g.fill(left0 + at - in + 1, top + at - in + 1, left0 + at + face + in - 1, top + at + face + in - 1, 0xFF1B1D24u);
            for (const float u : {8.0f, 40.0f}) g.blit(g.textures().get(skin_), left0 + at, top + at, u, 8.0f, face, face, 8, 8, 64, 64);
            return;
        }
        // (kept for good, and never freed: the graphics are gone before the program's statics are)
        static auto& pictures = *new std::map<std::string, Texture2D, std::less<>>;
        auto it = pictures.find(icon_);
        if (it == pictures.end()) it = pictures.emplace(icon_, Texture2D(menuIcon(icon_), FilterMode::Nearest)).first;
        g.blit(it->second, left0, top, 0.0f, 0.0f, size, size, 16, 16, 16, 16);
    }

private:
    std::string icon_;  // a texture (its name ends in .png), a menuIcon, or "face": that of `skin_`
    std::string skin_;
};

// The skin a player without another has.
std::string ownSkinPath(const std::string& playerUuid) {
    net::Uuid id{};
    return PlayerBodyRenderer::defaultSkinPath(net::parseUuid(playerUuid, id) ? net::defaultSkinOf(id) : 15);  // (Steve)
}

// Horizontal position of the `index`-th (1-based) of `count` equally sized buttons with a 4px
// gap, centred on the screen.
int horizontalPosition(int width, int index, int count, int size) {
    const int total = count * size + (count - 1) * 4;
    return width / 2 - total / 2 + (index - 1) * (size + 4);
}

}  // namespace

TitleScreenLayout computeTitleScreenLayout(int width, int height, int copyrightWidth) {
    TitleScreenLayout l;
    int y = height / 4 + 48;

    l.singleplayer = {width / 2 - 100, y, 200, kButtonHeight};
    y += kRowSpacing;
    l.multiplayer = {width / 2 - 100, y, 200, kButtonHeight};
    y += kRowSpacing;
    l.realms = {width / 2 - 100, y, 200, kButtonHeight};

    y += kRowSpacing;
    l.friends = {horizontalPosition(width, 1, 3, kButtonHeight), y, kButtonHeight, kButtonHeight};
    l.language = {horizontalPosition(width, 2, 3, kButtonHeight), y, kButtonHeight, kButtonHeight};
    l.accessibility = {horizontalPosition(width, 3, 3, kButtonHeight), y, kButtonHeight,
                       kButtonHeight};

    y += kRowSpacing;
    l.options = {width / 2 - 100, y, 98, kButtonHeight};
    l.quit = {width / 2 + 2, y, 98, kButtonHeight};

    l.copyrightX = width - copyrightWidth - 2;
    l.copyrightY = height - 10;
    return l;
}

TitleScreen::TitleScreen(ScreenNavigator& navigator, ScreenServices& services,
                         TitleScreenOptions options)
    : Screen(navigator),
      services_(services),
      language_(services.language),
      font_(services.font),
      panorama_(services.panorama),
      options_(std::move(options)),
      fading_(options_.fadeIn) {
    waiting_ = handheld && options_.fadeIn;
    panorama_.startSpin();
}

void TitleScreen::init() {
    footerText_ = "Not Affiliated with Microsoft or Mojang";
    const TitleScreenLayout l = computeTitleScreenLayout(width_, height_, font().width(footerText_));
    footerY_ = l.copyrightY;
    // The version stands left of the other text, or a line above it where the screen is too narrow for both.
    versionY_ = font().width(options_.versionText) + 6 + font().width(footerText_) + 4 <= width_ ? footerY_ : footerY_ - 9;
    if (handheld) {  // Minecraft: New Nintendo 3DS Edition's: START first, then the player beside a column of buttons
        if (waiting_) return;
        const ConsoleMenuScreen::Item items[] = {
            {"Play", openPlayMenu(navigator_, services_), "world"},
            {"Multiplayer", [this] { openPlayGameTab(navigator_, services_, 2, false); }, "players"},
            {"Options", openScreen<HandheldOptionsScreen>(navigator_, services_), "gear"},
            {"Skins", openScreen<SkinCustomizationScreen>(navigator_, services_), "face"},
            {"Manual", openScreen<HowToPlayScreen>(navigator_, services_), "paper"},
            {"Exit", [this] { navigator_.quit(); }, "door"},
        };
        int y = 4;
        for (const auto& item : items) {
            addWidget<PictureButton>(item.label, Rect{122, y, 192, 37}, item.icon, ownSkinPath(services_.playerUuid)).onPress = item.press;
            y += 39;
        }
        return;
    }
    if (consoleStyle) {  // Legacy Console Edition's main menu: wide buttons under the logo (servers are Play Game's Join tab)
        int i = 0;
        const auto at = [&] { return consoleMenuButton(width_, height_, 4, i++); };
        addButton("Play Game", at(), openScreen<SelectWorldScreen>(navigator_, services_));
        addButton("Languages", at(), openScreen<LanguageSelectScreen>(navigator_, services_));
        addButton("Help & Options", at(), openHelpAndOptions(navigator_, services_));
        addButton("Exit Game", at(), [this] { navigator_.quit(); });
        return;
    }

    // Singleplayer and Options open on top of the main menu (Done / Escape come back).
    addButton(text("menu.singleplayer"), l.singleplayer, openScreen<SelectWorldScreen>(navigator_, services_));
    // Multiplayer: the third-party warning first, unless the player turned it off; then the server list.
    addButton(text("menu.multiplayer"), l.multiplayer, [this] {
        if (services_.options.skipMultiplayerWarning) {
            navigator_.push(std::make_unique<JoinMultiplayerScreen>(navigator_, services_));
        } else {
            navigator_.push(std::make_unique<SafetyScreen>(navigator_, services_));
        }
    });
    // The hosted-worlds service is an online service this client does not talk to: shown with the
    // padlock, like the other buttons that lead somewhere that does not exist here.
    addLockedButton(text("menu.online"), l.realms);
    // The three icons under the hosted-worlds button open the matching Options screens. The friends icon
    // opens Online Options, where the Friends List settings live.
    addIconButton("friends/friends", 15, l.friends, openScreen<OnlineOptionsScreen>(navigator_, services_));
    addIconButton("icon/language", 15, l.language, openScreen<LanguageSelectScreen>(navigator_, services_));
    addIconButton("icon/accessibility", 15, l.accessibility,
                  openScreen<AccessibilityOptionsScreen>(navigator_, services_));
    addButton(text("menu.options"), l.options, openScreen<OptionsScreen>(navigator_, services_));
    // Quit Game: the reference game.stop() - leave the main loop and close the window.
    addButton(text("menu.quit"), l.quit, [this] { navigator_.quit(); });
}

void TitleScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    if (!fadeInStart_ && fading_) fadeInStart_ = time.millis;

    float alpha = 1.0f;
    if (fading_) {
        float t = static_cast<float>((time.millis - *fadeInStart_) / 2000.0);
        if (t > 1.0f) {
            fading_ = false;
        } else {
            t = clampf(t, 0.0f, 1.0f);
            alpha = clampedMap(t, 0.5f, 1.0f, 0.0f, 1.0f);
        }
        for (auto& widget : widgets_) widget->alpha = alpha;
    }

    if (secondScreen.holds(width_)) {  // (the rest is on the first screen)
        if (waiting_) {
            if (std::fmod(time.millis, 1400.0) < 1000.0) outlinedText(graphics, "Press START Button", static_cast<float>(width_ / 2), static_cast<float>(height_ / 2 - 8), 2.0f);
        } else if (handheld) {
            drawFigure(graphics, {13, 24, 96, 192});
        }
        return Screen::render(graphics, mouseX, mouseY, time);
    }
    panorama_.render(graphics, time.deltaTicks);
    Screen::render(graphics, mouseX, mouseY, time);  // widgets
    renderLogo(graphics, alpha);
    if (options_.splash && !services_.options.hideSplashTexts) renderSplash(graphics, width_, height_, alpha, time.millis);

    if (consoleStyle) return;  // (no text at the bottom on consoles: Ty, 2026-12-23)
    graphics.text(options_.versionText, 2.0f, static_cast<float>(versionY_), argbWhite(alpha));
    graphics.text(footerText_, static_cast<float>(width_ - 2 - font().width(footerText_)), static_cast<float>(footerY_), argbWhite(alpha));
}

void TitleScreen::renderLogo(GuiGraphics& graphics, float alpha) {
    drawLogo(graphics, width_, height_, argbWhite(alpha), options_.easterEggLogo);
}

// The player from the front, `box` 16 by 32 of their skin's pixels. ponytail: flat, and one of the game's own skins (the one a player without
// another has): the account's comes with a server's answer.
void TitleScreen::drawFigure(GuiGraphics& g, const Rect& box) {
    net::Uuid id{};
    const int skin = net::parseUuid(services_.playerUuid, id) ? net::defaultSkinOf(id) : 15;  // (Steve)
    const Texture2D& t = g.textures().get(PlayerBodyRenderer::defaultSkinPath(skin));
    const int s = box.width / 16, arm = skin < 9 ? 3 : 4;
    const struct { int x, y, w, h, u, v, overU, overV; } kParts[] = {
        {4, 0, 8, 8, 8, 8, 40, 8},          {4, 8, 8, 12, 20, 20, 20, 36},   {4 - arm, 8, arm, 12, 44, 20, 44, 36},
        {12, 8, arm, 12, 36, 52, 52, 52},   {4, 20, 4, 12, 4, 20, 4, 36},    {8, 20, 4, 12, 20, 52, 4, 52},
    };
    for (const bool over : {false, true}) {
        for (const auto& p : kParts)
            g.blit(t, box.x + p.x * s, box.y + p.y * s, static_cast<float>(over ? p.overU : p.u), static_cast<float>(over ? p.overV : p.v), p.w * s, p.h * s, p.w, p.h, 64, 64);
    }
}

bool TitleScreen::keyPressed(int key, int mods) {
    if (!waiting_) return Screen::keyPressed(key, mods);
    waiting_ = false;
    navigator_.playButtonClick();
    relayout();
    return true;
}

bool TitleScreen::mouseClicked(double x, double y, int button) { return waiting_ ? keyPressed(0, 0) : Screen::mouseClicked(x, y, button); }

void ConsoleMenuScreen::init() {
    const int count = static_cast<int>(items_.size());
    if (!title_.empty() && secondScreen.holds(width_)) {  // (a page: big buttons with a picture on a panel under the title)
        const int step = std::min(48, (height_ - 48) / std::max(count, 1)), top = 30 + (height_ - 36 - count * step) / 2;
        for (int i = 0; i < count; ++i) {
            const Item& item = items_[static_cast<std::size_t>(i)];
            addWidget<PictureButton>(item.label, Rect{20, top + i * step + 2, width_ - 40, step - 8}, item.icon).onPress = item.press;
        }
        return;
    }
    for (int i = 0; i < count; ++i) {
        const Item& item = items_[static_cast<std::size_t>(i)];
        addButton(item.label, consoleMenuButton(width_, height_, count, i), item.press);
    }
}

void ConsoleMenuScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    if (!title_.empty() && secondScreen.holds(width_)) {
        consolePanel(graphics, 6, 30, width_ - 12, height_ - 36);
        consoleTitle(graphics, title_, width_);
    }
    Screen::render(graphics, mouseX, mouseY, time);
    drawLogo(graphics, width_, height_, 0xFFFFFFFFu, false);
}

void drawConsoleLogo(GuiGraphics& graphics, int width, int height, bool badge) { drawLogo(graphics, width, height, 0xFFFFFFFFu, false, badge); }

static int logoDrop(int width, int height) {  // (how far under its place at the top it is then: a little over the middle)
    const ConsoleLogo l = consoleLogo(width, height);
    return height * 40 / 100 - (l.y + l.bottom) / 2;
}
void drawConsoleLogoAbove(GuiGraphics& g, int width, int height) {
    g.pushPose();
    g.pose().translate(0.0f, static_cast<float>(logoDrop(width, height)));
    drawLogo(g, width, height, 0xFFFFFFFFu, false);
    g.popPose();
}

void drawConsoleLoading(GuiGraphics& graphics, int width, int height, const std::string& title, const std::string& step, float progress) {
    const std::vector<std::string> tips = controlTips(controlSettings.scheme);
    drawLogo(graphics, width, height, 0xFFFFFFFFu, false);
    outlinedText(graphics, title, static_cast<float>(width / 2), static_cast<float>(height * 42 / 100 - 8), 2.0f * graphics.textWidth(title) <= width ? 2.0f : 1.0f);

    const int barW = width / 2, barX = width / 2 - barW / 2, barY = height * 54 / 100;
    graphics.text(step, static_cast<float>(barX), static_cast<float>(barY - 11), 0xFFFFFFFFu);
    graphics.fill(barX, barY, barX + barW, barY + 6, 0xFF8B8B8Bu);
    graphics.fill(barX, barY, barX + static_cast<int>(std::clamp(progress, 0.0f, 1.0f) * static_cast<float>(barW)), barY + 6, 0xFF00E000u);

    const int boxW = width * 62 / 100, boxX = width / 2 - boxW / 2, boxY = height * 70 / 100;
    const std::string tip = tips[static_cast<std::size_t>(graphics.timeMillis() / 6000.0) % tips.size()];
    const GlyphText words(graphics.font(), tip, boxW - 16);  // (the buttons among them drawn; a long tip takes more lines)
    constexpr int kLine = 14;  // (a button is 13 high)
    const int boxH = std::max(32, static_cast<int>(words.lines.size()) * kLine + 14);
    consoleTip(graphics, boxX, boxY, boxW, boxH);
    int lineY = boxY + boxH / 2 - static_cast<int>(words.lines.size()) * kLine / 2 + 3;
    for (std::size_t i = 0; i < words.lines.size(); ++i, lineY += kLine) words.draw(graphics, i, width / 2 - words.lines[i].width / 2, lineY);
}

void resetSettings(ScreenNavigator& n, ScreenServices& s) {
    n.push(std::make_unique<ConfirmScreen>(n, "Reset Settings", "Are you sure you would like to reset your settings to their default values?", "OK",
                                           s.language.get("gui.cancel"), [&s](bool yes) {
                                               if (!yes) return;
                                               // ponytail: the language, the packs and the view distance stay; a default view distance
                                               // of 12 would not fit in the Wii's memory.
                                               GameOptions fresh;
                                               fresh.language = s.options.language;
                                               fresh.resourcePacks = s.options.resourcePacks;
                                               fresh.highContrast = s.options.highContrast;
                                               fresh.tutorialStep = s.options.tutorialStep;
                                               fresh.lastServer = s.options.lastServer;
                                               if (!handheld) fresh.renderDistance = s.options.renderDistance;
                                               s.options = std::move(fresh);
                                           }));
}

std::function<void()> openPlayMenu(ScreenNavigator& navigator, ScreenServices& services) {
    return [&n = navigator, &s = services] {
        std::vector<ConsoleMenuScreen::Item> items = {
            {"New World", [&n, &s] { openNewWorld(n, s); }, "block/grass_block_side.png"},
            {"Load Existing World", [&n, &s] { openPlayGameTab(n, s, 0, false); }, "item/filled_map.png"},
        };  // (servers are the main menu's Multiplayer)
        n.push(std::make_unique<ConsoleMenuScreen>(n, s, std::move(items), "Play"));
    };
}

std::function<void()> openSettings(ScreenNavigator& navigator, ScreenServices& services) {
    return [&navigator, &services] {
        auto& n = navigator;
        auto& s = services;
        std::vector<ConsoleMenuScreen::Item> items = {
            {"Graphics", openScreen<ConsoleGraphicsScreen>(n, s)},
            {"Effects", openScreen<ConsoleEffectsScreen>(n, s)},
            {"Sound", openScreen<SoundOptionsScreen>(n, s)},
            {"User Interface", openScreen<ConsoleInterfaceScreen>(n, s)},
            {"Chat", openScreen<ChatOptionsScreen>(n, s)},
            {"Languages", openScreen<LanguageSelectScreen>(n, s)},
            {"Reset to Defaults", [&n, &s] { resetSettings(n, s); }},
        };
        n.push(std::make_unique<ConsoleMenuScreen>(n, s, std::move(items)));
    };
}

std::function<void()> openHelpAndOptions(ScreenNavigator& navigator, ScreenServices& services) {
    return [&navigator, &services] {
        auto& n = navigator;
        auto& s = services;
        std::vector<ConsoleMenuScreen::Item> items = {
            {"Change Skin", openScreen<SkinCustomizationScreen>(n, s)},
            {"Resource Packs", openScreen<PackSelectionScreen>(n, s)},
            {"Controls", openScreen<ControlSchemeScreen>(n, s)},
            {"Settings", openSettings(n, s)},
            {"How To Play", openScreen<HowToPlayScreen>(n, s)},
            {"Credits", [&n, &s] {
                 if (s.resources != nullptr) n.push(std::make_unique<EndScreen>(n, s, *s.resources, [] {}, true));
             }},
        };
        n.push(std::make_unique<ConsoleMenuScreen>(n, s, std::move(items)));
    };
}

void TitleScreen::renderAbove(GuiGraphics& graphics, int width, int height, const FrameTime& time) {
    if (!options_.splash || services_.options.hideSplashTexts) return;
    // The 3DS's: straight, in the middle under the logo.
    const ConsoleLogo l = consoleLogo(width, height);
    const int wide = std::max(graphics.textWidth(*options_.splash), 1);
    const float beat = 1.0f - std::abs(std::sin(static_cast<float>(static_cast<long long>(time.millis) % 1000) / 1000.0f * 6.2831855f)) * 0.05f;
    const float scale = std::min(2.0f, static_cast<float>(width - 24) / static_cast<float>(wide)) * beat;
    graphics.pushPose();
    graphics.pose().translate(static_cast<float>(width) / 2.0f, static_cast<float>(l.bottom + logoDrop(width, height) + 16)).scale(scale);
    graphics.text(*options_.splash, static_cast<float>(-wide) / 2.0f, -4.0f, 0xFFFFFF00u);
    graphics.popPose();
}

void TitleScreen::renderSplash(GuiGraphics& graphics, int width, int height, float alpha, double millis) {
    const std::string& splash = *options_.splash;
    const int textWidth = graphics.textWidth(splash);

    const auto ms = static_cast<long long>(millis) % 1000;
    float scale = 1.8f - std::abs(std::sin(static_cast<float>(ms) / 1000.0f * 6.2831855f) * 0.1f);
    const SplashPlace place = consoleStyle ? consoleSplash(width, height, textWidth) : SplashPlace{static_cast<float>(width) / 2.0f + 123.0f, 69.0f, 0.0f};
    scale = consoleStyle ? place.scale * scale / 1.8f : scale * 100.0f / static_cast<float>(textWidth + 32);

    graphics.pushPose();
    graphics.pose().translate(place.x, place.y)
        .rotate(-0.34906584f)
        .scale(scale);
    graphics.text(splash, static_cast<float>(-textWidth / 2), -8.0f,
                  argbWithAlpha(0x00FFFF00u, alpha));
    graphics.popPose();
}

}  // namespace falcon
