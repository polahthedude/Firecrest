#include "falcon/game/pack_browser_screen.hpp"

#include "falcon/platform/control_schemes.hpp"
#include "falcon/platform/second_screen.hpp"
#include "falcon/text/text_layout.hpp"
#include "falcon/util/text_util.hpp"

#include <algorithm>
#include <cstdio>

namespace falcon {
namespace {

using packstore::Kind;
using packstore::Order;

std::string shortCount(std::uint64_t n) {
    char text[32];
    if (n >= 1000000) std::snprintf(text, sizeof text, "%.1fM", static_cast<double>(n) / 1e6);
    else if (n >= 1000) std::snprintf(text, sizeof text, "%.1fK", static_cast<double>(n) / 1e3);
    else std::snprintf(text, sizeof text, "%u", static_cast<unsigned>(n));
    return text;
}

std::string megabytes(std::uint64_t bytes) {
    char text[32];
    std::snprintf(text, sizeof text, "%.1f MB", static_cast<double>(bytes) / 1048576.0);
    return text;
}

// Words over the width of the list, wrapped anew when `text` says something else (it is asked each frame).
class WordsRow : public ScrollList::Entry {
public:
    WordsRow(const Font& font, std::function<std::string()> text, int room, int lines = 0) : Entry(4), font_(font), text_(std::move(text)), room_(room), lines_(lines) { wrap(); }

    void render(GuiGraphics& g, const Rect& r, int, int, const ScrollList::RowState&) override {
        wrap();
        for (std::size_t i = 0; i < wrapped_.size(); ++i)
            g.text(wrapped_[i], static_cast<float>(r.x + 2), static_cast<float>(r.y + 2 + 10 * static_cast<int>(i)), consoleStyle ? 0xFF404040u : 0xFFFFFFFFu, !consoleStyle);
    }

private:
    void wrap() {
        std::string now = text_();
        if (now == said_ && !wrapped_.empty()) return;
        said_ = std::move(now);
        wrapped_ = wrapText(font_, said_, room_);
        height = 4 + 10 * std::max(lines_, static_cast<int>(wrapped_.size()));
    }
    const Font& font_;
    std::function<std::string()> text_;
    int room_, lines_;
    std::string said_;
    std::vector<std::string> wrapped_;
};

class PackRow : public ScrollList::Entry {
public:
    PackRow(const packstore::Listing& pack, std::function<void()> open) : Entry(secondScreen.roomy() ? 40 : 36), pack_(pack), open_(std::move(open)) {
        under_ = (pack.author.empty() ? "" : "by " + pack.author + "  ") + shortCount(pack.downloads) + " downloads";
        for (std::size_t i = 0; i < pack.title.size(); ++i) {  // (its first letter, however many bytes that is)
            if (i > 0 && (static_cast<unsigned char>(pack.title[i]) & 0xC0) != 0x80) break;
            letter_ += pack.title[i];
        }
    }

