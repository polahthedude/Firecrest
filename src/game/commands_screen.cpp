#include "falcon/game/commands_screen.hpp"

#include "falcon/game/chat_screen.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/game/progress_screens.hpp"

#include <algorithm>
#include <iterator>
#include <memory>
#include <utility>

namespace falcon {
namespace {

constexpr int kPanelW = 220;

// What each command is for, under the list.
constexpr std::pair<const char*, const char*> kAbout[] = {
    {"advancement", "Give or take advancements."},
    {"attribute", "Read or change an attribute."},
    {"bossbar", "Make and change boss bars."},
    {"clear", "Take items away."},
    {"clone", "Copy blocks somewhere else."},
    {"compute", "Work out a number."},
    {"damage", "Hurt someone."},
    {"data", "Read or change stored data."},
    {"datapack", "Turn data packs on or off."},
    {"debug", "Record what the game does."},
    {"defaultgamemode", "The game mode of new players."},
    {"dialog", "Show or close a dialog."},
    {"difficulty", "Change the difficulty."},
    {"effect", "Give or take effects."},
    {"enchant", "Enchant the held item."},
    {"execute", "Run a command some other way."},
    {"experience", "Give or take experience."},
    {"fetchprofile", "Look up a player's profile."},
    {"fill", "Fill a space with a block."},
    {"fillbiome", "Change a space's biome."},
    {"forceload", "Keep chunks running."},
    {"function", "Run a data pack's function."},
    {"gamemode", "Change your game mode."},
    {"gamerule", "Change the world's rules."},
    {"give", "Give an item."},
    {"help", "List the commands."},
    {"item", "Change the items in slots."},
    {"kill", "Kill yourself, or others."},
    {"list", "Who is playing."},
    {"locate", "Find a structure or a biome."},
    {"loot", "Give or drop loot."},
    {"me", "Say what you are doing."},
    {"msg", "Whisper to someone."},
    {"particle", "Show particles."},
    {"place", "Place a feature or structure."},
    {"playsound", "Play a sound."},
    {"posteffect", "Colour the view."},
    {"random", "Draw a random number."},
    {"recipe", "Give or take recipes."},
    {"reload", "Read the data packs again."},
    {"return", "End a function."},
    {"ride", "Get on or off something."},
    {"rotate", "Turn someone."},
    {"save-all", "Save the world."},
    {"say", "Say something to everyone."},
    {"schedule", "Run a function later."},
    {"scoreboard", "Objectives and scores."},
    {"seed", "Show the world's seed."},
    {"setblock", "Change a block."},
    {"setworldspawn", "Set where the world starts."},
    {"spawnpoint", "Set where you wake up."},
    {"spectate", "See through a mob's eyes."},
    {"spreadplayers", "Scatter players about."},
    {"stopsound", "Stop sounds."},
    {"stopwatch", "Measure time."},
    {"summon", "Make a mob or an object."},
    {"swing", "Swing an arm."},
    {"tag", "Mark someone with a tag."},
    {"team", "Make and change teams."},
    {"teammsg", "Talk to your team."},
    {"teleport", "Go somewhere else."},
    {"tellraw", "Send formatted text."},
    {"tick", "Freeze or speed up the game."},
    {"time", "Change the time of day."},
    {"title", "Show large text."},
    {"trigger", "Set off a trigger."},
    {"version", "Show the version."},
    {"waypoint", "Change a waypoint."},
    {"weather", "Change the weather."},
    {"worldborder", "Change the world's border."},
};

// The text cut to a width, with "..." for what is gone.
std::string fitted(GuiGraphics& g, const std::string& text, int width) {
    if (g.textWidth(text) <= width) return text;
    std::string cut = text;
    while (!cut.empty() && g.textWidth(cut + "...") > width) cut.pop_back();
    return cut + "...";
}

}  // namespace

std::unique_ptr<CommandsScreen> CommandsScreen::make(ScreenNavigator& navigator, ScreenServices& services) {
    ScreenNavigator* nav = &navigator;
    ScreenServices* s = &services;
    std::vector<Row> rows;
    const CommandTree* tree = services.session != nullptr ? services.session->commandTree() : nullptr;
    if (tree != nullptr) {
        for (const std::string& name : suggestCommands(*tree, services.session->commandContext(), "").list) {
            if (const CommandNode* node = tree->resolve({name}); node == nullptr || !node->redirect.empty()) continue;  // (/tp, /w ...: another name for one that is there)
            const auto about = std::find_if(std::begin(kAbout), std::end(kAbout), [&](const auto& a) { return name == a.first; });
            Row row{"/" + name, about != std::end(kAbout) ? about->second : "", nullptr};
            if (name == "gamerule") row.press = [nav, s] { nav->push(std::make_unique<GameRulesScreen>(*nav, *s)); };
            else if (commandUsage(*tree, services.session->commandContext(), name + " ").empty()) {
                row.press = [nav, s, name] {  // (nothing more to say)
                    if (s->session != nullptr) s->session->chatInput("/" + name);
                    nav->pop();
                };
            } else {
                row.press = [nav, s, name] {
                    auto chat = std::make_unique<ChatScreen>(*nav, *s, "/" + name + " ");
                    chat->afterSend = [nav] { nav->pop(); };
                    nav->push(std::move(chat));
                };
            }
            rows.push_back(std::move(row));
        }
    }
    return std::make_unique<CommandsScreen>(navigator, services, "Commands", std::move(rows));
}

void CommandsScreen::init() {
    buttons_.clear();
    // As many rows as fit, in one column where they all do, else in two; what is left goes on further pages.
    constexpr int kRowH = 14;
    const int count = static_cast<int>(rows_.size()), room = std::max(1, (height_ - 46) / kRowH), columns = count <= room ? 1 : 2;
    perPage_ = room * columns;
    pages_ = std::max(1, (count + perPage_ - 1) / perPage_);
    page_ = std::clamp(page_, 0, pages_ - 1);
    const int lines = pages_ > 1 ? room : (count + columns - 1) / columns, w = columns == 1 ? kPanelW - 16 : std::min(150, (width_ - 32) / 2);
    const int h = 20 + lines * kRowH + 18;
    panel_ = {width_ / 2 - (w * columns + 16) / 2, std::max(2, (height_ - h) / 2), w * columns + 16, h};
    for (int i = 0; i < perPage_ && page_ * perPage_ + i < count; ++i) {
        const Row& row = rows_[static_cast<std::size_t>(page_ * perPage_ + i)];
        buttons_.push_back(&addButton(row.label, {panel_.x + 8 + i / lines * w, panel_.y + 20 + i % lines * kRowH, w - (columns - 1), kRowH - 2}, row.press));
    }
    if (pages_ > 1) {
        addButton("<", {panel_.x + 8, panel_.y + 4, 24, 13}, [this] { turn(-1); });
        addButton(">", {panel_.x + panel_.width - 32, panel_.y + 4, 24, 13}, [this] { turn(1); });
    }
}

void CommandsScreen::turn(int by) {
    page_ = (page_ + by + pages_) % pages_;
    relayout();
}

bool CommandsScreen::mouseScrolled(double, double, double dy) {
    if (pages_ < 2 || dy == 0.0) return false;
    turn(dy > 0.0 ? -1 : 1);
    return true;
}

bool CommandsScreen::keyPressed(int key, int mods) {
    if (pages_ > 1 && (key == 266 || key == 267)) {  // (page up and down)
        turn(key == 266 ? -1 : 1);
        return true;
    }
    return Screen::keyPressed(key, mods);
}

void CommandsScreen::render(GuiGraphics& g, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(g, width_, height_, time.deltaTicks);
    consolePanel(g, panel_.x, panel_.y, panel_.width, panel_.height);
    std::string title = title_ + (pages_ > 1 ? "  " + std::to_string(page_ + 1) + "/" + std::to_string(pages_) : "");
    while (g.textWidth(title) > panel_.width - 72 && title.size() > 4) title.erase(0, title.starts_with("...") ? 4 : 1).insert(0, "...");  // (a long command: its end)
    g.text(title, static_cast<float>(panel_.x + panel_.width / 2 - g.textWidth(title) / 2), static_cast<float>(panel_.y + 7), 0xFF404040u, false);
    Screen::render(g, mouseX, mouseY, time);
    // The rows as the reference draws them, over the buttons: a dark bar (green when chosen), the command at its left, ">" at its right.
    for (std::size_t i = 0; i < buttons_.size(); ++i) {
        const Widget& b = *buttons_[i];
        const Row& row = rows_[static_cast<std::size_t>(page_ * perPage_) + i];
        const bool on = b.isHovered();
        g.fill(b.x, b.y, b.x + b.width, b.y + b.height, on ? 0xFFDDEEDDu : 0xFF8B8B8Bu);
        g.fill(b.x + 1, b.y + 1, b.x + b.width - 1, b.y + b.height - 1, on ? 0xFF5A7D50u : 0xFF3C3C3Cu);
        g.text(fitted(g, row.label, b.width - 20), static_cast<float>(b.x + 6), static_cast<float>(b.y + (b.height - 7) / 2), 0xFFFFFFFFu);
        g.text(">", static_cast<float>(b.x + b.width - 10), static_cast<float>(b.y + (b.height - 7) / 2), 0xFFF0D060u);
        if (b.isHovered()) {  // what it does, under the list
            g.text(fitted(g, row.about, panel_.width - 16), static_cast<float>(panel_.x + 8), static_cast<float>(panel_.y + panel_.height - 14), 0xFF404040u, false);
        }
    }
}

}  // namespace falcon
