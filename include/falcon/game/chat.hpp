#pragma once

#include "falcon/game/game_options.hpp"
#include "falcon/text/styled_text.hpp"

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace falcon {

class GuiGraphics;
class Font;

// The chat: the scrolling log of messages at the bottom-left of the screen, and the sent-message history. It follows the
// game's ChatComponent: messages are word-wrapped to a width that the Chat Width option sets, each stays bright for 200
// ticks and then fades, and when the chat is open (focused) all of them show at full brightness and can be scrolled.
class ChatComponent {
public:
    // Chat dimensions follow the game's own formulas (ChatComponent.getWidth / getHeight), from the chat options.
    [[nodiscard]] static int width(const GameOptions& o) { return static_cast<int>(o.chatWidth * 280.0 + 40.0); }
    [[nodiscard]] static int heightFocused(const GameOptions& o) { return static_cast<int>(o.chatHeightFocused * 160.0 + 20.0); }
    [[nodiscard]] static int heightUnfocused(const GameOptions& o) { return static_cast<int>(o.chatHeightUnfocused * 160.0 + 20.0); }

    static constexpr int kBottomMargin = 40;  // the chat's lowest line sits this far above the bottom
    int bottomMargin = kBottomMargin;         // (the console look's, over the hotbar and the bars: GameSession::renderHud)
    static constexpr int kIndent = 4;
    static constexpr std::size_t kMaxLines = 100;
    static constexpr std::size_t kMaxSentHistory = 100;
    static constexpr std::size_t kMaxMessageLength = 256;

    // Adds a message to the log (word-wrapped).
    void addMessage(StyledText text, const Font& font, const GameOptions& options);
    // What a player said, which waits its turn while the Chat Delay option is on.
    void addPlayerMessage(StyledText text, const Font& font, const GameOptions& options);
    // One game tick: ages the messages for the fade, and shows one that waited long enough.
    void tick(const Font& font, const GameOptions& options);
    [[nodiscard]] std::size_t waiting() const { return queue_.size(); }
    // What a click there does while the chat is open (TextSpan::click), "queue" on the line that says how many wait; empty: nothing.
    [[nodiscard]] std::string clickAt(double x, double y, const Font& font, int guiHeight, const GameOptions& options) const;
    void showNextWaiting(const Font& font, const GameOptions& options);
    std::function<std::string(std::size_t)> queueText;  // "[+3 pending line(s)]"
    std::string draft;  // what was typed and not sent (Save Chat Drafts)

    // Draws the log. `focused` (the chat screen is open) shows every line at full brightness with a scrollbar.
    void render(GuiGraphics& g, int guiWidth, int guiHeight, const GameOptions& options, bool focused);

    // Scrolling while the chat is open.
    void scroll(int lines, const GameOptions& options);
    void resetScroll() { scrollPos_ = 0; }
    [[nodiscard]] int scrollPos() const { return scrollPos_; }
    // ChatComponent.getLineHeight (the Line Spacing option) and getLinesPerPage.
    [[nodiscard]] static int lineHeight(const GameOptions& o) { return static_cast<int>(9.0 * (o.chatLineSpacing + 1.0)); }
    [[nodiscard]] static int linesPerPage(const GameOptions& o, bool focused) {
        return std::max(1, (focused ? heightFocused(o) : heightUnfocused(o)) / lineHeight(o));
    }

    // The sent-message history (Up/Down in the chat screen), newest last.
    void remember(const std::string& sent);
    [[nodiscard]] const std::vector<std::string>& history() const { return sentHistory_; }

    void clear() { lines_.clear(), messages_.clear(), queue_.clear(); scrollPos_ = 0; }

private:
    struct Line {
        StyledText text;  // one wrapped line, its colour runs kept
        int addedClock = 0;
    };
    struct Message {
        StyledText text;
        int addedClock = 0;
    };
    void wrap(const Message& message, const Font& font);
    [[nodiscard]] int wrapWidth(const GameOptions& options) const;
    [[nodiscard]] int indent() const { return acrossScreen_ > 0 ? left_ : kIndent; }
    int acrossScreen_ = 0, left_ = kIndent;  // the console look: its lines are bands from edge to edge of the screen, their words begin where the prompts do
    std::deque<Message> messages_;       // as they came: the lines are made again when the chat's width changes
    int wrappedAt_ = 0;                  // the width the lines are for
    std::deque<StyledText> queue_;       // the ones that wait (Chat Delay)
    int lastShown_ = -100000;            // the tick the last player's message was shown
    std::deque<Line> lines_;             // wrapped lines, oldest at the front, newest at the back
    std::vector<std::string> sentHistory_;
    int clock_ = 0;
    int scrollPos_ = 0;                  // lines scrolled up from the bottom
};

}  // namespace falcon
