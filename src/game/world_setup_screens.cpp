#include "falcon/game/world_setup_screens.hpp"

#include "falcon/game/create_world_screen.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/game/world_customize_screens.hpp"
#include "falcon/packs/pack_selection_model.hpp"
#include "falcon/platform/second_screen.hpp"
#include "falcon/text/text_layout.hpp"
#include "falcon/ui/console_layout.hpp"
#include "falcon/util/text_util.hpp"

#include <algorithm>

namespace falcon {

namespace {

constexpr std::uint32_t kInk = 0xFF404040u, kInkFocus = 0xFFFFFF40u;
constexpr const char* kDifficulties[] = {"peaceful", "easy", "normal", "hard"};

// A world at the top of Load Save: its picture, its name, what it was made as and its seed.
class WorldHead : public Widget {
public:
    WorldHead(const std::optional<Texture2D>& picture, std::vector<std::string> lines) : Widget(0, 0, 100, 27), picture_(picture), lines_(std::move(lines)) { interactive = false; }
    [[nodiscard]] int rowHeight() const override { return 27; }

protected:
    void renderContents(GuiGraphics& g) override {
        g.fill(x, y, x + 27, y + 27, 0xFF000000u);
        if (picture_) {
            g.blit(*picture_, x + 1, y + 1, 0.0f, 0.0f, 25, 25, 64, 64, 64, 64);
        } else {
            const Texture2D& unknown = g.textures().get("misc/unknown_server.png");
            g.blit(unknown, x + 1, y + 1, 0.0f, 0.0f, 25, 25, unknown.width(), unknown.height(), unknown.width(), unknown.height());
        }
        for (std::size_t i = 0; i < lines_.size(); ++i) {
            std::string line = lines_[i];
            while (line.size() > 1 && g.textWidth(line) > width - 32) line.pop_back();
            g.text(line, static_cast<float>(x + 32), static_cast<float>(y + 1 + 9 * static_cast<int>(i)), kInk, false);
        }
    }

private:
    const std::optional<Texture2D>& picture_;
    std::vector<std::string> lines_;
};

// The green button over a page on the second screen.
class GreenButton : public Button {
public:
    using Button::Button;

protected:
    void renderContents(GuiGraphics& g) override {
        g.pushPose();
        g.pose().translate(static_cast<float>(x), static_cast<float>(y)).scale(2.0f);
        consoleCell(g, {0, 0, width / 2, height / 2}, 2);
        if (isHovered()) g.fill(1, 1, width / 2 - 1, height / 2 - 1, 0x40FFFFFFu);
        g.popPose();
        drawLabel(g);
    }
};

}  // namespace

SetupFrame setupFrame(int width, int height, int top, int wanted) {
    SetupFrame f;
    const int h = std::min(wanted, height - 2 - top), y = top + (height - 2 - top - h) / 3;
    const bool beside = width >= 280;
    const int w = std::min(242, beside ? width * 61 / 100 : width - 8), t = beside ? std::min(170, width - w - 4) : 0;
    f.panel = {(width - w - t) / 2, y, w, h};
    if (beside) f.tip = {f.panel.x + w - 1, y + 4, t, h - 8};
    return f;
}

// ---- the packs' strip ----

PackStrip::PackStrip(ScreenServices& services, std::string caption) : Widget(0, 0, 100, 0), services_(services), caption_(std::move(caption)) {
    height = rowHeight();
    for (const auto& [id, pack] : services_.packs.packs()) {
        if (pack.required) ids_.insert(ids_.begin(), id);
        else ids_.push_back(id);
    }
    const PackInfo* now = current();
    for (std::size_t i = 0; i < ids_.size(); ++i)
        if (now != nullptr && now->id == ids_[i]) at_ = static_cast<int>(i);
}

int PackStrip::side() const { return secondScreen.roomy() ? 30 : 19; }
int PackStrip::rowHeight() const { return 10 + side() + 4; }
int PackStrip::shown() const { return std::max(1, (width - 26) / (side() + 2)); }

const PackInfo* PackStrip::current() const {
    const PackSelectionModel model(services_.packs, services_.options.resourcePacks);
    return model.selected().empty() ? nullptr : services_.packs.find(model.selected().front());
}

const Texture2D& PackStrip::picture(const PackInfo& pack, GuiGraphics& graphics) {
    if (!pack.icon || pack.icon->empty()) return graphics.textures().get("misc/unknown_pack.png");
    auto it = pictures_.find(pack.id);
    if (it == pictures_.end()) it = pictures_.emplace(pack.id, Texture2D(*pack.icon, FilterMode::Nearest)).first;
    return it->second;
}

void PackStrip::choose(int index) {
    if (index < 0 || index >= static_cast<int>(ids_.size()) || index == at_) return;
    at_ = index;
    PackSelectionModel model(services_.packs, {});
    model.select(ids_[static_cast<std::size_t>(index)]);
    services_.options.resourcePacks = model.commitIds();
    services_.options.highContrast = model.isSelected("high_contrast");
    if (services_.packsChanged) services_.packsChanged();
}

bool PackStrip::mouseClicked(double px, double py, int button) {
    if (!visible || !active || button != 0 || !contains(px, py)) return false;
    if (stepped && stepped()) return true;
    const int at = static_cast<int>(px) - x;
    if (at < 12) choose(at_ - 1);
    else if (at >= width - 12) choose(at_ + 1);
    else if (const int slot = (at - 13) / (side() + 2); slot < shown()) choose(first_ + slot);
    return true;
}

bool PackStrip::keyPressed(int key, int) {
    if (key != 262 && key != 263) return false;
    choose(at_ + (key == 262 ? 1 : -1));
    return true;
}

void PackStrip::renderContents(GuiGraphics& g) {
    const bool on = isHovered();
    g.text(caption_, static_cast<float>(x), static_cast<float>(y + 1), on ? kInkFocus : kInk, on);
    const int top = y + 10, s = side(), n = shown(), count = static_cast<int>(ids_.size());
    consoleWell(g, x, top, width, s + 4);
    first_ = std::clamp(first_, std::max(0, at_ - n + 1), at_);
    for (int i = first_; i < std::min(count, first_ + n); ++i) {
        const PackInfo* pack = services_.packs.find(ids_[static_cast<std::size_t>(i)]);
        if (pack == nullptr) continue;
        const int px = x + 13 + (i - first_) * (s + 2);
        if (i == at_) g.fill(px - 1, top + 1, px + s + 1, top + s + 3, 0xFFFFFF00u);
        g.blit(picture(*pack, g), px, top + 2, 0.0f, 0.0f, s, s, 1, 1, 1, 1);
    }
    if (at_ > 0) consoleArrow(g, x + 4, top + s / 2 - 2, ArrowWay::Left);
    if (at_ + 1 < count) consoleArrow(g, x + width - 9, top + s / 2 - 2, ArrowWay::Right);
}

// ---- what both screens share ----

SetupFrame WorldSetupScreen::frame() const {
    const ConsoleLogo l = consoleLogo(width_, height_);
    return setupFrame(width_, height_, l.y + l.h - 3, 168);
}
Rect WorldSetupScreen::panelRect() const {
    if (secondScreen.roomy()) return {0, 64, width_, height_ - 70};
    return frame().panel;
}
Rect WorldSetupScreen::tipRect() const { return secondScreen.roomy() ? Rect{} : frame().tip; }

void WorldSetupScreen::addAround() {
    if (!secondScreen.roomy()) return;
    auto& button = addWidget<GreenButton>(goLabel(), 6, 32, width_ - 12, 30);
    button.onPress = [this] { go(); };
}

void WorldSetupScreen::addWide(std::string label, std::function<void()> press) {
    auto button = std::make_unique<Button>(std::move(label), 0, 0, kBigWidth, 18);
    button->onPress = std::move(press);
    addBig(std::move(button));
}

void WorldSetupScreen::addPackStrip() {
    auto strip = std::make_unique<PackStrip>(services_, text("resourcePack.title"));
    strip_ = strip.get();
    strip->stepped = [this] { return navigator_.pointerStepped(); };
    addBig(std::move(strip));
}

std::unique_ptr<CycleButton> WorldSetupScreen::modeSlider(std::vector<std::string> modes, int now, std::function<void(int)> change) {
    std::vector<std::string> keys;
    for (const std::string& mode : modes) keys.push_back("selectWorld.gameMode." + mode);
    auto button = makeChoice("selectWorld.gameMode", keys, now, kBigWidth, nullptr);
    CycleButton* raw = button.get();
    const auto tell = [this, raw, keys](int i) { raw->tooltip = text(keys[static_cast<std::size_t>(i)] + ".info"); };
    tell(now);
    button->onChange = [tell, change = std::move(change)](int i) { tell(i), change(i); };
    return button;
}

std::unique_ptr<CycleButton> WorldSetupScreen::difficultySlider(int now, std::function<void(int)> change) {
    std::vector<std::string> keys;
    for (const char* name : kDifficulties) keys.push_back(std::string("options.difficulty.") + name);
    auto button = makeChoice("options.difficulty", keys, now, kBigWidth, nullptr);
    CycleButton* raw = button.get();
    const auto tell = [this, raw, keys](int i) { raw->tooltip = text(keys[static_cast<std::size_t>(i)] + ".info"); };
    tell(now);
    button->onChange = [tell, change = std::move(change)](int i) { tell(i), change(i); };
    return button;
}

void WorldSetupScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) { GameOptionsScreen::render(graphics, mouseX, mouseY, time); }

