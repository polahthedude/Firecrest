#include "falcon/assets/data_packs.hpp"
#include "falcon/game/world_customize_screens.hpp"
#include "falcon/game/pack_browser_screen.hpp"

#include "falcon/text/text_layout.hpp"
#include "falcon/ui/gui_graphics.hpp"
#include "falcon/util/text_util.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>

namespace falcon {
namespace {

namespace fs = std::filesystem;

nlohmann::json readJson(const fs::path& file) {
    std::istringstream in = datapacks::open(file);
    return in ? nlohmann::json::parse(in, nullptr, false) : nlohmann::json();
}
fs::path dataOf(const ScreenServices& services) { return services.dataRoot / "data" / "minecraft"; }
std::string bare(std::string id) { return id.rfind("minecraft:", 0) == 0 ? id.substr(10) : id; }
std::string prettyName(std::string id) {
    std::replace(id.begin(), id.end(), '_', ' ');
    if (!id.empty()) id[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(id[0])));
    return id;
}
std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// ponytail: no picture of the block, as the game has: the item pictures belong to a world, and none is open here.
class TextRow : public ScrollList::Entry {
public:
    TextRow(std::string label, std::string right) : Entry(18), label_(std::move(label)), right_(std::move(right)) {}
    void render(GuiGraphics& g, const Rect& r, int, int, const ScrollList::RowState& state) override {
        const std::uint32_t color = consoleStyle && state.hovered ? 0xFFFFFF40u : kWhite;
        const float y = static_cast<float>(r.y + (r.height - 8) / 2);
        g.textIn(label_, static_cast<float>(r.x + 5), y, r.width - 10 - (right_.empty() ? 0 : g.textWidth(right_) + 6), color, state.hovered);
        if (!right_.empty()) g.text(right_, static_cast<float>(r.x + r.width - 5 - g.textWidth(right_)), y, color);
    }

private:
    std::string label_, right_;
};

}  // namespace

// ---- the picking screen ----

void PickListScreen::init() {
    buttons_.clear();
    listTop_ = 33;
    if (EditBox* box = makeBox({width_ / 2 - 140, 32, 280, 18}); box != nullptr) listTop_ = 58;
    const std::vector<Foot> foot = feet();
    const int perRow = 2, lines = (static_cast<int>(foot.size()) + perRow - 1) / perRow, footer = 9 + lines * 24;
    const int rowWidth = std::min(270, width_ - 40);
    list_ = &addWidget<ScrollList>(0, listTop_, width_, height_ - listTop_ - footer, 18, rowWidth, ScrollList::ScrollbarPlacement::RightOfRow, false, true);
    list_->keepsBar = true;
    list_->onSelectionChanged = [this](int index) {
        row_ = index;
        for (auto& [button, needs] : buttons_) button->active = !needs || row_ >= 0;
        picked();
    };
    list_->onActivate = [this](int index) {
        row_ = index;
        activated();
    };
    for (std::size_t i = 0; i < foot.size(); ++i) {
        const int line = static_cast<int>(i) / perRow, at = static_cast<int>(i) % perRow;
        Button& b = addButton(foot[i].label, {width_ / 2 - 154 + at * 158, height_ - footer + 7 + line * 24, 150, 20}, foot[i].press);
        buttons_.emplace_back(&b, foot[i].needsRow);
    }
    refill();
    if (row_ >= 0) list_->scrollToEntry(row_);
}

void PickListScreen::refill() {
    if (list_ == nullptr) return;
    const double scroll = list_->scrollAmount();
    list_->clearEntries();
    const std::vector<Row> all = rows();
    for (const Row& r : all) list_->addEntry<TextRow>(r.label, r.right);
    row_ = std::min(row_, static_cast<int>(all.size()) - 1);
    list_->setSelectedIndex(row_);
    list_->setScrollAmount(scroll);
    for (auto& [button, needs] : buttons_) button->active = !needs || row_ >= 0;
}

void PickListScreen::render(GuiGraphics& g, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(g, width_, height_, time.deltaTicks);
    const std::string title = text(titleKey_), over = caption();
    g.text(title, static_cast<float>(width_ / 2 - g.textWidth(title) / 2), over.empty() ? 13.0f : 8.0f, kWhite);
    if (!over.empty()) g.text(over, static_cast<float>(width_ / 2 - 140), 21.0f, 0xFFA0A0A0u);
    Screen::render(g, mouseX, mouseY, time);
}

