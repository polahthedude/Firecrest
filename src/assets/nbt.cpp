#include "falcon/assets/nbt.hpp"

#include <stb_image.h>  // declarations only; also provides the raw-deflate decoder we reuse

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <ostream>

namespace falcon {
namespace {

constexpr int kMaxDepth = 512;  // the game's own limit

// Java's "modified UTF-8" differs from UTF-8 in two ways: U+0000 is the two bytes C0 80, and a
// character above U+FFFF is written as its two UTF-16 surrogates, three bytes each.
std::string fromModifiedUtf8(const unsigned char* p, std::size_t n) {
    std::string out;
    out.reserve(n);
    const auto surrogateAt = [&](std::size_t i, unsigned& unit) {
        if (i + 2 >= n || p[i] != 0xED || (p[i + 1] & 0xC0) != 0x80 || (p[i + 2] & 0xC0) != 0x80) return false;
        unit = 0xD000u | ((p[i + 1] & 0x3Fu) << 6) | (p[i + 2] & 0x3Fu);
        return unit >= 0xD800 && unit <= 0xDFFF;
    };
    for (std::size_t i = 0; i < n;) {
        unsigned high = 0;
        unsigned low = 0;
        if (p[i] == 0xC0 && i + 1 < n && p[i + 1] == 0x80) {
            out.push_back('\0');
            i += 2;
        } else if (surrogateAt(i, high) && high <= 0xDBFF && surrogateAt(i + 3, low) && low >= 0xDC00) {
            const unsigned cp = 0x10000u + ((high - 0xD800u) << 10) + (low - 0xDC00u);
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            i += 6;
        } else {
            out.push_back(static_cast<char>(p[i++]));
        }
    }
    return out;
}

// Inflates a raw deflate stream a piece at a time, so a big file never needs a block of its whole size: 32 KB of what came before (deflate looks back
// that far) and up to 32 KB of new bytes.
class Inflater {
public:
    Inflater(const unsigned char* in, std::size_t size, std::size_t total) : in_(in), inEnd_(in + size), total_(total), out_(std::min(total, 2 * kWindow) + kLongest) {}

    [[nodiscard]] const unsigned char* data() const { return out_.data(); }
    [[nodiscard]] std::size_t end() const { return end_; }  // the bytes of data() that are filled

    // More bytes after the ones from `from` on, which move to the front with the window. Returns where `from` lies now; ok() tells of a broken stream.
    std::size_t more(std::size_t from) {
        if (const std::size_t keep = std::min(from, end_ > kWindow ? end_ - kWindow : 0); keep > 0) {
            std::memmove(out_.data(), out_.data() + keep, end_ - keep);
            end_ -= keep;
            from -= keep;
        }
        const std::size_t before = end_;
        while (ok_ && !done_ && end_ + kLongest <= out_.size()) ok_ = step();
        made_ += end_ - before;
        if (made_ > total_) ok_ = false;
        return from;
    }
    [[nodiscard]] std::size_t total() const { return total_; }
    [[nodiscard]] bool ok() const { return ok_; }
    [[nodiscard]] bool done() const { return done_; }
    [[nodiscard]] bool whole() const { return ok_ && done_ && made_ == total_; }

private:
    static constexpr std::size_t kWindow = 32768, kLongest = 258;
    struct Codes {
        std::array<std::uint16_t, 512> fast{};   // by the next 9 bits: symbol << 4 | length, 0 for a longer code
        std::array<std::uint16_t, 16> count{};   // codes of each length
        std::array<std::uint16_t, 288> symbol{};  // in the order of their codes
        bool build(const std::uint8_t* lengths, int n) {
            count.fill(0);
            fast.fill(0);
            for (int i = 0; i < n; ++i) ++count[lengths[i]];
            count[0] = 0;
            std::array<std::uint16_t, 16> next{}, code{};
            int left = 1;
            for (std::size_t l = 1; l < 16; ++l) {
                left = left * 2 - count[l];
                if (left < 0) return false;  // (more codes than fit)
                next[l] = static_cast<std::uint16_t>(next[l - 1] + count[l - 1]);
                code[l] = static_cast<std::uint16_t>((code[l - 1] + count[l - 1]) << 1);
            }
            for (int i = 0; i < n; ++i) {
                const unsigned l = lengths[i];
                if (l == 0) continue;
                symbol[next[l]++] = static_cast<std::uint16_t>(i);
                unsigned reversed = 0;
                for (unsigned b = 0, c = code[l]++; b < l; ++b, c >>= 1) reversed = reversed << 1 | (c & 1);
                if (l <= 9) {
                    for (unsigned at = reversed; at < 512; at += 1u << l) fast[at] = static_cast<std::uint16_t>(i << 4 | static_cast<int>(l));
                }
            }
            return true;
        }
    };

