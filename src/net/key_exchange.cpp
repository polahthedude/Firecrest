#include "falcon/net/key_exchange.hpp"

#include "falcon/net/crypto.hpp"

#include <algorithm>
#include <string_view>

namespace falcon::net {

namespace {

// A number modulo 2^255 - 19 in sixteen limbs of 16 bits, which may be out of range (or negative) between carries.
using Field = std::array<std::int64_t, 16>;

void carry(Field& f) {
    for (std::size_t i = 0; i < 16; ++i) {
        const std::int64_t over = f[i] >> 16;
        f[i] -= over * 65536;
        if (i < 15) f[i + 1] += over;
        else f[0] += 38 * over;  // (2^256 is 38)
    }
}

Field add(const Field& a, const Field& b) {
    Field r;
    for (std::size_t i = 0; i < 16; ++i) r[i] = a[i] + b[i];
    return r;
}

Field subtract(const Field& a, const Field& b) {
    Field r;
    for (std::size_t i = 0; i < 16; ++i) r[i] = a[i] - b[i];
    return r;
}

Field multiply(const Field& a, const Field& b) {
    std::array<std::int64_t, 31> t{};
    for (std::size_t i = 0; i < 16; ++i) {
        for (std::size_t j = 0; j < 16; ++j) t[i + j] += a[i] * b[j];
    }
    Field r;
    for (std::size_t i = 0; i < 16; ++i) r[i] = t[i] + (i < 15 ? 38 * t[i + 16] : 0);
    carry(r);
    carry(r);
    return r;
}

Field invert(const Field& a) {  // a^(p - 2)
    Field r = a;
    for (int bit = 253; bit >= 0; --bit) {
        r = multiply(r, r);
        if (bit != 2 && bit != 4) r = multiply(r, a);
    }
    return r;
}

// Swaps the two when `on` is 1, taking the same time either way.
void swapIf(std::int64_t on, Field& a, Field& b) {
    for (std::size_t i = 0; i < 16; ++i) {
        const std::int64_t t = -on & (a[i] ^ b[i]);
        a[i] ^= t;
        b[i] ^= t;
    }
}

Key32 pack(Field f) {
    for (int i = 0; i < 3; ++i) carry(f);
    for (int pass = 0; pass < 2; ++pass) {  // less p, twice, when that does not go under 0
        Field m = f;
        m[0] -= 0xFFED;
        for (std::size_t i = 1; i < 16; ++i) {
            m[i] -= (i < 15 ? 0xFFFF : 0x7FFF) + ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xFFFF;
        }
        const std::int64_t under = (m[15] >> 16) & 1;
        m[15] &= 0xFFFF;
        swapIf(1 - under, f, m);
    }
    Key32 out;
    for (std::size_t i = 0; i < 16; ++i) {
        out[2 * i] = static_cast<std::uint8_t>(f[i] & 0xFF);
        out[2 * i + 1] = static_cast<std::uint8_t>((f[i] >> 8) & 0xFF);
    }
    return out;
}

Bytes bytesOf(std::string_view s) { return Bytes(s.begin(), s.end()); }

template <typename T>
void append(Bytes& to, const T& from) {
    to.insert(to.end(), from.begin(), from.end());
}

std::string base32Hex(const Bytes& data) {
    static const char kDigits[] = "0123456789ABCDEFGHIJKLMNOPQRSTUV";
    std::string out;
    std::uint32_t held = 0;
    int bits = 0;
    for (const std::uint8_t b : data) {
        held = (held << 8) | b;
        for (bits += 8; bits >= 5; bits -= 5) out += kDigits[(held >> (bits - 5)) & 31];
    }
    return out;  // (only for whole groups of five bytes: no padding)
}

// java.util.Random's bytes, from a seed.
struct JavaRandom {
    std::uint64_t state;
    explicit JavaRandom(std::int64_t seed) : state((static_cast<std::uint64_t>(seed) ^ 0x5DEECE66Dull) & 0xFFFFFFFFFFFFull) {}
    std::array<std::uint8_t, 16> next16() {
        std::array<std::uint8_t, 16> out;
        for (std::size_t i = 0; i < 16; i += 4) {
            state = (state * 0x5DEECE66Dull + 0xB) & 0xFFFFFFFFFFFFull;
            const std::uint32_t n = static_cast<std::uint32_t>(state >> 16);
            for (std::size_t k = 0; k < 4; ++k) out[i + k] = static_cast<std::uint8_t>(n >> (8 * k));
        }
        return out;
    }
};

// SubjectPublicKeyInfo of a Curve25519 key: always these twelve bytes, then the key.
constexpr std::array<std::uint8_t, 12> kKeyHeader = {0x30, 0x2A, 0x30, 0x05, 0x06, 0x03, 0x2B, 0x65, 0x6E, 0x03, 0x21, 0x00};
// What the game puts behind the server's salt.
constexpr std::array<std::int64_t, 3> kSalt = {3195254534265565831, 8302438179253405948, 6794457759077931664};

}  // namespace

Key32 x25519(const Key32& scalar, const Key32& point) {
    Field x1{};
    for (std::size_t i = 0; i < 16; ++i) x1[i] = point[2 * i] | (point[2 * i + 1] << 8);
    x1[15] &= 0x7FFF;
    Field x2{1}, z2{}, x3 = x1, z3{1};
    const Field a24 = {0xDB41, 1};  // 121665
    std::int64_t swapped = 0;
    for (int t = 254; t >= 0; --t) {
        // (the lowest three bits and the highest count as 0, the one under it as 1)
        const std::int64_t bit = t < 3 ? 0 : t == 254 ? 1 : (scalar[static_cast<std::size_t>(t >> 3)] >> (t & 7)) & 1;
        swapIf(swapped ^ bit, x2, x3);
        swapIf(swapped ^ bit, z2, z3);
        swapped = bit;
        const Field a = add(x2, z2), b = subtract(x2, z2), aa = multiply(a, a), bb = multiply(b, b), e = subtract(aa, bb);
        const Field da = multiply(subtract(x3, z3), a), cb = multiply(add(x3, z3), b), sum = add(da, cb), apart = subtract(da, cb);
        x3 = multiply(sum, sum);
        z3 = multiply(x1, multiply(apart, apart));
        x2 = multiply(aa, bb);
        z2 = multiply(e, add(aa, multiply(a24, e)));
    }
    swapIf(swapped, x2, x3);
    swapIf(swapped, z2, z3);
    return pack(multiply(x2, invert(z2)));
}

Bytes hmacSha256(const Bytes& key, const Bytes& data) {
    Bytes block = key.size() > 64 ? sha256(key) : key;
    block.resize(64, 0);
    Bytes inner = block, outer = block;
    for (std::uint8_t& b : inner) b ^= 0x36;
    for (std::uint8_t& b : outer) b ^= 0x5C;
    append(inner, data);
    append(outer, sha256(inner));
    return sha256(outer);
}

Bytes hkdfExtract(const Bytes& salt, const Bytes& secret) { return hmacSha256(salt, secret); }

Bytes hkdfExpand(const Bytes& prk, const std::string& info, std::size_t length) {
    Bytes out, last;
    for (std::uint8_t n = 1; out.size() < length; ++n) {
        append(last, info);
        last.push_back(n);
        last = hmacSha256(prk, last);
        if (last.empty()) break;  // (the system has no SHA-256)
        append(out, last);
    }
    out.resize(length);
    return out;
}

bool agreeOnKeys(const KeyRequest& request, const std::string& username, int protocol, const Key32& ownPrivate, LoginKeys& out) {
    if (request.publicKey.size() != kKeyHeader.size() + 32 || !std::equal(kKeyHeader.begin(), kKeyHeader.end(), request.publicKey.begin())) return false;
    Key32 theirs;
    std::copy(request.publicKey.begin() + kKeyHeader.size(), request.publicKey.end(), theirs.begin());
    const Key32 secret = x25519(ownPrivate, theirs);
    if (secret == Key32{}) return false;  // (a key that makes no secret at all)
    out.publicKey.assign(kKeyHeader.begin(), kKeyHeader.end());
    append(out.publicKey, x25519(ownPrivate, Key32{9}));

    Writer salt;
    salt.i64(request.salt);
    for (const std::int64_t part : kSalt) salt.i64(part);
    const Bytes prk = hkdfExtract(salt.data, Bytes(secret.begin(), secret.end()));
    const std::string names = ";a=" + request.serverName + ";b=" + username, version = ";protocol=" + std::to_string(protocol);
    const auto stream = [&](const char* way, std::array<std::uint8_t, 16>& key) {
        const Bytes b = hkdfExpand(prk, way + names + version, key.size());
        std::copy(b.begin(), b.end(), key.begin());
    };
    stream("a_to_b", out.stream.inKey);
    stream("b_to_a", out.stream.outKey);

    // The proof covers the whole exchange, its parts set apart by a '+'.
    Writer seen;
    seen.i32(protocol);
    seen.u8('+');
    seen.i64(request.salt);
    seen.u8('+');
    seen.u8(request.authenticate ? 1 : 2);
    for (const Bytes& part : {bytesOf(request.serverName), request.publicKey, bytesOf(username), out.publicKey}) {
        seen.u8('+');
        seen.raw(part);
    }
    out.proof = hmacSha256(hkdfExpand(prk, "verify" + names, 32), seen.data);

    Bytes keys = request.publicKey;
    keys.push_back('+');
    append(keys, out.publicKey);
    Bytes digest = hmacSha256(hkdfExpand(prk, "authenticate" + names, 32), keys);
    if (digest.size() != 32 || out.proof.size() != 32) return false;
    digest.resize(25);
    out.sessionHash = base32Hex(digest);

    std::uint32_t hash = 1;  // Arrays.hashCode of the proof: the seed of the first IVs
    for (const std::uint8_t b : out.proof) hash = 31 * hash + static_cast<std::uint32_t>(static_cast<std::int8_t>(b));
    JavaRandom random(static_cast<std::int32_t>(hash));
    out.stream.inIv = random.next16();
    out.stream.outIv = random.next16();
    return true;
}

}  // namespace falcon::net