std::string PickListScreen::blockTitle(const std::string& id) const {
    const std::string name = text("block.minecraft." + bare(id));
    return name.starts_with("block.") ? prettyName(bare(id)) : name;
}

// ---- Superflat ----

std::vector<PickListScreen::Row> FlatLayersScreen::rows() {
    std::vector<Row> out;
    const int n = static_cast<int>(settings_.layers.size());
    for (int i = n - 1; i >= 0; --i) {  // (the top layer first)
        const FlatSettings::Layer& l = settings_.layers[static_cast<std::size_t>(i)];
        const std::string height = std::to_string(l.height);
        out.push_back({blockTitle(l.block), i == 0 ? formatLanguageString(text("createWorld.customize.flat.layer.bottom"), {height})
                                            : i == n - 1 ? formatLanguageString(text("createWorld.customize.flat.layer.top"), {height}) : height});
    }
    return out;
}

std::vector<PickListScreen::Foot> FlatLayersScreen::feet() {
    std::vector<Foot> out = {{text("createWorld.customize.flat.removeLayer"), [this] {
                                  const int n = static_cast<int>(settings_.layers.size());
                                  if (row_ < 0 || row_ >= n) return;
                                  settings_.layers.erase(settings_.layers.begin() + (n - 1 - row_));
                                  refill();
                              }, true},
                             {text("createWorld.customize.presets"), [this] {
                                  navigator_.push(std::make_unique<FlatPresetsScreen>(navigator_, services_, settings_, [this](const FlatSettings& s) {
                                      settings_ = s;
                                      row_ = -1;
                                      refill();
                                  }));
                              }}};
    if (!consoleStyle) {  // (B is Done there)
        out.push_back({text("gui.done"), [this] { onClose(); }});
        out.push_back({text("gui.cancel"), [this] { done_ = nullptr, onClose(); }});
    }
    return out;
}

void FlatLayersScreen::onClose() {
    if (done_) done_(settings_);
    Screen::onClose();
}

FlatPresetsScreen::FlatPresetsScreen(ScreenNavigator& navigator, ScreenServices& services, const FlatSettings& now, std::function<void(const FlatSettings&)> use)
    : PickListScreen(navigator, services, "createWorld.customize.presets.title"), text_(now.text()), use_(std::move(use)) {
    const fs::path data = dataOf(services);
    const nlohmann::json tag = readJson(data / "tags" / "worldgen" / "flat_level_generator_preset" / "visible.json");
    if (!tag.is_object()) return;
    for (const auto& v : tag.value("values", nlohmann::json::array())) {
        if (!v.is_string()) continue;
        const std::string id = bare(v.get<std::string>());
        const nlohmann::json doc = readJson(data / "worldgen" / "flat_level_generator_preset" / (id + ".json"));
        if (!doc.is_object() || !doc.contains("settings")) continue;
        FlatSettings s;
        s.layers.clear();
        for (const auto& l : doc["settings"].value("layers", nlohmann::json::array())) s.layers.push_back({l.value("block", std::string("minecraft:air")), l.value("height", 1)});
        s.biome = doc["settings"].value("biome", s.biome);
        presets_.emplace_back(text("flat_world_preset.minecraft." + id), s.text());
    }
}

std::vector<PickListScreen::Row> FlatPresetsScreen::rows() {
    std::vector<Row> out;
    for (const auto& p : presets_) out.push_back({p.first, {}});
    return out;
}

std::vector<PickListScreen::Foot> FlatPresetsScreen::feet() {
    std::vector<Foot> out = {{text("createWorld.customize.presets.select"), [this] { use(); }}};
    out.push_back({text("gui.cancel"), [this] { onClose(); }});
    return out;
}

void FlatPresetsScreen::picked() {
    if (row_ < 0) return;
    text_ = presets_[static_cast<std::size_t>(row_)].second;
    if (box_ != nullptr) box_->setText(text_);
}

std::string FlatPresetsScreen::caption() const { return text("createWorld.customize.presets.share"); }

EditBox* FlatPresetsScreen::makeBox(const Rect& at) {
    box_ = &addEditBox(at, "", 1230);
    box_->setText(text_);
    box_->onChange = [this](const std::string& value) { text_ = value; };
    return box_;
}

void FlatPresetsScreen::use() {
    // (which blocks there are is known only once a world is open: a name with a translation is one)
    const FlatSettings s = FlatSettings::parse(text_, [this](const std::string& block) { return !text("block.minecraft." + bare(block)).starts_with("block."); });
    use_(s);
    onClose();
}

// ---- Single Biome ----

