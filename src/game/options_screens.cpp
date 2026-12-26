#include "falcon/game/options_screens.hpp"
#include "falcon/util/console.hpp"
#include "falcon/util/log.hpp"

#include "falcon/game/control_scheme_screen.hpp"
#include "falcon/game/options_video_screens.hpp"
#include "falcon/game/pack_selection_screen.hpp"
#include "falcon/game/end_screen.hpp"
#include "falcon/game/how_to_play_screen.hpp"
#include "falcon/game/language_screen.hpp"
#include "falcon/game/progress_screens.hpp"
#include "falcon/game/sound_options_screen.hpp"
#include "falcon/game/title_screen.hpp"
#include "falcon/util/text_util.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace falcon {
namespace {

std::string fixed(double v, int decimals) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.*f", decimals, v);
    return buffer;
}

// Options that need a world, a signed-in account or a feature that does not exist here are shown
// but cannot be pressed; this is what the not-yet-built screens print.
void notImplemented(const char* what) {
    falcon::log::line("'%s' pressed (not implemented yet)\n", what);
    std::fflush(stdout);
}

}  // namespace

// ---- Skin Customization ---------------------------------------------------------------------

void SkinCustomizationScreen::addOptions() {
    static constexpr const char* kParts[7] = {"cape", "jacket", "left_sleeve", "right_sleeve",
                                              "left_pants_leg", "right_pants_leg", "hat"};
    std::vector<std::unique_ptr<Widget>> widgets;
    for (std::size_t i = 0; i < 7; ++i) {
        widgets.push_back(makeToggle(std::string("options.modelPart.") + kParts[i], services_.options.modelParts[i],
                                     kSmallWidth, [this, i](bool on) { services_.options.modelParts[i] = on; }));
    }
    widgets.push_back(makeChoice("options.mainHand", {"options.mainHand.left", "options.mainHand.right"},
                                 services_.options.mainHandRight ? 1 : 0, kSmallWidth,
                                 [this](int i) { services_.options.mainHandRight = i == 1; }));
    for (std::size_t i = 0; i < widgets.size(); i += 2) addPair(std::move(widgets[i]), std::move(widgets[i + 1]));
}

// ---- Chat Settings --------------------------------------------------------------------------

void ChatOptionsScreen::addOptions() {
    GameOptions& o = services_.options;

    addPair(makeChoice("options.chat.visibility",
                       {"options.chat.visibility.full", "options.chat.visibility.system", "options.chat.visibility.hidden"},
                       static_cast<int>(o.chatVisibility), kSmallWidth,
                       [this](int i) { services_.options.chatVisibility = static_cast<ChatVisibility>(i); }),
            optionToggle("options.chat.color", &GameOptions::chatColors));
    if (!consoleStyle) {  // (a console has no browser to open one with)
        addPair(optionToggle("options.chat.links", &GameOptions::chatLinks),
                optionToggle("options.chat.links.prompt", &GameOptions::chatLinksPrompt));
    }
    addPair(makeSlider(
                o.chatOpacity, kSmallWidth,
                [this](double v) { return percentLabel("options.chat.opacity", v * 0.9 + 0.1); },
                [this](double v) { services_.options.chatOpacity = v; }),
            percentSlider("options.accessibility.text_background_opacity", &GameOptions::textBackgroundOpacity));
    addPair(percentSlider("options.chat.scale", &GameOptions::chatScale, {}, /*zeroIsOff=*/true),
            percentSlider("options.chat.line_spacing", &GameOptions::chatLineSpacing));
    addPair(makeIntSlider(
                0, 60, static_cast<int>(std::lround(o.chatDelay * 10.0)), kSmallWidth,
                [this](int i) {
                    const double seconds = i / 10.0;
                    return seconds <= 0.0 ? text("options.chat.delay_none")
                                          : formatLanguageString(text("options.chat.delay"), {fixed(seconds, 1)});
                },
                [this](int i) { services_.options.chatDelay = i / 10.0; }),
            makeSlider(
                o.chatWidth, kSmallWidth,
                [this](double v) { return pixelLabel("options.chat.width", static_cast<int>(std::floor(v * 280.0 + 40.0))); },
                [this](double v) { services_.options.chatWidth = v; }));
    addPair(makeSlider(
                o.chatHeightFocused, kSmallWidth,
                [this](double v) { return pixelLabel("options.chat.height.focused", static_cast<int>(std::floor(v * 160.0 + 20.0))); },
                [this](double v) { services_.options.chatHeightFocused = v; }),
            makeSlider(
                o.chatHeightUnfocused, kSmallWidth,
                [this](double v) { return pixelLabel("options.chat.height.unfocused", static_cast<int>(std::floor(v * 160.0 + 20.0))); },
                [this](double v) { services_.options.chatHeightUnfocused = v; }));
    // (the console look: no narrator, no debug screen, and the on-screen keyboard always lists the commands)
    if (!consoleStyle) addPair(makeNarratorButton(), optionToggle("options.autoSuggestCommands", &GameOptions::autoSuggestions));
    addPair(optionToggle("options.hideMatchedNames", &GameOptions::hideMatchedNames, "options.hideMatchedNames.tooltip"),
            consoleStyle ? nullptr : optionToggle("options.reducedDebugInfo", &GameOptions::reducedDebugInfo));
    addPair(optionToggle("options.onlyShowSecureChat", &GameOptions::onlyShowSecureChat, "options.onlyShowSecureChat.tooltip"),
            optionToggle("options.chat.drafts", &GameOptions::saveChatDrafts, "options.chat.drafts.tooltip"));
}