    void render(GuiGraphics& g, const Rect& r, int, int, const ScrollList::RowState& state) override {
        const int h = r.height - 2, side = h - 4, left = r.x + side + 7, room = r.width - side - 11;
        g.fill(r.x, r.y, r.x + r.width, r.y + h, state.hovered ? 0xFFFFFFFFu : 0xFF000000u);
        g.fill(r.x + 1, r.y + 1, r.x + r.width - 1, r.y + h - 1, state.hovered ? 0xFF4A4A5Au : 0xFF3A3A3Au);
        g.fill(r.x + 2, r.y + 2, r.x + 2 + side, r.y + 2 + side, 0xFF000000u | pack_.color);
        g.text(letter_, static_cast<float>(r.x + 2 + (side - g.textWidth(letter_, true)) / 2), static_cast<float>(r.y + 2 + (side - 8) / 2), 0xFFFFFFFFu, true, false, true);
        const int top = r.y + (h - 28) / 2;
        g.textIn(pack_.title, static_cast<float>(left), static_cast<float>(top), room, state.hovered ? 0xFFFFFF40u : 0xFFFFFFFFu, state.hovered);
        g.textIn(under_, static_cast<float>(left), static_cast<float>(top + 10), room, 0xFFB0B0B0u, state.hovered);
        g.textIn(pack_.about, static_cast<float>(left), static_cast<float>(top + 20), room, 0xFFD8D8D8u, state.hovered);
    }
    ScrollList::ClickOutcome mouseClicked(const Rect&, double, double, int button) override {
        if (button != 0) return {};
        open_();
        return {true, true};
    }
    void navTargets(const Rect& r, bool, std::vector<NavTarget>& out) override { out.push_back({r}); }

private:
    packstore::Listing pack_;
    std::string under_, letter_;
    std::function<void()> open_;
};

constexpr double kTypingPause = 600.0;

}  // namespace

// ---- the list ----

PackBrowserScreen::PackBrowserScreen(ScreenNavigator& navigator, ScreenServices& services, Kind kind, Installed installed)
    : GameOptionsScreen(navigator, services, "Get More Packs"), kind_(kind), installed_(std::move(installed)) {}

PackBrowserScreen::~PackBrowserScreen() {
    if (task_) task_->cancel = true;
}

ListScreenLayout PackBrowserScreen::computeLayout(int titleWidth) const {
    ListScreenLayout l = GameOptionsScreen::computeLayout(titleWidth);
    l.title.y = 8;
    l.list.y += 12, l.list.height -= 12;  // (the search box is between the title and the list)
    return l;
}

void PackBrowserScreen::addOptions() {
    const auto typed = [this] { searchSoon(kTypingPause); };
    if (consoleStyle) {
        addBig(makeField("Search", words_, 64, typed));
    } else {
        EditBox& box = addEditBox({width_ / 2 - 155, 22, 310, 18}, "Search", 64);
        box.setText(words_);
        box.onChange = [this, typed](const std::string& now) { words_ = now, typed(); };
        setFocus(&box);
    }
    rebuild();
}

void PackBrowserScreen::rebuild() {
    // The rows after the search box (which is not made anew: the console look's stands in this list, and the arrows are on it).
    const double scroll = list().scrollAmount();
    list().keepEntries(consoleStyle ? 1 : 0);
    addBig(makeChoice("Sort By", {"Best Match", "Downloads", "Newest"}, static_cast<int>(order_), kBigWidth, [this](int i) { order_ = static_cast<Order>(i), searchSoon(0.0); }));
    const int room = list().entryWidth() - 8;
    for (const packstore::Listing& pack : items_)
        list().addEntry<PackRow>(pack, [this, &pack] { navigator_.push(std::make_unique<PackPageScreen>(navigator_, services_, kind_, pack, installed_)); });
    const bool waits = task_ != nullptr || due_ >= 0.0;
    if (!error_.empty()) list().addEntry<WordsRow>(font(), [error = error_] { return error; }, room);
    else if (waits) list().addEntry<WordsRow>(font(), [] { return std::string("Asking..."); }, room);
    else if (items_.empty()) list().addEntry<WordsRow>(font(), [] { return std::string("Nothing found for this version of the game."); }, room);
    if (!waits && (!error_.empty() || asked_ < total_)) {
        auto button = std::make_unique<Button>(error_.empty() ? "Show More" : "Try Again", 0, 0, kBigWidth, 18);
        button->onPress = [this] { searchSoon(0.0), more_ = !items_.empty(); };
        addBig(std::move(button));
    }
    list().setScrollAmount(scroll);
}

void PackBrowserScreen::ask() {
    due_ = -1.0;
    if (task_) task_->cancel = true, task_.reset();  // (its answer is not looked at any more)
    error_.clear();
    if (!more_) items_.clear(), asked_ = total_ = 0, list().setScrollAmount(0.0);
    task_ = packstore::start<packstore::Page>([kind = kind_, words = words_, order = order_, from = asked_](const auto&) { return packstore::search(kind, words, order, from); });
}

void PackBrowserScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    now_ = time.millis;
    if (!padTyping) {  // (the keyboard is over it: it types into this screen's box)
        bool changed = false;
        if (due_ >= 0.0 && now_ >= due_) ask(), changed = true;
        if (task_ && task_->ready) {
            packstore::Page page = std::move(task_->value);
            task_.reset();
            error_ = std::move(page.error);
            if (error_.empty()) {
                asked_ += packstore::kPageSize, total_ = page.total;
                items_.insert(items_.end(), std::make_move_iterator(page.items.begin()), std::make_move_iterator(page.items.end()));
            }
            changed = true;
        }
        if (changed) rebuild();
    }
    GameOptionsScreen::render(graphics, mouseX, mouseY, time);
}