SingleBiomeScreen::SingleBiomeScreen(ScreenNavigator& navigator, ScreenServices& services, std::string now, std::function<void(const std::string&)> done)
    : PickListScreen(navigator, services, "createWorld.customize.buffet.title"), now_(std::move(now)), done_(std::move(done)) {
    for (const fs::path& f : datapacks::list(dataOf(services) / "worldgen" / "biome")) {
        const std::string id = f.stem().string(), title = text("biome.minecraft." + id);
        all_.emplace_back("minecraft:" + id, title.starts_with("biome.") ? prettyName(id) : title);
    }
    std::sort(all_.begin(), all_.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
}

std::vector<PickListScreen::Row> SingleBiomeScreen::rows() {
    std::vector<Row> out;
    shown_.clear();
    row_ = -1;
    for (const auto& [id, title] : all_) {
        if (!search_.empty() && lower(title).find(lower(search_)) == std::string::npos) continue;
        if (id == now_) row_ = static_cast<int>(shown_.size());
        shown_.push_back(id);
        out.push_back({title, {}});
    }
    return out;
}

std::vector<PickListScreen::Foot> SingleBiomeScreen::feet() {
    return {{text("gui.done"), [this] { finish(); }, true}, {text("gui.cancel"), [this] { onClose(); }}};
}

void SingleBiomeScreen::picked() {
    if (row_ >= 0) now_ = shown_[static_cast<std::size_t>(row_)];
}

std::string SingleBiomeScreen::caption() const { return text("createWorld.customize.buffet.biome"); }

EditBox* SingleBiomeScreen::makeBox(const Rect& at) {
    EditBox& box = addEditBox(at, text("createWorld.customize.buffet.search"), 64);
    box.setText(search_);
    box.onChange = [this](const std::string& value) {
        search_ = value;
        refill();
    };
    return &box;
}

void SingleBiomeScreen::finish() {
    picked();
    if (done_) done_(now_);
    onClose();
}

// ---- data packs and experiments ----

void NewWorldPacksScreen::addOptions() {
    if (experiments_) {
        // ponytail: only the experiment Falcon can do. Minecart Improvements and Redstone Experiments change the rules of those parts, which it has not.
        auto toggle = makeToggle("dataPack.trade_rebalance.name", settings_.tradeRebalance, kBigWidth, [this](bool on) { settings_.tradeRebalance = on; });
        toggle->tooltip = text("dataPack.trade_rebalance.description");
        std::error_code ec;
        toggle->active = fs::exists(dataOf(services_) / "datapacks" / "trade_rebalance" / "data", ec);
        addBig(std::move(toggle));
        return;
    }
    addBig(makeLink("Get More Packs", kBigWidth, [this] {
        return std::make_unique<PackBrowserScreen>(navigator_, services_, packstore::Kind::Data, [this](const fs::path& file) {
            if (std::find(settings_.dataPacks.begin(), settings_.dataPacks.end(), file) == settings_.dataPacks.end()) settings_.dataPacks.push_back(file);
            relayout();
        });
    }));
    std::vector<fs::path> packs = settings_.dataPacks;  // (Re-Create: the old world's own)
    std::error_code ec;
    const fs::path folder = services_.gameDir / "datapacks";
    for (const fs::path& pack : datapacks::discover(folder)) {
        if (std::find(packs.begin(), packs.end(), pack) == packs.end()) packs.push_back(pack);
    }
    if (packs.empty()) {
#ifdef FALCON_CONSOLE
        const int room = (panelRect().width - 60) / (secondScreen.roomy() ? 2 : 1);  // (less the borders and the scroll bar; the text is twice the size there)
        for (const std::string& line : wrapText(font(), "No data packs yet. Get some here, put them on the card with Firecrest Builder, or in " + utf8FromPath(folder), room)) addHeader(line);
#else
        addHeader("Put data packs (.zip or folders) in " + utf8FromPath(folder));
#endif
    }
    for (const fs::path& pack : packs) {
        const bool on = std::find(settings_.dataPacks.begin(), settings_.dataPacks.end(), pack) != settings_.dataPacks.end();
        auto toggle = makeToggle(utf8FromPath(pack.filename()), on, kBigWidth, [this, pack](bool now) {
            std::erase(settings_.dataPacks, pack);
            if (now) settings_.dataPacks.push_back(pack);
        });
        const datapacks::PackInfo info = datapacks::inspect(pack);
        toggle->tooltip = info.problem.empty() ? info.description : info.description + "\n" + info.problem;
        addBig(std::move(toggle));
    }
}

}  // namespace falcon