    void fill() {
        while (bits_ <= 24) {
            if (in_ < inEnd_) hold_ |= static_cast<std::uint32_t>(*in_++) << bits_;
            else ++past_;
            bits_ += 8;
        }
    }
    unsigned take(unsigned n) {  // (n <= 16)
        fill();
        const unsigned v = hold_ & ((1u << n) - 1);
        hold_ >>= n;
        bits_ -= n;
        return v;
    }
    int decode(const Codes& c) {  // -1: no such code
        fill();
        if (const unsigned f = c.fast[hold_ & 511]; f != 0) {
            hold_ >>= f & 15;
            bits_ -= f & 15;
            return static_cast<int>(f >> 4);
        }
        int code = 0, first = 0, index = 0;
        std::uint32_t h = hold_;
        for (unsigned l = 1; l < 16; ++l, h >>= 1) {
            code |= static_cast<int>(h & 1);
            const int n = c.count[l];
            if (code - n < first) {
                hold_ >>= l;
                bits_ -= l;
                return c.symbol[static_cast<std::size_t>(index + code - first)];
            }
            index += n;
            first = (first + n) << 1;
            code <<= 1;
        }
        return -1;
    }

    bool header() {
        last_ = take(1) != 0;
        const unsigned type = take(2);
        if (type == 0) {
            take(bits_ & 7);
            stored_ = take(16);
            if ((stored_ ^ 0xFFFF) != take(16)) return false;
            mode_ = Mode::Stored;
            return true;
        }
        if (type == 3) return false;
        mode_ = Mode::Codes;
        std::array<std::uint8_t, 320> lengths{};
        if (type == 1) {
            for (std::size_t i = 0; i < 288; ++i) lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            literals_.build(lengths.data(), 288);
            std::fill_n(lengths.begin(), 30, std::uint8_t{5});
            return distances_.build(lengths.data(), 30);
        }
        const int literals = static_cast<int>(take(5)) + 257, distances = static_cast<int>(take(5)) + 1, sizes = static_cast<int>(take(4)) + 4;
        if (literals > 286 || distances > 30) return false;
        static constexpr std::array<std::uint8_t, 19> kOrder = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        for (int i = 0; i < sizes; ++i) lengths[kOrder[static_cast<std::size_t>(i)]] = static_cast<std::uint8_t>(take(3));
        if (!literals_.build(lengths.data(), 19)) return false;
        lengths.fill(0);
        for (int i = 0; i < literals + distances;) {
            const int s = decode(literals_);
            if (s < 0) return false;
            if (s < 16) {
                lengths[static_cast<std::size_t>(i++)] = static_cast<std::uint8_t>(s);
                continue;
            }
            if (s == 16 && i == 0) return false;
            const std::uint8_t value = s == 16 ? lengths[static_cast<std::size_t>(i - 1)] : std::uint8_t{0};
            const int times = s == 16 ? 3 + static_cast<int>(take(2)) : s == 17 ? 3 + static_cast<int>(take(3)) : 11 + static_cast<int>(take(7));
            if (i + times > literals + distances) return false;
            std::fill_n(lengths.begin() + i, times, value);
            i += times;
        }
        return literals_.build(lengths.data(), literals) && distances_.build(lengths.data() + literals, distances);
    }

    // One block header, one run of stored bytes, or one symbol: at most kLongest bytes.
    bool step() {
        if (past_ > 8) return false;  // (reading on after the end)
        if (mode_ == Mode::Header) return header();
        if (mode_ == Mode::Stored) {
            const unsigned n = std::min<unsigned>(stored_, kLongest);
            for (unsigned i = 0; i < n; ++i) out_[end_++] = static_cast<unsigned char>(take(8));
            stored_ -= n;
            return stored_ > 0 || endBlock();
        }
        const int s = decode(literals_);
        if (s < 0) return false;
        if (s < 256) {
            out_[end_++] = static_cast<unsigned char>(s);
            return true;
        }
        if (s == 256) return endBlock();
        static constexpr std::array<std::uint16_t, 29> kLength = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static constexpr std::array<std::uint8_t, 29> kLengthBits = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        if (s > 285) return false;
        const std::size_t l = static_cast<std::size_t>(s - 257);
        const std::size_t length = kLength[l] + take(kLengthBits[l]);
        const int d = decode(distances_);
        if (d < 0 || d > 29) return false;
        const unsigned extra = d < 4 ? 0u : static_cast<unsigned>(d) / 2 - 1;
        const std::size_t distance = (d < 4 ? static_cast<std::size_t>(d) : (2u + (static_cast<unsigned>(d) & 1)) << extra) + 1 + take(extra);
        if (distance > end_) return false;
        for (std::size_t i = 0; i < length; ++i, ++end_) out_[end_] = out_[end_ - distance];
        return true;
    }
    bool endBlock() {
        mode_ = Mode::Header;
        done_ = last_;
        return !done_ || past_ * 8 <= bits_;  // (no bit used that the stream does not have)
    }

