#include "falcon/ui/text_edit.hpp"
#include "falcon/game/chat_screen.hpp"

#include "falcon/game/game_session.hpp"
#include "falcon/platform/clipboard.hpp"
#include "falcon/platform/dialog.hpp"
#include "falcon/ui/confirm_screen.hpp"
#include "falcon/ui/keyboard_screen.hpp"
#include "falcon/text/styled_text.hpp"
#include "falcon/util/text_util.hpp"

#include <algorithm>

namespace falcon {
namespace {
constexpr int kEnter = 257, kKpEnter = 335, kEscape = 256, kTab = 258;
constexpr int kArrowDown = 264, kArrowUp = 265, kPageUp = 266, kPageDown = 267;
constexpr int kSuggestionLines = 10;      // the most the list shows at once (autoSuggestions' line limit)
constexpr int kRowHeight = 12;
constexpr std::uint32_t kListBackground = 0xD0000000u, kSelectedColor = 0xFFFFFF00u, kListColor = 0xFFAAAAAAu, kGhostColor = 0xFF808080u;
constexpr const char* kSection = "\xC2\xA7";
}  // namespace

ChatScreen::ChatScreen(ScreenNavigator& navigator, ScreenServices& services, std::string initial, bool inBed)
    : Screen(navigator), services_(services), inBed_(inBed) {
    for (const char32_t cp : decodeUtf8(initial)) input_.push_back(cp);
    cursor_ = highlight_ = input_.size();
    draft_ = initial;
    if (services_.session != nullptr) services_.session->chatOpen = !(inBed_ && consoleStyle);
    refreshCommand();
}

ChatScreen::~ChatScreen() {
    if (services_.session != nullptr) services_.session->chatOpen = false;
}

void ChatScreen::init() {
    if (!inBed_) return;
    addButton(services_.language.get("multiplayer.stopSleeping"), {width_ / 2 - 100, height_ - 40, 200, 20}, [this] {
        if (services_.session != nullptr) services_.session->leaveBed();
    });
}

void ChatScreen::onClose() {
    if (inBed_ && services_.session != nullptr && services_.session->sleeping()) {  // (InBedChatScreen.onClose: getting up; it goes once they are)
        services_.session->leaveBed();
        return;
    }
    if (services_.session != nullptr) {
        services_.session->chat().resetScroll();
        services_.session->chat().draft = services_.options.saveChatDrafts ? encodeUtf8(input_) : std::string();
    }
    navigator_.pop();
}

void ChatScreen::setInput(const std::string& text) {
    input_.clear();
    for (const char32_t cp : decodeUtf8(text)) input_.push_back(cp);
    cursor_ = highlight_ = input_.size();
    historyPos_ = -1;
    refreshCommand();
}

bool ChatScreen::mouseClicked(double x, double y, int button) {
    if (Screen::mouseClicked(x, y, button)) return true;
    if (button != 0 || services_.session == nullptr) return false;
    follow(services_.session->chat().clickAt(x, y, font(), height_, services_.options));
    return true;
}

// Screen.defaultHandleGameClickEvent.
void ChatScreen::follow(const std::string& click) {
    if (click == "queue") return services_.session->chat().showNextWaiting(font(), services_.options);
    const std::size_t colon = click.find(':');
    if (colon == std::string::npos) return;
    const std::string action = click.substr(0, colon), value = click.substr(colon + 1);
    if (action == "suggest_command") return setInput(value);
    if (action == "copy_to_clipboard") return setClipboardText(value);
    if (action == "run_command") {
        services_.session->chatInput(value.starts_with("/") ? value : "/" + value);
        return onClose();
    }
    if (!services_.options.chatLinks) return;
    if (!services_.options.chatLinksPrompt) return void(openFolderInFileManager(value));  // (the system opens a web address the same way)
    navigator_.push(std::make_unique<ConfirmScreen>(navigator_, services_.language.get("chat.link.confirm"), value + "\n\n" + services_.language.get("chat.link.warning"),
                                                    services_.language.get("chat.link.open"), services_.language.get("gui.cancel"), [value](bool yes) {
        if (yes) openFolderInFileManager(value);
    }));
}

bool ChatScreen::focusFirst() {
    if (!consoleStyle || keyboardShown_ || inBed_) return Screen::focusFirst();  // (LCE's sleeper has a button to get up, and no chat)
    keyboardShown_ = true;
    navigator_.push(std::make_unique<KeyboardScreen>(navigator_, KeyboardTarget{
        .type = [this](unsigned int c) { charTyped(c); },
        .key = [this](int k, int m) { return k != 257 && keyPressed(k, m); },  // (not Enter: sending would close the keyboard's screen, not the chat)
        .text = [this] { return encodeUtf8(input_); }, .done = [this] { send(); }, .back = [this] { onClose(); }, .caret = [this] { return cursor_; },
        .title = [this] { return std::string(!input_.empty() && input_[0] == U'/' ? "Command" : "Chat"); },
        .words = [this] { return suggestions_.list; }, .pick = [this](std::size_t i) { pickSuggestion(i); }, .note = [this] { return commandNote(); },
        .behind = [this](GuiGraphics& g, int width, int height) { if (services_.session != nullptr) services_.session->renderHud(g, width, height, /*chatFocused=*/true); }}));
    return true;
}

void ChatScreen::send() {
    std::string text = encodeUtf8(input_);
    // Trim trailing spaces, as the game does.
    while (!text.empty() && text.back() == ' ') text.pop_back();
    if (services_.session != nullptr && !text.empty()) services_.session->chatInput(text);
    if (inBed_) {  // (InBedChatScreen: what was sent goes, the screen stays)
        input_.clear();
        cursor_ = highlight_ = 0;
        refreshCommand();
        return;
    }
    input_.clear();  // (nothing is left for a draft)
    const std::function<void()> then = afterSend;
    onClose();
    navigator_.popBeneath();
    if (then) then();
}

void ChatScreen::setFromHistory(int delta) {
    if (services_.session == nullptr) return;
    const std::vector<std::string>& history = services_.session->chat().history();
    if (history.empty()) return;
    if (delta < 0) {  // older
        if (historyPos_ == -1) {
            draft_ = encodeUtf8(input_);
            historyPos_ = 0;
        } else {
            historyPos_ = std::min(historyPos_ + 1, static_cast<int>(history.size()) - 1);
        }
    } else {  // newer
        if (historyPos_ <= 0) {
            historyPos_ = -1;
            input_.clear();
            for (const char32_t cp : decodeUtf8(draft_)) input_.push_back(cp);
            cursor_ = highlight_ = input_.size();
            refreshCommand();
            return;
        }
        --historyPos_;
    }
    const std::string& entry = history[history.size() - 1 - static_cast<std::size_t>(historyPos_)];
    input_.clear();
    for (const char32_t cp : decodeUtf8(entry)) input_.push_back(cp);
    cursor_ = highlight_ = input_.size();
    refreshCommand();
}

// CommandSuggestions.updateCommandInfo: for a text that starts with "/", the suggestions at the caret, and when there are none the usage of what could come
// next (or the mistake, when what is typed cannot be a command).
void ChatScreen::refreshCommand() {
    suggestions_ = CommandSuggestions();
    usage_.clear();
    commandError_.clear();
    selected_ = 0;
    firstShown_ = 0;
    hidden_ = !services_.options.autoSuggestions && !consoleStyle;  // (the on-screen keyboard's list stays)
    if (services_.session == nullptr || input_.empty() || input_[0] != U'/') return;
    const CommandTree* tree = services_.session->commandTree();
    if (tree == nullptr) return;
    const CommandContext context = services_.session->commandContext();
    const std::string before = encodeUtf8(input_.substr(1, cursor_ > 0 ? cursor_ - 1 : 0));
    suggestions_ = suggestCommands(*tree, context, before);
    if (consoleStyle && suggestions_.start < before.size()) {  // (the on-screen keyboard shows few at once: the names that start with what is typed come first)
        const std::string typed = before.substr(suggestions_.start);
        std::stable_partition(suggestions_.list.begin(), suggestions_.list.end(), [&](const std::string& s) { return s.starts_with(typed) || s.starts_with("minecraft:" + typed); });
    }
    if (consoleStyle) {  // (and oneself, whom most commands are for)
        if (const auto self = std::find(suggestions_.list.begin(), suggestions_.list.end(), "@s"); self != suggestions_.list.end()) std::rotate(suggestions_.list.begin(), self, self + 1);
    }
    if (!suggestions_.list.empty()) return;
    const CommandParse parse = parseCommand(*tree, context, before);
    if (!parse.complete && parse.end < before.find_last_not_of(' ') + 1 && !parse.error.empty()) {  // (a space after a whole command is no mistake)
        commandError_ = parse.error.rfind("command.", 0) == 0 ? services_.language.get(parse.error) : parse.error;
        return;
    }
    usage_ = commandUsage(*tree, context, before);
    if (usage_.size() > static_cast<std::size_t>(kSuggestionLines)) usage_.resize(kSuggestionLines);
}

void ChatScreen::cycleSuggestion(int delta) {
    const int count = static_cast<int>(suggestions_.list.size());
    if (count == 0) return;
    selected_ = ((selected_ + delta) % count + count) % count;
    if (selected_ < firstShown_) firstShown_ = selected_;
    if (selected_ >= firstShown_ + kSuggestionLines) firstShown_ = selected_ - kSuggestionLines + 1;
    if (delta > 0 && selected_ == 0) firstShown_ = 0;
    if (delta < 0 && selected_ == count - 1) firstShown_ = std::max(0, count - kSuggestionLines);
}

// SuggestionsList.useSuggestion: the word being typed becomes the chosen suggestion.
void ChatScreen::applySuggestion() {
    if (suggestions_.list.empty() || hidden_) return;
    const std::string& chosen = suggestions_.list[static_cast<std::size_t>(selected_)];
    const std::size_t from = std::min(1 + suggestions_.start, input_.size());
    input_.erase(from, cursor_ > from ? cursor_ - from : 0);
    const std::vector<char32_t> decoded = decodeUtf8(chosen);
    const std::u32string text(decoded.begin(), decoded.end());
    input_.insert(from, text);
    cursor_ = highlight_ = from + text.size();
    historyPos_ = -1;
    refreshCommand();
}

void ChatScreen::pickSuggestion(std::size_t index) {
    if (index >= suggestions_.list.size()) return;
    selected_ = static_cast<int>(index);
    hidden_ = false;
    applySuggestion();
    const CommandTree* tree = services_.session != nullptr ? services_.session->commandTree() : nullptr;
    if (tree == nullptr || cursor_ != input_.size() || std::u32string(U"[{=,:.").find(input_.back()) != std::u32string::npos) return;
    const CommandContext context = services_.session->commandContext();
    const std::string next = encodeUtf8(input_.substr(1)) + " ";
    if (!commandUsage(*tree, context, next).empty() || !suggestCommands(*tree, context, next).list.empty()) charTyped(' ');
}

// What the command wants from the word being typed on, or what is wrong with it.
std::string ChatScreen::commandNote() const {
    const CommandTree* tree = services_.session != nullptr ? services_.session->commandTree() : nullptr;
    if (tree == nullptr || input_.empty() || input_[0] != U'/') return {};
    if (!commandError_.empty()) return commandError_;
    if (suggestions_.list.empty()) return usage_.empty() ? std::string() : usage_.front();
    if (suggestions_.start == 0) return {};  // (the command's name itself)
    const std::vector<std::string> usage = commandUsage(*tree, services_.session->commandContext(), encodeUtf8(input_.substr(1, suggestions_.start)));
    std::string out;
    for (const std::string& u : usage) out += (out.empty() ? "" : " | ") + u;
    return out;
}

bool ChatScreen::keyPressed(int key, int mods) {
    if (services_.session == nullptr) return true;
    if (consoleStyle && inBed_) return Screen::keyPressed(key, mods);
    {  // the keys that edit the line (Ctrl+A / C / X / V, Backspace, Delete, the arrows, Home, End) are the game's EditBox
        TextSelection selection{cursor_, highlight_};
        bool textChanged = false;
        if (editKey(input_, selection, ChatComponent::kMaxMessageLength, key, mods, textChanged)) {
            cursor_ = selection.cursor;
            highlight_ = selection.highlight;
            if (textChanged) historyPos_ = -1;
            refreshCommand();
            return true;
        }
    }
    const bool listShown = !suggestions_.list.empty() && !hidden_;
    switch (key) {
        case kEnter:
        case kKpEnter:
            send();
            return true;
        case kTab:
            if (listShown) {
                const bool shift = (mods & 1) != 0;
                if (shift) cycleSuggestion(-1);
                applySuggestion();
                hidden_ = false;
            } else {
                hidden_ = false;  // (Command Suggestions off: Tab shows them)
            }
            return true;
        case kEscape:
            if (listShown) {  // the first Escape only puts the list away
                hidden_ = true;
                return true;
            }
            return true;
        case kArrowUp:
            if (listShown) cycleSuggestion(-1);
            else setFromHistory(-1);
            return true;
        case kArrowDown:
            if (listShown) cycleSuggestion(1);
            else setFromHistory(1);
            return true;
        case kPageUp:
            services_.session->chat().scroll(ChatComponent::linesPerPage(services_.options, true) - 1, services_.options);
            return true;
        case kPageDown:
            services_.session->chat().scroll(-(ChatComponent::linesPerPage(services_.options, true) - 1), services_.options);
            return true;
        default:
            return true;  // swallow everything else so the world does not receive it
    }
}

void ChatScreen::charTyped(unsigned int codePoint) {
    if (!isAllowedTextChar(static_cast<char32_t>(codePoint)) || (input_.size() >= ChatComponent::kMaxMessageLength && cursor_ == highlight_)) return;
    TextSelection selection{cursor_, highlight_};
    insertText(input_, selection, ChatComponent::kMaxMessageLength, std::u32string(1, static_cast<char32_t>(codePoint)));
    cursor_ = selection.cursor;
    highlight_ = selection.highlight;
    historyPos_ = -1;
    refreshCommand();
}

bool ChatScreen::mouseScrolled(double /*x*/, double /*y*/, double dy) {
    if (!suggestions_.list.empty() && !hidden_) {  // over the list the wheel moves the choice
        cycleSuggestion(dy > 0 ? -1 : 1);
        return true;
    }
    if (services_.session != nullptr) services_.session->chat().scroll(static_cast<int>(dy > 0 ? 1 : -1) * (dy == 0 ? 0 : std::max(1, static_cast<int>(std::abs(dy)))), services_.options);
    return true;
}

// CommandSuggestions.formatChat: the arguments of a command take turns in aqua, yellow, green, light purple and gold; what could not be understood is red.
std::string ChatScreen::coloredInput() const {
    const std::string all = encodeUtf8(input_);
    if (services_.session == nullptr || input_.empty() || input_[0] != U'/') return all;
    const CommandTree* tree = services_.session->commandTree();
    if (tree == nullptr) return all;
    const std::string text = all.substr(1);
    const CommandParse parse = parseCommand(*tree, services_.session->commandContext(), text);
    static const char kColors[] = {'b', 'e', 'a', 'd', '6'};
    std::string out = "/";
    std::size_t at = 0;
    int argument = 0;
    for (const CommandPart& part : parse.parts) {
        if (part.start > at) out += text.substr(at, part.start - at);
        const std::string word = text.substr(part.start, part.end - part.start);
        if (part.node->isArgument()) out += std::string(kSection) + kColors[argument++ % 5] + word + kSection + "r";
        else out += word;
        at = part.end;
    }
    if (at < text.size()) {
        const std::size_t keep = parse.complete ? text.size() : std::min(std::max(parse.end, at), text.size());
        if (keep > at) out += text.substr(at, keep - at);
        if (keep < text.size()) out += std::string(kSection) + "c" + text.substr(keep);
    }
    return out;
}

void ChatScreen::render(GuiGraphics& g, int mouseX, int mouseY, const FrameTime& time) {
    if (inBed_ && (services_.session == nullptr || !services_.session->sleeping())) {  // (InBedChatScreen.onPlayerWokeUp: gone, or the plain chat with what was typed)
        inBed_ = false;
        if (input_.empty()) {
            onClose();
            return;
        }
        relayout();
    }
    if (services_.session != nullptr) services_.session->renderHud(g, width_, height_, /*chatFocused=*/!(consoleStyle && inBed_));
    if (inBed_) Screen::render(g, mouseX, mouseY, time);
    if (consoleStyle && inBed_) return;

    // The input box across the bottom, with the typed text and a blinking caret.
    const int boxTop = height_ - 14;
    g.fill(2, boxTop, width_ - 2, height_ - 2, 0x80000000u);
    const std::string before = encodeUtf8(input_.substr(0, cursor_));
    const float textY = static_cast<float>(height_ - 12);
    {  // (the colour runs of a command: arguments in turn, what is not understood in red)
        float x = 4.0f;
        for (const TextSpan& span : parseLegacyFormatting(coloredInput())) {
            g.text(span.text, x, textY, 0xFF000000u | (span.hasColor ? span.rgb : 0xE0E0E0u), true, span.underlined, span.bold);
            x += static_cast<float>(g.textWidth(span.text, span.bold));
        }
    }
    if (cursor_ != highlight_) {  // what is selected: a light bar with the text in blue on it
        const std::size_t from = std::min(cursor_, highlight_), to = std::max(cursor_, highlight_);
        const int left = 4 + g.textWidth(encodeUtf8(input_.substr(0, from))), right = 4 + g.textWidth(encodeUtf8(input_.substr(0, to)));
        g.fill(left, static_cast<int>(textY) - 1, right, static_cast<int>(textY) + Font::kLineHeight, 0xFFFFFFFFu);
        g.text(encodeUtf8(input_.substr(from, to - from)), static_cast<float>(left), textY, 0xFF1F1FFFu, false);
    }
    const int caretX = 4 + g.textWidth(before);
    // The first suggestion's rest, as grey text after the caret (only when what is typed so far is a start of it).
    const bool listShown = !suggestions_.list.empty() && !hidden_;
    if (listShown && cursor_ == input_.size()) {
        const std::string typed = encodeUtf8(input_.substr(std::min(1 + suggestions_.start, input_.size())));
        const std::string& chosen = suggestions_.list[static_cast<std::size_t>(selected_)];
        if (chosen.size() > typed.size() && chosen.compare(0, typed.size(), typed) == 0) g.text(chosen.substr(typed.size()), static_cast<float>(caretX), textY, kGhostColor);
    }
    const bool caretOn = (static_cast<long long>(time.millis / 400.0) % 2) == 0;
    if (caretOn) {
        if (cursor_ < input_.size()) {
            g.fill(caretX, static_cast<int>(textY) - 1, caretX + 1, static_cast<int>(textY) + Font::kLineHeight, 0xFFE0E0E0u);
        } else {
            g.text("_", static_cast<float>(caretX), textY, 0xFFE0E0E0u);
        }
    }

    // Above the box: the list of suggestions, or what could come next, or the mistake.
    const int listX = std::max(0, 4 + g.textWidth(encodeUtf8(input_.substr(0, std::min(1 + suggestions_.start, input_.size())))));
    if (listShown) {
        const int count = std::min(static_cast<int>(suggestions_.list.size()), kSuggestionLines);
        int widest = 0;
        for (const std::string& s : suggestions_.list) widest = std::max(widest, g.textWidth(s));
        const int x = std::clamp(listX, 0, std::max(0, width_ - widest - 1));
        const int bottom = height_ - 15, top = bottom - count * kRowHeight;
        g.fill(x - 1, top, x + widest + 1, bottom, kListBackground);
        for (int i = 0; i < count; ++i) {
            const int index = firstShown_ + i;
            if (index >= static_cast<int>(suggestions_.list.size())) break;
            g.text(suggestions_.list[static_cast<std::size_t>(index)], static_cast<float>(x), static_cast<float>(top + i * kRowHeight + 2), index == selected_ ? kSelectedColor : kListColor);
        }
    } else if (!commandError_.empty() || !usage_.empty()) {
        std::vector<std::pair<std::string, std::uint32_t>> lines;
        if (!commandError_.empty()) lines.push_back({commandError_, 0xFFFF5555u});
        for (const std::string& u : usage_) lines.push_back({u, kListColor});
        int widest = 0;
        for (const auto& line : lines) widest = std::max(widest, g.textWidth(line.first));
        const int x = std::clamp(listX, 0, std::max(0, width_ - widest - 1));
        const int bottom = height_ - 15, top = bottom - static_cast<int>(lines.size()) * kRowHeight;
        g.fill(x - 1, top, x + widest + 1, bottom, kListBackground);
        for (std::size_t i = 0; i < lines.size(); ++i) g.text(lines[i].first, static_cast<float>(x), static_cast<float>(top + static_cast<int>(i) * kRowHeight + 2), lines[i].second);
    }
}

}  // namespace falcon
