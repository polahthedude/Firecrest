// The ciphers of online mode on the Wii, on mbedTLS (src/net/crypto.cpp has OpenSSL and Windows CNG):
// randomness, SHA-256, RSA signing and AES-128-CFB8. Also the randomness and the clock mbedTLS itself asks for
// (mbedtls_wii_config.h), which the TLS of net_wii.cpp uses too.
#include "falcon/net/crypto.hpp"

#include <mbedtls/aes.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/pk.h>
#include <mbedtls/platform_time.h>
#include <mbedtls/sha256.h>

#include <ogc/lwp_watchdog.h>
#include <unistd.h>

#include <mutex>

extern "C" {
// The Wii has no random source a program can reach: the timer's low bits across short sleeps, which wake on interrupts that the
// IOS, the bus and the radio make come at uneven times. ponytail: timing jitter only; a seed kept on the card between runs if this proves thin.
int mbedtls_hardware_poll(void*, unsigned char* out, size_t len, size_t* olen) {
    for (size_t i = 0; i < len; ++i) {
        unsigned char byte = 0;
        for (int k = 0; k < 8; ++k) {
            const u64 before = gettime();
            usleep(1);
            const u64 after = gettime();
            byte = static_cast<unsigned char>((byte << 1 | byte >> 7) ^ static_cast<unsigned char>(after - before) ^ static_cast<unsigned char>(after));
        }
        out[i] = byte;
    }
    *olen = len;
    return 0;
}
mbedtls_ms_time_t mbedtls_ms_time(void) { return static_cast<mbedtls_ms_time_t>(ticks_to_millisecs(gettime())); }
}

namespace falcon::net {

namespace {
std::mutex randomLock;  // (mbedTLS's generator serves one thread at a time: the skins, the session server and the game share it)
mbedtls_ctr_drbg_context* generator() {
    static mbedtls_entropy_context entropy;
    static mbedtls_ctr_drbg_context drbg;
    static const bool seeded = [] {
        mbedtls_entropy_init(&entropy);
        mbedtls_ctr_drbg_init(&drbg);
        static const unsigned char who[] = "falcon wii";
        return mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, who, sizeof who) == 0;
    }();
    return seeded ? &drbg : nullptr;
}
}  // namespace

// The generator for mbedTLS's own calls (f_rng), locked.
int wiiRandom(void*, unsigned char* out, size_t n) {
    std::lock_guard<std::mutex> lock(randomLock);
    mbedtls_ctr_drbg_context* g = generator();
    return g != nullptr ? mbedtls_ctr_drbg_random(g, out, n) : MBEDTLS_ERR_CTR_DRBG_ENTROPY_SOURCE_FAILED;
}

bool randomBytes(std::uint8_t* out, std::size_t n) { return wiiRandom(nullptr, out, n) == 0; }

Bytes sha256(const Bytes& data) {
    Bytes digest(32);
    return mbedtls_sha256(data.data(), data.size(), digest.data(), 0) == 0 ? digest : Bytes{};
}

bool rsaSign(const Bytes& privateKey, const Bytes& message, Bytes& signature, std::string& error) {
    mbedtls_pk_context key;
    mbedtls_pk_init(&key);
    bool ok = false;
    const Bytes digest = sha256(message);
    if (mbedtls_pk_parse_key(&key, privateKey.data(), privateKey.size(), nullptr, 0, wiiRandom, nullptr) != 0) {  // (PKCS#8 or PKCS#1)
        error = "the private key cannot be read";
    } else {
        signature.assign(MBEDTLS_PK_SIGNATURE_MAX_SIZE, 0);
        size_t size = 0;
        ok = mbedtls_pk_sign(&key, MBEDTLS_MD_SHA256, digest.data(), digest.size(), signature.data(), signature.size(), &size, wiiRandom, nullptr) == 0;
        if (ok) signature.resize(size);
        else error = "signing failed";
    }
    mbedtls_pk_free(&key);
    return ok;
}

// key_ is the AES context (CFB uses the cipher forwards both ways, so one key schedule serves encrypting and decrypting); alg_ is unused.
Cfb8::~Cfb8() {
    if (key_ == nullptr) return;
    mbedtls_aes_free(static_cast<mbedtls_aes_context*>(key_));
    delete static_cast<mbedtls_aes_context*>(key_);
}

bool Cfb8::init(const std::uint8_t* key, const std::uint8_t* iv) {
    auto* context = new mbedtls_aes_context;
    mbedtls_aes_init(context);
    if (mbedtls_aes_setkey_enc(context, key, 128) != 0) {
        mbedtls_aes_free(context);
        delete context;
        return false;
    }
    key_ = context;
    std::copy(iv, iv + 16, iv_);
    return true;
}

void Cfb8::process(std::uint8_t* data, std::size_t n, bool encrypt) {
    if (key_ == nullptr || n == 0) return;
    mbedtls_aes_crypt_cfb8(static_cast<mbedtls_aes_context*>(key_), encrypt ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT, n, iv_, data, data);
}

}  // namespace falcon::net
