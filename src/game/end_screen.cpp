#include "falcon/game/end_screen.hpp"

#include "falcon/assets/resource_manager.hpp"
#include "falcon/text/font.hpp"
#include "falcon/ui/context.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <new>
#include <sstream>

namespace falcon {

namespace {

constexpr int kColumn = 256;      // the width the poem is wrapped to and the credits are set in
constexpr int kLineHeight = 12;
constexpr std::uint32_t kYellow = 0xFFFF55u, kGray = 0xAAAAAAu, kWhiteText = 0xFFFFFFu;
// The mark the poem's scrambled words are written as: white, obfuscated, green, aqua.
constexpr const char* kScrambled = "\xC2\xA7"
                                   "f\xC2\xA7"
                                   "k\xC2\xA7"
                                   "a\xC2\xA7"
                                   "b";

void blank(std::vector<CreditsLine>& out, int count = 1) {
    for (int i = 0; i < count; ++i) out.push_back({});
}

void plain(std::vector<CreditsLine>& out, std::string text, std::uint32_t color, bool centred) {
    TextSpan span;
    span.text = std::move(text);
    span.rgb = color;
    span.hasColor = true;
    out.push_back({{std::move(span)}, centred, {}});
}

// The poem and the post-credits: paragraphs of formatted text, wrapped, a blank line after each.
void addText(std::vector<CreditsLine>& out, const TextMeasure& measure, const std::string& file, const std::string& player) {
    std::istringstream in(file);
    std::uint32_t random = 12345;
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        for (std::size_t at = 0; (at = line.find("PLAYERNAME", at)) != std::string::npos; at += player.size()) line.replace(at, 10, player);  // (past the name: it may be that very word)
        for (std::size_t at; (at = line.find(kScrambled)) != std::string::npos;) {
            random = random * 1103515245u + 12345u;
            line.replace(at, std::string(kScrambled).size(), std::string(3 + (random >> 16) % 4, '\x01'));
        }
        for (StyledText& wrapped : wrapStyledText(measure, parseLegacyFormatting(line), kColumn, 64)) {
            CreditsLine made{std::move(wrapped), false, {}};
            for (int s = 0; s < static_cast<int>(made.text.size()); ++s) {
                std::string& text = made.text[static_cast<std::size_t>(s)].text;
                for (int c = 0; c < static_cast<int>(text.size()); ++c) {
                    if (text[static_cast<std::size_t>(c)] != '\x01') continue;
                    text[static_cast<std::size_t>(c)] = 'X';
                    made.scrambled.push_back({s, c});
                }
            }
            out.push_back(std::move(made));
        }
        blank(out);
    }
}

// credits.json: sections of disciplines of titles of names.
void addCredits(std::vector<CreditsLine>& out, const std::string& file) {
    const nlohmann::json root = nlohmann::json::parse(file, nullptr, false);
    if (!root.is_array()) return;
    const auto heading = [&out](const std::string& text) {
        plain(out, "============", kWhiteText, true);
        plain(out, text, kYellow, true);
        plain(out, "============", kWhiteText, true);
        blank(out, 2);
    };
    for (const auto& section : root) {
        if (!section.is_object()) continue;
        heading(section.value("section", ""));
        for (const auto& discipline : section.value("disciplines", nlohmann::json::array())) {
            if (const std::string name = discipline.value("discipline", ""); !name.empty()) {
                plain(out, name, kYellow, true);
                blank(out, 2);
            }
            for (const auto& title : discipline.value("titles", nlohmann::json::array())) {
                plain(out, title.value("title", ""), kGray, false);
                for (const auto& person : title.value("names", nlohmann::json::array())) {
                    if (person.is_string()) plain(out, "           " + person.get<std::string>(), kWhiteText, false);
                }
                blank(out, 2);
            }
        }
    }
}

}  // namespace

