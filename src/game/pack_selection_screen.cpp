#include "falcon/game/pack_selection_screen.hpp"

#include "falcon/platform/dialog.hpp"
#include "falcon/text/text_layout.hpp"
#include "falcon/game/menu_background.hpp"
#include "falcon/game/pack_browser_screen.hpp"
#include "falcon/game/title_screen.hpp"
#include "falcon/ui/console_layout.hpp"
#include "falcon/util/text_util.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <system_error>

namespace falcon {
namespace {

constexpr int kListWidth = 200;
// The console look has no files to drop and no folder to open: a smaller header, lists that fit beside each other, one button.
int headerHeight() { return consoleStyle ? 42 : 49; }
int footerHeight() { return consoleStyle ? 30 : 33; }
constexpr int kIconSize = 32;
constexpr int kPackRowHeight = 36;
int consolePackRow() { return secondScreen.roomy() ? 30 : 22; }
constexpr int kConsoleWords = 32;  // (at the console panel's foot: what the pack pointed at says of itself)
constexpr int kHeadingHeight = 13;  // (int)(9 * 1.5)
constexpr int kFooterButton = 110;
constexpr int kButtonHeight = 20;

int javaRound(double v) { return static_cast<int>(std::floor(v + 0.5)); }

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

// "Available" / "Selected": centred, bold and underlined.
class HeadingEntry : public ScrollList::Entry {
public:
    explicit HeadingEntry(std::string title) : Entry(kHeadingHeight), title_(std::move(title)) {}

    void render(GuiGraphics& graphics, const Rect& r, int, int, const ScrollList::RowState&) override {
        const int w = graphics.textWidth(title_, /*bold=*/true);
        graphics.text(title_, static_cast<float>(r.x + r.width / 2 - w / 2),
                      static_cast<float>(r.y + kHeadingHeight / 2 - Font::kLineHeight / 2), 0xFFFFFFFFu,
                      /*shadow=*/true, /*underline=*/true, /*bold=*/true);
    }

private:
    std::string title_;
};

// The console look's way to the packs of Modrinth, over the packs that are here.
class MorePacksEntry : public ScrollList::Entry {
public:
    explicit MorePacksEntry(PackSelectionScreen& screen) : Entry(consolePackRow()), screen_(screen) {}

    void render(GuiGraphics& graphics, const Rect& r, int, int, const ScrollList::RowState& state) override {
        graphics.fill(r.x + 1, r.y + 1, r.x + r.width - 1, r.y + r.height - 1, 0x40000000u);
        graphics.textIn("Get More Packs", static_cast<float>(r.x + 5), static_cast<float>(r.y + (r.height - 8) / 2), r.width - 9, state.hovered ? 0xFFFFFF40u : 0xFFFFFFFFu, state.hovered);
    }
    ScrollList::ClickOutcome mouseClicked(const Rect&, double, double, int button) override {
        if (button != 0) return {};
        screen_.getMore();
        return {true, true};
    }

private:
    PackSelectionScreen& screen_;
};

// The console look's row: the pack's picture and its name. A press moves it to the other list.
class ConsolePackEntry : public ScrollList::Entry {
public:
    ConsolePackEntry(PackSelectionScreen& screen, const PackInfo& pack) : Entry(consolePackRow()), screen_(screen), pack_(pack) {}

    void render(GuiGraphics& graphics, const Rect& r, int, int, const ScrollList::RowState& state) override {
        const int side = r.height - 6;
        if (pack_.compatibility != PackCompatibility::Compatible) graphics.fill(r.x + 1, r.y + 1, r.x + r.width - 1, r.y + r.height - 1, 0x80770000u);
        graphics.blit(screen_.iconTexture(pack_, graphics), r.x + 3, r.y + 3, 0.0f, 0.0f, side, side, side, side);
        graphics.textIn(pack_.title, static_cast<float>(r.x + side + 7), static_cast<float>(r.y + (r.height - 8) / 2), r.width - side - 11, state.hovered ? 0xFFFFFF40u : 0xFFFFFFFFu, state.hovered);
        if (state.hovered) screen_.pointed = &pack_;
    }

