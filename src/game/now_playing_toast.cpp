#include "falcon/game/now_playing_toast.hpp"

#include "falcon/game/item_render.hpp"
#include "falcon/world/item_registry.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace falcon {
namespace {

constexpr int kPadding = 7;
constexpr int kNotesSize = 16;
constexpr int kNotesSpace = 30;
constexpr int kNoteFrames = 8;        // icon/music_notes is 16x128: eight 16x16 frames
constexpr double kNoteFrameMillis = 100.0;  // frametime 2 ticks
constexpr std::uint32_t kTextColor = 0xFFD3D3D3u;  // DyeColor.LIGHT_GRAY text colour

// Dye colours the notes cycle through (MUSIC_NOTE): each is the dye's RGB * 1.25, clamped; white
// is a fixed light grey.
constexpr std::array<std::uint32_t, 12> kDyes = {
    0xE6E6E6,  // white (hard-coded)
    0x9D9D97,  // light gray
    0x3AB3DA,  // light blue
    0x3C44AA,  // blue
    0x169C9C,  // cyan
    0x5E7C16,  // green
    0x80C71F,  // lime
    0xFED83D,  // yellow
    0xF9801D,  // orange
    0xF38BAA,  // pink
    0xB02E26,  // red
    0xC74EBD,  // magenta
};

std::uint32_t boosted(std::uint32_t rgb, bool isWhite) {
    if (isWhite) return rgb;
    const auto channel = [](std::uint32_t c) {
        return std::min<std::uint32_t>(255u, static_cast<std::uint32_t>(static_cast<float>(c) * 1.25f));
    };
    return (channel((rgb >> 16) & 0xFF) << 16) | (channel((rgb >> 8) & 0xFF) << 8) | channel(rgb & 0xFF);
}

}  // namespace

void NowPlayingToast::show(std::string title, double nowMillis) {
    title_ = std::move(title);
    startMillis_ = nowMillis;
    active_ = true;
}

double NowPlayingToast::visiblePortion(double nowMillis) const {
    if (!active_) return 0.0;
    const double elapsed = nowMillis - startMillis_;
    const auto ease = [](double t) {
        const double p = std::clamp(t / kSlideMillis, 0.0, 1.0);
        return p * p;
    };
    if (elapsed < kSlideMillis) return ease(elapsed);
    if (elapsed < kSlideMillis + kVisibleMillis) return 1.0;
    const double out = elapsed - kSlideMillis - kVisibleMillis;
    return out < kSlideMillis ? 1.0 - ease(out) : 0.0;
}

std::uint32_t NowPlayingToast::noteColor(double nowMillis) {
    const auto tick = static_cast<long long>(nowMillis / 25.0);
    const auto index = static_cast<std::size_t>((tick / 30) % static_cast<long long>(kDyes.size()));
    const std::size_t next = (index + 1) % kDyes.size();
    const float t = static_cast<float>(tick % 30) / 30.0f;

    const std::uint32_t a = boosted(kDyes[index], index == 0);
    const std::uint32_t b = boosted(kDyes[next], next == 0);
    const auto mix = [t](std::uint32_t from, std::uint32_t to) {
        return static_cast<std::uint32_t>(static_cast<float>(from) + (static_cast<float>(to) - static_cast<float>(from)) * t);
    };
    return 0xFF000000u | (mix((a >> 16) & 0xFF, (b >> 16) & 0xFF) << 16) |
           (mix((a >> 8) & 0xFF, (b >> 8) & 0xFF) << 8) | mix(a & 0xFF, b & 0xFF);
}

// ponytail: every unlocked recipe gets a display; vanilla skips the ones with show_notification false, which the loader does not read.
void RecipeToast::add(const std::vector<Item>& results) {
    items_.insert(items_.end(), results.begin(), results.end());
    changed_ = true;
}

// RecipeToast: the hide time counts from the slide-in's end, or from the last add when that is later (an add during the slide-in counts as 0).
double RecipeToast::hideAtMillis() const {
    return std::max(startMillis_ + kSlideMillis, lastAddMillis_) + kDisplayMillis * multiplier_;
}

int RecipeToast::update(double nowMillis, double multiplier) {
    nowMillis_ = nowMillis;
    multiplier_ = multiplier;
    int event = 0;
    if (changed_) {
        if (!active_) {
            active_ = true;
            hiding_ = false;
            startMillis_ = nowMillis;
            event = 1;
        }
        lastAddMillis_ = nowMillis;
        changed_ = false;
    }
    if (!active_) return 0;
    if (hiding_ && nowMillis < hideAtMillis()) hiding_ = false;  // an add brought it back: ponytail: it snaps to fully shown, it does not slide back in
    if (!hiding_ && nowMillis >= hideAtMillis()) {
        hiding_ = true;
        event = -1;
    }
    if (nowMillis > hideAtMillis() + kSlideMillis) {
        items_.clear();
        active_ = false;
        hiding_ = false;
    }
    return event;
}

