#include "falcon/game/dialog_screen.hpp"

#include "falcon/assets/snbt.hpp"
#include "falcon/game/chat_screen.hpp"
#include "falcon/game/command_data.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/platform/clipboard.hpp"
#include "falcon/platform/dialog.hpp"
#include "falcon/text/styled_text.hpp"
#include "falcon/ui/confirm_screen.hpp"
#include "falcon/world/item_registry.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

namespace falcon {
using nlohmann::json;
std::string legacyText(const StyledText& styled);                                                                              // (game_commands.cpp)
int legacyWidth(GuiGraphics& g, const std::string& text);                                                                      // (game_session_render.cpp)
void drawLegacy(GuiGraphics& g, const std::string& text, float x, float y, std::uint32_t alpha, bool shadow = true);
namespace {

const json kNothing;

const json& at(const json& of, const char* key) {
    const auto it = of.is_object() ? of.find(key) : of.end();
    return it != of.end() ? *it : kNothing;
}
std::string word(const json& of, const char* key, const char* otherwise = "") {
    const json& v = at(of, key);
    return v.is_string() ? v.get<std::string>() : otherwise;
}
int whole(const json& of, const char* key, int otherwise) {
    const json& v = at(of, key);
    return v.is_number() ? v.get<int>() : otherwise;
}
bool flag(const json& of, const char* key, bool otherwise) {
    const json& v = at(of, key);
    return v.is_boolean() ? v.get<bool>() : otherwise;
}
std::string bare(std::string id) { return id.starts_with("minecraft:") ? id.substr(10) : id; }

// A number as the game writes one in a command: no point when it is whole.
std::string number(double v) {
    if (v == std::floor(v) && std::abs(v) < 1e9) return std::to_string(static_cast<long long>(v));
    std::string s = std::to_string(v);
    while (s.back() == '0') s.pop_back();
    return s;
}

// A list that may be written as one thing alone.
std::vector<const json*> each(const json& list) {
    std::vector<const json*> out;
    if (list.is_array()) for (const json& v : list) out.push_back(&v);
    else if (!list.is_null()) out.push_back(&list);
    return out;
}

}  // namespace

json dialogJson(const NbtTag& dialog) {
    const std::function<NbtTag(const NbtTag&)> kept = [&](const NbtTag& tag) {
        NbtTag out = tag;
        for (auto& [key, value] : out.fields) value = key == "payload" || key == "additions" ? NbtTag::ofString(toSnbt(value)) : kept(value);
        for (NbtTag& value : out.items) value = kept(value);
        return out;
    };
    return nbtToJson(kept(dialog));
}

DialogScreen::DialogScreen(ScreenNavigator& navigator, ScreenServices& services, std::shared_ptr<const json> dialog)
    : Screen(navigator), services_(services), dialog_(std::move(dialog)), escape_(flag(*dialog_, "can_close_with_escape", true)), pause_(flag(*dialog_, "pause", true)) {
    for (const json* input : each(at(*dialog_, "inputs"))) {
        const std::string key = word(*input, "key"), type = bare(word(*input, "type"));
        if (type == "boolean") values_[key] = flag(*input, "initial", false) ? word(*input, "on_true", "true") : word(*input, "on_false", "false");
        else if (type == "single_option") {
            const auto options = each(at(*input, "options"));
            const auto id = [](const json& o) { return o.is_string() ? o.get<std::string>() : word(o, "id"); };
            const auto chosen = std::find_if(options.begin(), options.end(), [](const json* o) { return flag(*o, "initial", false); });
            if (!options.empty()) values_[key] = id(chosen != options.end() ? **chosen : *options.front());
        } else if (type == "number_range") {
            const double a = at(*input, "start").is_number() ? at(*input, "start").get<double>() : 0.0, b = at(*input, "end").is_number() ? at(*input, "end").get<double>() : 1.0;
            values_[key] = number(at(*input, "initial").is_number() ? at(*input, "initial").get<double>() : (a + b) / 2.0);
        } else values_[key] = word(*input, "initial");
    }
}

DialogScreen::~DialogScreen() = default;

std::string DialogScreen::words(const json& component) const {
    return component.is_null() ? std::string() : services_.session != nullptr ? services_.session->componentText(component) : legacyText(parseChatComponent(component));
}

std::string DialogScreen::fillTemplate(const std::string& text, const std::map<std::string, std::string>& values) {
    std::string out;
    for (std::size_t i = 0; i < text.size();) {
        const std::size_t open = text.find("$(", i), close = open == std::string::npos ? open : text.find(')', open);
        if (close == std::string::npos) return out + text.substr(i);
        out += text.substr(i, open - i);
        if (const auto it = values.find(text.substr(open + 2, close - open - 2)); it != values.end()) out += it->second;
        i = close + 1;
    }
    return out;
}

void DialogScreen::onClose() {
    const json& type = at(*dialog_, "type");
    const std::string kind = type.is_string() ? bare(type.get<std::string>()) : "";
    // (Escape is the exit action: a notice's one button, a confirmation's "no")
    const json& exit = kind == "notice" ? at(*dialog_, "action") : kind == "confirmation" ? at(*dialog_, "no") : at(*dialog_, "exit_action");
    if (!at(exit, "action").is_null()) return press(at(exit, "action"));
    navigator_.pop();
}

void DialogScreen::press(const json& action) {
    const std::string type = bare(word(action, "type")), after = word(*dialog_, "after_action", "close");
    GameSession* session = services_.session;
    const auto close = [&] {
        if (after == "none") return;
        navigator_.pop();
        if (after != "wait_for_response" || session == nullptr || !session->isRemote()) return;  // (in a world of one's own there is no answer to wait for)
        // WaitingForResponseScreen: up until the server shows another or clears it. ponytail: its button works at once, the game's after five seconds
        navigator_.push(std::make_unique<DialogScreen>(navigator_, services_, std::make_shared<const json>(json{{"type", "notice"}, {"title", {{"translate", "gui.waitingForResponse.title"}}}, {"pause", false}, {"action", {{"label", {{"translate", "gui.back"}}}}}})));
    };
    if (type == "custom" || type == "dynamic/custom") {  // for the server to know what to do with
        std::optional<NbtTag> payload = parseSnbt(word(action, type == "custom" ? "payload" : "additions"));
        if (type == "dynamic/custom") {  // CustomAll: with every input's value
            if (!payload || payload->type != NbtTag::Type::Compound) payload = NbtTag::compound();
            for (const json* input : each(at(*dialog_, "inputs"))) {
                const std::string key = word(*input, "key"), kind = bare(word(*input, "type"));
                NbtTag value = NbtTag::ofString(values_[key]);
                if (kind == "boolean") value = NbtTag::ofBool(values_[key] == word(*input, "on_true", "true"));
                if (kind == "number_range") {
                    value = NbtTag();
                    value.type = NbtTag::Type::Float;
                    value.real = std::atof(values_[key].c_str());
                }
                payload->put(key, std::move(value));
            }
        }
        const std::string id = word(action, "id");
        close();
        if (session != nullptr) session->customClick(id.find(':') == std::string::npos ? "minecraft:" + id : id, payload ? &*payload : nullptr);
        return;
    }
    if (type == "run_command" || type == "dynamic/run_command") {
        std::string command = type == "run_command" ? word(action, "command") : fillTemplate(word(action, "template"), values_);
        if (!command.empty() && command[0] != '/') command = "/" + command;
        close();
        if (session != nullptr) session->chatInput(command);
        return;
    }
    if (type == "suggest_command") {
        navigator_.pop();
        return navigator_.push(std::make_unique<ChatScreen>(navigator_, services_, word(action, "command")));
    }
    if (type == "show_dialog") {
        const json& next = at(action, "dialog");
        std::shared_ptr<const json> dialog = next.is_object() ? std::make_shared<const json>(next) : session != nullptr && next.is_string() ? session->dialogNamed(next.get<std::string>()) : nullptr;
        if (!dialog) return close();
        navigator_.pop();
        return navigator_.push(std::make_unique<DialogScreen>(navigator_, services_, std::move(dialog)));
    }
    if (type == "copy_to_clipboard") setClipboardText(word(action, "value"));
    close();
    if (type == "open_url") {  // (ConfirmLinkScreen: asked first, and nothing but a web page)
        const std::string url = word(action, "url");
        if (!url.starts_with("https://") && !url.starts_with("http://")) return;
        navigator_.push(std::make_unique<ConfirmScreen>(navigator_, text("chat.link.confirm"), url, text("chat.link.open"), text("gui.cancel"), [url](bool yes) {
            if (yes) openFolderInFileManager(url);  // (the system opens a web address the same way)
        }));
    }
}

void DialogScreen::init() {
    lines_.clear();
    pictures_.clear();
    const json& d = *dialog_;
    const std::string kind = bare(word(d, "type"));
    struct Element {
        int height;
        std::function<void(int y)> place;
    };
    std::vector<Element> all;
    const int middle = width_ / 2, room = std::max(80, width_ - 20);
    const auto wrapped = [&](const std::string& legacy, int width) {
        std::vector<std::string> out;
        for (const StyledText& line : wrapStyledText(font(), parseLegacyFormatting(legacy), width, 64)) out.push_back(legacyText(line));
        return out;
    };
    const auto widthOf = [&](const std::string& legacy) {
        int w = 0;
        for (const TextSpan& span : parseLegacyFormatting(legacy)) w += font().width(span.text, span.bold);
        return w;
    };
    const auto paragraph = [&](const std::string& legacy, int width) {
        for (const std::string& line : wrapped(legacy, std::min(width, room))) {
            const int x = middle - widthOf(line) / 2;
            all.push_back({9, [this, line, x](int y) { lines_.push_back({line, x, y, 0xFFFFFFu}); }});
        }
        if (!all.empty()) all.back().height += 6;
    };
    // One of the dialog's buttons: {label, tooltip, width, action}.
    const auto button = [this](const json& b, const Rect& r, const char* label) {
        const json* action = &at(b, "action");
        Widget& made = addButton(b.is_null() || at(b, "label").is_null() ? text(label) : plainText(parseLegacyFormatting(words(at(b, "label")))), r, [this, action] { press(*action); });
        if (!at(b, "tooltip").is_null()) made.tooltip = plainText(parseLegacyFormatting(words(at(b, "tooltip"))));
    };

    for (const json* body : each(at(d, "body"))) {
        if (bare(word(*body, "type")) == "item") {
            const json& item = at(*body, "item");
            const std::string id = bare(item.is_string() ? item.get<std::string>() : word(item, "id"));
            const auto found = itemRegistry().find(id);
            if (!found) continue;
            const ItemStack stack(*found, std::max(1, whole(item, "count", 1)));
            const json& about = at(*body, "description");
            const json& contents = at(about, "contents").is_null() ? about : at(about, "contents");
            std::vector<std::string> text;
            if (!about.is_null()) text = wrapped(words(contents), std::min(whole(about, "width", 200), room - 22));
            int widest = 0;
            for (const std::string& line : text) widest = std::max(widest, widthOf(line));
            const int x = middle - (16 + (text.empty() ? 0 : 6 + widest)) / 2, tall = std::max(16, static_cast<int>(text.size()) * 9);
            all.push_back({tall + 6, [this, stack, text, x, tall, decorated = flag(*body, "show_decorations", true)](int y) {
                               pictures_.push_back({stack, x, y + (tall - 16) / 2, decorated});
                               int at = y + (tall - static_cast<int>(text.size()) * 9) / 2;
                               for (const std::string& line : text) lines_.push_back({line, x + 22, at, 0xFFFFFFu}), at += 9;
                           }});
        } else {
            const json& contents = at(*body, "contents");
            paragraph(words(contents.is_null() ? *body : contents), whole(*body, "width", 200));
        }
    }

    for (const json* input : each(at(d, "inputs"))) {
        const std::string key = word(*input, "key"), type = bare(word(*input, "type")), label = plainText(parseLegacyFormatting(words(at(*input, "label"))));
        const int w = std::min(whole(*input, "width", 200), room), x = middle - w / 2;
        if (type == "boolean") {
            all.push_back({22, [this, input, key, label](int y) {
                               const std::string yes = word(*input, "on_true", "true"), no = word(*input, "on_false", "false");
                               addCheckbox(label, width_ / 2 - (17 + 4 + font().width(label)) / 2, y, values_[key] == yes, [this, key, yes, no](bool on) { values_[key] = on ? yes : no; });
                           }});
        } else if (type == "single_option") {
            all.push_back({24, [this, input, key, label, x, w](int y) {
                               const auto options = each(at(*input, "options"));
                               const auto id = [](const json& o) { return o.is_string() ? o.get<std::string>() : word(o, "id"); };
                               std::size_t now = 0;
                               for (std::size_t i = 0; i < options.size(); ++i) now = id(*options[i]) == values_[key] ? i : now;
                               if (options.empty()) return;
                               const std::string shown = at(*options[now], "display").is_null() ? id(*options[now]) : plainText(parseLegacyFormatting(words(at(*options[now], "display"))));
                               const std::string next = id(*options[(now + 1) % options.size()]), before = id(*options[(now + options.size() - 1) % options.size()]);
                               addButton(flag(*input, "label_visible", true) ? label + ": " + shown : shown, {x, y, w, 20}, [this, key, next, before] {
                                   values_[key] = navigator_.isShiftDown() ? before : next;
                                   relayout();
                               });
                           }});
        } else if (type == "number_range") {
            all.push_back({24, [this, input, key, label, x, w](int y) {
                               const auto real = [&](const char* k, double otherwise) { return at(*input, k).is_number() ? at(*input, k).get<double>() : otherwise; };
                               const double a = real("start", 0.0), b = real("end", 1.0), step = real("step", 0.0), span = b != a ? b - a : 1.0;
                               const auto value = [a, b, step, span](double t) {
                                   double v = a + t * (b - a);
                                   if (step > 0.0) v = a + std::round((v - a) / step) * step;  // (steps go from the start)
                                   return std::clamp(v, std::min(a, a + span), std::max(a, a + span));
                               };
                               const std::string format = services_.language.get(word(*input, "label_format", "options.generic_value"));
                               addSlider({x, y, w, 20}, (std::atof(values_[key].c_str()) - a) / span, [value, format, label](double t) {
                                   std::string out = format;
                                   if (const std::size_t p = out.find("%s"); p != std::string::npos) out.replace(p, 2, label);
                                   if (const std::size_t p = out.rfind("%s"); p != std::string::npos) out.replace(p, 2, number(value(t)));
                                   return out;
                               }, [this, key, value](double t) { values_[key] = number(value(t)); });
                           }});
        } else {  // text. ponytail: a multiline one is one line here
            const bool shown = flag(*input, "label_visible", true);
            all.push_back({shown ? 37 : 26, [this, input, key, label, x, w, shown](int y) {
                               if (shown) lines_.push_back({label, x, y, 0xFFFFFFu});
                               EditBox& box = addEditBox({x, y + (shown ? 11 : 0), w, 20}, "", static_cast<std::size_t>(std::max(1, whole(*input, "max_length", 32))));
                               box.setText(values_[key]);
                               box.onChange = [this, key](const std::string& now) { values_[key] = now; };
                           }});
        }
    }

    // The buttons of the body, in rows of `columns`.
    std::vector<std::pair<const json*, std::shared_ptr<const json>>> buttons;  // an action button, or a dialog to open
    if (kind == "multi_action") {
        for (const json* b : each(at(d, "actions"))) buttons.push_back({b, nullptr});
    } else if (kind == "server_links" && services_.session != nullptr) {
        links_ = std::make_shared<const json>(services_.session->serverLinkButtons());
        for (const json& b : *links_) buttons.push_back({&b, nullptr});
    } else if (kind == "dialog_list" && services_.session != nullptr) {
        for (const json* v : each(at(d, "dialogs"))) {
            if (v->is_object()) buttons.push_back({nullptr, std::make_shared<const json>(*v)});
            else if (v->is_string()) {
                for (const std::string& id : services_.session->dialogsNamed(v->get<std::string>())) {
                    if (auto named = services_.session->dialogNamed(id)) buttons.push_back({nullptr, std::move(named)});
                }
            }
        }
    }
    const int columns = std::clamp(whole(d, "columns", 2), 1, 8);
    for (std::size_t first = 0; first < buttons.size(); first += static_cast<std::size_t>(columns)) {
        all.push_back({22, [this, &d, buttons, first, columns, room, middle, button](int y) {
                           const std::size_t last = std::min(buttons.size(), first + static_cast<std::size_t>(columns));
                           std::vector<int> wide;
                           int total = 0;
                           const int most = (room - 2 * (columns - 1)) / columns;
                           for (std::size_t i = first; i < last; ++i) {
                               wide.push_back(std::min(most, buttons[i].first != nullptr ? whole(*buttons[i].first, "width", whole(d, "button_width", 150)) : whole(d, "button_width", 150)));
                               total += wide.back() + (i > first ? 2 : 0);
                           }
                           int x = middle - total / 2;
                           for (std::size_t i = first; i < last; ++i) {
                               const Rect r{x, y, wide[i - first], 20};
                               x += r.width + 2;
                               if (buttons[i].first != nullptr) {
                                   button(*buttons[i].first, r, "gui.ok");
                                   continue;
                               }
                               const std::shared_ptr<const json> dialog = buttons[i].second;
                               const json& name = at(*dialog, "external_title").is_null() ? at(*dialog, "title") : at(*dialog, "external_title");
                               addButton(plainText(parseLegacyFormatting(words(name))), r, [this, dialog] {
                                   navigator_.pop();
                                   navigator_.push(std::make_unique<DialogScreen>(navigator_, services_, dialog));
                               });
                           }
                       }});
    }

    // The pages: as many of the elements on each as there is room for.
    const int top = 24, bottom = height_ - 30;
    std::vector<std::size_t> starts{0};
    int y = top;
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (y + all[i].height > bottom && i > starts.back()) starts.push_back(i), y = top;
        y += all[i].height;
    }
    page_ = std::clamp(page_, 0, static_cast<int>(starts.size()) - 1);
    const std::size_t from = starts[static_cast<std::size_t>(page_)], to = static_cast<std::size_t>(page_) + 1 < starts.size() ? starts[static_cast<std::size_t>(page_) + 1] : all.size();
    int tall = 0;
    for (std::size_t i = from; i < to; ++i) tall += all[i].height;
    y = top + (starts.size() == 1 ? std::max(0, (bottom - top - tall) / 2) : 0);
    for (std::size_t i = from; i < to; ++i) {
        all[i].place(y);
        y += all[i].height;
    }
    const std::string title = words(at(d, "title"));
    lines_.push_back({title, middle - widthOf(title) / 2, 8, 0xFFFFFFu});