// ---- Accessibility Settings -----------------------------------------------------------------

// High Contrast works by selecting the built-in High Contrast resource pack.
std::unique_ptr<Widget> GameOptionsScreen::makeHighContrast() {
    const bool packAvailable = services_.packs.find("high_contrast") != nullptr;
    const auto packSelected = [this] {
        const auto& packs = services_.options.resourcePacks;
        return std::find(packs.begin(), packs.end(), "high_contrast") != packs.end();
    };
    auto highContrast = makeToggle("options.accessibility.high_contrast", packSelected(), kSmallWidth, [this](bool on) {
        auto& packs = services_.options.resourcePacks;
        const auto it = std::find(packs.begin(), packs.end(), "high_contrast");
        if (on && it == packs.end()) packs.push_back("high_contrast");
        if (!on && it != packs.end()) packs.erase(it);
        services_.options.highContrast = on;
        if (services_.packsChanged) services_.packsChanged();
    });
    highContrast->tooltip = text(packAvailable ? "options.accessibility.high_contrast.tooltip"
                                               : "options.accessibility.high_contrast.error.tooltip");
    highContrast->active = packAvailable;
    return highContrast;
}

// The effect strengths that feel linear are stored squared: the slider shows the square root.
std::unique_ptr<Widget> GameOptionsScreen::squaredSlider(const std::string& captionKey, double GameOptions::*field, const std::string& tip) {
    auto slider = makeSlider(
        std::sqrt(services_.options.*field), kSmallWidth,
        [this, captionKey](double s) { return percentOrOffLabel(captionKey, s * s); },
        [this, field](double s) { services_.options.*field = s * s; });
    slider->tooltip = text(tip);
    return slider;
}

std::unique_ptr<Widget> GameOptionsScreen::makeDisplayTime() {
    const int now = static_cast<int>(std::lround(services_.options.notificationDisplayTime * 10.0));
    return withTooltip(makeIntSlider(
                           5, 100, now, kSmallWidth,
                           [this](int i) { return optionLabel("options.notifications.display_time", formatLanguageString(text("options.multiplier"), {fixed(i / 10.0, 1)})); },
                           [this](int i) { services_.options.notificationDisplayTime = i / 10.0; }),
                       "options.notifications.display_time.tooltip");
}

