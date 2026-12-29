#pragma once

#include "falcon/assets/nbt.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {

// SNBT, the text form of NBT that commands use (TagParser / SnbtPrinterTagVisitor): {a: 1b, b: [1, 2], c: "x"}, numbers with their
// suffixes (b s l f d; a plain whole number is an int, a plain decimal a double), true/false as bytes, [B; ..], [I; ..], [L; ..] arrays.
// nullopt (and `error`) for text that does not parse.
[[nodiscard]] std::optional<NbtTag> parseSnbt(std::string_view text, std::string* error = nullptr);
// The game's command output form: keys bare when they can be, "quoted" strings, suffixed numbers, ", " between entries.
[[nodiscard]] std::string toSnbt(const NbtTag& tag);

// NbtPathArgument: a.b, a[0], a[-1], a[], a[{k: v}], a{k: v}, "quoted key". Each step picks tags from those the last picked.
class NbtPath {
public:
    [[nodiscard]] static std::optional<NbtPath> parse(std::string_view text, std::string* error = nullptr);
    // The tags the path reaches (pointers into `root`).
    [[nodiscard]] std::vector<NbtTag*> get(NbtTag& root) const;
    // The tags at the path, made on the way (missing compounds, a list's [] given) where they can be; for setting.
    [[nodiscard]] std::vector<NbtTag*> getOrCreate(NbtTag& root) const;
    // Takes away what the path reaches; how many were.
    int remove(NbtTag& root) const;
    [[nodiscard]] const std::string& text() const { return text_; }
    [[nodiscard]] bool onlyKeys() const {  // a.b.c: one tag at most
        for (const Node& n : nodes_) {
            if (n.kind != Node::Kind::Key) return false;
        }
        return true;
    }
    [[nodiscard]] std::string firstKey() const { return !nodes_.empty() && nodes_[0].kind != Node::Kind::MatchObject ? nodes_[0].key : std::string(); }  // (empty: it may reach any)

    struct Node {
        enum class Kind { Key, Index, AllElements, MatchElement, MatchObject } kind = Kind::Key;
        std::string key;
        int index = 0;
        NbtTag pattern;  // (MatchElement / MatchObject)
    };

private:
    std::vector<Node> nodes_;
    std::string text_;
};

// NbtUtils.compareNbt: every entry of `pattern` is in `tag` (lists: each pattern element matches some element).
[[nodiscard]] bool nbtMatches(const NbtTag& pattern, const NbtTag& tag);
// A number tag's value as a double (0 for others).
[[nodiscard]] double nbtNumber(const NbtTag& tag);

}  // namespace falcon
