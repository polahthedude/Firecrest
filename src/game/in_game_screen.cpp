#include "falcon/game/in_game_screen.hpp"
#include "falcon/game/title_screen.hpp"
#include "falcon/game/options_screens.hpp"
#include "falcon/platform/second_screen.hpp"
#include "falcon/ui/confirm_screen.hpp"
#include "falcon/util/console.hpp"
#include "falcon/game/crafting_screen.hpp"
#include "falcon/game/commands_screen.hpp"

#include "falcon/game/game_session.hpp"
#include "falcon/game/gamemode_switcher_screen.hpp"
#include "falcon/game/chat_screen.hpp"
#include "falcon/game/dialog_screen.hpp"
#include "falcon/game/social_screen.hpp"
#include "falcon/text/styled_text.hpp"

#include <nlohmann/json.hpp>
#include "falcon/game/inventory_screen.hpp"
#include "falcon/game/options_screen.hpp"
#include "falcon/game/progress_screens.hpp"
#include "falcon/game/menu_background.hpp"

#include <cstdlib>

namespace falcon {

void InGameScreen::render(GuiGraphics& graphics, int, int, const FrameTime& time) {
    if (services_.session == nullptr) {  // the world is still being read (GameSession::prepare): the loading screen, with nothing on it yet
        renderMenuBackground(graphics, services_.panorama, services_.options, width_, height_, time.deltaTicks);
        if (consoleStyle) {
            const auto at = GameSession::prepareProgress();
            drawConsoleLoading(graphics, width_, height_, "Initializing world",
                               at.second, at.first);
            return;
        }
        const std::string text = services_.language.get("multiplayer.downloadingTerrain");
        graphics.text(text, static_cast<float>(width_ / 2 - graphics.textWidth(text) / 2), static_cast<float>(height_ / 2 - 17 * 2 - 9 * 3), 0xFFFFFFFFu);
        return;
    }
    if (!services_.session->ready()) {
        services_.session->renderLoading(graphics, width_, height_, time.deltaTicks);  // "Loading terrain..." until the world is ready
        return;
    }
    services_.session->renderHud(graphics, width_, height_);
    // FALCON_TEST_INVENTORY=1: the inventory key is pressed once the world is ready (a test aid, for a machine with no hands on it).
    static bool testInventory = std::getenv("FALCON_TEST_INVENTORY") != nullptr;
    if (testInventory) {
        testInventory = false;
        keyPressed(69, 0);  // (E, its default key)
    }
}

bool InGameScreen::keyPressed(int key, int mods) {
    constexpr int kEscape = 256;
    if (services_.session == nullptr) return true;  // (nothing to pause yet)
    if (key == kEscape) {
        navigator_.push(std::make_unique<PauseScreen>(navigator_, services_));
        return true;
    }
    if (services_.session != nullptr) {
        // The inventory key opens the "E" screen of the game mode (not for a spectator, who has none).
        if (services_.session->ready() && services_.session->info().gameType != 3 && services_.session->keyIs("key.inventory", key)) {
            services_.session->inventoryOpened();
            if (services_.session->openMountInventory()) return true;  // (its window comes up through the container hand-off)
            if (services_.session->creative()) {
                navigator_.push(std::make_unique<CreativeScreen>(navigator_, services_));
            } else {
                navigator_.push(std::make_unique<InventoryScreen>(navigator_, services_));
            }
            return true;
        }
        // The console look: C (the Wii's 2) is LCE's crafting, 2x2, outside creative (ponytail: a fixed key, not a binding).
        if (consoleStyle && key == 67 && services_.session->ready() && !services_.session->creative() && services_.session->info().gameType != 3) {
            navigator_.push(std::make_unique<CraftingScreen>(navigator_, services_, 2));
            return true;
        }
        // The chat opens on its key (empty) or the command key (starting with "/").
        if (services_.session->ready() && services_.session->isRemote() && services_.session->keyIs("key.quickActions", key)) {  // Minecraft.openQuickActions
            if (auto dialog = services_.session->dialogForMenu("quick_actions")) navigator_.push(std::make_unique<DialogScreen>(navigator_, services_, std::move(dialog)));
            return true;
        }
        if (services_.session->ready() && services_.session->keyIs("key.chat", key)) {
            navigator_.push(std::make_unique<ChatScreen>(navigator_, services_, services_.session->chat().draft));
            return true;
        }
        if (services_.session->ready() && services_.session->keyIs("key.socialInteractions", key)) {
            if (services_.session->server() != nullptr) navigator_.push(std::make_unique<SocialInteractionsScreen>(navigator_, services_));
            else services_.session->setActionBar(services_.language.get("multiplayer.socialInteractions.not_available"));
            return true;
        }
        // The Quick Actions key: the one dialog a data pack puts in the quick_actions tag, or the list of them; nothing without any.
        if (services_.session->ready() && services_.session->keyIs("key.quickActions", key)) {
            const std::vector<std::string> all = services_.session->dialogsNamed("#minecraft:quick_actions");
            auto dialog = all.empty() ? nullptr : services_.session->dialogNamed(all.size() == 1 ? all.front() : "minecraft:quick_actions");
            if (dialog) navigator_.push(std::make_unique<DialogScreen>(navigator_, services_, std::move(dialog)));
            return true;
        }
        if (services_.session->ready() && services_.session->keyIs("key.command", key)) {
            if (consoleStyle) navigator_.push(CommandsScreen::make(navigator_, services_));  // (the console look: the commands as a list)
            else navigator_.push(std::make_unique<ChatScreen>(navigator_, services_, services_.session->chat().draft.starts_with("/") ? services_.session->chat().draft : "/"));
            return true;
        }
        services_.session->onKey(key, mods);
        if (services_.session->consumeGameModeSwitcherRequest()) navigator_.push(std::make_unique<GameModeSwitcherScreen>(navigator_, services_));  // F3 + F4
    }
    return Screen::keyPressed(key, mods);
}

bool InGameScreen::mouseClicked(double, double, int button) {
    if (services_.session != nullptr) services_.session->onMouseButton(button);
    return true;
}

bool InGameScreen::mouseScrolled(double, double, double dy) {
    if (services_.session != nullptr) services_.session->onScroll(dy);
    return true;
}

PauseLayout computePauseLayout(int width, int height) {
    // A GridLayout of two columns (106 wide: a 98 button and 4 of padding each side), rows 24 tall, the first one
    // 70 (50 more padding above Back to Game). Buttons sit 4 in from the cell's left and 4 down from its top.
    constexpr int kGridWidth = 212;
    constexpr int kGridHeight = 70 + 24 + 24 + 24;
    PauseLayout l;
    const int x0 = static_cast<int>(0.5f * static_cast<float>(width - kGridWidth));
    const int y0 = static_cast<int>(0.25f * static_cast<float>(height - kGridHeight));
    l.back = {x0 + 4, y0 + 50, 204, 20};
    l.advancements = {x0 + 4, y0 + 74, 98, 20};
    l.statistics = {x0 + 110, y0 + 74, 98, 20};
    l.options = {x0 + 4, y0 + 98, 98, 20};
    l.worldOptions = {x0 + 110, y0 + 98, 98, 20};
    l.quit = {x0 + 4, y0 + 122, 204, 20};
    return l;
}

// What the server adds to the pause menu (its dialogs, or its links): the button's words and what it opens.
static std::string dialogName(ScreenServices& services, const nlohmann::json& dialog) {
    const auto name = dialog.contains("external_title") ? dialog.find("external_title") : dialog.find("title");
    return name == dialog.end() ? std::string() : plainText(parseLegacyFormatting(services.session->componentText(*name)));
}
static std::function<void()> showDialog(ScreenNavigator& navigator, ScreenServices& services, std::shared_ptr<const nlohmann::json> dialog) {
    return [&navigator, &services, dialog] { navigator.push(std::make_unique<DialogScreen>(navigator, services, dialog)); };
}

void PauseScreen::leave() {
    if (services_.quitWorld) services_.quitWorld();
}

// The 3DS's first screen: the world dark behind the pause sign.
void PauseScreen::renderAbove(GuiGraphics& g, int width, int height, const FrameTime&) {
    if (!handheld) return;
    g.fillScreen(0x98000000u);
    const int x = width / 2, y = height * 40 / 100;
    for (const int left : {x - 20, x + 6}) {
        g.fill(left, y - 26, left + 14, y + 26, 0xFF202020u);
        g.fill(left + 1, y - 25, left + 13, y + 25, 0xFFFFFFFFu);
    }
    bigText(g, "Pause Menu", x - g.textWidth("Pause Menu"), y + 46, 0xFFFFFFFFu);
}

void PauseScreen::init() {
    const auto servers = services_.session != nullptr && services_.session->isRemote() ? services_.session->dialogForMenu("pause_screen_additions") : nullptr;
    if (handheld && services_.session != nullptr) {  // Minecraft: New Nintendo 3DS Edition's order, with the statistics and the commands
        std::vector<std::pair<std::string, std::function<void()>>> rows;
        GameSession& session = *services_.session;
        const bool own = !session.isRemote();
        rows.emplace_back("Resume", [this] { onClose(); });
        if (own) rows.emplace_back("Save Game", [this, &session] {
            session.save(true);
            onClose();
        });
        rows.emplace_back("Options", openScreen<HandheldOptionsScreen>(navigator_, services_));
        rows.emplace_back("Achievements", openScreen<AdvancementsScreen>(navigator_, services_));
        rows.emplace_back(text("gui.stats"), openScreen<StatisticsScreen>(navigator_, services_));
        if (session.allowCommands()) rows.emplace_back("Commands", [this] { navigator_.push(CommandsScreen::make(navigator_, services_)); });
        if (servers) rows.emplace_back(dialogName(services_, *servers), showDialog(navigator_, services_, servers));
        rows.emplace_back(own ? "Save & Quit" : "Disconnect", [this] { leave(); });
        if (own) rows.emplace_back("Quit", [this, &session] {
            navigator_.push(std::make_unique<ConfirmScreen>(navigator_, "Quit", "Leave the world without saving? What was done since it was last saved is lost.", "Quit",
                                                            text("gui.cancel"), [this, &session](bool yes) {
                                                                if (!yes) return;
                                                                session.setSavingEnabled(false);
                                                                leave();
                                                            }));
        });
        for (std::size_t i = 0; i < rows.size(); ++i)
            addButton(rows[i].first, consoleMenuButton(width_, height_, static_cast<int>(rows.size()), static_cast<int>(i)), rows[i].second);
        return;
    }
    if (consoleStyle) {  // LCE's pause menu: a column under the logo
        int i = 0;
        const bool commands = services_.session != nullptr && services_.session->allowCommands();
        const auto at = [&] { return consoleMenuButton(width_, height_, (commands ? 7 : 6) + (servers ? 1 : 0), i++); };
        addButton("Resume Game", at(), [this] { onClose(); });
        addButton("Help & Options", at(), openHelpAndOptions(navigator_, services_));
        addButton("Host Options", at(), openScreen<WorldOptionsScreen>(navigator_, services_));
        addButton(text("gui.advancements"), at(), openScreen<AdvancementsScreen>(navigator_, services_));
        addButton(text("gui.stats"), at(), openScreen<StatisticsScreen>(navigator_, services_));
        if (commands) addButton("Commands", at(), [this] { navigator_.push(CommandsScreen::make(navigator_, services_)); });
        if (servers) addButton(dialogName(services_, *servers), at(), showDialog(navigator_, services_, servers));
        addButton("Exit Game", at(), [this] { leave(); });
        return;
    }
    const PauseLayout l = computePauseLayout(width_, height_);
    addButton(text("menu.returnToGame"), l.back, [this] { onClose(); });
    addButton(text("gui.advancements"), l.advancements, openScreen<AdvancementsScreen>(navigator_, services_));
    addButton(text("gui.stats"), l.statistics, openScreen<StatisticsScreen>(navigator_, services_));
    addButton(text("menu.options"), l.options, openScreen<OptionsScreen>(navigator_, services_));
    addButton(text("options.worldOptions.button"), l.worldOptions, openScreen<WorldOptionsScreen>(navigator_, services_));
    if (servers) addButton(dialogName(services_, *servers), {l.back.x, l.quit.y, l.back.width, 20}, showDialog(navigator_, services_, servers));
    addButton(text("menu.returnToMenu"), {l.quit.x, l.quit.y + (servers ? 24 : 0), l.quit.width, l.quit.height}, [this] { leave(); });
}

void PauseScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    if (consoleStyle) {
        Screen::render(graphics, mouseX, mouseY, time);
        drawConsoleLogo(graphics, width_, height_);
        return;
    }
    const std::string title = text("menu.game");
    graphics.text(title, static_cast<float>(width_ / 2 - graphics.textWidth(title) / 2), 40.0f, kWhite);
    Screen::render(graphics, mouseX, mouseY, time);
}

}  // namespace falcon
