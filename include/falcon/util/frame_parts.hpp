#pragma once

#include <array>
#include <chrono>

namespace falcon {

// Where a frame's time on the main thread goes, by part, each without the parts inside it: the log's words for a slow frame (the Wii,
// whose real frames no profiler sees). Main thread only. `FramePart part(FramePart::kTick);` for a block.
class FramePart {
public:
    enum Kind { kOther, kTick, kMobs, kChunks, kUpload, kMeshNow, kDraw, kModels, kGui, kSound, kSave, kPack, kWait, kKinds };
    static constexpr std::array<const char*, kKinds> kNames = {"other", "tick", "mobs", "chunks", "upload", "mesh now", "draw", "models", "gui", "sound", "save", "pack", "wait"};
    using Millis = std::array<float, kKinds>;

    explicit FramePart(Kind kind) : before_(current_) { change(kind); }
    ~FramePart() { change(before_); }
    FramePart(const FramePart&) = delete;
    FramePart& operator=(const FramePart&) = delete;

    // What has gathered since the last call; starts again from nothing.
    static Millis take() {
        change(current_);
        const Millis out = spent_;
        spent_ = {};
        return out;
    }

private:
    static void change(Kind to) {
        const auto now = std::chrono::steady_clock::now();
        spent_[current_] += std::chrono::duration<float, std::milli>(now - since_).count();
        since_ = now;
        current_ = to;
    }
    Kind before_;
    static inline Kind current_ = kOther;
    static inline Millis spent_{};
    static inline std::chrono::steady_clock::time_point since_ = std::chrono::steady_clock::now();
};

}  // namespace falcon
