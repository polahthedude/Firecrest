#include "falcon/game/chat.hpp"

#include "falcon/text/font.hpp"
#include "falcon/ui/gui_graphics.hpp"
#include "falcon/ui/widgets.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {
namespace {

// ChatComponent's fade: a message is at full brightness for its first ticks and then fades out, gone by 200 ticks.
double timeFactor(int ticksLived) {
    double d = static_cast<double>(ticksLived) / 200.0;
    d = 1.0 - d;
    d *= 10.0;
    d = std::clamp(d, 0.0, 1.0);
    return d * d;
}

// The Chat Scale option, and the console look's smaller text on top of it.
double scaleOf(const GameOptions& options) { return options.chatScale * static_cast<double>(smallText); }

}  // namespace

int ChatComponent::wrapWidth(const GameOptions& options) const {
    const double room = acrossScreen_ > 0 ? (acrossScreen_ - 2 * left_) * options.chatWidth : width(options);
    // (small text is a little wider than its scale says: its gaps are whole pixels)
    return static_cast<int>(room / std::max(0.05, scaleOf(options) * (smallText != 1.0f ? 1.15 : 1.0)));
}

void ChatComponent::wrap(const Message& message, const Font& font) {
    const std::vector<StyledText> wrapped = wrapStyledText(font, message.text, wrappedAt_, kMaxLines);
    for (const StyledText& line : wrapped) lines_.push_back({line, message.addedClock});
    while (lines_.size() > kMaxLines) lines_.pop_front();
    // Keep the view where it was if the player has scrolled up.
    if (scrollPos_ > 0) scrollPos_ = std::min(scrollPos_ + static_cast<int>(wrapped.size()), static_cast<int>(lines_.size()) - 1);
}

void ChatComponent::addMessage(StyledText text, const Font& font, const GameOptions& options) {
    if (wrappedAt_ == 0) wrappedAt_ = wrapWidth(options);
    messages_.push_back({std::move(text), clock_});
    if (messages_.size() > kMaxLines) messages_.pop_front();
    wrap(messages_.back(), font);
}

// ChatListener.handleMessage / tick: with a delay every player's message waits, and one is shown each time it has passed.
void ChatComponent::addPlayerMessage(StyledText text, const Font& font, const GameOptions& options) {
    if (options.chatDelay > 0.0) queue_.push_back(std::move(text));
    else addMessage(std::move(text), font, options);
}

void ChatComponent::showNextWaiting(const Font& font, const GameOptions& options) {
    if (queue_.empty()) return;
    StyledText next = std::move(queue_.front());
    queue_.pop_front();
    lastShown_ = clock_;
    addMessage(std::move(next), font, options);
}

void ChatComponent::tick(const Font& font, const GameOptions& options) {
    ++clock_;
    if (options.chatDelay <= 0.0) {
        while (!queue_.empty()) showNextWaiting(font, options);
    } else if (clock_ - lastShown_ >= options.chatDelay * 20.0) {
        showNextWaiting(font, options);
    }
}

std::string ChatComponent::clickAt(double x, double y, const Font& font, int guiHeight, const GameOptions& options) const {
    const double scale = scaleOf(options);
    if (scale <= 0.0 || options.chatVisibility == ChatVisibility::Hidden) return {};
    const int bottom = static_cast<int>(std::floor((guiHeight - bottomMargin) / scale));  // ponytail: the console look's small text has no pointer clicks worth the odd pixel
    x /= scale, y /= scale;
    if (!queue_.empty() && y >= bottom && y < bottom + 9 && x >= 0 && x < (acrossScreen_ > 0 ? acrossScreen_ : width(options)) / scale) return "queue";
    if (y >= bottom) return {};
    const int row = static_cast<int>((bottom - y) / lineHeight(options));
    if (row >= linesPerPage(options, true) || row + scrollPos_ >= static_cast<int>(lines_.size())) return {};
    double at = acrossScreen_ > 0 ? left_ / scale : kIndent;
    for (const TextSpan& span : lines_[lines_.size() - 1 - static_cast<std::size_t>(row + scrollPos_)].text) {
        const double end = at + font.width(span.text, span.bold);
        if (x >= at && x < end) return span.click;
        at = end;
    }
    return {};
}

void ChatComponent::scroll(int lines, const GameOptions& options) {
    const int page = linesPerPage(options, true);
    const int maxScroll = std::max(0, static_cast<int>(lines_.size()) - page);
    scrollPos_ = std::clamp(scrollPos_ + lines, 0, maxScroll);
}