void WorldSetupScreen::renderTip(GuiGraphics& graphics, const Rect& r, const std::string& tip) {
    const PackInfo* pack = strip_ != nullptr && tip.empty() ? strip_->current() : nullptr;
    if (pack == nullptr) return ListScreen::renderTip(graphics, r, tip);
    // The pack: its picture with its name beside, then what it says of itself.
    ListScreen::renderTip(graphics, {r.x, r.y, r.width, r.height}, "\n\n\n" + pack->description);
    graphics.blit(strip_->picture(*pack, graphics), r.x + 5, r.y + 5, 0.0f, 0.0f, 26, 26, 1, 1, 1, 1);
    int y = r.y + 6;
    for (const std::string& line : wrapText(font(), pack->title, r.width - 40)) {
        if (y > r.y + 26) break;
        graphics.text(line, static_cast<float>(r.x + 35), static_cast<float>(y), 0xFFFFFFFFu);
        y += 10;
    }
}

// ---- Create World ----

void ConsoleCreateWorldScreen::addOptions() {
    const bool page = secondScreen.roomy();
    addBig(makeField(text("selectWorld.enterName"), settings_.name));
    auto difficulty = difficultySlider(static_cast<int>(settings_.effectiveDifficulty()), [this](int i) { settings_.difficulty = static_cast<NewWorldDifficulty>(i); });
    CycleButton* raw = difficulty.get();
    raw->active = !settings_.hardcore();
    addBig(modeSlider({"survival", "hardcore", "creative"}, static_cast<int>(settings_.mode), [this, raw](int i) {
        settings_.mode = static_cast<NewWorldMode>(i);
        raw->active = !settings_.hardcore();
        raw->setValues(4, static_cast<int>(settings_.effectiveDifficulty()));
    }));
    addBig(std::move(difficulty));
    addPackStrip();
    addWide("More Options", [this] { navigator_.push(std::make_unique<WorldMoreScreen>(navigator_, services_, settings_, false)); });
    if (!page) addWide(goLabel(), [this] { go(); });
}