    enum class Mode : std::uint8_t { Header, Stored, Codes };
    const unsigned char* in_;
    const unsigned char* inEnd_;
    std::size_t total_, made_ = 0, end_ = 0;
    std::vector<unsigned char> out_;
    Codes literals_, distances_;
    std::uint32_t hold_ = 0;
    unsigned bits_ = 0, past_ = 0, stored_ = 0;
    Mode mode_ = Mode::Header;
    bool last_ = false, done_ = false, ok_ = true;
};

// Big-endian reader over a byte range, or over what an Inflater makes; every read reports failure instead of running past the end.
class Reader {
public:
    Reader(const unsigned char* data, std::size_t size) : data_(data), end_(size), left_(size) {}
    Reader(Inflater& from, std::size_t total) : data_(from.data()), end_(0), left_(total), from_(&from) {}

    [[nodiscard]] std::size_t remaining() const { return left_; }

    std::string_view streamed;                         // parseNbt's list that goes to `each` instead of being kept
    const std::function<void(NbtTag&&)>* each = nullptr;
    const std::function<bool(std::string_view, int)>* keep = nullptr;  // NbtPart::keep; null: all of it

    bool skip(std::uint64_t n) {
        if (left_ < n) return false;
        while (n > 0) {
            if (end_ == pos_ && !have(1)) return false;
            const std::size_t some = static_cast<std::size_t>(std::min<std::uint64_t>(n, end_ - pos_));
            pos_ += some, left_ -= some, n -= some;
        }
        return true;
    }

    bool u8(std::uint8_t& out) {
        return raw(out);
    }
    bool u16(std::uint16_t& out) { return raw(out); }
    bool i16(std::int16_t& out) {
        std::uint16_t v = 0;
        if (!raw(v)) return false;
        out = static_cast<std::int16_t>(v);
        return true;
    }
    bool i32(std::int32_t& out) {
        std::uint32_t v = 0;
        if (!raw(v)) return false;
        out = static_cast<std::int32_t>(v);
        return true;
    }
    bool i64(std::int64_t& out) {
        std::uint64_t v = 0;
        if (!raw(v)) return false;
        out = static_cast<std::int64_t>(v);
        return true;
    }
    bool f32(double& out) {
        std::uint32_t v = 0;
        if (!raw(v)) return false;
        float f = 0.0f;
        std::memcpy(&f, &v, sizeof(f));
        out = static_cast<double>(f);
        return true;
    }
    bool f64(double& out) {
        std::uint64_t v = 0;
        if (!raw(v)) return false;
        std::memcpy(&out, &v, sizeof(out));
        return true;
    }
    bool string(std::string& out) {
        std::uint16_t length = 0;
        if (!raw(length) || left_ < length) return false;
        if (end_ - pos_ >= length || have(length)) {
            out = fromModifiedUtf8(data_ + pos_, length);
            pos_ += length;
            left_ -= length;
            return true;
        }
        std::string whole;  // (longer than a piece)
        for (std::size_t n = length; n > 0;) {
            if (!have(1)) return false;
            const std::size_t some = std::min(n, end_ - pos_);
            whole.append(reinterpret_cast<const char*>(data_ + pos_), some);
            pos_ += some;
            left_ -= some;
            n -= some;
        }
        out = fromModifiedUtf8(reinterpret_cast<const unsigned char*>(whole.data()), whole.size());
        return true;
    }

private:
    template <class T>
    bool raw(T& out) {
        if (left_ < sizeof(T) || !have(sizeof(T))) return false;
        T v = 0;
        for (std::size_t i = 0; i < sizeof(T); ++i) v = static_cast<T>((v << 8) | data_[pos_ + i]);
        pos_ += sizeof(T);
        left_ -= sizeof(T);
        out = v;
        return true;
    }
    // Whether n bytes lie at pos_ in one piece.
    bool have(std::size_t n) {
        while (end_ - pos_ < n) {
            if (from_ == nullptr || !from_->ok() || from_->done()) return false;
            const std::size_t before = end_ - pos_;
            pos_ = from_->more(pos_);
            end_ = from_->end();
            if (end_ - pos_ == before && !from_->done()) return false;  // (full: n is more than a piece)
        }
        return from_ == nullptr || from_->ok();
    }