    ScrollList::ClickOutcome mouseClicked(const Rect&, double, double, int button) override {
        if (button != 0) return {};
        const PackSelectionModel& model = screen_.model();
        if (screen_.shiftDown()) {
            if (model.canMoveDown(pack_.id)) screen_.request(PackSelectionScreen::Action::MoveDown, pack_.id);
        } else if (model.canSelect(pack_.id)) screen_.request(PackSelectionScreen::Action::Select, pack_.id);
        else if (model.canUnselect(pack_.id)) screen_.request(PackSelectionScreen::Action::Unselect, pack_.id);
        return {true, true};
    }

private:
    PackSelectionScreen& screen_;
    const PackInfo& pack_;
};

// One pack: 32px icon, title, two description lines, and the transfer arrows on hover.
class PackEntry : public ScrollList::Entry {
public:
    PackEntry(PackSelectionScreen& screen, const PackInfo& pack)
        : Entry(kPackRowHeight), screen_(screen), pack_(pack) {}

    void render(GuiGraphics& graphics, const Rect& r, int mouseX, int mouseY,
                const ScrollList::RowState& state) override {
        const Language& lang = screen_.services().language;
        const Font& font = screen_.services().font;
        const PackSelectionModel& model = screen_.model();

        const int cx = r.x + 2;
        const int cy = r.y + 2;
        const bool incompatible = pack_.compatibility != PackCompatibility::Compatible;
        if (incompatible) {
            graphics.fill(cx - 1, cy - 1, cx + (r.width - 4) + 1, cy + kIconSize + 1, 0xFF770000u);
        }

        graphics.blit(screen_.iconTexture(pack_, graphics), cx, cy, 0.0f, 0.0f, kIconSize, kIconSize,
                      kIconSize, kIconSize);

        std::string title = pack_.title;
        std::string description = pack_.description;
        const bool overlay = state.hovered || (state.selected && state.listFocused);
        if (overlay) {
            graphics.fill(cx, cy, cx + kIconSize, cy + kIconSize, 0xA0909090u);
            if (incompatible) {
                title = lang.get("pack.incompatible");
                switch (pack_.compatibility) {
                    case PackCompatibility::TooOld: description = lang.get("pack.incompatible.old"); break;
                    case PackCompatibility::TooNew: description = lang.get("pack.incompatible.new"); break;
                    default: description = lang.get("pack.incompatible.unknown"); break;
                }
            }
            const int lx = mouseX - cx;
            const int ly = mouseY - cy;
            const bool onIcon = lx >= 0 && lx < kIconSize && ly >= 0 && ly < kIconSize;
            if (model.canSelect(pack_.id)) {
                graphics.blitSprite(onIcon ? "transferable_list/select_highlighted" : "transferable_list/select",
                                    cx, cy, kIconSize, kIconSize);
                if (onIcon) graphics.requestCursor(CursorType::PointingHand);
            } else {
                if (model.canUnselect(pack_.id)) {
                    const bool hot = onIcon && lx < 16;
                    graphics.blitSprite(hot ? "transferable_list/unselect_highlighted" : "transferable_list/unselect",
                                        cx, cy, kIconSize, kIconSize);
                    if (hot) graphics.requestCursor(CursorType::PointingHand);
                }
                if (model.canMoveUp(pack_.id)) {
                    const bool hot = onIcon && lx >= 16 && ly < 16;
                    graphics.blitSprite(hot ? "transferable_list/move_up_highlighted" : "transferable_list/move_up",
                                        cx, cy, kIconSize, kIconSize);
                    if (hot) graphics.requestCursor(CursorType::PointingHand);
                }
                if (model.canMoveDown(pack_.id)) {
                    const bool hot = onIcon && lx >= 16 && ly >= 16;
                    graphics.blitSprite(hot ? "transferable_list/move_down_highlighted" : "transferable_list/move_down",
                                        cx, cy, kIconSize, kIconSize);
                    if (hot) graphics.requestCursor(CursorType::PointingHand);
                }
            }
        }

        // Text to the right of the icon; rows are 6px narrower while the list scrolls.
        const int textX = cx + kIconSize + 2;
        const int maxWidth = r.width - 39;
        graphics.textIn(title, static_cast<float>(textX), static_cast<float>(cy + 1), maxWidth, 0xFFFFFFFFu, state.hovered);

        std::vector<std::string> lines = wrapText(font, description, maxWidth);
        if (lines.size() > 2) {  // at most two rows; the second is clipped with "..."
            lines[1] = ellipsize(font, lines[1] + " " + lines[2], maxWidth);
            lines.resize(2);
        }
        for (std::size_t i = 0; i < lines.size(); ++i) {
            graphics.text(lines[i], static_cast<float>(textX),
                          static_cast<float>(cy + 12 + static_cast<int>(i) * Font::kLineHeight),
                          pack_.descriptionColor);
        }
    }