std::vector<CreditsLine> endCreditsLines(const TextMeasure& measure, const std::string& poem, const std::string& credits, const std::string& after,
                                         const std::string& player) {
    std::vector<CreditsLine> out;
    if (!poem.empty()) {
        addText(out, measure, poem, player);
        blank(out, 8);
    }
    if (!credits.empty()) addCredits(out, credits);
    if (!after.empty()) addText(out, measure, after, player);
    return out;
}

void EndScreen::init() {
    if (!lines_.empty()) return;  // (the window was resized)
    const Font& font = ui().font();
    const auto read = [this](const char* path) { return resources_.readText(ResourceLocation("minecraft", path)).value_or(std::string()); };
    try {  // (all from the player's install)
        lines_ = endCreditsLines([&font](std::string_view t, bool bold) { return font.width(t, bold); }, creditsAlone_ ? std::string() : read("texts/end.txt"), read("texts/credits.json"),
                                 creditsAlone_ ? std::string() : read("texts/postcredits.txt"), services_.playerName);
    } catch (const std::bad_alloc&) {  // (the Wii's heap full: the logo alone scrolls by)
        lines_.clear();
    }
}

void EndScreen::onClose() {
    if (done_) {
        const auto done = std::move(done_);
        done_ = nullptr;
        done();
    }
    navigator_.pop();
}

bool EndScreen::mouseClicked(double, double, int button) {
    if (button == 0) held_ = true;
    return true;
}
void EndScreen::mouseReleased(double, double, int button) {
    if (button == 0) held_ = false;
}
bool EndScreen::keyPressed(int key, int mods) {
    if (key == 32) {  // (space)
        space_ = true;
        return true;
    }
    return Screen::keyPressed(key, mods);
}
void EndScreen::keyReleased(int key, int) {
    if (key == 32) space_ = false;
}

void EndScreen::render(GuiGraphics& g, int, int, const FrameTime& time) {
    // Half a pixel a tick, fifteen times that while hurried.
    if (done_ == nullptr) return;
    scroll_ += static_cast<double>(time.deltaTicks) * (held_ || space_ ? 7.5 : 0.5);
    g.fill(0, 0, width_, height_ + 40, 0xFF000000u);  // (the console look keeps a strip under the screen for its prompts)
    const int top = height_ + 20 - static_cast<int>(scroll_);  // where the logo is now: it starts just under the screen
    const int left = width_ / 2 - kColumn / 2;
    if (top + 44 > 0) g.blit(g.textures().get("gui/title/minecraft.png"), width_ / 2 - 128, top, 0.0f, 0.0f, 256, 44, 256, 64);
    const int first = top + 100;
    scramble_ += time.deltaTicks;
    const bool change = scramble_ >= 1.0;
    if (change) scramble_ = 0.0;
    const int from = std::max(0, -first / kLineHeight);
    for (int i = from; i < static_cast<int>(lines_.size()); ++i) {
        const int y = first + i * kLineHeight;
        if (y > height_) break;
        CreditsLine& line = lines_[static_cast<std::size_t>(i)];
        int x = left;
        if (line.centred) {
            int w = 0;
            for (const TextSpan& span : line.text) w += g.textWidth(span.text, span.bold);
            x = width_ / 2 - w / 2;
        }
        if (change) {  // (the scrambled words' letters, all six wide, change every tick)
            for (const auto& [span, at] : line.scrambled) {
                seed_ = seed_ * 1103515245u + 12345u;
                line.text[static_cast<std::size_t>(span)].text[static_cast<std::size_t>(at)] = "ABCDEGHJKLMNOPQRSUVWXYZ"[(seed_ >> 16) % 23];
            }
        }
        for (const TextSpan& span : line.text) {
            g.text(span.text, static_cast<float>(x), static_cast<float>(y), 0xFF000000u | (span.hasColor ? span.rgb : kWhiteText), true, span.underlined, span.bold);
            x += g.textWidth(span.text, span.bold);
        }
    }
    if (first + static_cast<int>(lines_.size()) * kLineHeight < -kLineHeight) onClose();
}

}  // namespace falcon