    const unsigned char* data_;
    std::size_t end_;       // of the bytes at data_
    std::size_t pos_ = 0;
    std::size_t left_;      // to the end of it all
    Inflater* from_ = nullptr;
};

bool readPayload(Reader& in, NbtTag::Type type, NbtTag& out, int depth);

// Reads the elements of an array tag: `bytesPer` is 1, 4 or 8.
bool readNumbers(Reader& in, std::size_t bytesPer, NbtTag& out) {
    std::int32_t count = 0;
    if (!in.i32(count) || count < 0 || in.remaining() / bytesPer < static_cast<std::size_t>(count)) return false;
    out.numbers.reserve(static_cast<std::size_t>(in.keep != nullptr ? std::min(count, 4096) : count));  // (a zlib stream does not say its length: a broken count takes no memory)
    for (std::int32_t i = 0; i < count; ++i) {
        std::int64_t v = 0;
        if (bytesPer == 1) {
            std::uint8_t b = 0;
            if (!in.u8(b)) return false;
            v = static_cast<std::int8_t>(b);
        } else if (bytesPer == 4) {
            std::int32_t n = 0;
            if (!in.i32(n)) return false;
            v = n;
        } else if (!in.i64(v)) {
            return false;
        }
        out.numbers.push_back(v);
    }
    return true;
}

// Passes over a tag.
bool skipPayload(Reader& in, NbtTag::Type type, int depth) {
    if (depth > kMaxDepth) return false;
    std::int32_t count = 0;
    std::uint16_t length = 0;
    std::uint8_t child = 0;
    switch (type) {
        case NbtTag::Type::Byte: return in.skip(1);
        case NbtTag::Type::Short: return in.skip(2);
        case NbtTag::Type::Int:
        case NbtTag::Type::Float: return in.skip(4);
        case NbtTag::Type::Long:
        case NbtTag::Type::Double: return in.skip(8);
        case NbtTag::Type::String: return in.u16(length) && in.skip(length);
        case NbtTag::Type::ByteArray: return in.i32(count) && count >= 0 && in.skip(static_cast<std::uint64_t>(count));
        case NbtTag::Type::IntArray: return in.i32(count) && count >= 0 && in.skip(static_cast<std::uint64_t>(count) * 4);
        case NbtTag::Type::LongArray: return in.i32(count) && count >= 0 && in.skip(static_cast<std::uint64_t>(count) * 8);
        case NbtTag::Type::List:
            if (!in.u8(child) || !in.i32(count) || count < 0 || child > 12 || (count > 0 && child == 0)) return false;
            for (std::int32_t i = 0; i < count; ++i)
                if (!skipPayload(in, static_cast<NbtTag::Type>(child), depth + 1)) return false;
            return true;
        case NbtTag::Type::Compound:
            for (;;) {
                if (!in.u8(child) || child > 12) return false;
                if (child == 0) return true;
                if (!in.u16(length) || !in.skip(length) || !skipPayload(in, static_cast<NbtTag::Type>(child), depth + 1)) return false;
            }
        case NbtTag::Type::End: return false;
    }
    return false;
}

bool readPayload(Reader& in, NbtTag::Type type, NbtTag& out, int depth) {
    if (depth > kMaxDepth) return false;
    out.type = type;
    switch (type) {
        case NbtTag::Type::Byte: {
            std::uint8_t v = 0;
            if (!in.u8(v)) return false;
            out.integer = static_cast<std::int8_t>(v);
            return true;
        }
        case NbtTag::Type::Short: {
            std::int16_t v = 0;
            if (!in.i16(v)) return false;
            out.integer = v;
            return true;
        }
        case NbtTag::Type::Int: {
            std::int32_t v = 0;
            if (!in.i32(v)) return false;
            out.integer = v;
            return true;
        }
        case NbtTag::Type::Long: return in.i64(out.integer);
        case NbtTag::Type::Float: return in.f32(out.real);
        case NbtTag::Type::Double: return in.f64(out.real);
        case NbtTag::Type::String: return in.string(out.text);
        case NbtTag::Type::ByteArray: return readNumbers(in, 1, out);
        case NbtTag::Type::IntArray: return readNumbers(in, 4, out);
        case NbtTag::Type::LongArray: return readNumbers(in, 8, out);
        case NbtTag::Type::List: {
            std::uint8_t elementType = 0;
            std::int32_t count = 0;
            if (!in.u8(elementType) || !in.i32(count) || count < 0 || elementType > 12) return false;
            if (count > 0 && elementType == 0) return false;
            // Every element takes at least one byte except empty compounds' end tags, so this
            // keeps a corrupt count from reserving gigabytes.
            if (static_cast<std::size_t>(count) > in.remaining()) return false;
            const auto wanted = static_cast<std::size_t>(count);
            out.items.resize(in.keep != nullptr ? std::min<std::size_t>(wanted, 4096) : wanted);  // (as readNumbers)
            for (std::size_t i = 0; i < wanted; ++i) {
                if (i == out.items.size()) out.items.resize(std::min(wanted, i * 2));
                if (!readPayload(in, static_cast<NbtTag::Type>(elementType), out.items[i], depth + 1)) return false;
            }
            return true;
        }
        case NbtTag::Type::Compound: {
            for (;;) {
                std::uint8_t childType = 0;
                if (!in.u8(childType) || childType > 12) return false;
                if (childType == 0) return true;  // End
                std::string name;
                if (!in.string(name)) return false;
                if (in.keep != nullptr && !(*in.keep)(name, depth)) {
                    if (!skipPayload(in, static_cast<NbtTag::Type>(childType), depth + 1)) return false;
                    continue;
                }
                if (depth == 0 && in.each != nullptr && childType == static_cast<std::uint8_t>(NbtTag::Type::List) && name == in.streamed) {
                    std::uint8_t elementType = 0;
                    std::int32_t count = 0;
                    if (!in.u8(elementType) || !in.i32(count) || count < 0 || elementType > 12 || (count > 0 && elementType == 0)) return false;
                    for (std::int32_t i = 0; i < count; ++i) {
                        NbtTag element;
                        if (!readPayload(in, static_cast<NbtTag::Type>(elementType), element, depth + 2)) return false;
                        (*in.each)(std::move(element));
                    }
                    continue;
                }
                NbtTag child;
                if (!readPayload(in, static_cast<NbtTag::Type>(childType), child, depth + 1)) return false;
                out.fields.emplace_back(std::move(name), std::move(child));
            }
        }
        case NbtTag::Type::End: return false;
    }
    return false;
}

}  // namespace

void NbtNumbers::widen(unsigned shift) {
    NbtNumbers wide;
    wide.shift_ = static_cast<unsigned char>(shift);
    wide.reserve(std::max(size() + 1, bytes_.capacity() >> shift_));
    wide.bytes_.resize(size() << shift);
    for (std::size_t i = 0; i < size(); ++i) wide.put(i, (*this)[i]);
    *this = std::move(wide);
}

const NbtTag* NbtTag::get(std::string_view key) const {
    if (type != Type::Compound) return nullptr;
    for (const auto& [name, value] : fields) {
        if (name == key) return &value;
    }
    return nullptr;
}

std::string NbtTag::getString(std::string_view key, const std::string& fallback) const {
    const NbtTag* tag = get(key);
    return tag != nullptr && tag->type == Type::String ? tag->text : fallback;
}

std::int64_t NbtTag::getInt(std::string_view key, std::int64_t fallback) const {
    const NbtTag* tag = get(key);
    if (tag == nullptr || !tag->isNumber()) return fallback;
    return tag->isInteger() ? tag->integer : static_cast<std::int64_t>(tag->real);
}

double NbtTag::getDouble(std::string_view key, double fallback) const {
    const NbtTag* tag = get(key);
    if (tag == nullptr || !tag->isNumber()) return fallback;
    return tag->isInteger() ? static_cast<double>(tag->integer) : tag->real;
}

bool NbtTag::getBool(std::string_view key, bool fallback) const {
    const NbtTag* tag = get(key);
    if (tag == nullptr || !tag->isNumber()) return fallback;
    return getInt(key) != 0;
}

namespace {
struct GzipBody {
    const unsigned char* deflate;
    std::size_t size, inflated;
};
std::optional<GzipBody> gzipBody(const unsigned char* data, std::size_t size) {
    // Header: 1f 8b, method 8, flags, mtime(4), extra flags, OS; then optional fields.
    if (size < 18 || data[0] != 0x1f || data[1] != 0x8b || data[2] != 8) return std::nullopt;
    const unsigned flags = data[3];
    std::size_t pos = 10;
    if ((flags & 0x04) != 0) {  // FEXTRA
        if (pos + 2 > size) return std::nullopt;
        pos += 2 + (static_cast<std::size_t>(data[pos]) | (static_cast<std::size_t>(data[pos + 1]) << 8));
    }
    for (const unsigned zeroTerminated : {0x08u, 0x10u}) {  // FNAME, FCOMMENT
        if ((flags & zeroTerminated) == 0) continue;
        while (pos < size && data[pos] != 0) ++pos;
        ++pos;
    }
    if ((flags & 0x02) != 0) pos += 2;  // FHCRC
    if (pos + 8 > size) return std::nullopt;

    const std::size_t deflateSize = size - pos - 8;  // the last 8 bytes are CRC32 and ISIZE
    const unsigned char* trailer = data + size - 4;  // ISIZE: the uncompressed length mod 2^32
    const std::uint32_t isize = static_cast<std::uint32_t>(trailer[0]) | (static_cast<std::uint32_t>(trailer[1]) << 8) |
                                (static_cast<std::uint32_t>(trailer[2]) << 16) | (static_cast<std::uint32_t>(trailer[3]) << 24);
    if (isize / 1032 > deflateSize || isize > 0x7FFFFFFFu) return std::nullopt;  // (deflate makes a byte into 1032 at most: a broken length takes no memory)
    return GzipBody{data + pos, deflateSize, isize};
}
}  // namespace

std::optional<std::vector<unsigned char>> gunzip(const unsigned char* data, std::size_t size) {
    const auto body = gzipBody(data, size);
    if (!body) return std::nullopt;
    // (straight into a block of its size. Let to grow and then copied, a 256 KB template wanted 1 MB on the way, and lost half of it when the copy found no
    // room: three times in 200 s under the Ice Caves on the Wii, 2026-12-23)
    std::vector<unsigned char> out(body->inflated);
    if (stbi_zlib_decode_noheader_buffer(reinterpret_cast<char*>(out.data()), static_cast<int>(out.size()), reinterpret_cast<const char*>(body->deflate), static_cast<int>(body->size)) !=
        static_cast<int>(out.size())) return std::nullopt;
    return out;
}

namespace {
std::optional<NbtTag> parse(const unsigned char* bytes, std::size_t size, std::string_view streamed, const std::function<void(NbtTag&&)>* each,
                            const std::function<bool(std::string_view, int)>* keep = nullptr) {
    // A compressed one is inflated as it is read: as one block, the trial chambers' biggest rooms wanted 687 KB in one piece, which the Wii did not have with
    // 14 MB free in smaller ones, and every chunk under them asked again (18,001 times in 20 minutes on the real Wii, 2026-12-23).
    std::unique_ptr<Inflater> inflater;  // (not on the stack: 66 KB of buffer aside, its tables are 3 KB)
    bool sized = false;
    if (size >= 2 && bytes[0] == 0x1f && bytes[1] == 0x8b) {
        const auto body = gzipBody(bytes, size);
        if (!body) return std::nullopt;
        inflater = std::make_unique<Inflater>(body->deflate, body->size, body->inflated);
        sized = true;
    } else if (keep != nullptr && size > 2 && (bytes[0] & 15) == 8 && (bytes[0] << 8 | bytes[1]) % 31 == 0 && (bytes[1] & 32) == 0) {  // (zlib; NBT itself begins with a type, 10)
        inflater = std::make_unique<Inflater>(bytes + 2, size - 2, std::size_t{64} << 20);
    }

    Reader in = inflater ? Reader(*inflater, inflater->total()) : Reader(bytes, size);
    in.keep = keep;
    in.streamed = streamed;
    in.each = each;
    std::uint8_t rootType = 0;
    std::string rootName;
    if (!in.u8(rootType) || rootType == 0 || rootType > 12 || !in.string(rootName)) return std::nullopt;
    NbtTag root;
    if (!readPayload(in, static_cast<NbtTag::Type>(rootType), root, 0)) return std::nullopt;
    if (sized) {
        while (inflater->ok() && !inflater->done()) (void)inflater->more(inflater->end());
        if (!inflater->whole()) return std::nullopt;
    }
    return root;
}

}  // namespace

std::optional<NbtTag> parseNbt(const std::vector<unsigned char>& bytes) { return parse(bytes.data(), bytes.size(), {}, nullptr); }

std::optional<NbtTag> parseNbt(const std::vector<unsigned char>& bytes, std::string_view streamed, const std::function<void(NbtTag&&)>& each) {
    return parse(bytes.data(), bytes.size(), streamed, &each);
}

std::optional<NbtTag> parseNbt(const unsigned char* data, std::size_t size, const NbtPart& part) {
    return parse(data, size, part.streamed, part.each ? &part.each : nullptr, &part.keep);
}

// ---- writing ------------------------------------------------------------------------------

NbtTag NbtTag::compound() {
    NbtTag tag;
    tag.type = Type::Compound;
    return tag;
}

NbtTag NbtTag::ofString(std::string value) {
    NbtTag tag;
    tag.type = Type::String;
    tag.text = std::move(value);
    return tag;
}

NbtTag NbtTag::ofInteger(Type type, std::int64_t value) {
    NbtTag tag;
    tag.type = type;
    tag.integer = value;
    return tag;
}

NbtTag NbtTag::ofList(std::vector<NbtTag> items) {
    NbtTag tag;
    tag.type = Type::List;
    tag.items = std::move(items);
    return tag;
}

NbtTag& NbtTag::put(std::string key, NbtTag value) {
    for (auto& [name, existing] : fields) {
        if (name == key) {
            existing = std::move(value);
            return *this;
        }
    }
    fields.emplace_back(std::move(key), std::move(value));
    return *this;
}

namespace {

class Writer {
public:
    std::vector<unsigned char> bytes;
    std::function<void(std::vector<unsigned char>&)> full;  // (writeNbtGzip) takes the bytes so far whenever there are 32 KB of them

