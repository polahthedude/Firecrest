#include "falcon/world/item_stack.hpp"

#include <initializer_list>
#include <string>
#include <vector>

#include <cmath>

namespace falcon {
namespace {

// Mth.hsvToRgb.
std::uint32_t hsvToRgb(float hue, float saturation, float value) {
    const int i = static_cast<int>(hue * 6.0f) % 6;
    const float f = hue * 6.0f - static_cast<float>(i);
    const float f1 = value * (1.0f - saturation);
    const float f2 = value * (1.0f - f * saturation);
    const float f3 = value * (1.0f - (1.0f - f) * saturation);
    float r = 0, g = 0, b = 0;
    switch (i) {
        case 0: r = value; g = f3; b = f1; break;
        case 1: r = f2; g = value; b = f1; break;
        case 2: r = f1; g = value; b = f3; break;
        case 3: r = f1; g = f2; b = value; break;
        case 4: r = f3; g = f1; b = value; break;
        default: r = value; g = f1; b = f2; break;
    }
    const auto byte = [](float v) { return static_cast<std::uint32_t>(std::clamp(static_cast<int>(v * 255.0f), 0, 255)); };
    return (byte(r) << 16) | (byte(g) << 8) | byte(b);
}

}  // namespace

// Item.getBarWidth: 13 pixels when new, shrinking with the wear.
int ItemStack::barWidth() const {
    const int max = maxDamage();
    if (max <= 0) return 0;
    const float width = 13.0f - static_cast<float>(damage) * 13.0f / static_cast<float>(max);
    return std::clamp(static_cast<int>(std::floor(width + 0.5f)), 0, 13);
}

// Item.getBarColor: hue from green (new) to red (nearly broken).
std::uint32_t ItemStack::barColor() const {
    const int max = maxDamage();
    if (max <= 0) return 0xFFFFFF;
    const float f = std::max(0.0f, (static_cast<float>(max) - static_cast<float>(damage)) / static_cast<float>(max));
    return hsvToRgb(f / 3.0f, 1.0f, 1.0f);
}

// The components a stack carries, as text: "[key=value,...]" (as typed in a command) or "{\"minecraft:key\":value,...}". Each top-level entry
// with its name (no namespace, no quotes).
std::vector<std::pair<std::string, std::string>> componentEntries(const std::string& text) {
    std::vector<std::pair<std::string, std::string>> out;
    if (text.size() < 2) return out;
    std::size_t start = 1;
    int depth = 0;
    bool quoted = false;
    for (std::size_t i = 1; i < text.size(); ++i) {
        const char c = text[i];
        if (quoted) {
            if (c == '\\') ++i;
            else if (c == '"') quoted = false;
            continue;
        }
        if (c == '"') quoted = true;
        else if (c == '{' || c == '[') ++depth;
        else if ((c == '}' || c == ']') && depth > 0) --depth;
        else if ((c == ',' && depth == 0) || i + 1 == text.size()) {
            std::string entry = text.substr(start, i - start);
            start = i + 1;
            const std::size_t first = entry.find_first_not_of(' ');
            if (first == std::string::npos) continue;
            entry.erase(0, first);
            std::string name = entry;
            if (!name.empty() && name[0] == '"') name.erase(0, 1);
            if (name.compare(0, 10, "minecraft:") == 0) name.erase(0, 10);
            name = name.substr(0, name.find_first_of("=:\""));
            out.emplace_back(name, entry);
        }
    }
    return out;
}

std::string componentValue(const std::string& text, std::string_view name) {
    for (const auto& [n, entry] : componentEntries(text)) {
        if (n != name) continue;
        std::size_t at = 0;
        if (!entry.empty() && entry[0] == '"') at = entry.find('"', 1) + 1;          // "minecraft:key":value
        else at = entry.find('=') == std::string::npos ? entry.find(':') : entry.find('=');  // key=value (or key:value)
        if (at == std::string::npos || at == 0) return {};
        while (at < entry.size() && (entry[at] == ':' || entry[at] == '=' || entry[at] == ' ')) ++at;
        return entry.substr(at);
    }
    return {};
}

std::string cooldownGroup(const ItemStack& stack) {
    const auto entry = stack.components.empty() ? std::string() : componentValue(stack.components, "use_cooldown");
    std::string group;
    if (const std::size_t at = entry.find("cooldown_group"); at != std::string::npos) {
        const std::size_t from = entry.find_first_not_of("\": ", at + 14), to = entry.find_first_of("\",} ", from);
        if (from != std::string::npos) group = entry.substr(from, to == std::string::npos ? to : to - from);
    }
    if (group.starts_with("minecraft:")) group.erase(0, 10);
    return group.empty() ? stack.type().name : group;
}

// The components without the named entries, and with `add` (name, value in SNBT) when given.
std::string editComponents(const std::string& text, std::initializer_list<const char*> drop, const std::string& addName, const std::string& addValue) {
    const bool command = text.empty() || text[0] == '[';
    std::string out;
    for (const auto& [name, entry] : componentEntries(text)) {
        bool gone = name == addName;
        for (const char* d : drop) gone = gone || name == d;
        if (!gone) out += (out.empty() ? "" : ",") + entry;
    }
    if (!addName.empty()) out += (out.empty() ? "" : ",") + (command ? addName + "=" : "\"minecraft:" + addName + "\":") + addValue;
    return out.empty() ? std::string() : (command ? "[" + out + "]" : "{" + out + "}");
}

// The pot_decorations component (back, left, right, front item ids) in either text form; empty for none.
std::vector<std::string> potDecorations(const std::string& components) {
    std::vector<std::string> out;
    for (const auto& [key, value] : componentEntries(components)) {
        if (key != "pot_decorations" && key != "minecraft:pot_decorations") continue;
        std::string item;
        for (const char c : value + ",") {
            if (c == ',') {
                if (!item.empty()) out.push_back(item.find(':') == std::string::npos ? "minecraft:" + item : item);
                item.clear();
            } else if (c != '[' && c != ']' && c != '"' && c != '\'' && c != ' ') {
                item += c;
            }
        }
    }
    if (out.size() > 4) out.resize(4);
    return out;
}

std::vector<std::pair<std::string, std::string>> bannerPatterns(const ItemStack& stack) {
    std::vector<std::pair<std::string, std::string>> out;
    if (stack.components.find("banner_patterns") == std::string::npos) return out;
    for (const auto& [name, entry] : componentEntries(stack.components)) {
        if (name != "banner_patterns") continue;
        const auto value = [&entry](std::size_t from, std::string_view key, std::size_t end) -> std::string {
            for (std::size_t at = entry.find(key, from); at != std::string::npos && at < end; at = entry.find(key, at + 1)) {
                std::size_t p = at + key.size();
                if (p < entry.size() && entry[p] == '"') ++p;
                while (p < entry.size() && (entry[p] == ' ' || entry[p] == ':' || entry[p] == '=')) ++p;
                if (p < entry.size() && entry[p] == '"') ++p;
                std::size_t q = p;
                while (q < entry.size() && entry[q] != '"' && entry[q] != ',' && entry[q] != '}') ++q;
                return entry.substr(p, q - p);
            }
            return {};
        };
        const std::size_t list = entry.find('[');
        if (list == std::string::npos) continue;
        for (std::size_t open = entry.find('{', list); open != std::string::npos; open = entry.find('{', open + 1)) {
            const std::size_t close = entry.find('}', open);
            if (close == std::string::npos) break;
            std::string pattern = value(open, "pattern", close), color = value(open, "color", close);
            if (pattern.starts_with("minecraft:")) pattern.erase(0, 10);
            if (!pattern.empty()) out.emplace_back(pattern, color.empty() ? "white" : color);
        }
    }
    return out;
}

void setBannerPatterns(ItemStack& stack, const std::vector<std::pair<std::string, std::string>>& layers) {
    std::string value;
    for (const auto& [pattern, color] : layers) value += std::string(value.empty() ? "" : ",") + "{pattern:\"minecraft:" + pattern + "\",color:\"" + color + "\"}";
    stack.components = layers.empty() ? editComponents(stack.components, {"banner_patterns"}) : editComponents(stack.components, {}, "banner_patterns", "[" + value + "]");
}

}  // namespace falcon
