#pragma once

#include <algorithm>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <iosfwd>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace falcon {

// The numbers of an array tag, each in as many bytes (1, 2, 4 or 8) as the widest of them needs: a map's 16,384 colours or what a mob of a Minecraft world
// carries along took eight times their size. Read by value; written through push_back, insert, assign and set.
class NbtNumbers {
public:
    class Iterator {
    public:
        using iterator_category = std::random_access_iterator_tag;
        using value_type = std::int64_t;
        using difference_type = std::ptrdiff_t;
        using pointer = const std::int64_t*;
        using reference = std::int64_t;
        Iterator() = default;
        Iterator(const NbtNumbers* of, std::size_t at) : of_(of), at_(at) {}
        std::int64_t operator*() const { return (*of_)[at_]; }
        std::int64_t operator[](difference_type n) const { return (*of_)[at_ + static_cast<std::size_t>(n)]; }
        Iterator& operator++() { return ++at_, *this; }
        Iterator operator++(int) { return {of_, at_++}; }
        Iterator& operator--() { return --at_, *this; }
        Iterator operator--(int) { return {of_, at_--}; }
        Iterator& operator+=(difference_type n) { return at_ += static_cast<std::size_t>(n), *this; }
        Iterator& operator-=(difference_type n) { return at_ -= static_cast<std::size_t>(n), *this; }
        friend Iterator operator+(Iterator i, difference_type n) { return i += n; }
        friend Iterator operator+(difference_type n, Iterator i) { return i += n; }
        friend Iterator operator-(Iterator i, difference_type n) { return i -= n; }
        friend difference_type operator-(Iterator a, Iterator b) { return static_cast<difference_type>(a.at_) - static_cast<difference_type>(b.at_); }
        friend bool operator==(Iterator a, Iterator b) { return a.at_ == b.at_; }
        friend auto operator<=>(Iterator a, Iterator b) { return a.at_ <=> b.at_; }

    private:
        const NbtNumbers* of_ = nullptr;
        std::size_t at_ = 0;
    };
    using value_type = std::int64_t;
    using const_iterator = Iterator;

    NbtNumbers() = default;
    NbtNumbers(std::initializer_list<std::int64_t> v) { assign(v.begin(), v.end()); }
    NbtNumbers(const std::vector<std::int64_t>& v) { assign(v.begin(), v.end()); }

    [[nodiscard]] std::size_t size() const { return bytes_.size() >> shift_; }
    [[nodiscard]] bool empty() const { return bytes_.empty(); }
    [[nodiscard]] std::int64_t operator[](std::size_t i) const {
        switch (shift_) {
            case 0: return static_cast<std::int8_t>(bytes_[i]);
            case 1: return at<std::int16_t>(i);
            case 2: return at<std::int32_t>(i);
            default: return at<std::int64_t>(i);
        }
    }
    [[nodiscard]] Iterator begin() const { return {this, 0}; }
    [[nodiscard]] Iterator end() const { return {this, size()}; }
    [[nodiscard]] std::vector<std::int64_t> list() const { return {begin(), end()}; }
    void truncate(std::size_t n) {
        if (n < size()) bytes_.resize(n << shift_);
    }
    void clear() { bytes_.clear(), shift_ = 0; }
    void reserve(std::size_t n) { bytes_.reserve(n << shift_); }
    void set(std::size_t i, std::int64_t v) { fit(v), put(i, v); }
    void push_back(std::int64_t v) {
        fit(v);
        const std::size_t n = size();
        bytes_.resize(bytes_.size() + (std::size_t{1} << shift_));
        put(n, v);
    }
    template <class It>
    void append(It from, It to) {
        for (; from != to; ++from) push_back(static_cast<std::int64_t>(*from));
    }
    void append(std::initializer_list<std::int64_t> v) { append(v.begin(), v.end()); }
    template <class It>
    void assign(It from, It to) {
        clear();
        append(from, to);
        bytes_.shrink_to_fit();
    }
    friend bool operator==(const NbtNumbers& a, const NbtNumbers& b) { return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin()); }

private:
    template <class T>
    [[nodiscard]] std::int64_t at(std::size_t i) const {
        T v;
        std::memcpy(&v, bytes_.data() + i * sizeof(T), sizeof(T));
        return v;
    }
    void put(std::size_t i, std::int64_t v) {
        const auto one = [&](auto as) { std::memcpy(bytes_.data() + i * sizeof(as), &as, sizeof(as)); };
        switch (shift_) {
            case 0: one(static_cast<std::int8_t>(v)); break;
            case 1: one(static_cast<std::int16_t>(v)); break;
            case 2: one(static_cast<std::int32_t>(v)); break;
            default: one(v); break;
        }
    }
    void fit(std::int64_t v) {
        const unsigned needs = v == static_cast<std::int8_t>(v) ? 0 : v == static_cast<std::int16_t>(v) ? 1 : v == static_cast<std::int32_t>(v) ? 2 : 3;
        if (needs > shift_) widen(needs);
    }
    void widen(unsigned shift);

    std::vector<unsigned char> bytes_;
    unsigned char shift_ = 0;  // each is 1 << shift_ bytes
};

