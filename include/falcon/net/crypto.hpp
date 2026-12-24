#pragma once

#include "falcon/net/bytes.hpp"

#include <cstdint>
#include <string>

namespace falcon::net {

// The cryptography a server in online mode asks for, on the system's own library: no code of its own for the ciphers. (How the keys are agreed on: key_exchange.hpp.)

// Random bytes from the system's generator. False when it fails.
[[nodiscard]] bool randomBytes(std::uint8_t* out, std::size_t n);

[[nodiscard]] Bytes sha256(const Bytes& data);  // empty when the system's library fails

// SHA256withRSA (what chat is signed with): `privateKey` is DER, PKCS#8 or PKCS#1.
[[nodiscard]] bool rsaSign(const Bytes& privateKey, const Bytes& message, Bytes& signature, std::string& error);

// AES-128 in CFB mode with a feedback of 8 bits: the stream cipher of an encrypted connection. Each direction has its own, and each keeps its
// place in the stream between calls.
class Cfb8 {
public:
    Cfb8() = default;
    ~Cfb8();
    Cfb8(const Cfb8&) = delete;
    Cfb8& operator=(const Cfb8&) = delete;

    // `key` is 16 bytes; `iv` is 16 bytes. False when the system's library fails.
    [[nodiscard]] bool init(const std::uint8_t* key, const std::uint8_t* iv);
    [[nodiscard]] bool ready() const { return key_ != nullptr; }
    // Encrypts or decrypts `n` bytes in place, continuing the stream.
    void encrypt(std::uint8_t* data, std::size_t n) { process(data, n, true); }
    void decrypt(std::uint8_t* data, std::size_t n) { process(data, n, false); }

private:
    void process(std::uint8_t* data, std::size_t n, bool encrypt);
    void* alg_ = nullptr;
    void* key_ = nullptr;
    std::uint8_t iv_[16] = {};
};

}  // namespace falcon::net