    void u8(unsigned v) { bytes.push_back(static_cast<unsigned char>(v)); }
    template <class T>
    void big(T v) {  // big-endian, `sizeof(T)` bytes
        for (int shift = static_cast<int>(sizeof(T)) * 8 - 8; shift >= 0; shift -= 8) {
            bytes.push_back(static_cast<unsigned char>((static_cast<std::uint64_t>(v) >> shift) & 0xFF));
        }
        if (full && bytes.size() >= 32768) full(bytes);
    }
    // u16 length + modified UTF-8. Anything longer than the format allows is cut (the game would
    // refuse to write it at all).
    void string(std::string_view utf8) {
        std::string encoded;
        encoded.reserve(utf8.size());
        for (std::size_t i = 0; i < utf8.size();) {
            const unsigned char c = static_cast<unsigned char>(utf8[i]);
            std::size_t len = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 1;
            if (i + len > utf8.size()) len = 1;
            if (c == 0) {
                encoded += "\xC0\x80";
            } else if (len == 4) {
                const unsigned cp = ((c & 0x07u) << 18) | ((static_cast<unsigned char>(utf8[i + 1]) & 0x3Fu) << 12) |
                                    ((static_cast<unsigned char>(utf8[i + 2]) & 0x3Fu) << 6) |
                                    (static_cast<unsigned char>(utf8[i + 3]) & 0x3Fu);
                const unsigned v = cp - 0x10000u;
                for (const unsigned unit : {0xD800u + (v >> 10), 0xDC00u + (v & 0x3FFu)}) {
                    encoded.push_back(static_cast<char>(0xE0 | (unit >> 12)));
                    encoded.push_back(static_cast<char>(0x80 | ((unit >> 6) & 0x3F)));
                    encoded.push_back(static_cast<char>(0x80 | (unit & 0x3F)));
                }
            } else {
                encoded.append(utf8.substr(i, len));
            }
            i += len;
        }
        if (encoded.size() > 0xFFFF) encoded.resize(0xFFFF);
        big<std::uint16_t>(static_cast<std::uint16_t>(encoded.size()));
        bytes.insert(bytes.end(), encoded.begin(), encoded.end());
    }
};

void writePayload(Writer& out, const NbtTag& tag) {
    switch (tag.type) {
        case NbtTag::Type::Byte: out.big<std::uint8_t>(static_cast<std::uint8_t>(tag.integer)); break;
        case NbtTag::Type::Short: out.big<std::uint16_t>(static_cast<std::uint16_t>(tag.integer)); break;
        case NbtTag::Type::Int: out.big<std::uint32_t>(static_cast<std::uint32_t>(tag.integer)); break;
        case NbtTag::Type::Long: out.big<std::uint64_t>(static_cast<std::uint64_t>(tag.integer)); break;
        case NbtTag::Type::Float: {
            const float f = static_cast<float>(tag.real);
            std::uint32_t bits = 0;
            std::memcpy(&bits, &f, sizeof(bits));
            out.big<std::uint32_t>(bits);
            break;
        }
        case NbtTag::Type::Double: {
            std::uint64_t bits = 0;
            std::memcpy(&bits, &tag.real, sizeof(bits));
            out.big<std::uint64_t>(bits);
            break;
        }
        case NbtTag::Type::String: out.string(tag.text); break;
        case NbtTag::Type::ByteArray:
            out.big<std::uint32_t>(static_cast<std::uint32_t>(tag.numbers.size()));
            for (const std::int64_t v : tag.numbers) out.big<std::uint8_t>(static_cast<std::uint8_t>(v));
            break;
        case NbtTag::Type::IntArray:
            out.big<std::uint32_t>(static_cast<std::uint32_t>(tag.numbers.size()));
            for (const std::int64_t v : tag.numbers) out.big<std::uint32_t>(static_cast<std::uint32_t>(v));
            break;
        case NbtTag::Type::LongArray:
            out.big<std::uint32_t>(static_cast<std::uint32_t>(tag.numbers.size()));
            for (const std::int64_t v : tag.numbers) out.big<std::uint64_t>(static_cast<std::uint64_t>(v));
            break;
        case NbtTag::Type::List:
            out.u8(tag.items.empty() ? 0u : static_cast<unsigned>(tag.items.front().type));
            out.big<std::uint32_t>(static_cast<std::uint32_t>(tag.items.size()));
            for (const NbtTag& item : tag.items) writePayload(out, item);
            break;
        case NbtTag::Type::Compound:
            for (const auto& [name, child] : tag.fields) {
                out.u8(static_cast<unsigned>(child.type));
                out.string(name);
                writePayload(out, child);
            }
            out.u8(0);  // End
            break;
        case NbtTag::Type::End: break;
    }
}

}  // namespace

std::uint32_t crc32(const std::vector<unsigned char>& data, std::uint32_t before) {  // (`before`: of the bytes that came first)
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t n = 0; n < 256; ++n) {
            std::uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = (c & 1u) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[n] = c;
        }
        return t;
    }();
    std::uint32_t crc = before ^ 0xFFFFFFFFu;
    for (const unsigned char b : data) crc = table[(crc ^ b) & 0xFFu] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

