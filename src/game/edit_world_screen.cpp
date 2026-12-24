#include "falcon/game/edit_world_screen.hpp"

#include "falcon/util/log.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/new_world.hpp"

#include <chrono>
#include <ctime>

namespace falcon {

void EditWorldScreen::init() {
    const std::filesystem::path dir = services_.gameDir / "saves" / pathFromUtf8(folder_);
    const int x = width_ / 2 - 100;
    int y = consoleStyle ? 34 : height_ / 4;
    addLabel(text("selectWorld.enterName"), x, y, kWhite);
    auto& edit = addEditBox({x, y + 11, 200, 18}, "", 32);
    edit.setText(name_);
    y += 34;
    saveButton_ = nullptr;
    edit.onChange = [this](const std::string& value) {
        name_ = value;
        if (saveButton_ != nullptr) saveButton_->active = !javaTrim(value).empty();
    };
    const auto button = [&](const std::string& label, std::function<void()> press) -> Button& {
        Button& made = addButton(label, {x, y, 200, 20}, std::move(press));
        y += 22;
        return made;
    };
    std::error_code ec;
    Button& icon = button(text("selectWorld.edit.resetIcon"), [] {});
    icon.active = std::filesystem::exists(dir / "icon.png", ec);
    icon.onPress = [this, dir, &icon] {
        std::error_code ignored;
        std::filesystem::remove(dir / "icon.png", ignored);
        icon.active = false;
        if (actions_.changed) actions_.changed();
    };
    button(text("selectWorld.edit.backup"), [this] { backUp(); });
    if (actions_.recreate) button(text("selectWorld.recreate"), [this] {
        const auto go = actions_.recreate;  // (this screen goes first)
        navigator_.pop();
        go();
    });
    if (actions_.remove) button(text("selectWorld.delete"), [this] {
        const auto go = actions_.remove;
        navigator_.pop();
        go();
    });
    saveButton_ = &button(text("selectWorld.edit.save"), [this] { save(); });
    saveButton_->active = !javaTrim(name_).empty();
    if (!consoleStyle) button(text("gui.cancel"), [this] { onClose(); });  // (B cancels)
    setFocus(&edit);
}

void EditWorldScreen::save() {
    if (!renameWorld(services_.gameDir / "saves" / pathFromUtf8(folder_), name_)) {
        status_ = "Could not save the name";
        falcon::log::line("could not rename world '%s'\n", folder_.c_str());
        return;
    }
    if (actions_.changed) actions_.changed();
    onClose();
}

void EditWorldScreen::backUp() {
    const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    char stamp[32] = "backup";
    if (const std::tm* at = std::localtime(&now)) std::strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H-%M-%S", at);
    // ponytail: copied on this thread; a world of hundreds of MB holds the screen still meanwhile.
    const auto made = backupWorld(services_.gameDir / "saves" / pathFromUtf8(folder_), services_.gameDir / "backups", stamp);
    status_ = made ? "Backed up to backups/" + *made : text("selectWorld.edit.backupFailed");
    falcon::log::line("world '%s': %s\n", folder_.c_str(), status_.c_str());
}

void EditWorldScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    Screen::render(graphics, mouseX, mouseY, time);
    const std::string title = text("selectWorld.edit.title");
    graphics.text(title, static_cast<float>(width_ / 2 - graphics.textWidth(title) / 2), consoleStyle ? 14.0f : 20.0f, kWhite);
    if (status_.empty()) return;
    std::string shown = status_;
    while (shown.size() > 1 && graphics.textWidth(shown) > width_ - 8) shown.pop_back();
    graphics.text(shown, static_cast<float>(width_ / 2 - graphics.textWidth(shown) / 2), static_cast<float>(height_ - 14), kWhite);
}

}  // namespace falcon
