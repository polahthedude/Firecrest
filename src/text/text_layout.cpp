#include "falcon/text/text_layout.hpp"

#include "falcon/util/text_util.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {

std::vector<std::string> wrapText(const Font& font, const std::string& text, int maxWidth) {
    std::vector<std::string> lines;
    if (const std::size_t end = text.find('\n'); end != std::string::npos) {  // each line of the text by itself, the empty ones too
        lines = wrapText(font, text.substr(0, end), maxWidth);
        if (lines.empty()) lines.emplace_back();
        for (std::string& more : wrapText(font, text.substr(end + 1), maxWidth)) lines.push_back(std::move(more));
        return lines;
    }
    std::string line;

    const auto flush = [&] {
        if (!line.empty()) lines.push_back(line);
        line.clear();
    };

    std::size_t pos = 0;
    while (pos <= text.size()) {
        const std::size_t space = text.find(' ', pos);
        const std::string word = text.substr(pos, space == std::string::npos ? std::string::npos : space - pos);
        pos = space == std::string::npos ? text.size() + 1 : space + 1;
        if (word.empty()) continue;

        const std::string candidate = line.empty() ? word : line + " " + word;
        if (font.width(candidate) <= maxWidth) {
            line = candidate;
            continue;
        }
        flush();
        if (font.width(word) <= maxWidth) {
            line = word;
            continue;
        }
        // A single word wider than the line: break it by characters.
        std::u32string piece;
        for (const char32_t cp : decodeUtf8(word)) {
            piece.push_back(cp);
            if (font.width(encodeUtf8(piece)) > maxWidth && piece.size() > 1) {
                piece.pop_back();
                lines.push_back(encodeUtf8(piece));
                piece.assign(1, cp);
            }
        }
        line = encodeUtf8(piece);
    }
    flush();
    return lines;
}

std::string ellipsize(const Font& font, const std::string& text, int maxWidth) {
    if (font.width(text) <= maxWidth) return text;
    const int room = maxWidth - font.width("...");
    std::u32string chars;
    int width = 0;
    for (const char32_t cp : decodeUtf8(text)) {
        width += font.glyph(cp).advance;
        if (width > room) break;
        chars.push_back(cp);
    }
    while (!chars.empty() && chars.back() == U' ') chars.pop_back();
    return encodeUtf8(chars) + "...";
}

double textSlide(double millis, double excess) {
    constexpr double kWait = 800.0, kSpeed = 0.035;  // (a millisecond)
    if (excess <= 0.0) return 0.0;
    const double way = excess / kSpeed, t = std::fmod(std::max(millis, 0.0), 2.0 * (kWait + way));
    if (t < kWait) return 0.0;
    if (t < kWait + way) return (t - kWait) * kSpeed;
    if (t < 2.0 * kWait + way) return excess;
    return excess - (t - 2.0 * kWait - way) * kSpeed;
}

}  // namespace falcon