namespace {

void littleEndian32(std::vector<unsigned char>& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<unsigned char>((v >> (8 * i)) & 0xFF));
}

}  // namespace

std::vector<unsigned char> serializeNbt(const NbtTag& root, std::string_view rootName) {
    Writer out;
    out.u8(static_cast<unsigned>(root.type));
    out.string(rootName);
    writePayload(out, root);
    return std::move(out.bytes);
}

std::vector<unsigned char> gzipStored(const std::vector<unsigned char>& data) {
    // Header: magic, method 8 (deflate), no flags, no timestamp, no extra flags, OS "unknown".
    std::vector<unsigned char> out = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 0xff};
    constexpr std::size_t kBlock = 0xFFFF;  // the most a stored block can hold
    std::size_t pos = 0;
    do {
        const std::size_t n = std::min(kBlock, data.size() - pos);
        const bool last = pos + n >= data.size();
        out.push_back(last ? 1 : 0);  // BFINAL, BTYPE = 00 (stored)
        out.push_back(static_cast<unsigned char>(n & 0xFF));
        out.push_back(static_cast<unsigned char>(n >> 8));
        out.push_back(static_cast<unsigned char>(~n & 0xFF));
        out.push_back(static_cast<unsigned char>((~n >> 8) & 0xFF));
        out.insert(out.end(), data.begin() + static_cast<std::ptrdiff_t>(pos),
                   data.begin() + static_cast<std::ptrdiff_t>(pos + n));
        pos += n;
    } while (pos < data.size());
    littleEndian32(out, crc32(data));
    littleEndian32(out, static_cast<std::uint32_t>(data.size()));
    return out;
}