// ---- one pack ----

PackPageScreen::PackPageScreen(ScreenNavigator& navigator, ScreenServices& services, Kind kind, packstore::Listing pack, PackBrowserScreen::Installed installed)
    : GameOptionsScreen(navigator, services, pack.title), kind_(kind), pack_(std::move(pack)), installed_(std::move(installed)) {
    looking_ = packstore::start<packstore::File>([kind, id = pack_.id](const auto&) { return packstore::newestFile(kind, id); });
}

PackPageScreen::~PackPageScreen() {
    if (fetching_) fetching_->cancel = true;  // (what came so far is taken away again)
}

void PackPageScreen::addOptions() {
    const int room = list().entryWidth() - 8;
    if (consoleStyle && !secondScreen.roomy()) addHeader(pack_.title);  // (there the name is on the tab)
    list().addEntry<WordsRow>(font(), [said = (pack_.author.empty() ? "" : "by " + pack_.author + "\n") + shortCount(pack_.downloads) + " downloads on Modrinth"] { return said; }, room);
    if (!pack_.about.empty()) list().addEntry<WordsRow>(font(), [this] { return pack_.about; }, room);
    auto button = std::make_unique<Button>("Download", 0, 0, kBigWidth, 18);
    button->onPress = [this] { pressed(); };
    button_ = button.get();
    addBig(std::move(button));
    list().addEntry<WordsRow>(font(), [this] { return status(); }, room, 3);
}

std::string PackPageScreen::status() const {
    if (!error_.empty()) return error_;
    if (here_) return kind_ == Kind::Resource ? "Downloaded. It is chosen in Resource Packs and is loaded when you leave that page." : "Downloaded. It is switched on for the world you are making.";
    if (looking_) return "Looking for its newest file...";
    if (fetching_) return "Downloading: " + megabytes(fetching_->done) + (file_.size > 0 ? " of " + megabytes(file_.size) : "");
    return "Version " + file_.version + ", " + megabytes(file_.size);
}

void PackPageScreen::pressed() {
    if (fetching_) {
        fetching_->cancel = true;
        return;
    }
    error_.clear();
    if (file_.url.empty()) {  // (Try Again)
        looking_ = packstore::start<packstore::File>([kind = kind_, id = pack_.id](const auto&) { return packstore::newestFile(kind, id); });
        return;
    }
    const std::filesystem::path folder = kind_ == Kind::Resource ? services_.packs.packDirectory() : services_.gameDir / "datapacks";
    fetching_ = packstore::start<packstore::Installed>([file = file_, folder](auto& task) { return packstore::install(file, folder, task.done, task.cancel); });
}

void PackPageScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    if (looking_ && looking_->ready) {
        file_ = std::move(looking_->value);
        looking_.reset();
        error_ = file_.error;
        if (!error_.empty()) file_ = {};
    }
    if (fetching_ && fetching_->ready) {
        const packstore::Installed got = std::move(fetching_->value);
        const bool cancelled = fetching_->cancel;
        fetching_.reset();
        here_ = got.error.empty();
        if (!here_ && !cancelled) error_ = got.error;
        if (here_ && installed_) installed_(got.file);
    }
    if (button_ != nullptr) {
        button_->active = !looking_ && !here_;
        button_->setMessage(here_ ? "Downloaded" : fetching_ ? "Cancel" : !error_.empty() ? "Try Again" : "Download");
    }
    GameOptionsScreen::render(graphics, mouseX, mouseY, time);
}

}  // namespace falcon