double RecipeToast::portion() const {
    if (!active_) return 0.0;
    const auto ease = [](double t) {
        const double p = std::clamp(t / kSlideMillis, 0.0, 1.0);
        return p * p;
    };
    const double elapsed = nowMillis_ - startMillis_;
    if (elapsed < kSlideMillis) return ease(elapsed);
    const double hideAt = hideAtMillis();
    if (nowMillis_ < hideAt) return 1.0;
    const double out = nowMillis_ - hideAt;
    return out < kSlideMillis ? 1.0 - ease(out) : 0.0;
}

Item RecipeToast::shown() const {
    if (items_.empty()) return Item::Air;
    // Each result gets an equal share of the display time (vanilla: the same index formula); the first is shown while sliding in.
    const double fullyFor = std::max(0.0, nowMillis_ - (startMillis_ + kSlideMillis));
    const double share = std::max(1.0, kDisplayMillis * multiplier_ / static_cast<double>(items_.size()));  // (an old save can unlock hundreds at once)
    return items_[static_cast<std::size_t>(fullyFor / share) % items_.size()];
}

void RecipeToast::render(GuiGraphics& graphics, ItemIcons& icons, const std::string& title, const std::string& description, int guiWidth, bool advancement, std::uint32_t titleColor, float y) const {
    const double p = portion();
    if (!active_ || p <= 0.0) return;
    const Item item = shown();
    const bool small = smallText != 1.0f;
    // Small: the box as wide as its words, its picture's four corners put together (what is between them is plain), so nothing in it is scaled.
    const int width = small ? std::clamp(std::max(graphics.textSmallWidth(title), graphics.textSmallWidth(description)) + 31, 80, kWidth) : kWidth, height = small ? kSmallHeight : kHeight;
    const float x = static_cast<float>(guiWidth) - static_cast<float>(width) * static_cast<float>(p);

    graphics.pushPose();
    graphics.pose().translate(x, y);
    const char* picture = advancement ? "toast/advancement" : "toast/recipe";
    if (small) {
        const int left = width / 2, right = width - left, top = height / 2, bottom = height - top;
        for (const bool r : {false, true})
            for (const bool b : {false, true})
                graphics.blit(graphics.sprite(picture), r ? left : 0, b ? top : 0, r ? static_cast<float>(kWidth - right) : 0.0f, b ? static_cast<float>(kHeight - bottom) : 0.0f, r ? right : left, b ? bottom : top,
                              kWidth, kHeight);
    } else {
        graphics.blitSprite(picture, 0, 0, kWidth, kHeight);
    }
    graphics.textSmall(title, small ? 25.0f : 30.0f, small ? 6.0f : 7.0f, titleColor, false);
    std::string words = description;  // ponytail: an advancement's long title is cut, the game shows it in turns with "Advancement Made!"
    while (!words.empty() && graphics.textSmallWidth(words) > (small ? width - 29 : kWidth - 34)) words.pop_back();
    graphics.textSmall(words, small ? 25.0f : 30.0f, small ? 14.0f : 18.0f, advancement ? 0xFFFFFFFFu : 0xFF000000u, false);
    // The crafting table that the recipe is made on, small in the corner (every recipe here is a crafting one).
    if (const auto table = itemRegistry().find("crafting_table"); table && !advancement) {
        graphics.pushPose();
        graphics.pose().scale(0.6f);
        drawItem(graphics, icons, ItemStack(*table, 1), small ? 1 : 3, small ? 1 : 3);
        graphics.popPose();
    }
    if (item != Item::Air) drawItem(graphics, icons, ItemStack(item, 1), small ? 5 : 8, small ? 5 : 8);
    graphics.popPose();
}

void NowPlayingToast::render(GuiGraphics& graphics, double nowMillis) {
    const double portion = visiblePortion(nowMillis);
    if (!active_ || portion <= 0.0) {
        if (active_ && nowMillis - startMillis_ > 2.0 * kSlideMillis + kVisibleMillis) active_ = false;
        return;
    }

    const int width = kNotesSpace + graphics.textSmallWidth(title_) + kPadding;
    const float x = static_cast<float>(width) * static_cast<float>(portion) - static_cast<float>(width);

    graphics.pushPose();
    graphics.pose().translate(x, 0.0f);
    graphics.blitSprite("toast/now_playing", 0, 0, width, kHeight);

    const int frame = static_cast<int>(nowMillis / kNoteFrameMillis) % kNoteFrames;
    graphics.blitSpriteFrame("icon/music_notes", kPadding, kPadding, kNotesSize, kNotesSize, frame,
                             kNoteFrames, noteColor(nowMillis));
    graphics.textSmall(title_, static_cast<float>(kNotesSpace),
                       static_cast<float>(kHeight / 2 - (smallText == 1.0f ? Font::kLineHeight / 2 : 3)), kTextColor);
    graphics.popPose();
}

}  // namespace falcon