    // The foot: what leaves the dialog, and the pages at its sides.
    const int foot = height_ - 26;
    if (kind == "confirmation") {
        const int w = std::min(150, (room - 60) / 2);
        button(at(d, "yes"), {middle - w - 2, foot, w, 20}, "gui.yes");
        button(at(d, "no"), {middle + 2, foot, w, 20}, "gui.no");
    } else {
        const json& exit = at(d, kind == "notice" ? "action" : "exit_action");
        if (kind == "notice" || !exit.is_null()) {
            const int w = std::min(whole(exit, "width", 150), room - 60);
            button(exit, {middle - w / 2, foot, w, 20}, "gui.ok");
        }
    }
    if (starts.size() > 1) {
        const int pages = static_cast<int>(starts.size());
        const auto turn = [this, pages](int by) {
            return [this, pages, by] {
                page_ = (page_ + by + pages) % pages;
                relayout();
            };
        };
        addButton("<", {10, foot, 20, 20}, turn(-1));
        addButton(">", {width_ - 30, foot, 20, 20}, turn(1));
    }
}

void DialogScreen::render(GuiGraphics& g, int mouseX, int mouseY, const FrameTime& time) {
    // FALCON_TEST_DIALOG=1: the first dialog's first action is pressed (a test aid, for a machine with no hands on it).
    static bool testPress = std::getenv("FALCON_TEST_DIALOG") != nullptr;
    if (testPress && !each(at(*dialog_, "actions")).empty()) {
        testPress = false;
        press(at(*each(at(*dialog_, "actions")).front(), "action"));
        return;
    }
    ui().drawBackdrop(g, width_, height_, time.deltaTicks);
    for (const Line& line : lines_) drawLegacy(g, line.text, static_cast<float>(line.x), static_cast<float>(line.y), 255u);
    if (services_.session != nullptr) {
        for (const Picture& p : pictures_) {
            if (p.decorated) drawItemStack(g, services_.session->itemIcons(), p.stack, p.x, p.y);
            else drawItem(g, services_.session->itemIcons(), p.stack, p.x, p.y);
        }
    }
    Screen::render(g, mouseX, mouseY, time);
}

}  // namespace falcon
