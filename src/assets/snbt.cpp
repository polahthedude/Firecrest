// SNBT text and NBT paths for the data commands (see snbt.hpp).
#include "falcon/assets/snbt.hpp"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace falcon {

namespace {

struct Reader {
    std::string_view t;
    std::size_t i = 0;
    std::string error;
    void skip() {
        while (i < t.size() && std::isspace(static_cast<unsigned char>(t[i]))) ++i;
    }
    bool eat(char c) {
        skip();
        if (i < t.size() && t[i] == c) {
            ++i;
            return true;
        }
        return false;
    }
    [[nodiscard]] static bool bare(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.' || c == '+'; }
    std::optional<std::string> quoted() {
        const char q = t[i++];
        std::string out;
        while (i < t.size() && t[i] != q) {
            if (t[i] == '\\' && i + 1 < t.size()) ++i;
            out += t[i++];
        }
        if (i >= t.size()) {
            error = "Unterminated string";
            return std::nullopt;
        }
        ++i;
        return out;
    }
    std::optional<std::string> key() {
        skip();
        if (i < t.size() && (t[i] == '"' || t[i] == '\'')) return quoted();
        const std::size_t start = i;
        while (i < t.size() && bare(t[i])) ++i;
        if (i == start) {
            error = "Expected key";
            return std::nullopt;
        }
        return std::string(t.substr(start, i - start));
    }
    // A bare word: a number with its suffix, true/false, or a string.
    static NbtTag scalar(const std::string& w) {
        if (w == "true") return NbtTag::ofBool(true);
        if (w == "false") return NbtTag::ofBool(false);
        if (!w.empty()) {
            const char last = static_cast<char>(std::tolower(static_cast<unsigned char>(w.back())));
            const std::string body = std::string("bslfd").find(last) != std::string::npos ? w.substr(0, w.size() - 1) : w;
            char* end = nullptr;
            const bool whole = !body.empty() && body.find_first_not_of("+-0123456789") == std::string::npos && body.find_first_of("0123456789") != std::string::npos;
            const double v = std::strtod(body.c_str(), &end);
            if (end != nullptr && *end == '\0' && !body.empty()) {
                NbtTag n;
                if (last == 'f' || last == 'd' || (!whole && std::string("bsl").find(last) == std::string::npos)) {
                    n.type = last == 'f' ? NbtTag::Type::Float : NbtTag::Type::Double;
                    n.real = v;
                    return n;
                }
                if (whole) return NbtTag::ofInteger(last == 'b' ? NbtTag::Type::Byte : last == 's' ? NbtTag::Type::Short : last == 'l' ? NbtTag::Type::Long : NbtTag::Type::Int,
                                                    std::strtoll(body.c_str(), nullptr, 10));
            }
        }
        return NbtTag::ofString(w);
    }
    std::optional<NbtTag> value() {
        skip();
        if (i >= t.size()) {
            error = "Expected value";
            return std::nullopt;
        }
        const char c = t[i];
        if (c == '{') {
            ++i;
            NbtTag out = NbtTag::compound();
            if (eat('}')) return out;
            do {
                auto k = key();
                if (!k) return std::nullopt;
                if (!eat(':')) {
                    error = "Expected ':'";
                    return std::nullopt;
                }
                auto v = value();
                if (!v) return std::nullopt;
                out.put(*k, std::move(*v));
            } while (eat(','));
            if (!eat('}')) {
                error = "Expected '}'";
                return std::nullopt;
            }
            return out;
        }
        if (c == '[') {
            ++i;
            skip();
            if (i + 1 < t.size() && t[i + 1] == ';' && std::string("BIL").find(t[i]) != std::string::npos) {  // typed arrays
                const char kind = t[i];
                i += 2;
                NbtTag arr;
                arr.type = kind == 'B' ? NbtTag::Type::ByteArray : kind == 'I' ? NbtTag::Type::IntArray : NbtTag::Type::LongArray;
                if (eat(']')) return arr;
                do {
                    auto v = value();
                    if (!v) return std::nullopt;
                    arr.numbers.push_back(static_cast<std::int64_t>(nbtNumber(*v)));
                } while (eat(','));
                if (!eat(']')) {
                    error = "Expected ']'";
                    return std::nullopt;
                }
                return arr;
            }
            std::vector<NbtTag> items;
            if (!eat(']')) {
                do {
                    auto v = value();
                    if (!v) return std::nullopt;
                    items.push_back(std::move(*v));
                } while (eat(','));
                if (!eat(']')) {
                    error = "Expected ']'";
                    return std::nullopt;
                }
            }
            NbtTag list;
            list.type = NbtTag::Type::List;
            list.items = std::move(items);
            return list;
        }
        if (c == '"' || c == '\'') {
            auto s = quoted();
            if (!s) return std::nullopt;
            return NbtTag::ofString(*s);
        }
        const std::size_t start = i;
        while (i < t.size() && bare(t[i])) ++i;
        if (i == start) {
            error = "Expected value";
            return std::nullopt;
        }
        return scalar(std::string(t.substr(start, i - start)));
    }
};

std::string quote(const std::string& s) {
    std::string out = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + "\"";
}

std::string number(double v) {
    char text[64];
    std::snprintf(text, sizeof text, "%.17g", v);
    std::string s = text;
    if (s.find_first_of(".eEn") == std::string::npos) s += ".0";
    return s;
}

}  // namespace

std::optional<NbtTag> parseSnbt(std::string_view text, std::string* error) {
    Reader r{text};
    auto v = r.value();
    r.skip();
    if (v && r.i != text.size()) r.error = "Unexpected trailing data", v.reset();
    if (!v && error != nullptr) *error = r.error;
    return v;
}

std::string toSnbt(const NbtTag& tag) {
    switch (tag.type) {
        case NbtTag::Type::Byte: return std::to_string(tag.integer) + "b";
        case NbtTag::Type::Short: return std::to_string(tag.integer) + "s";
        case NbtTag::Type::Int: return std::to_string(tag.integer);
        case NbtTag::Type::Long: return std::to_string(tag.integer) + "L";
        case NbtTag::Type::Float: return number(static_cast<float>(tag.real)) + "f";
        case NbtTag::Type::Double: return number(tag.real) + "d";
        case NbtTag::Type::String: return quote(tag.text);
        case NbtTag::Type::List: {
            std::string out = "[";
            for (std::size_t k = 0; k < tag.items.size(); ++k) out += (k ? ", " : "") + toSnbt(tag.items[k]);
            return out + "]";
        }
        case NbtTag::Type::Compound: {
            std::string out = "{";
            for (std::size_t k = 0; k < tag.fields.size(); ++k) {
                const std::string& key = tag.fields[k].first;
                bool plain = !key.empty();
                for (const char c : key) plain = plain && (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.' || c == '+');
                out += (k ? ", " : "") + (plain ? key : quote(key)) + ": " + toSnbt(tag.fields[k].second);
            }
            return out + "}";
        }
        case NbtTag::Type::ByteArray:
        case NbtTag::Type::IntArray:
        case NbtTag::Type::LongArray: {
            const char* kind = tag.type == NbtTag::Type::ByteArray ? "B" : tag.type == NbtTag::Type::IntArray ? "I" : "L";
            const char* suffix = tag.type == NbtTag::Type::ByteArray ? "B" : tag.type == NbtTag::Type::LongArray ? "L" : "";
            std::string out = std::string("[") + kind + ";";
            for (std::size_t k = 0; k < tag.numbers.size(); ++k) out += std::string(k ? ", " : " ") + std::to_string(tag.numbers[k]) + suffix;
            return out + "]";
        }
        default: return "END";
    }
}

double nbtNumber(const NbtTag& tag) {
    if (tag.isInteger()) return static_cast<double>(tag.integer);
    if (tag.type == NbtTag::Type::Float || tag.type == NbtTag::Type::Double) return tag.real;
    return 0.0;
}

bool nbtMatches(const NbtTag& pattern, const NbtTag& tag) {
    if (pattern.type == NbtTag::Type::Compound) {
        if (tag.type != NbtTag::Type::Compound) return false;
        for (const auto& [key, want] : pattern.fields) {
            const NbtTag* have = tag.get(key);
            if (have == nullptr || !nbtMatches(want, *have)) return false;
        }
        return true;
    }
    if (pattern.type == NbtTag::Type::List) {
        if (tag.type != NbtTag::Type::List) return false;
        if (pattern.items.empty()) return tag.items.empty();
        for (const NbtTag& want : pattern.items) {
            bool found = false;
            for (const NbtTag& have : tag.items) found = found || nbtMatches(want, have);
            if (!found) return false;
        }
        return true;
    }
    if (pattern.isNumber() && tag.isNumber()) return pattern.type == tag.type && nbtNumber(pattern) == nbtNumber(tag);
    if (pattern.type != tag.type) return false;
    if (pattern.type == NbtTag::Type::String) return pattern.text == tag.text;
    return pattern.numbers == tag.numbers;
}

std::optional<NbtPath> NbtPath::parse(std::string_view text, std::string* error) {
    NbtPath path;
    path.text_ = std::string(text);
    Reader r{text};
    bool first = true;
    while (r.i < text.size()) {
        const char c = text[r.i];
        Node node;
        if (c == '[') {
            ++r.i;
            r.skip();
            if (r.eat(']')) {
                node.kind = Node::Kind::AllElements;
            } else if (r.i < text.size() && text[r.i] == '{') {
                auto v = r.value();
                if (!v || !r.eat(']')) {
                    if (error != nullptr) *error = "Invalid NBT path element";
                    return std::nullopt;
                }
                node.kind = Node::Kind::MatchElement;
                node.pattern = std::move(*v);
            } else {
                const std::size_t start = r.i;
                while (r.i < text.size() && (std::isdigit(static_cast<unsigned char>(text[r.i])) || text[r.i] == '-')) ++r.i;
                node.kind = Node::Kind::Index;
                node.index = std::atoi(std::string(text.substr(start, r.i - start)).c_str());
                if (!r.eat(']')) {
                    if (error != nullptr) *error = "Invalid NBT path element";
                    return std::nullopt;
                }
            }
        } else if (c == '{') {
            auto v = r.value();
            if (!v) {
                if (error != nullptr) *error = "Invalid NBT path element";
                return std::nullopt;
            }
            node.kind = Node::Kind::MatchObject;
            node.pattern = std::move(*v);
        } else {
            if (!first) {
                if (c != '.') {
                    if (error != nullptr) *error = "Invalid NBT path element";
                    return std::nullopt;
                }
                ++r.i;
            }
            std::string key;
            if (r.i < text.size() && (text[r.i] == '"' || text[r.i] == '\'')) {
                auto q = r.quoted();
                if (!q) return std::nullopt;
                key = *q;
            } else {
                const std::size_t start = r.i;
                while (r.i < text.size() && text[r.i] != '.' && text[r.i] != '[' && text[r.i] != '{' && !std::isspace(static_cast<unsigned char>(text[r.i]))) ++r.i;
                key = std::string(text.substr(start, r.i - start));
            }
            if (key.empty()) {
                if (error != nullptr) *error = "Invalid NBT path element";
                return std::nullopt;
            }
            node.key = key;
        }
        path.nodes_.push_back(std::move(node));
        first = false;
    }
    if (path.nodes_.empty()) {
        if (error != nullptr) *error = "Invalid NBT path element";
        return std::nullopt;
    }
    return path;
}

namespace {
std::vector<NbtTag*> step(const NbtPath::Node& n, NbtTag* at, bool create, bool last) {
    std::vector<NbtTag*> out;
    using K = NbtPath::Node::Kind;
    switch (n.kind) {
        case K::Key:
            if (at->type != NbtTag::Type::Compound) {
                if (!create || at->type != NbtTag::Type::End) return out;
                *at = NbtTag::compound();
            }
            for (auto& [key, value] : at->fields) {
                if (key == n.key) return {&value};
            }
            if (create) {
                at->fields.emplace_back(n.key, last ? NbtTag{} : NbtTag::compound());
                out.push_back(&at->fields.back().second);
            }
            return out;
        case K::Index: {
            if (at->type != NbtTag::Type::List) return out;
            const int size = static_cast<int>(at->items.size()), k = n.index < 0 ? size + n.index : n.index;
            if (k >= 0 && k < size) out.push_back(&at->items[static_cast<std::size_t>(k)]);
            return out;
        }
        case K::AllElements:
            if (at->type == NbtTag::Type::List) {
                for (NbtTag& e : at->items) out.push_back(&e);
            }
            return out;
        case K::MatchElement:
            if (at->type == NbtTag::Type::List) {
                for (NbtTag& e : at->items) {
                    if (nbtMatches(n.pattern, e)) out.push_back(&e);
                }
            }
            return out;
        case K::MatchObject:
            if (nbtMatches(n.pattern, *at)) out.push_back(at);
            return out;
    }
    return out;
}
}  // namespace

std::vector<NbtTag*> NbtPath::get(NbtTag& root) const {
    std::vector<NbtTag*> at{&root};
    for (const Node& n : nodes_) {
        std::vector<NbtTag*> next;
        for (NbtTag* t : at) {
            for (NbtTag* r : step(n, t, false, false)) next.push_back(r);
        }
        at = std::move(next);
    }
    return at;
}

std::vector<NbtTag*> NbtPath::getOrCreate(NbtTag& root) const {
    std::vector<NbtTag*> at{&root};
    for (std::size_t k = 0; k < nodes_.size(); ++k) {
        std::vector<NbtTag*> next;
        for (NbtTag* t : at) {
            for (NbtTag* r : step(nodes_[k], t, true, k + 1 == nodes_.size())) next.push_back(r);
        }
        at = std::move(next);
    }
    return at;
}

int NbtPath::remove(NbtTag& root) const {
    if (nodes_.empty()) return 0;
    NbtPath parent = *this;
    const Node last = parent.nodes_.back();
    parent.nodes_.pop_back();
    std::vector<NbtTag*> owners = parent.nodes_.empty() ? std::vector<NbtTag*>{&root} : parent.get(root);
    int removed = 0;
    for (NbtTag* o : owners) {
        using K = Node::Kind;
        if (last.kind == K::Key && o->type == NbtTag::Type::Compound) {
            for (auto it = o->fields.begin(); it != o->fields.end(); ++it) {
                if (it->first == last.key) {
                    o->fields.erase(it);
                    ++removed;
                    break;
                }
            }
        } else if (o->type == NbtTag::Type::List) {
            const int size = static_cast<int>(o->items.size());
            for (int k = size - 1; k >= 0; --k) {
                const bool hit = last.kind == K::AllElements || (last.kind == K::Index && k == (last.index < 0 ? size + last.index : last.index)) ||
                                 (last.kind == K::MatchElement && nbtMatches(last.pattern, o->items[static_cast<std::size_t>(k)]));
                if (hit) {
                    o->items.erase(o->items.begin() + k);
                    ++removed;
                }
            }
        }
    }
    return removed;
}

}  // namespace falcon
