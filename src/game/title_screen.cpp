#include "falcon/game/title_screen.hpp"
#include "falcon/game/control_scheme_screen.hpp"

#include "falcon/game/join_multiplayer_screen.hpp"
#include "falcon/game/language_screen.hpp"
#include "falcon/game/options_video_screens.hpp"
#include "falcon/game/sound_options_screen.hpp"
#include "falcon/ui/confirm_screen.hpp"
#include "falcon/game/options_screen.hpp"
#include "falcon/game/options_screens.hpp"
#include "falcon/game/safety_screen.hpp"
#include "falcon/game/select_world_screen.hpp"
#include "falcon/text/text_layout.hpp"
#include "falcon/util/console.hpp"
#include "falcon/util/math.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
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
    panorama_.startSpin();
}

void TitleScreen::init() {
    footerText_ = "Not Affiliated with Microsoft or Mojang";
    const TitleScreenLayout l = computeTitleScreenLayout(width_, height_, font().width(footerText_));
    footerY_ = l.copyrightY;
    // The version stands left of the other text, or a line above it where the screen is too narrow for both.
    versionY_ = font().width(options_.versionText) + 6 + font().width(footerText_) + 4 <= width_ ? footerY_ : footerY_ - 9;
    if (consoleStyle) {  // Legacy Console Edition's main menu: five wide buttons under the logo; the icons are in Help & Options
        int i = 0;
        const auto at = [&] { return consoleMenuButton(width_, height_, 5, i++); };
        addButton("Play Game", at(), openScreen<SelectWorldScreen>(navigator_, services_));
        addButton(text("menu.multiplayer"), at(), [this] {
            if (services_.options.skipMultiplayerWarning) {
                navigator_.push(std::make_unique<JoinMultiplayerScreen>(navigator_, services_));
            } else {
                navigator_.push(std::make_unique<SafetyScreen>(navigator_, services_));
            }
        });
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

    if (secondScreen.holds(width_)) return Screen::render(graphics, mouseX, mouseY, time);  // (the rest is on the first screen)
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

void ConsoleMenuScreen::init() {
    const int count = static_cast<int>(items_.size());
    for (int i = 0; i < count; ++i) {
        const Item& item = items_[static_cast<std::size_t>(i)];
        addButton(item.label, consoleMenuButton(width_, height_, count, i), item.press);
    }
}

void ConsoleMenuScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    Screen::render(graphics, mouseX, mouseY, time);
    drawLogo(graphics, width_, height_, 0xFFFFFFFFu, false);
}

void drawConsoleLogo(GuiGraphics& graphics, int width, int height, bool badge) { drawLogo(graphics, width, height, 0xFFFFFFFFu, false, badge); }

void drawConsoleLoading(GuiGraphics& graphics, int width, int height, const std::string& title, const std::string& step, float progress) {
    const std::vector<std::string> tips = controlTips(controlSettings.scheme);
    drawLogo(graphics, width, height, 0xFFFFFFFFu, false);
    graphics.pushPose();
    graphics.pose().translate(static_cast<float>(width) / 2.0f, static_cast<float>(height * 42 / 100)).scale(2.0f);
    graphics.text(title, static_cast<float>(-graphics.textWidth(title) / 2), -4.0f, 0xFFFFFFFFu);
    graphics.popPose();

    const int barW = width / 2, barX = width / 2 - barW / 2, barY = height * 54 / 100;
    graphics.text(step, static_cast<float>(barX), static_cast<float>(barY - 11), 0xFFFFFFFFu);
    graphics.fill(barX - 1, barY - 1, barX + barW + 1, barY + 6, 0xFF555555u);
    graphics.fill(barX, barY, barX + barW, barY + 5, 0xFF1C1C1Cu);
    graphics.fill(barX, barY, barX + static_cast<int>(std::clamp(progress, 0.0f, 1.0f) * static_cast<float>(barW)), barY + 5, 0xFF00E000u);

    const int boxW = width * 62 / 100, boxX = width / 2 - boxW / 2, boxY = height * 70 / 100;
    const std::string tip = tips[static_cast<std::size_t>(graphics.timeMillis() / 6000.0) % tips.size()];
    // Its words, the buttons among them drawn (a long tip takes more lines).
    const bool classic = controlSettings.scheme == ControlScheme::Classic;
    const int space = graphics.textWidth(" ");
    struct Line {
        std::vector<std::string> words;
        int width = 0;
    };
    const auto wordWidth = [&](const std::string& word) { return word[0] == kTipGlyph ? padGlyphWidth(std::string_view(word).substr(1), classic) : graphics.textWidth(word); };
    std::vector<Line> lines(1);
    std::istringstream words(tip);
    for (std::string word; words >> word;) {
        const int w = wordWidth(word);
        if (!lines.back().words.empty() && lines.back().width + space + w > boxW - 16) lines.emplace_back();
        lines.back().width += (lines.back().words.empty() ? 0 : space) + w;
        lines.back().words.push_back(word);
    }
    constexpr int kLine = 14;  // (a button is 13 high)
    const int boxH = std::max(32, static_cast<int>(lines.size()) * kLine + 14);
    graphics.fill(boxX, boxY, boxX + boxW, boxY + boxH, 0xFFFFFFFFu);
    graphics.fill(boxX + 1, boxY + 1, boxX + boxW - 1, boxY + boxH - 1, 0xC0303C46u);
    int lineY = boxY + boxH / 2 - static_cast<int>(lines.size()) * kLine / 2 + 3;
    for (const Line& line : lines) {
        int x = width / 2 - line.width / 2;
        for (const std::string& word : line.words) {
            if (word[0] == kTipGlyph) drawPadGlyph(graphics, std::string_view(word).substr(1), x, lineY + 3, classic);
            else graphics.text(word, static_cast<float>(x), static_cast<float>(lineY), 0xFFFFFFFFu);
            x += wordWidth(word) + space;
        }
        lineY += kLine;
    }
}

std::function<void()> openHelpAndOptions(ScreenNavigator& navigator, ScreenServices& services) {
    return [&navigator, &services] {
        auto& n = navigator;
        auto& s = services;
        // All of LCE's Settings in one list, the ones a player looks for first at the top. Each page holds only what this console does something with.
        std::vector<ConsoleMenuScreen::Item> items = {
            {"Change Skin", openScreen<SkinCustomizationScreen>(n, s)},
            {"Controls", handheld ? openScreen<HandheldControlsScreen>(n, s) : openScreen<ControlSchemeScreen>(n, s)},
            {handheld ? "Button Mapping" : "Controller Mapping", [&n, &s] { n.push(std::make_unique<ControlSchemeScreen>(n, s, ControlSchemeScreen::Page::Mapping)); }},
            {"Game Options", openScreen<ConsoleGameOptionsScreen>(n, s)},
            {"Audio", openScreen<SoundOptionsScreen>(n, s)},
            {"Graphics", openScreen<ConsoleGraphicsScreen>(n, s)},
            {"User Interface", openScreen<ConsoleInterfaceScreen>(n, s)},
            {"Reset to Defaults", [&n, &s] {
                 n.push(std::make_unique<ConfirmScreen>(
                     n, "Reset Settings", "Are you sure you would like to reset your settings to their default values?",
                     "OK", s.language.get("gui.cancel"), [&s](bool yes) {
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
             }},
        };
        n.push(std::make_unique<ConsoleMenuScreen>(n, s, std::move(items)));
    };
}

void TitleScreen::renderAbove(GuiGraphics& graphics, int width, int height, const FrameTime& time) {
    if (options_.splash && !services_.options.hideSplashTexts) renderSplash(graphics, width, height, 1.0f, time.millis);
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
