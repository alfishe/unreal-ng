/* Unreal-NG additions to TF-PSA-Crypto's default configuration (tf-psa-crypto/include/psa/crypto_config.h), read
 * after it through TF_PSA_CRYPTO_USER_CONFIG_FILE (CMakeLists.txt).
 *
 * Thread safety: the PSA key store and random generator are process-wide, and TLS sessions run on several threads
 * (one host network bridge per emulator instance, the test's loopback server). POSIX hosts use pthreads; Windows
 * (MSVC and MinGW) the alternative layer of threading_alt.h, installed by unreal_mbedtls_threading_setup() before
 * psa_crypto_init(). */
#ifndef UNREAL_CRYPTO_CONFIG_H
#define UNREAL_CRYPTO_CONFIG_H

#define MBEDTLS_THREADING_C
#if defined(_WIN32)
#define MBEDTLS_THREADING_ALT
#else
#define MBEDTLS_THREADING_PTHREAD
#endif

#endif /* UNREAL_CRYPTO_CONFIG_H */
