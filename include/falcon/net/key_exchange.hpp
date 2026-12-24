#pragma once

#include "falcon/net/bytes.hpp"

#include <array>
#include <cstdint>
#include <string>

namespace falcon::net {

// How the client and a server that wants an encrypted connection agree on their keys (26.4.1): each sends a Curve25519 public key, and everything else is
// worked out from the secret the two make (X25519), the salt the server sent, both names and both keys. On top of crypto.hpp's SHA-256, the same code on
// every system.

using Key32 = std::array<std::uint8_t, 32>;

// X25519 (RFC 7748): the secret of our private key and the other side's public one; with the base point 9, our own public key.
[[nodiscard]] Key32 x25519(const Key32& scalar, const Key32& point);
[[nodiscard]] Bytes hmacSha256(const Bytes& key, const Bytes& data);
[[nodiscard]] Bytes hkdfExtract(const Bytes& salt, const Bytes& secret);                       // RFC 5869, with SHA-256
[[nodiscard]] Bytes hkdfExpand(const Bytes& prk, const std::string& info, std::size_t length);

// AES-128 keys and first IVs of the two directions.
struct StreamKeys {
    std::array<std::uint8_t, 16> inKey{}, inIv{}, outKey{}, outIv{};
};

struct LoginKeys {
    Bytes publicKey;          // ours, as X.509: goes to the server
    Bytes proof;              // 32 bytes that show we have the same keys and saw the same request: goes with it
    std::string sessionHash;  // what the session server is told about this login
    StreamKeys stream;
};

// What the server's key packet says.
struct KeyRequest {
    std::int64_t salt = 0;
    std::string serverName;
    Bytes publicKey;  // X.509
    bool authenticate = false;
};

// The answer to a server's request, with `ownPrivate` (32 random bytes) as our side. False when the server's key is not one of these.
[[nodiscard]] bool agreeOnKeys(const KeyRequest& request, const std::string& username, int protocol, const Key32& ownPrivate, LoginKeys& out);

}  // namespace falcon::net