void ChatComponent::remember(const std::string& sent) {
    if (sent.empty()) return;
    if (!sentHistory_.empty() && sentHistory_.back() == sent) return;
    sentHistory_.push_back(sent);
    if (sentHistory_.size() > kMaxSentHistory) sentHistory_.erase(sentHistory_.begin());
}

void ChatComponent::render(GuiGraphics& g, int guiWidth, int guiHeight, const GameOptions& options, bool focused) {
    acrossScreen_ = consoleStyle ? guiWidth : 0;
    left_ = std::max(kIndent, consolePromptLeft(g, guiWidth));
    if (const int now = wrapWidth(options); now != wrappedAt_) {  // (ChatComponent.rescaleChat)
        wrappedAt_ = now;
        lines_.clear();
        scrollPos_ = 0;
        for (const Message& m : messages_) wrap(m, g.font());
    }
    const double scale = scaleOf(options);
    if ((lines_.empty() && queue_.empty()) || options.chatVisibility == ChatVisibility::Hidden || scale <= 0.0) return;
    const int page = linesPerPage(options, focused);
    const int w = static_cast<int>(std::ceil(width(options) / scale));
    const bool small = smallText != 1.0f;
    const int high = small ? (lineHeight(options) + 1) / 2 * 2 : lineHeight(options);  // (small: even, so a line starts on a screen pixel at one and a half)
    const int textUp = static_cast<int>(std::lround(8.0 * (options.chatLineSpacing + 1.0) - 4.0 * options.chatLineSpacing)) + (small ? 1 : 0);
    const int shown = std::min(page, static_cast<int>(lines_.size()) - scrollPos_);
    const double textOpacity = options.chatOpacity * 0.9 + 0.1;
    const double bgOpacity = options.textBackgroundOpacity;
    int anchorBottom = static_cast<int>(std::floor((guiHeight - bottomMargin) / scale));
    if (small) anchorBottom -= anchorBottom % 2;
    const int from = acrossScreen_ > 0 ? -static_cast<int>(std::ceil(g.insetX() / scale)) : 0;
    const int to = acrossScreen_ > 0 ? static_cast<int>(std::ceil((guiWidth + g.insetX()) / scale)) : w + 2 * kIndent;
    const float textX = static_cast<float>(acrossScreen_ > 0 ? std::round(left_ / scale) : kIndent);
    g.pushPose();
    g.pose().scale(static_cast<float>(scale));

    for (int i = 0; i < shown; ++i) {
        const std::size_t index = lines_.size() - 1 - static_cast<std::size_t>(scrollPos_ + i);
        const Line& line = lines_[index];
        const double fade = focused ? 1.0 : timeFactor(clock_ - line.addedClock);
        if (fade <= 0.01) continue;
        const int bottom = anchorBottom - high * i;
        const auto alpha = [](double a) { return static_cast<std::uint32_t>(std::clamp(a, 0.0, 1.0) * 255.0) << 24; };
        g.fill(from, bottom - high, to, bottom, alpha(fade * bgOpacity));
        // The line's colour runs, left to right, each with the message's current fade.
        float x = textX;
        for (const TextSpan& span : line.text) {
            const std::uint32_t rgb = span.hasColor ? span.rgb : 0xFFFFFFu;
            g.text(span.text, x, static_cast<float>(bottom - textUp), alpha(fade * textOpacity) | rgb, true, span.underlined, span.bold);
            x += g.textAdvance(span.text, span.bold);
        }
    }

    if (!queue_.empty() && queueText) {  // how many wait, under the last line
        const auto part = [](double a) { return static_cast<std::uint32_t>(std::clamp(a, 0.0, 1.0) * 255.0) << 24; };
        g.fill(from, anchorBottom, to, anchorBottom + 9, part(bgOpacity));
        g.text(queueText(queue_.size()), textX, static_cast<float>(anchorBottom + 1), part(textOpacity * 0.5) | 0xFFFFFFu);
    }

    // The scrollbar, when the chat is open and there is more above the page.
    if (focused && static_cast<int>(lines_.size()) > page) {
        const int totalPx = static_cast<int>(lines_.size()) * high;
        const int pagePx = page * high;
        const int top = anchorBottom - pagePx;
        const int barHeight = std::max(4, pagePx * pagePx / totalPx);
        const int range = pagePx - barHeight;
        const int maxScroll = std::max(1, static_cast<int>(lines_.size()) - page);
        const int barTop = top + range - range * scrollPos_ / maxScroll;
        const int barX = acrossScreen_ > 0 ? static_cast<int>((guiWidth - left_ / 2) / scale) : w + kIndent;
        g.fill(barX, barTop, barX + 2, barTop + barHeight, 0x80CCCCCCu);
    }
    g.popPose();
}

}  // namespace falcon
