#pragma once

#include "falcon/ui/screen.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace falcon {

// BookEditScreen: a writable book's pages, one on show, typed in at its end. Up to 100 pages of 1024 characters. "<" and ">" turn the page (">" on the
// last page adds a blank one). Sign opens the title page; Sign and Close there signs the book with the title typed, as the player (the author). Done keeps
// the book writable.
class BookEditScreen final : public Screen {
public:
    // nullopt: Done (the book stays writable); a title: the book is signed with it.
    using Done = std::function<void(const std::vector<std::string>& pages, std::optional<std::string> title)>;
    BookEditScreen(ScreenNavigator& navigator, const std::vector<std::string>& pages, std::string author, Done done);

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool keyPressed(int key, int mods) override;
    void charTyped(unsigned int codePoint) override;
    [[nodiscard]] bool wantsAllKeys() const override { return true; }
    void onClose() override;
    bool focusFirst() override;  // the console look: the on-screen keyboard at once
    bool mouseClicked(double x, double y, int button) override;

protected:
    void init() override;
    void addNavTargets(std::vector<NavTarget>& out) override;

private:
    void turnPage(int by);
    void openPageKeyboard();
    [[nodiscard]] std::vector<std::u32string> wrap(const std::u32string& text) const;
    void typeInto(std::u32string& page, char32_t c) const;
    std::vector<std::u32string> pages_;
    std::string author_;
    std::string title_;  // kept across Cancel on the title page
    Button* signButton_ = nullptr;
    int page_ = 0;
    bool signing_ = false;  // the title page is showing
    bool signed_ = false;  // Sign and Close was pressed
    bool finished_ = false;
    bool keyboardShown_ = false;
    Done done_;
};

}  // namespace falcon