void ConsoleCreateWorldScreen::go() {
    const std::optional<std::string> folder = createWorld(services_, settings_);
    if (!folder) return;
    const Created created = created_;
    navigator_.pop();
    if (created) created(*folder);
}

// ---- Load Save ----

LoadSaveScreen::LoadSaveScreen(ScreenNavigator& navigator, ScreenServices& services, std::shared_ptr<const LevelSummary> world, std::function<void()> load)
    : WorldSetupScreen(navigator, services, "Load Save"), world_(std::move(world)), load_(std::move(load)) {
    settings_ = readWorldSettings(services.gameDir / "saves" / pathFromUtf8(world_->id)).value_or(NewWorldSettings{});
    before_ = settings_;
    mode_ = modeBefore_ = std::clamp(world_->gameType, 0, 2);
    if (world_->icon) picture_.emplace(*world_->icon, FilterMode::Nearest);
}

void LoadSaveScreen::addOptions() {
    const std::string made = text(std::string("selectWorld.gameMode.") + (world_->hardcore ? "hardcore" : before_.mode == NewWorldMode::Creative ? "creative" : "survival"));
    addBig(std::make_unique<WorldHead>(picture_, std::vector<std::string>{world_->displayName(), "Created in " + made, "Seed: " + settings_.seedText}));
    if (world_->hardcore) {
        auto mode = modeSlider({"hardcore"}, 0, [](int) {});
        mode->active = false;
        addBig(std::move(mode));
    } else {
        addBig(modeSlider({"survival", "creative", "adventure"}, mode_, [this](int i) { mode_ = i; }));
    }
    auto difficulty = difficultySlider(static_cast<int>(settings_.effectiveDifficulty()), [this](int i) { settings_.difficulty = static_cast<NewWorldDifficulty>(i); });
    difficulty->active = !world_->hardcore;
    addBig(std::move(difficulty));
    addPackStrip();
    addWide("More Options", [this] { navigator_.push(std::make_unique<WorldMoreScreen>(navigator_, services_, settings_, true)); });
    if (!secondScreen.roomy()) addWide(goLabel(), [this] { go(); });
}

bool LoadSaveScreen::focusFirst() {
    if (secondScreen.roomy()) return WorldSetupScreen::focusFirst();
    std::vector<NavTarget> targets;
    for (auto& widget : widgets_) widget->navTargets(targets);
    if (targets.empty()) return false;
    pointAtTarget(static_cast<int>(targets.size()) - 1);
    return true;
}

