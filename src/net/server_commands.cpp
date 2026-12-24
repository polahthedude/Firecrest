#include "falcon/net/server_commands.hpp"

#include "falcon/net/protocol_data.hpp"

namespace falcon::net {

namespace {

// The argument types by their number (the game's command_argument_type registry, 26.4.1): the ones that matter here.
constexpr int kGreedyString = 20;
constexpr int kMessage = 33;

// The least and the most of a number: which of them are there, then them.
template <typename Fn>
void skipBounds(Reader& r, Fn&& value) {
    const int flags = r.u8();
    if (flags & 1) value();
    if (flags & 2) value();
}

// Skips what an argument type says of itself (SerializableArgument.Type.streamCodec). Most have nothing; these are the ones that do.
bool skipProperties(Reader& r, int type) {
    switch (type) {
        case 11: skipBounds(r, [&] { r.f64(); }); break;            // double
        case 15: skipBounds(r, [&] { r.f32(); }); break;            // float
        case 24: case 58: skipBounds(r, [&] { r.i32(); }); break;   // integer, time
        case 29: skipBounds(r, [&] { r.i64(); }); break;            // long
        case 12: r.u8(); break;                                     // entity: one only, players only
        case 48: case 60: case 61: r.boolean(); break;              // score_holder: several; vec2, vec3: in the middle of the block
        case 7: case 8: case 30: case 31: case 32: case 50: r.varint(); break;  // context_float_provider, context_int_provider, loot_modifier, loot_predicate, loot_table, slot_source: where it is used
        case 43: case 45: case 46: (void)r.string(); break;         // resource, resource_or_tag, resource_selector: which registry
        case 41:                                                    // pattern: a regular expression, and what is said when it does not fit
            (void)r.string();
            if (r.boolean()) (void)readNetworkNbt(r);
            break;
        default: break;
    }
    return r.ok;
}

// Who suggests what an argument can be: the server, the sounds, the creatures, the post effects, or a list of words that is written out.
bool skipSuggestions(Reader& r) {
    if (r.varint() != 4) return r.ok;
    const int n = r.varint();
    for (int i = 0; i < n && r.ok; ++i) (void)r.string();
    return r.ok;
}

// The end of the word that starts at `at`: a space ends it, except inside quotes or brackets or braces.
std::size_t wordEnd(const std::string& s, std::size_t at) {
    int depth = 0;
    bool quoted = false;
    char quote = 0;
    for (std::size_t i = at; i < s.size(); ++i) {
        const char c = s[i];
        if (quoted) {
            if (c == '\\') ++i;
            else if (c == quote) quoted = false;
            continue;
        }
        if (c == '"' || c == '\'') {
            quoted = true;
            quote = c;
        } else if (c == '[' || c == '{') {
            ++depth;
        } else if (c == ']' || c == '}') {
            if (depth > 0) --depth;
        } else if (c == ' ' && depth == 0) {
            return i;
        }
    }
    return s.size();
}

}  // namespace

bool ServerCommands::read(Reader& r) {
    nodes_.clear();
    const int count = r.varint();
    if (!r.ok || count < 0 || count > 100000) return false;
    nodes_.resize(static_cast<std::size_t>(count));
    for (Node& node : nodes_) {
        const int flags = r.u8();
        node.kind = flags & 3;
        node.executable = (flags & 4) != 0;
        const int children = r.varint();
        if (!r.ok || children < 0 || children > count) {
            nodes_.clear();
            return false;
        }
        for (int i = 0; i < children; ++i) node.children.push_back(r.varint());
        if (flags & 8) node.redirect = r.varint();
        if (node.kind == 1 || node.kind == 2) node.name = r.string();
        if (node.kind == 2) {
            node.parser = r.varint();
            if (!skipProperties(r, node.parser) || ((flags & 0x10) != 0 && !skipSuggestions(r))) {
                nodes_.clear();
                return false;
            }
        }
        if (!r.ok) {
            nodes_.clear();
            return false;
        }
    }
    root_ = r.varint();
    if (!r.ok || root_ < 0 || root_ >= count || r.left() != 0) {  // (something left over: a layout that was read wrongly)
        nodes_.clear();
        return false;
    }
    return true;
}

bool ServerCommands::walk(int node, const std::string& text, std::size_t at, std::vector<SignableArgument>& out, int depth) const {
    if (depth > 64) return false;
    if (at >= text.size()) return true;  // nothing is left to match
    const Node& here = nodes_[static_cast<std::size_t>(node)];
    const std::vector<int>& children = here.redirect >= 0 && static_cast<std::size_t>(here.redirect) < nodes_.size() ? nodes_[static_cast<std::size_t>(here.redirect)].children : here.children;
    const std::size_t end = wordEnd(text, at);
    const std::string word = text.substr(at, end - at);
    const std::size_t next = end < text.size() ? end + 1 : text.size();
    for (const int c : children) {  // a literal that is this word comes first (as in Brigadier, which only looks at arguments when no literal fits)
        if (c < 0 || static_cast<std::size_t>(c) >= nodes_.size()) continue;
        const Node& child = nodes_[static_cast<std::size_t>(c)];
        if (child.kind == 1 && child.name == word) {
            std::vector<SignableArgument> found = out;
            if (walk(c, text, next, found, depth + 1)) {
                out = std::move(found);
                return true;
            }
        }
    }
    for (const int c : children) {
        if (c < 0 || static_cast<std::size_t>(c) >= nodes_.size()) continue;
        const Node& child = nodes_[static_cast<std::size_t>(c)];
        if (child.kind != 2) continue;
        if (child.parser == kMessage) {  // a message takes everything that is left, and that is what is signed
            out.push_back({child.name, text.substr(at)});
            return true;
        }
        if (child.parser == kGreedyString) return true;  // a greedy string: everything that is left, not signed
        std::vector<SignableArgument> found = out;
        if (walk(c, text, next, found, depth + 1)) {
            out = std::move(found);
            return true;
        }
    }
    return false;
}

std::vector<SignableArgument> ServerCommands::signableArguments(const std::string& command) const {
    std::vector<SignableArgument> out;
    if (nodes_.empty()) return out;
    if (!walk(root_, command, 0, out, 0)) out.clear();
    return out;
}

}  // namespace falcon::net