std::unique_ptr<Widget> GameOptionsScreen::makeTextBackground() {
    return makeChoice("options.accessibility.text_background", {"options.accessibility.text_background.chat", "options.accessibility.text_background.everywhere"},
                      services_.options.backgroundForChatOnly ? 0 : 1, kSmallWidth, [this](int i) { services_.options.backgroundForChatOnly = i == 0; });
}

void AccessibilityOptionsScreen::addFooter(const ListScreenLayout&) {
    // Two 150x20 buttons, 8 apart: the guide link and Done.
    const auto footer = layout::footerRow(width_, height_, 2, metrics::kButtonWidth);
    addButton(text("options.accessibility.link"), footer[0], [] { notImplemented("accessibility guide"); });
    addButton(text("gui.done"), footer[1], [this] { onClose(); });
}

void AccessibilityOptionsScreen::addOptions() {
    GameOptions& o = services_.options;

    addPair(makeNarratorButton(), makeLink("options.controls", kSmallWidth, [this] {
                return std::make_unique<ControlsScreen>(navigator_, services_);
            }));

    addPair(optionToggle("options.showSubtitles", &GameOptions::showSubtitles, "options.showSubtitles.tooltip"), makeHighContrast());

    addPair(withTooltip(makeIntSlider(
                            0, 10, o.menuBackgroundBlurriness, kSmallWidth,
                            [this](int v) { return numberOrOffLabel("options.accessibility.menu_background_blurriness", v); },
                            [this](int v) { services_.options.menuBackgroundBlurriness = v; }),
                        "options.accessibility.menu_background_blurriness.tooltip"),
            percentSlider("options.accessibility.text_background_opacity", &GameOptions::textBackgroundOpacity));
    addPair(makeTextBackground(),
            makeSlider(
                o.chatOpacity, kSmallWidth,
                [this](double v) { return percentLabel("options.chat.opacity", v * 0.9 + 0.1); },
                [this](double v) { services_.options.chatOpacity = v; }));
    addPair(percentSlider("options.chat.line_spacing", &GameOptions::chatLineSpacing),
            makeIntSlider(
                0, 60, static_cast<int>(std::lround(o.chatDelay * 10.0)), kSmallWidth,
                [this](int i) {
                    const double seconds = i / 10.0;
                    return seconds <= 0.0 ? text("options.chat.delay_none")
                                          : formatLanguageString(text("options.chat.delay"), {fixed(seconds, 1)});
                },
                [this](int i) { services_.options.chatDelay = i / 10.0; }));
    addPair(makeDisplayTime(),
            optionToggle("options.viewBobbing", &GameOptions::bobView));

    addPair(percentSlider("options.screenEffectScale", &GameOptions::screenEffectScale, "options.screenEffectScale.tooltip", true),
            squaredSlider("options.fovEffectScale", &GameOptions::fovEffectScale, "options.fovEffectScale.tooltip"));
    addPair(squaredSlider("options.darknessEffectScale", &GameOptions::darknessEffectScale, "options.darknessEffectScale.tooltip"),
            percentSlider("options.damageTiltStrength", &GameOptions::damageTiltStrength, "options.damageTiltStrength.tooltip", true));
    addPair(percentSlider("options.glintSpeed", &GameOptions::glintSpeed, "options.glintSpeed.tooltip", true),
            percentSlider("options.glintStrength", &GameOptions::glintStrength, "options.glintStrength.tooltip", true));
    addPair(optionToggle("options.hideLightningFlashes", &GameOptions::hideLightningFlash, "options.hideLightningFlashes.tooltip"),
            optionToggle("options.darkMojangStudiosBackgroundColor", &GameOptions::darkMojangStudiosBackground,
                         "options.darkMojangStudiosBackgroundColor.tooltip"));
    addPair(percentSlider("options.accessibility.panorama_speed", &GameOptions::panoramaSpeed),
            optionToggle("options.hideSplashTexts", &GameOptions::hideSplashTexts, "options.hideSplashTexts.tooltip"));

    auto minecart = optionToggle("options.rotateWithMinecart", &GameOptions::rotateWithMinecart, "options.rotateWithMinecart.tooltip");
    minecart->active = false;  // only in worlds with the Minecart Improvements experiment
    addPair(optionToggle("options.accessibility.narrator_hotkey", &GameOptions::narratorHotkey,
                         "options.accessibility.narrator_hotkey.tooltip"),
            std::move(minecart));
    addPair(optionToggle("options.accessibility.high_contrast_block_outline", &GameOptions::highContrastBlockOutline,
                         "options.accessibility.high_contrast_block_outline.tooltip"));
}