    ScrollList::ClickOutcome mouseClicked(const Rect& r, double px, double py, int button) override {
        if (button != 0) return {};
        const PackSelectionModel& model = screen_.model();
        const double lx = px - (r.x + 2);
        const double ly = py - (r.y + 2);
        const bool onIcon = lx >= 0 && lx < kIconSize && ly >= 0 && ly < kIconSize;
        if (!onIcon) return {};  // anywhere else just selects the row

        using Action = PackSelectionScreen::Action;
        if (model.canSelect(pack_.id)) {
            screen_.request(Action::Select, pack_.id);
        } else if (model.canUnselect(pack_.id) && lx < 16) {
            screen_.request(Action::Unselect, pack_.id);
        } else if (model.canMoveUp(pack_.id) && lx >= 16 && ly < 16) {
            screen_.request(Action::MoveUp, pack_.id);
        } else if (model.canMoveDown(pack_.id) && lx >= 16 && ly >= 16) {
            screen_.request(Action::MoveDown, pack_.id);
        } else {
            return {};
        }
        return {true, /*clickSound=*/false};  // the pack arrows are silent
    }

private:
    PackSelectionScreen& screen_;
    const PackInfo& pack_;
};

}  // namespace

PackSelectionScreen::PackSelectionScreen(ScreenNavigator& navigator, ScreenServices& services)
    : Screen(navigator),
      services_(services),
      model_((void(services.packs.refresh()), std::make_unique<PackSelectionModel>(services.packs, services.options.resourcePacks))) {}  // (a pack put in a folder while the game ran is there now)

const Texture2D& PackSelectionScreen::iconTexture(const PackInfo& pack, GuiGraphics& graphics) {
    return icons_.get(services_, pack.id, graphics);
}

bool PackSelectionScreen::matchesFilter(const PackInfo& pack) const {
    if (filter_.empty()) return true;
    return lower(pack.id).find(filter_) != std::string::npos ||
           lower(pack.title).find(filter_) != std::string::npos ||
           lower(pack.description).find(filter_) != std::string::npos;
}

void PackSelectionScreen::request(Action action, const std::string& packId) {
    pending_.push_back({action, packId});
}

void PackSelectionScreen::getMore() {
    navigator_.push(std::make_unique<PackBrowserScreen>(navigator_, services_, packstore::Kind::Resource, [this](const std::filesystem::path& file) {
        // (the rows point into the list of packs, which is about to be read again)
        if (availableList_ != nullptr) availableList_->clearEntries();
        if (selectedList_ != nullptr) selectedList_->clearEntries();
        pointed = nullptr;
        const std::vector<std::string> chosen = model_->commitIds();
        services_.packs.refresh();
        model_ = std::make_unique<PackSelectionModel>(services_.packs, chosen);
        const std::string id = "file/" + utf8FromPath(file.filename());
        if (model_->canSelect(id)) model_->select(id);
        needsPopulate_ = true;
    }));
}

void PackSelectionScreen::applyPending() {
    for (const Pending& p : pending_) {
        switch (p.action) {
            case Action::Select: model_->select(p.id); break;
            case Action::Unselect: model_->unselect(p.id); break;
            case Action::MoveUp: model_->moveUp(p.id); break;
            case Action::MoveDown: model_->moveDown(p.id); break;
        }
        focusId_ = p.id;
    }
    if (!pending_.empty()) needsPopulate_ = true;
    pending_.clear();
}

void PackSelectionScreen::populate() {
    if (availableList_ == nullptr || selectedList_ == nullptr) return;
    const Language& lang = services_.language;

    int focusIndexAvailable = -1;
    int focusIndexSelected = -1;
    const auto fill = [&](ScrollList& list, const std::vector<std::string>& ids, const char* titleKey,
                          int& focusIndex) {
        list.clearEntries();
        if (!consoleStyle) list.addEntry<HeadingEntry>(lang.get(titleKey));
        else if (&list == availableList_) list.addEntry<MorePacksEntry>(*this);
        for (const std::string& id : ids) {
            const PackInfo* pack = services_.packs.find(id);
            if (pack == nullptr || !matchesFilter(*pack)) continue;
            if (id == focusId_) focusIndex = static_cast<int>(list.entryCount());
            if (consoleStyle) list.addEntry<ConsolePackEntry>(*this, *pack);
            else list.addEntry<PackEntry>(*this, *pack);
        }
    };
    fill(*availableList_, model_->available(), "pack.available.title", focusIndexAvailable);
    fill(*selectedList_, model_->selected(), "pack.selected.title", focusIndexSelected);

    // The pack that was just moved keeps the (focused) selection frame, wherever it landed.
    if (focusIndexSelected >= 0) {
        selectedList_->setSelectedIndex(focusIndexSelected);
        setFocus(selectedList_);
    } else if (focusIndexAvailable >= 0) {
        availableList_->setSelectedIndex(focusIndexAvailable);
        setFocus(availableList_);
    }
    // Chosen with the D-pad or a stick: that goes with the pack, so it can be put in its place or back.
    ScrollList* const list = focusIndexSelected >= 0 ? selectedList_ : focusIndexAvailable >= 0 ? availableList_ : nullptr;
    if (consoleStyle && list != nullptr && navigator_.pointerStepped()) {
        const int index = focusIndexSelected >= 0 ? focusIndexSelected : focusIndexAvailable;
        list->scrollToEntry(index);
        const Rect r = list->entryRect(static_cast<std::size_t>(index));
        navigator_.pointAt(r.x + r.width / 2.0, r.y + r.height / 2.0);
    }
    focusId_.clear();
    needsPopulate_ = false;
}

// LCE's: one panel under the logo with the two lists in it, and a line at its foot about the pack pointed at.
Rect PackSelectionScreen::consoleFrame() const {
    Rect p = consolePage(width_, height_);
    const int w = std::min(312, width_ - 8);
    return secondScreen.roomy() ? Rect{4, p.y, width_ - 8, p.height} : Rect{(width_ - w) / 2, p.y, w, p.height};
}

void PackSelectionScreen::initConsole() {
    const Rect f = consoleFrame();
    const int w = (f.width - 22) / 2, y = f.y + 20, h = f.height - 28 - kConsoleWords;
    const auto list = [&](int x, bool chosen) {
        auto& l = addWidget<ScrollList>(x, y, w, h, consolePackRow(), w - 4, ScrollList::ScrollbarPlacement::RightOfRow, false, /*selectable=*/true);
        l.bare = true;
        if (chosen) l.onOptions = [this](int index) {  // (in the order they stand: the uppermost wins)
            const auto& ids = model_->selected();
            if (index >= 0 && index < static_cast<int>(ids.size()) && model_->canMoveUp(ids[static_cast<std::size_t>(index)])) request(Action::MoveUp, ids[static_cast<std::size_t>(index)]);
        };
        return &l;
    };
    availableList_ = list(f.x + 8, false);
    selectedList_ = list(f.x + 14 + w, true);
    populate();  // (now: the first pack is pointed at when a button opened this)
}

void PackSelectionScreen::init() {
    if (consoleStyle) return initConsole();
    // Header: title, drag-and-drop hint, search box - a centred column 4px apart.
    const std::string title = text("resourcePack.title");
    const std::string hint = text("pack.dropInfo");
    const int blockW = std::max({font().width(title), font().width(hint), kListWidth});
    const int blockY = javaRound((49 - (9 + 4 + 9 + 4 + 15)) / 2.0);
    const int searchY = consoleStyle ? blockY + 12 : blockY + 9 + 4 + 9 + 4;

    addCenteredLabel(title, width_ / 2, blockY);
    if (!consoleStyle) addCenteredLabel(hint, width_ / 2, blockY + 9 + 4, 0xAAAAAAu);
    auto& search = addEditBox({layout::centeredX(width_, blockW) + (blockW - kListWidth) / 2, searchY,
                               kListWidth, 15},
                              text("gui.packSelection.search"));
    search.setText(filter_);
    search.onChange = [this](const std::string& text) {
        std::string lowered = text;
        std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        filter_ = lowered;
        needsPopulate_ = true;
    };

    // Lists: 200 wide, 30px apart, centred - so on a 427px screen they overhang both edges.
    const int listHeight = height_ - headerHeight() - footerHeight();
    const int gap = consoleStyle ? 9 : 15, listWidth = consoleStyle ? std::min(kListWidth, width_ / 2 - gap - 6) : kListWidth;
    availableList_ = &addWidget<ScrollList>(width_ / 2 - gap - listWidth, headerHeight(), listWidth,
                                            listHeight, kPackRowHeight, /*rowWidth=*/0,
                                            ScrollList::ScrollbarPlacement::InsideRight,
                                            /*shrinkRowsWhenScrollable=*/true, /*selectable=*/true);
    selectedList_ = &addWidget<ScrollList>(width_ / 2 + gap, headerHeight(), listWidth, listHeight,
                                           kPackRowHeight, 0, ScrollList::ScrollbarPlacement::InsideRight,
                                           true, true);

    // Footer: Open Pack Folder, Get More Packs and Done, 8px apart, centred.
    const int footerY = height_ - footerHeight() + javaRound((footerHeight() - kButtonHeight) / 2.0) + (consoleStyle ? 3 : 0);
    const auto footer = layout::centeredRow(width_, footerY, {kFooterButton, kFooterButton, kFooterButton}, 8, kButtonHeight);
    if (!consoleStyle) addButton(text("pack.openFolder"), footer[0], [this] {
        const std::filesystem::path dir = services_.packs.packDirectory();
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);  // the game creates it at startup
        openFolderInFileManager(dir.string());
    });
    if (!consoleStyle) addButton("Get More Packs", footer[1], [this] { getMore(); });
    addButton(text("gui.done"), consoleStyle ? layout::centeredRow(width_, footerY, {kListWidth}, 0, kButtonHeight)[0] : footer[2], [this] { onClose(); });

