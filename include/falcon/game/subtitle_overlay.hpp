#pragma once

// The closed captions at the bottom right (SubtitleOverlay): the subtitle of each sound the player heard lately, brightest when new,
// with an arrow towards it when it is out of view.

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace falcon {

class GuiGraphics;
class Language;

class SubtitleOverlay {
public:
    // SubtitleOverlay.onPlaySound: a sound with subtitle `key` played at `at`, heard within `range` blocks. Only while listening
    // (the option was on at the last render), as the game's overlay is a sound engine listener only then.
    void onPlay(const std::string& key, const std::array<double, 3>& at, float range, std::int64_t nowMs);
    [[nodiscard]] bool listening() const { return listening_; }

    struct Frame {
        bool show = false;                      // options.showSubtitles
        std::array<double, 3> position{};       // the listener
        std::array<double, 3> forward{}, up{};  // its view and up vectors
        double displayTime = 1.0;               // options.notificationDisplayTime
        std::uint32_t background = 0xCC000000u;  // options.getBackgroundColor(0.8)
        int width = 0, height = 0;              // the GUI
    };
    void render(GuiGraphics& g, const Language& language, const Frame& frame, std::int64_t nowMs);

private:
    struct Played {
        std::array<double, 3> at;
        std::int64_t time;
    };
    struct Subtitle {
        std::string key;
        float range = 16.0f;
        std::vector<Played> played;
    };
    std::vector<Subtitle> subtitles_;
    bool listening_ = false;
};

}  // namespace falcon
