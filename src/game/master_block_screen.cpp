#include "falcon/game/master_block_screen.hpp"

#include "falcon/text/text_layout.hpp"
#include "falcon/ui/gui_graphics.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>

namespace falcon {
namespace {
constexpr const char* kNumbers[] = {"posX", "posY", "posZ", "sizeX", "sizeY", "sizeZ", "placement_priority", "selection_priority"};
constexpr const char* kFlags[] = {"TrackOutput", "auto", "ignoreEntities", "strict", "showair", "showboundingbox"};
bool among(const char* const* first, const char* const* last, const std::string& key) {
    return std::any_of(first, last, [&](const char* k) { return key == k; });
}
}  // namespace

MasterBlockScreen::MasterBlockScreen(ScreenNavigator& navigator, GameSession::MasterBlockRequest block, Done done)
    : Screen(navigator), block_(std::move(block)), done_(std::move(done)) {
    for (const auto& [key, tag] : block_.data.fields) values_[key] = tag.type == NbtTag::Type::String ? tag.text : tag.isInteger() ? std::to_string(tag.integer) : std::to_string(tag.real);
    if (block_.kind == StorageKind::Command && !block_.data.contains("TrackOutput")) values_["TrackOutput"] = "1";
}

void MasterBlockScreen::field(const char* label, const Rect& r, const char* key, std::size_t longest) {
    if (label != nullptr) caption(text(label), r.x, r.y - 10);
    EditBox& box = addEditBox(r, "", longest);
    const bool number = among(std::begin(kNumbers), std::end(kNumbers), key);
    box.setText(number && values_[key].empty() ? "0" : values_[key]);
    box.onChange = [this, key = std::string(key)](const std::string& now) { values_[key] = now; };
}

void MasterBlockScreen::toggle(const Rect& r, const char* key) {
    const bool on = std::atoi(values_[key].c_str()) != 0, shown = std::string_view(key) == "ignoreEntities" ? !on : on;  // ("Include Entities" is the other way round)
    addButton(text(shown ? "options.on" : "options.off"), r, [this, key, on] {
        values_[key] = on ? "0" : "1";
        relayout();
    });
}

void MasterBlockScreen::init() {
    captions_.clear();
    if (block_.kind == StorageKind::Command) initCommand();
    else if (block_.kind == StorageKind::Structure) initStructure();
    else initJigsaw();
}

void MasterBlockScreen::finish(const std::string& action) {
    NbtTag out = NbtTag::compound();
    for (const auto& [key, value] : values_) {
        if (among(std::begin(kFlags), std::end(kFlags), key)) out.put(key, NbtTag::ofBool(std::atoi(value.c_str()) != 0));
        else if (among(std::begin(kNumbers), std::end(kNumbers), key)) {
            const int v = std::atoi(value.c_str());
            out.put(key, NbtTag::ofInteger(NbtTag::Type::Int, key.starts_with("pos") ? std::clamp(v, -48, 48) : key.starts_with("size") ? std::clamp(v, 0, 48) : v));
        } else if (key != "powered" && key != "conditionMet" && key != "SuccessCount" && key != "LastExecution" && key != "UpdateLastExecution") {
            out.put(key, NbtTag::ofString(value));  // (those the block keeps itself are not the screen's to set)
        }
    }
    navigator_.pop();
    done_(out, block_.block, block_.conditional, action);
}

void MasterBlockScreen::initCommand() {
    title_ = text("advMode.setCommand");
    const int m = width_ / 2;
    field("advMode.command", {m - 150, 50, 300, 20}, "Command", 32500);
    const bool track = values_["TrackOutput"] != "0";
    caption(text("advMode.previousOutput"), m - 150, 125);
    caption(track && !values_["LastOutput"].empty() ? ellipsize(font(), values_["LastOutput"], 270) : "-", m - 146, 141);
    addButton(track ? "O" : "X", {m + 130, 135, 20, 20}, [this, track] {
        values_["TrackOutput"] = track ? "0" : "1";
        relayout();
    }).tooltip = text("advMode.trackOutput");
    const bool chain = block_.block == "chain_command_block", repeat = block_.block == "repeating_command_block", always = values_["auto"] == "1";
    addButton(text(chain ? "advMode.mode.sequence" : repeat ? "advMode.mode.auto" : "advMode.mode.redstone"), {m - 154, 165, 100, 20}, [this, chain, repeat] {
        block_.block = chain ? "repeating_command_block" : repeat ? "command_block" : "chain_command_block";
        relayout();
    });
    addButton(text(block_.conditional ? "advMode.mode.conditional" : "advMode.mode.unconditional"), {m - 50, 165, 100, 20}, [this] {
        block_.conditional = !block_.conditional;
        relayout();
    });
    addButton(text(always ? "advMode.mode.autoexec.bat" : "advMode.mode.redstoneTriggered"), {m + 54, 165, 100, 20}, [this, always] {
        values_["auto"] = always ? "0" : "1";
        relayout();
    });
    addButton(text("gui.done"), {m - 154, height_ / 4 + 132, 150, 20}, [this] { finish(""); });
    addButton(text("gui.cancel"), {m + 4, height_ / 4 + 132, 150, 20}, [this] { onClose(); });
}

void MasterBlockScreen::initStructure() {
    title_ = text("block.minecraft.structure_block");
    const int m = width_ / 2;
    const std::string mode = values_["mode"];
    const char* const next = mode == "SAVE" ? "LOAD" : mode == "LOAD" ? "CORNER" : mode == "CORNER" ? "DATA" : "SAVE";
    std::string lower = mode.empty() ? "data" : mode;
    for (char& c : lower) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    if (mode != "DATA") field("structure_block.structure_name", {m - 152, 40, 300, 20}, "name", 128);
    if (mode == "SAVE" || mode == "LOAD") {
        field("structure_block.position", {m - 152, 80, 80, 20}, "posX", 15);
        field(nullptr, {m - 72, 80, 80, 20}, "posY", 15);
        field(nullptr, {m + 8, 80, 80, 20}, "posZ", 15);
        const auto right = [&](const char* label, int y) { caption(text(label), m + 154 - font().width(text(label)), y); };
        right("structure_block.include_entities", 150);
        toggle({m + 104, 160, 50, 20}, "ignoreEntities");
        if (mode == "SAVE") {
            field("structure_block.size", {m - 152, 120, 80, 20}, "sizeX", 15);
            field(nullptr, {m - 72, 120, 80, 20}, "sizeY", 15);
            field(nullptr, {m + 8, 120, 80, 20}, "sizeZ", 15);
            right("structure_block.detect_size", 110);
            addButton(text("structure_block.button.detect_size"), {m + 104, 120, 50, 20}, [this] { finish("detect"); });
        } else {
            field("structure_block.integrity", {m - 152, 120, 80, 20}, "integrity", 15);
            field(nullptr, {m - 72, 120, 80, 20}, "seed", 31);
            right("structure_block.show_boundingbox", 70);
            toggle({m + 104, 80, 50, 20}, "showboundingbox");
            const std::string mirror = values_["mirror"], turned = values_["rotation"];
            addButton(mirror == "LEFT_RIGHT" ? "< >" : mirror == "FRONT_BACK" ? "^ v" : "|", {m - 20, 185, 40, 20}, [this, mirror] {
                values_["mirror"] = mirror == "LEFT_RIGHT" ? "FRONT_BACK" : mirror == "FRONT_BACK" ? "NONE" : "LEFT_RIGHT";
                relayout();
            });
            const std::array<std::pair<const char*, const char*>, 4> turns = {{{"0", "NONE"}, {"90", "CLOCKWISE_90"}, {"180", "CLOCKWISE_180"}, {"270", "COUNTERCLOCKWISE_90"}}};
            const int at[4] = {m - 102, m - 61, m + 21, m + 62};
            for (std::size_t i = 0; i < 4; ++i) {
                addButton(turns[i].first, {at[i], 185, 40, 20}, [this, name = turns[i].second] {
                    values_["rotation"] = name;
                    relayout();
                }).active = turned != turns[i].second && !(turned.empty() && i == 0);
            }
        }
        const bool save = mode == "SAVE";
        addButton(text(save ? "structure_block.button.save" : "structure_block.button.load"), {m + 104, 185, 50, 20}, [this, save] { finish(save ? "save" : "load"); });
    } else if (mode != "CORNER") {
        field("structure_block.custom_data", {m - 152, 120, 240, 20}, "metadata", 128);
    }
    caption(text("structure_block.mode_info." + lower), m - 153, 174);
    addButton(text("structure_block.mode." + lower), {m - 154, 185, 50, 20}, [this, next] {
        values_["mode"] = next;
        relayout();
    });
    addButton(text("gui.done"), {m - 154, 210, 150, 20}, [this] { finish(""); });
    addButton(text("gui.cancel"), {m + 4, 210, 150, 20}, [this] { onClose(); });
}

void MasterBlockScreen::initJigsaw() {
    title_ = "";
    const int m = width_ / 2;
    field("jigsaw_block.pool", {m - 153, 20, 300, 20}, "pool", 128);
    field("jigsaw_block.name", {m - 153, 55, 300, 20}, "name", 128);
    field("jigsaw_block.target", {m - 153, 90, 300, 20}, "target", 128);
    field("jigsaw_block.final_state", {m - 153, 125, 300, 20}, "final_state", 256);
    field("jigsaw_block.selection_priority", {m - 153, 160, 98, 20}, "selection_priority", 3);
    field("jigsaw_block.placement_priority", {m - 50, 160, 98, 20}, "placement_priority", 3);
    const bool rolls = values_["joint"] == "rollable";
    addButton(text(rolls ? "jigsaw_block.joint.rollable" : "jigsaw_block.joint.aligned"), {m + 54, 160, 100, 20}, [this, rolls] {
        values_["joint"] = rolls ? "aligned" : "rollable";
        relayout();
    });
    addSlider({m - 154, 185, 100, 20}, levels_ / 20.0, [this](double t) {
        std::string out = text("jigsaw_block.levels");
        if (const std::size_t p = out.find("%s"); p != std::string::npos) out.replace(p, 2, std::to_string(static_cast<int>(std::lround(t * 20.0))));
        return out;
    }, [this](double t) { levels_ = static_cast<int>(std::lround(t * 20.0)); });
    addButton(text("jigsaw_block.keep_jigsaws") + ": " + text(keepJigsaws_ ? "options.on" : "options.off"), {m - 50, 185, 100, 20}, [this] {
        keepJigsaws_ = !keepJigsaws_;
        relayout();
    });
    addButton(text("jigsaw_block.generate"), {m + 54, 185, 100, 20}, [this] { finish("generate " + std::to_string(levels_) + (keepJigsaws_ ? " 1" : " 0")); });
    addButton(text("gui.done"), {m - 154, 210, 150, 20}, [this] { finish(""); });
    addButton(text("gui.cancel"), {m + 4, 210, 150, 20}, [this] { onClose(); });
}

void MasterBlockScreen::render(GuiGraphics& g, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(g, width_, height_, time.deltaTicks);
    g.text(title_, static_cast<float>(width_ / 2 - g.textWidth(title_) / 2), block_.kind == StorageKind::Command ? 20.0f : 10.0f, kWhite);
    for (const Caption& c : captions_) g.text(c.words, static_cast<float>(c.x), static_cast<float>(c.y), 0xFFA0A0A0u);
    Screen::render(g, mouseX, mouseY, time);
}

}  // namespace falcon
