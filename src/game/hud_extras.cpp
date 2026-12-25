#include "falcon/game/hud_extras.hpp"

#include "falcon/assets/nbt.hpp"
#include "falcon/world/world_save.hpp"

#include <cmath>
#include <fstream>
#include <iterator>

namespace falcon {

void SavedHotbars::load(const std::filesystem::path& file) {
    loaded = true;
    std::ifstream in(file, std::ios::binary);
    if (!in) return;
    const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto root = parseNbt(bytes);
    if (!root) return;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const NbtTag* row = root->get(std::to_string(i));
        for (std::size_t k = 0; row != nullptr && k < std::min(row->items.size(), rows[i].size()); ++k) rows[i][k] = stackFromNbt(row->items[k]);
    }
}

bool SavedHotbars::save(const std::filesystem::path& file) const {
    NbtTag root = NbtTag::compound();
    for (std::size_t i = 0; i < rows.size(); ++i) {
        std::vector<NbtTag> row;
        for (const ItemStack& s : rows[i]) row.push_back(s.isEmpty() ? NbtTag::compound() : stackToNbt(s));
        root.put(std::to_string(i), NbtTag::ofList(std::move(row)));
    }
    const std::vector<unsigned char> bytes = serializeNbt(root);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    out.flush();
    return static_cast<bool>(out);
}

// ---- the hints ----

void Tutorial::start(const std::string& name) {
    *this = {};
    for (int i = 0; i < 6; ++i) {
        if (name == kNames[i]) step_ = static_cast<Step>(i);
    }
}

bool Tutorial::go(Step step) {
    *this = {};
    step_ = step;
    return true;
}

bool Tutorial::tick(const Seen& s) {
    if (step_ == Step::None) return false;
    ++waited_;
    if (step_ == Step::Movement) {
        moved_ += s.moved ? 1 : 0;
        turned_ += s.turned ? 1 : 0;
        if (moved_ > kTicksToLearn && learnedMoving_ < 0) learnedMoving_ = waited_;
        return learnedMoving_ >= 0 && turned_ > kTicksToLearn && go(s.survival ? Step::FindTree : Step::None);
    }
    if (!s.survival) return go(Step::None);
    switch (step_) {
        case Step::FindTree:
            if (s.hasTree) return go(Step::CraftPlanks);
            return s.atTree && go(Step::PunchTree);
        case Step::PunchTree:
            if (s.digging >= 1.0f) return go(Step::OpenInventory);
            if (s.hasLog) return go(Step::CraftPlanks);
            if (s.digging <= 0.0f && dig_ > 0.0f) ++letGo_;
            dig_ = s.digging;
            return false;
        case Step::OpenInventory: return s.inventoryOpen && go(Step::CraftPlanks);
        case Step::CraftPlanks: return s.hasPlanks && go(Step::None);
        default: return false;
    }
}

Tutorial::Hint Tutorial::hint() const {
    switch (step_) {
        case Step::Movement:
            if (waited_ < 100) return Hint::None;
            if (learnedMoving_ < 0) return Hint::Move;
            return turned_ <= kTicksToLearn && waited_ - learnedMoving_ >= 20 ? Hint::Look : Hint::None;
        case Step::FindTree: return waited_ >= 6000 ? Hint::FindTree : Hint::None;
        case Step::PunchTree: return waited_ >= 600 || letGo_ > 3 ? Hint::PunchTree : Hint::None;
        case Step::OpenInventory: return waited_ >= 600 ? Hint::OpenInventory : Hint::None;
        case Step::CraftPlanks: return waited_ >= 1200 ? Hint::CraftPlanks : Hint::None;
        default: return Hint::None;
    }
}

float Tutorial::progress() const {
    switch (hint()) {
        case Hint::Move: return static_cast<float>(moved_) / kTicksToLearn;
        case Hint::Look: return static_cast<float>(turned_) / kTicksToLearn;
        case Hint::PunchTree: return dig_;
        default: return -1.0f;
    }
}

// ---- the spectator's menu ----

void SpectatorMenu::open(std::vector<Entry> players, std::vector<Entry> teams, double now) {
    *this = {};
    players_ = std::move(players), teams_ = std::move(teams);
    shown = true, used_ = now;
}

const std::vector<SpectatorMenu::Entry>& SpectatorMenu::list() const { return page == Page::Teams ? teams_ : page == Page::Members ? members_ : players_; }

// Six of a list a page, between the arrows; the last slot closes.
SpectatorMenu::Slot SpectatorMenu::slot(int i) const {
    if (i < 0 || i > 8) return Slot::Empty;
    if (i == 8) return Slot::Close;
    if (page == Page::Root) return i == 0 ? Slot::Players : i == 1 ? Slot::Teams : i == 7 ? Slot::Next : Slot::Empty;
    if (i == 7) return Slot::Next;
    if (i == 0 && first_ > 0) return Slot::Back;
    return entry(i) != nullptr ? Slot::Entry : Slot::Empty;
}

const SpectatorMenu::Entry* SpectatorMenu::entry(int i) const {
    const std::size_t at = static_cast<std::size_t>(i + first_ * 6);
    return page != Page::Root && i >= 0 && at < list().size() ? &list()[at] : nullptr;
}

bool SpectatorMenu::usable(int i) const {
    switch (slot(i)) {
        case Slot::Empty: return false;
        case Slot::Players: return !players_.empty();
        case Slot::Teams: return !teams_.empty();
        case Slot::Next: return page != Page::Root && static_cast<std::size_t>(7 + first_ * 6) < list().size();
        default: return true;
    }
}

std::optional<net::Uuid> SpectatorMenu::choose(int i, double now) {
    used_ = now;
    const Slot what = slot(i);
    if (what == Slot::Empty) return std::nullopt;
    if (selected != i || !usable(i)) {
        selected = i;
        return std::nullopt;
    }
    const auto turnTo = [this](Page to) { page = to, selected = -1, first_ = 0; };
    switch (what) {
        case Slot::Close: shown = false; break;
        case Slot::Back: --first_; break;
        case Slot::Next: ++first_; break;
        case Slot::Players: turnTo(Page::Players); break;
        case Slot::Teams: turnTo(Page::Teams); break;
        default: {
            const Entry e = *entry(i);
            if (page != Page::Teams) return e.id;
            members_ = e.members;
            turnTo(Page::Members);
        }
    }
    return std::nullopt;
}

void SpectatorMenu::scroll(int by, double now) {
    if (by == 0) return;
    int to = selected + by;
    while (to >= 0 && to <= 8 && !usable(to)) to += by;
    if (to >= 0 && to <= 8) selected = to, used_ = now;
}

float SpectatorMenu::alpha(double now) const { return static_cast<float>(std::clamp((used_ + 5000.0 - now) / 2000.0, 0.0, 1.0)); }

int waypointPicture(double distance, double nearDistance, double farDistance, int pictures) {
    if (distance < nearDistance || pictures < 2) return 0;
    if (distance >= farDistance || pictures == 2) return pictures - 1;
    const double way = (distance - nearDistance) / (farDistance - nearDistance);
    return 1 + static_cast<int>(std::floor(way * (pictures - 2)));
}

}  // namespace falcon