    setFocus(&search);  // typing goes to the search box straight away
    needsPopulate_ = true;
}

bool PackSelectionScreen::mouseClicked(double x, double y, int button) {
    applyPending();
    if (needsPopulate_) populate();
    return Screen::mouseClicked(x, y, button);
}

void PackSelectionScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    applyPending();
    if (needsPopulate_) populate();
    if (consoleStyle) {
        drawConsoleLogo(graphics, width_, height_, false);
        const Rect f = consoleFrame();
        consolePanel(graphics, f.x, f.y, f.width, f.height);
        const int w = (f.width - 22) / 2;
        for (int i = 0; i < 2; ++i) {
            const std::string title = text(i == 0 ? "pack.available.title" : "pack.selected.title");
            graphics.text(title, static_cast<float>(f.x + 8 + i * (w + 6) + (w - graphics.textWidth(title)) / 2), static_cast<float>(f.y + 8), 0xFF404040u, false);
        }
        pointed = nullptr;
        Screen::render(graphics, mouseX, mouseY, time);
        if (secondScreen.roomy()) consoleTitle(graphics, text("resourcePack.title"), width_);
        prompt_.clear();
        if (pointed != nullptr) {
            const std::string& id = pointed->id;
            if (model_->canSelect(id)) prompt_ += "A Select|";
            if (model_->canUnselect(id)) prompt_ += "A Remove|";
            if (model_->canMoveUp(id)) prompt_ += "2 Move Up|";
            if (model_->canMoveDown(id)) prompt_ += "1 Move Down|";
        }
        prompt_ += "B Done";
        if (pointed == nullptr) return;
        const std::vector<std::string> lines = wrapText(font(), pointed->description, f.width - 16);
        for (std::size_t i = 0; i < std::min<std::size_t>(3, lines.size()); ++i)
            graphics.text(lines[i], static_cast<float>(f.x + 8), static_cast<float>(f.y + f.height - kConsoleWords - 1 + 9 * static_cast<int>(i)), 0xFF404040u, false);
        return;
    }
    Screen::render(graphics, mouseX, mouseY, time);
}

void PackSelectionScreen::onClose() {
    // Commit: the selected pack ids go into the options, then back to the previous screen.
    const std::vector<std::string> before = services_.options.resourcePacks;
    services_.options.resourcePacks = model_->commitIds();
    services_.options.highContrast = model_->isSelected("high_contrast");
    // Only an actual change loads anything; the loading itself runs in the background.
    if (services_.options.resourcePacks != before && services_.packsChanged) services_.packsChanged();
    navigator_.pop();
}

}  // namespace falcon