// One value of the reference game's NBT format (what `level.dat` and `.dat` files are made of).
struct NbtTag {
    enum class Type { End, Byte, Short, Int, Long, Float, Double, ByteArray, String, List, Compound, IntArray, LongArray };

    Type type = Type::End;
    std::int64_t integer = 0;                              // Byte, Short, Int, Long
    double real = 0.0;                                     // Float, Double
    std::string text;                                      // String
    std::vector<NbtTag> items;                             // List
    std::vector<std::pair<std::string, NbtTag>> fields;    // Compound, in file order
    NbtNumbers numbers;                                    // ByteArray, IntArray, LongArray

    [[nodiscard]] bool isInteger() const { return type >= Type::Byte && type <= Type::Long; }
    [[nodiscard]] bool isNumber() const { return isInteger() || type == Type::Float || type == Type::Double; }

    // Compound lookup; null if this is not a compound or has no such key.
    [[nodiscard]] const NbtTag* get(std::string_view key) const;
    // Typed lookups with the defaults the game uses for a missing or differently typed entry.
    [[nodiscard]] std::string getString(std::string_view key, const std::string& fallback = {}) const;
    [[nodiscard]] std::int64_t getInt(std::string_view key, std::int64_t fallback = 0) const;
    [[nodiscard]] double getDouble(std::string_view key, double fallback = 0.0) const;
    [[nodiscard]] bool getBool(std::string_view key, bool fallback = false) const;  // a nonzero byte
    [[nodiscard]] bool contains(std::string_view key) const { return get(key) != nullptr; }

    // ---- building tags (for writing files) ----
    [[nodiscard]] static NbtTag compound();
    [[nodiscard]] static NbtTag ofString(std::string value);
    // `type` is Byte, Short, Int or Long; the value is truncated to that width when written.
    [[nodiscard]] static NbtTag ofInteger(Type type, std::int64_t value);
    [[nodiscard]] static NbtTag ofBool(bool value) { return ofInteger(Type::Byte, value ? 1 : 0); }
    [[nodiscard]] static NbtTag ofList(std::vector<NbtTag> items);  // every item must have the same type
    // Adds (or replaces) a field of a compound and returns the compound, so calls can be chained.
    NbtTag& put(std::string key, NbtTag value);
    [[nodiscard]] bool operator==(const NbtTag&) const = default;
};

// Writes a whole NBT document: the type byte and name of the root, then the root's contents.
// Strings use Java's "modified UTF-8" (what the game reads back). The result is raw NBT; pass it
// to gzipStored() for a file the game accepts (level.dat, servers.dat's sibling .dat files).
[[nodiscard]] std::vector<unsigned char> serializeNbt(const NbtTag& root, std::string_view rootName = "");

// The CRC-32 that gzip and zip files carry; `before`: that of the bytes that came first.
[[nodiscard]] std::uint32_t crc32(const std::vector<unsigned char>& data, std::uint32_t before = 0);

// Wraps `data` in a gzip stream made of stored (uncompressed) deflate blocks. It is a valid gzip file
// for any reader (including Java's GZIPInputStream) and needs no compressor.
[[nodiscard]] std::vector<unsigned char> gzipStored(const std::vector<unsigned char>& data);

// gzipStored(serializeNbt(root)) written to `out` 32 KB at a time, never all in memory (a world's save is megabytes: the Wii's heap often
// has no piece that big).
void writeNbtGzip(std::ostream& out, const NbtTag& root, const std::vector<std::pair<std::string_view, const NbtTag*>>& more = {});

// Parses a whole NBT document (a named root tag, almost always a compound). Accepts the
// gzip-compressed form that the reference game writes as well as raw NBT. Nullopt if it is malformed.
[[nodiscard]] std::optional<NbtTag> parseNbt(const std::vector<unsigned char>& bytes);
// The same, but the root compound's list named `streamed` is not kept: each element goes to `each` as it is read (a structure template's
// blocks: its whole tree was a few MB at once on the Wii).
[[nodiscard]] std::optional<NbtTag> parseNbt(const std::vector<unsigned char>& bytes, std::string_view streamed, const std::function<void(NbtTag&&)>& each);

// What to read of a document that is not wanted whole (a chunk of a region file, of which light and heightmaps are the most).
struct NbtPart {
    // Whether a field is read; else it is passed over without being kept. depth 0: the root's fields, 2: those of a streamed list's elements, and so on in.
    std::function<bool(std::string_view name, int depth)> keep;
    std::string_view streamed;  // (as above)
    std::function<void(NbtTag&&)> each;
};
// Raw, gzip or zlib, told apart by their first bytes; a packed one is unpacked as it is read.
[[nodiscard]] std::optional<NbtTag> parseNbt(const unsigned char* data, std::size_t size, const NbtPart& part);

// Decompresses a gzip stream (the header is skipped; the length trailer is checked). Nullopt on error.
[[nodiscard]] std::optional<std::vector<unsigned char>> gunzip(const unsigned char* data, std::size_t size);

}  // namespace falcon