void writeNbtGzip(std::ostream& out, const NbtTag& root, const std::vector<std::pair<std::string_view, const NbtTag*>>& more) {
    const auto put = [&out](const std::vector<unsigned char>& b) { out.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size())); };
    put({0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 0xff});  // (as gzipStored)
    std::uint32_t crc = 0, size = 0;
    const auto block = [&](std::vector<unsigned char>& b, bool last) {
        for (std::size_t pos = 0; pos < b.size() || last;) {  // (one long string may have put more than a block holds)
            const std::size_t n = std::min<std::size_t>(0xFFFF, b.size() - pos);
            const bool end = last && pos + n == b.size();
            put({static_cast<unsigned char>(end ? 1 : 0), static_cast<unsigned char>(n & 0xFF), static_cast<unsigned char>(n >> 8), static_cast<unsigned char>(~n & 0xFF),
                 static_cast<unsigned char>((~n >> 8) & 0xFF)});
            out.write(reinterpret_cast<const char*>(b.data() + pos), static_cast<std::streamsize>(n));
            pos += n;
            if (end) break;
        }
        crc = crc32(b, crc), size += static_cast<std::uint32_t>(b.size());
        b.clear();
    };
    Writer w;
    w.full = [&](std::vector<unsigned char>& b) { block(b, false); };
    w.u8(static_cast<unsigned>(root.type));
    w.string("");
    if (more.empty()) {
        writePayload(w, root);
    } else {
        const auto field = [&](std::string_view name, const NbtTag& value) {
            w.u8(static_cast<unsigned>(value.type));
            w.string(name);
            writePayload(w, value);
        };
        for (const auto& [name, value] : root.fields) field(name, value);
        for (const auto& [name, value] : more) field(name, *value);
        w.u8(0);  // End
    }
    block(w.bytes, true);
    std::vector<unsigned char> tail;
    littleEndian32(tail, crc);
    littleEndian32(tail, size);
    put(tail);
}

}  // namespace falcon
