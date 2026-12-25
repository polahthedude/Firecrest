// The ciphers of online mode on the 3DS, on mbedTLS: ports/wii/crypto_wii.cpp with the console's own random generator and its clock.
#include "falcon/net/crypto.hpp"

#include <mbedtls/aes.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/pk.h>
#include <mbedtls/platform_time.h>
#include <mbedtls/sha256.h>

#include <3ds.h>

#include <algorithm>
#include <cstring>
#include <mutex>

extern "C" {
// The console's generator, through the "ps:ps" service, else through "ssl:C". Neither: an error, and so no secure connection at all.
int mbedtls_hardware_poll(void*, unsigned char* out, size_t len, size_t* olen) {
    alignas(32) unsigned char bytes[64] = {};
    const auto filled = [&] { return std::any_of(std::begin(bytes), std::end(bytes), [](unsigned char b) { return b != 0; }); };
    Result r = psInit();
    if (R_SUCCEEDED(r)) {
        r = PS_GenerateRandomBytes(bytes, sizeof bytes);
        psExit();
    }
    if (R_FAILED(r) || !filled()) {
        r = sslcInit(0);
        if (R_SUCCEEDED(r)) {
            r = sslcGenerateRandomData(bytes, sizeof bytes);
            sslcExit();
        }
    }
    *olen = 0;
    if (R_FAILED(r) || !filled()) return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    *olen = std::min(len, sizeof bytes);  // (mbedTLS asks again until it has enough)
    std::memcpy(out, bytes, *olen);
    return 0;
}
mbedtls_ms_time_t mbedtls_ms_time(void) { return static_cast<mbedtls_ms_time_t>(svcGetSystemTick() / static_cast<u64>(CPU_TICKS_PER_MSEC)); }
}

namespace falcon::net {

// The generator, also for mbedTLS's own calls (f_rng). It locks itself; the lock here is for the seeding, which is tried again if it failed.
int consoleRandom(void*, unsigned char* out, size_t n) {
    static std::mutex seeding;
    static mbedtls_entropy_context entropy;
    static mbedtls_ctr_drbg_context drbg;
    static bool seeded = false;
    {
        const std::lock_guard lock(seeding);
        if (!seeded) {
            mbedtls_entropy_init(&entropy);
            mbedtls_ctr_drbg_init(&drbg);
            static const unsigned char who[] = "falcon 3ds";
            if (const int r = mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, who, sizeof who); r != 0) {
                mbedtls_ctr_drbg_free(&drbg);
                mbedtls_entropy_free(&entropy);
                return r;
            }
            seeded = true;
        }
    }
    while (n > 0) {
        const size_t piece = std::min<size_t>(n, MBEDTLS_CTR_DRBG_MAX_REQUEST);
        if (const int r = mbedtls_ctr_drbg_random(&drbg, out, piece); r != 0) return r;
        out += piece;
        n -= piece;
    }
    return 0;
}

bool randomBytes(std::uint8_t* out, std::size_t n) { return consoleRandom(nullptr, out, n) == 0; }

Bytes sha256(const Bytes& data) {
    Bytes digest(32);
    return mbedtls_sha256(data.data(), data.size(), digest.data(), 0) == 0 ? digest : Bytes{};
}

bool rsaSign(const Bytes& privateKey, const Bytes& message, Bytes& signature, std::string& error) {
    mbedtls_pk_context key;
    mbedtls_pk_init(&key);
    bool ok = false;
    const Bytes digest = sha256(message);
    if (mbedtls_pk_parse_key(&key, privateKey.data(), privateKey.size(), nullptr, 0, consoleRandom, nullptr) != 0) {  // (PKCS#8 or PKCS#1)
        error = "the private key cannot be read";
    } else {
        signature.assign(MBEDTLS_PK_SIGNATURE_MAX_SIZE, 0);
        size_t size = 0;
        ok = mbedtls_pk_sign(&key, MBEDTLS_MD_SHA256, digest.data(), digest.size(), signature.data(), signature.size(), &size, consoleRandom, nullptr) == 0;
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
    auto* context = static_cast<mbedtls_aes_context*>(key_);  // (a second init: the same context with the new key)
    if (context == nullptr) {
        context = new mbedtls_aes_context;
        mbedtls_aes_init(context);
        key_ = context;
    }
    if (mbedtls_aes_setkey_enc(context, key, 128) != 0) {
        mbedtls_aes_free(context);
        delete context;
        key_ = nullptr;
        return false;
    }
    std::copy(iv, iv + 16, iv_);
    return true;
}

void Cfb8::process(std::uint8_t* data, std::size_t n, bool encrypt) {
    if (key_ == nullptr || n == 0) return;
    mbedtls_aes_crypt_cfb8(static_cast<mbedtls_aes_context*>(key_), encrypt ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT, n, iv_, data, data);
}

}  // namespace falcon::net