// ---- Online Options -------------------------------------------------------------------------

void OnlineOptionsScreen::addOptions() {
    GameOptions& o = services_.options;

    // Friends need a signed-in account, so this section is shown but off and not usable.
    addHeader(text("options.online.friends.header"));
    auto friends = makeToggle("options.friendsList", false, kSmallWidth, nullptr);
    friends->active = false;
    auto requests = withTooltip(makeToggle("options.allowFriendRequests", false, kSmallWidth, nullptr),
                                "options.allowFriendRequests.tooltip");
    requests->active = false;
    addPair(std::move(friends), std::move(requests));

    auto notification = optionToggle("options.inGameNotification", &GameOptions::inGameNotification,
                                     "options.inGameNotification.tooltip");
    notification->active = false;
    static constexpr const char* kPresence[3] = {"none", "limited", "all"};  // cycle order: Hidden, Limited, Full
    auto presence = makeChoice("options.sharePresence",
                               {"options.sharePresence.none", "options.sharePresence.limited", "options.sharePresence.all"},
                               static_cast<int>(o.sharePresence), kSmallWidth, nullptr);
    CycleButton* presenceRaw = presence.get();
    const auto presenceTip = [this](int i) { return text(std::string("options.sharePresence.") + kPresence[i] + ".tooltip"); };
    presence->tooltip = presenceTip(static_cast<int>(o.sharePresence));
    presence->onChange = [this, presenceRaw, presenceTip](int i) {
        services_.options.sharePresence = static_cast<PresenceSharing>(i);
        presenceRaw->tooltip = presenceTip(i);
    };
    presence->active = false;
    addPair(std::move(notification), std::move(presence));
    addBig(makeLink("options.online.xboxSettings", kBigWidth, [] {
        notImplemented("xbox settings");
        return std::unique_ptr<Screen>();
    }));

    addHeader(text("options.online.servers.header"));
    addBig(optionToggle("options.allowServerListing", &GameOptions::allowServerListing, "options.allowServerListing.tooltip", kBigWidth));
    addHeader(text("options.online.realms.header"));
    addBig(optionToggle("options.realmsNotifications.button", &GameOptions::realmsNotifications,
                        "options.realmsNotifications.tooltip", kBigWidth));
}

// ---- the console look's pages -----------------------------------------------------------------

void ConsoleGameOptionsScreen::addOptions() {
    addBig(optionToggle("options.autoJump", &GameOptions::autoJump));
    addBig(optionToggle("options.viewBobbing", &GameOptions::bobView));
    addBig(optionToggle("Hints", &GameOptions::controlHints));
    addBig(optionToggle("options.autosaveIndicator", &GameOptions::showAutosaveIndicator));
    addBig(optionToggle("options.operatorItemsTab", &GameOptions::operatorItemsTab));
    if (!handheld) {  // (the 3DS has them on its Controls page)
        addHeader("Buttons");
        addBig(optionToggle("Toggle Sneak", &GameOptions::toggleCrouch));  // (LCE's words; the game has none this short)
        addBig(optionToggle("Toggle Sprint", &GameOptions::toggleSprint));
        addBig(optionToggle("Toggle Mine, Attack", &GameOptions::toggleAttack));
        addBig(optionToggle("Toggle Use, Place", &GameOptions::toggleUse));
        addBig(makeSprintWindow());
        addHeader("More");
    }
    addBig(makeLink("options.chat", kBigWidth, [this] { return std::make_unique<ChatOptionsScreen>(navigator_, services_); }));
    addBig(makeLink("options.resourcepack", kBigWidth, [this] { return std::make_unique<PackSelectionScreen>(navigator_, services_); }));
}

