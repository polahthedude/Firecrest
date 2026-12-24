#include "falcon/game/subtitle_overlay.hpp"

#include "falcon/text/language.hpp"
#include "falcon/ui/gui_graphics.hpp"

#include <algorithm>
#include <cmath>
#include <optional>

namespace falcon {
namespace {

constexpr double kDisplayTime = 3000.0;  // SubtitleOverlay.DISPLAY_TIME (ms)

double distanceSqr(const std::array<double, 3>& a, const std::array<double, 3>& b) {
    const double dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

}  // namespace

void SubtitleOverlay::onPlay(const std::string& key, const std::array<double, 3>& at, float range, std::int64_t nowMs) {
    if (!listening_ || key.empty()) return;
    for (Subtitle& s : subtitles_) {
        if (s.key != key) continue;
        // (Subtitle.refresh: the play at the same spot is replaced)
        s.played.erase(std::remove_if(s.played.begin(), s.played.end(), [&](const Played& p) { return p.at == at; }), s.played.end());
        s.played.push_back({at, nowMs});
        return;
    }
    subtitles_.push_back({key, range, {{at, nowMs}}});
}

void SubtitleOverlay::render(GuiGraphics& g, const Language& language, const Frame& frame, std::int64_t nowMs) {
    listening_ = frame.show;
    if (!listening_) return;
    const auto& f = frame.forward;
    const auto& u = frame.up;
    const std::array<double, 3> right{f[1] * u[2] - f[2] * u[1], f[2] * u[0] - f[0] * u[2], f[0] * u[1] - f[1] * u[0]};  // forward x up
    const double maxAge = kDisplayTime * frame.displayTime;

    // Subtitle.getBestSubtitleCandidate: the only play, else the latest one in range.
    const auto best = [&](const Subtitle& s) -> std::optional<Played> {
        if (s.played.empty()) return std::nullopt;
        if (s.played.size() == 1) return s.played[0];
        std::optional<Played> out;
        for (const Played& p : s.played) {
            if (distanceSqr(p.at, frame.position) >= static_cast<double>(s.range) * s.range) continue;
            if (!out || p.time > out->time || (p.time == out->time && distanceSqr(p.at, frame.position) > distanceSqr(out->at, frame.position))) out = p;
        }
        return out;
    };

    struct Row {
        std::string text;
        Played at;
        int width;
    };
    std::vector<Row> rows;
    int width = 0;
    for (Subtitle& s : subtitles_) {
        s.played.erase(std::remove_if(s.played.begin(), s.played.end(), [&](const Played& p) { return static_cast<double>(nowMs - p.time) > maxAge; }),
                       s.played.end());
        const auto candidate = best(s);
        if (!candidate || distanceSqr(frame.position, candidate->at) >= static_cast<double>(s.range) * s.range) continue;
        std::string text = language.get(s.key);
        const int w = g.textWidth(text);
        width = std::max(width, w);
        rows.push_back({std::move(text), *candidate, w});
    }
    subtitles_.erase(std::remove_if(subtitles_.begin(), subtitles_.end(), [](const Subtitle& s) { return s.played.empty(); }), subtitles_.end());
    if (rows.empty()) return;
    width += g.textWidth("<") + g.textWidth(" ") + g.textWidth(">") + g.textWidth(" ");

    const int halfWidth = width / 2, lineHeight = 9, halfHeight = lineHeight / 2;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const Row& row = rows[i];
        std::array<double, 3> d{row.at.at[0] - frame.position[0], row.at.at[1] - frame.position[1], row.at.at[2] - frame.position[2]};
        const double length = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        for (double& c : d) c = length < 1.0e-5 ? 0.0 : c / length;  // (Vec3.normalize)
        const double rightness = d[0] * right[0] + d[1] * right[1] + d[2] * right[2];
        const double forwardness = d[0] * f[0] + d[1] * f[1] + d[2] * f[2];
        // Subtitle.getBrightness: 255 fading to 75 over the display time
        const float t = static_cast<float>(static_cast<double>(nowMs - row.at.time) / maxAge);
        const int brightness = static_cast<int>(std::floor(t < 0.0f ? 255.0f : t > 1.0f ? 75.0f : 255.0f + t * (75.0f - 255.0f)));
        const std::uint32_t b = static_cast<std::uint32_t>(brightness) & 0xFFu;
        const std::uint32_t color = 0xFF000000u | b << 16 | b << 8 | b;
        const int cx = frame.width - halfWidth - 2, cy = frame.height - 35 - static_cast<int>(i) * (lineHeight + 1);
        g.fill(cx - halfWidth - 1, cy - halfHeight - 1, cx + halfWidth + 1, cy + halfHeight + 1, frame.background);
        if (forwardness <= 0.5) {
            if (rightness > 0.0) g.text(">", static_cast<float>(cx + halfWidth - g.textWidth(">")), static_cast<float>(cy - halfHeight), color);
            else if (rightness < 0.0) g.text("<", static_cast<float>(cx - halfWidth), static_cast<float>(cy - halfHeight), color);
        }
        g.text(row.text, static_cast<float>(cx - row.width / 2), static_cast<float>(cy - halfHeight), color);
    }
}

}  // namespace falcon