void LoadSaveScreen::go() {
    // Only what was changed: the world's own save knows the rest better than its level.dat.
    WorldChanges& to = services_.worldChanges;
    to = {};
    if (mode_ != modeBefore_) to.gameType = mode_;
    if (settings_.difficulty != before_.difficulty) to.difficulty = static_cast<int>(settings_.difficulty);
    if (settings_.effectiveAllowCommands() != before_.effectiveAllowCommands()) to.commands = settings_.effectiveAllowCommands();
    for (const auto& [rule, value] : settings_.gameRules)
        if (const auto was = before_.gameRules.find(rule); was == before_.gameRules.end() || was->second != value) to.rules[rule] = value;
    for (const auto& [rule, value] : before_.gameRules)
        if (!settings_.gameRules.contains(rule)) to.rules[rule] = GameSession::knownGameRules().at(rule);  // (back at its default)
    const std::function<void()> load = load_;
    navigator_.pop();
    if (load) load();
}

// ---- More Options ----

Rect WorldMoreScreen::panelRect() const {
    if (secondScreen.roomy()) return {0, 30, width_, height_ - 36};
    return setupFrame(width_, height_, 24, 190).panel;
}
Rect WorldMoreScreen::tipRect() const { return secondScreen.roomy() ? Rect{} : setupFrame(width_, height_, 24, 190).tip; }

void WorldMoreScreen::addAround() {
    Rect p = panelRect();
    if (secondScreen.roomy()) p.x += 6, p.width -= 12;
    addConsoleTabs(p, {"World Options", "Game Options"}, tab_, [this](int tab) { openTab(tab); });
}

void WorldMoreScreen::openTab(int tab) {
    tab_ = tab;
    scrollToTop();
    relayout();
}

bool WorldMoreScreen::keyPressed(int key, int mods) {
    if (key != 258) return GameRulesScreen::keyPressed(key, mods);  // (Tab: the console's tab button)
    navigator_.playButtonClick();
    openTab(1 - tab_);
    return true;
}

void WorldMoreScreen::addOptions() {
    if (tab_ == 0) return addWorldOptions();
    auto host = makeToggle("Host Privileges", settings_.effectiveAllowCommands(), kBigWidth, [this](bool on) { settings_.allowCommands = on; });
    host->active = !settings_.hardcore() || made_;
    host->tooltip = "When enabled, the host can use commands and change the game mode.";
    addBig(std::move(host));
    GameRulesScreen::addOptions();
}

void WorldMoreScreen::addWorldOptions() {
    const auto add = [this](std::unique_ptr<Widget> widget) {
        widget->active = widget->active && !made_;
        addBig(std::move(widget));
    };
    add(makeField("Seed for the world generator", settings_.seedText, 32, nullptr, "Leave blank for a random seed"));
    auto structures = makeToggle("selectWorld.mapFeatures", settings_.generateStructures, kBigWidth, [this](bool on) { settings_.generateStructures = on; });
    structures->tooltip = text("selectWorld.mapFeatures.info");
    add(std::move(structures));
    auto bonus = makeToggle("selectWorld.bonusItems", settings_.effectiveBonusChest(), kBigWidth, [this](bool on) { settings_.bonusChest = on; });
    bonus->active = !settings_.hardcore();
    bonus->tooltip = "A chest with basic items is placed near the point where you begin.";
    add(std::move(bonus));
    auto customize = std::make_unique<Button>(text("selectWorld.customizeType"), 0, 0, kBigWidth, 18);
    Button* raw = customize.get();
    const auto editable = [this] { return !made_ && (settings_.type == NewWorldType::Superflat || settings_.type == NewWorldType::SingleBiome); };
    customize->onPress = [this] { customizeWorldType(navigator_, services_, settings_); };
    const std::vector<std::string> ids = worldTypeIds(settings_.dataPacks);
    std::vector<std::string> types;
    for (const std::string& id : ids) {
        const std::string key = worldTypeKey(id);
        types.push_back(text(key) == key ? worldTypeFallback(id) : key);
    }
    add(makeChoice("selectWorld.mapType", types, worldTypeIndex(settings_, ids), kBigWidth, [this, raw, editable, ids](int i) {
        chooseWorldType(settings_, ids, i);
        raw->active = editable();
    }));
    customize->active = editable();
    addBig(std::move(customize));
    if (made_) return;
    addBig(makeLink("selectWorld.experiments", kBigWidth, [this] { return std::make_unique<NewWorldPacksScreen>(navigator_, services_, settings_, true); }));
    addBig(makeLink("selectWorld.dataPacks", kBigWidth, [this] { return std::make_unique<NewWorldPacksScreen>(navigator_, services_, settings_, false); }));
}

}  // namespace falcon