std::unique_ptr<Widget> GameOptionsScreen::makeSprintWindow() {
    return withTooltip(makeIntSlider(
                           0, 10, services_.options.sprintWindow, kSmallWidth, [this](int n) { return numberOrOffLabel("options.sprintWindow", n); },
                           [this](int n) { services_.options.sprintWindow = n; }),
                       "options.sprintWindow.tooltip");
}

void ConsoleInterfaceScreen::addOptions() {
    GameOptions& o = services_.options;
    if (!handheld) {  // (a TV may cut the picture's edges off; the 3DS shows all of it, and only one GUI scale fits on it)
        addHeader("Screen");
        std::vector<std::string> sizes;
        for (int percent = GameOptions::kMinScreenSize; percent <= 100; percent += 5) sizes.push_back(std::to_string(percent) + "%");
        addBig(makeChoice("Screen Size", std::move(sizes), (o.screenSize - GameOptions::kMinScreenSize) / 5, kBigWidth,
                          [&o](int i) { o.screenSize = GameOptions::kMinScreenSize + 5 * i; }));
        const int most = services_.maxGuiScale ? std::max(1, services_.maxGuiScale()) : 2;
        std::vector<std::string> scales{"options.guiScale.auto"};
        for (int i = 1; i <= most; ++i) scales.push_back(std::to_string(i));
        addBig(makeChoice("options.guiScale", std::move(scales), std::min(o.guiScale, most), kBigWidth, [&o](int i) { o.guiScale = i; }));
        addBig(optionToggle("Small Text (Chat, Toasts, Hints)", &GameOptions::smallText));
        addBig(makeIntSlider(
            0, 10, o.menuBackgroundBlurriness, kBigWidth, [this](int v) { return numberOrOffLabel("options.accessibility.menu_background_blurriness", v); },
            [&o](int v) { o.menuBackgroundBlurriness = v; }));
    }
    addHeader("HUD");
    addBig(optionToggle("Animated Character", &GameOptions::animatedCharacter));
    if (!handheld) addBig(percentSlider("Interface Opacity", &GameOptions::interfaceOpacity));  // (the 3DS's hotbar is on its other screen)
    addBig(makeChoice("options.attackIndicator", {"options.off", "options.attack.crosshair", "options.attack.hotbar"}, static_cast<int>(o.attackIndicator), kBigWidth,
                      [&o](int i) { o.attackIndicator = static_cast<AttackIndicator>(i); }));
    addBig(makeDisplayTime());
    addBig(makeTextBackground());
    addBig(percentSlider("options.accessibility.text_background_opacity", &GameOptions::textBackgroundOpacity));
    addBig(optionToggle("options.accessibility.high_contrast_block_outline", &GameOptions::highContrastBlockOutline));
    addBig(makeHighContrast());
    addHeader("Effects");
    addBig(percentSlider("options.screenEffectScale", &GameOptions::screenEffectScale, {}, true));
    addBig(squaredSlider("options.fovEffectScale", &GameOptions::fovEffectScale, "options.fovEffectScale.tooltip"));
    addBig(squaredSlider("options.darknessEffectScale", &GameOptions::darknessEffectScale, "options.darknessEffectScale.tooltip"));
    addBig(percentSlider("options.damageTiltStrength", &GameOptions::damageTiltStrength, {}, true));
    addBig(percentSlider("options.glintSpeed", &GameOptions::glintSpeed, {}, true));
    addBig(percentSlider("options.glintStrength", &GameOptions::glintStrength, {}, true));
    addBig(optionToggle("options.hideLightningFlashes", &GameOptions::hideLightningFlash));
    addHeader("Main Menu");
    addBig(percentSlider("options.accessibility.panorama_speed", &GameOptions::panoramaSpeed));
    addBig(optionToggle("options.hideSplashTexts", &GameOptions::hideSplashTexts));
}

