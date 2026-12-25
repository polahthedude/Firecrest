// mbedTLS for the 3DS: the Wii's settings (TLS 1.2, no PSA, no files; the randomness and the clock are crypto_3ds.cpp's), and its locks on:
// the 3DS runs threads on several cores at once, and they share the generator and the trusted certificates.
#include "../../wii/mbedtls_wii_config.h"
#define MBEDTLS_THREADING_C
#define MBEDTLS_THREADING_PTHREAD