void HandheldOptionsScreen::addOptions() {
    const auto page = [this](const char* label, std::function<void()> open) {
        auto b = std::make_unique<Button>(text(label), 0, 0, kBigWidth, 18);
        b->onPress = std::move(open);
        addBig(std::move(b));
    };
    page("Game Options", openScreen<ConsoleGameOptionsScreen>(navigator_, services_));
    if (services_.session != nullptr) page("Host Options", openScreen<WorldOptionsScreen>(navigator_, services_));
    page("Controls", openScreen<HandheldControlsScreen>(navigator_, services_));
    page("Graphics", openScreen<ConsoleGraphicsScreen>(navigator_, services_));
    page("Sound", openScreen<SoundOptionsScreen>(navigator_, services_));
    page("User Interface", openScreen<ConsoleInterfaceScreen>(navigator_, services_));
    page("Select Language", openScreen<LanguageSelectScreen>(navigator_, services_));
    page("options.resourcepack", openScreen<PackSelectionScreen>(navigator_, services_));
    if (services_.session != nullptr) page("Skins", openScreen<SkinCustomizationScreen>(navigator_, services_));
    page("Manual", openScreen<HowToPlayScreen>(navigator_, services_));
    if (services_.resources != nullptr && services_.session == nullptr) page("Credits", [this] { navigator_.push(std::make_unique<EndScreen>(navigator_, services_, *services_.resources, [] {}, true)); });
    page("Reset to Defaults", [this] { resetSettings(navigator_, services_); });
}

void HandheldControlsScreen::addOptions() {
    GameOptions& o = services_.options;
    ControlSettings& c = o.controls;
    const auto percent = [](const char* name, double times) { return [name, times](double v) { return std::string(name) + ": " + std::to_string(std::lround(v * times)) + "%"; }; };
    addBig(makeLink("Button Mapping", kBigWidth, [this] { return std::make_unique<ControlSchemeScreen>(navigator_, services_, ControlSchemeScreen::Page::Mapping); }));
    addHeader("Looking");
    addBig(makeSlider(o.mouseSensitivity, kBigWidth, percent("Look Speed", 200.0), [&o](double v) { o.mouseSensitivity = v; }));
    addBig(optionToggle("Invert Up and Down", &GameOptions::invertYMouse));
    addBig(optionToggle("Invert Left and Right", &GameOptions::invertXMouse));
    addHeader("Sticks");
    addBig(makeToggle("Swap the Two Sticks", c.swapSticks, kBigWidth, [&c](bool on) { c.swapSticks = on; }));
    addHeader("Dead Zones");  // (how much of a stick's way does nothing)
    addBig(makeSlider(c.padDeadZone / ControlSettings::kMostDeadZone, kBigWidth, percent("Circle Pad", 100.0 * ControlSettings::kMostDeadZone), [&c](double v) { c.padDeadZone = v * ControlSettings::kMostDeadZone; }));
    addBig(makeSlider(c.stickDeadZone / ControlSettings::kMostDeadZone, kBigWidth, percent("C-Stick", 100.0 * ControlSettings::kMostDeadZone), [&c](double v) { c.stickDeadZone = v * ControlSettings::kMostDeadZone; }));
    addHeader("Buttons");
    addBig(makeChoice("Sneak", {"Tap or Hold", "Hold"}, c.sneakByHolding ? 1 : 0, kBigWidth, [this](int i) { services_.options.controls.sneakByHolding = i == 1, services_.options.toggleCrouch = false; }));
    addBig(optionToggle("Toggle Sprint", &GameOptions::toggleSprint));
    addBig(optionToggle("Toggle Mine, Attack", &GameOptions::toggleAttack));
    addBig(optionToggle("Toggle Use, Place", &GameOptions::toggleUse));
    addBig(makeSprintWindow());
}

}  // namespace falcon
