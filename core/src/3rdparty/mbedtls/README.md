# Mbed TLS 4.1.2 (vendored)

The TLS of the emulated network modules whose firmware speaks TLS itself (the ZiFi ESP32-S3's HTTPS): the host
makes the connection, does the handshake and the encryption, the guest sees the plaintext
([`hosttls.cpp`](../../common/network/hosttls.cpp)). Its test runs a loopback TLS server with a self-signed
certificate made by the same library ([`hosttls_test.cpp`](../../../tests/common/network/hosttls_test.cpp)).

Vendored, so that no build needs a TLS library of the host (OpenSSL from vcpkg, MSYS2, Homebrew or the distribution)
and every package links the same pinned code. `-DUNREAL_HOST_TLS=OFF` leaves it out of the build.

| | |
|---|---|
| Version | 4.1.2, the 4.1 LTS branch (supported until March 2029) |
| Source | `mbedtls-4.1.2.tar.bz2` of https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-4.1.2 |
| SHA-256 | `392215e5e4846df04e2f4c4516079303bd73edde837d8f3e68fb4d4d7ddf0126` (the release's `mbedtls-4.1.2-sha256sum.txt`) |
| License | Apache-2.0 (upstream dual-licenses Apache-2.0 OR GPL-2.0-or-later; Apache-2.0 elected), [`LICENSE`](LICENSE) |

## Layout

```
core/src/3rdparty/mbedtls/
├── CMakeLists.txt        # ours: one static library, unreal_mbedtls
├── README.md             # this file
├── LICENSE               # upstream
├── config/               # ours: the configuration additions and the Windows threading layer
├── include/              # upstream include/ (TLS, X.509)
├── library/              # upstream library/ (.c, .h)
└── tf-psa-crypto/        # upstream tf-psa-crypto/: include, core, dispatch, extras, platform, utilities, drivers
```

The upstream files are unmodified; only `*.c`, `*.h`, the license files and the drivers' READMEs were copied. Left
out: tests, programs, docs, scripts, the `framework` submodule and upstream's CMake (it needs `framework`, and the
generated sources it would make are already in the release tarball).

## Configuration

Upstream's defaults (`include/mbedtls/mbedtls_config.h`, `tf-psa-crypto/include/psa/crypto_config.h`) with the
additions of [`config/`](config/), named by `MBEDTLS_USER_CONFIG_FILE` / `TF_PSA_CRYPTO_USER_CONFIG_FILE` (PUBLIC
compile definitions: every user of the headers sees the configuration the library was built with):

- **Thread safety** (`unreal_crypto_config.h`): the PSA key store and random generator are process-wide and TLS
  sessions run on several threads. pthreads on Linux and macOS; on Windows (MSVC and MinGW) slim reader/writer locks
  and condition variables (`threading_alt.h`, `threading_win32.c`), installed by `unreal_mbedtls_threading_setup()`
  before `psa_crypto_init()` (hosttls.cpp does both on its first session).
- **No sockets layer** (`unreal_tls_config.h`, `MBEDTLS_NET_C` off): the bridge moves the ciphertext with its own
  sockets and feeds the session through callbacks.

The library is built with its warnings off (`-w`, `/W0`), like the other third-party C code of the core. On Windows
it links `bcrypt` (the PSA entropy source), elsewhere the platform's threads.

## Updating

1. Download the release tarball and its `-sha256sum.txt` from the release page; check the sum.
2. Replace `include/`, `library/` and the `tf-psa-crypto/` folders above with the release's, copying only `*.c`,
   `*.h`, `LICENSE*` and the drivers' `README.md` (for example `rsync -a --prune-empty-dirs --include='*/'
   --include='*.c' --include='*.h' --include='LICENSE*' --exclude='*'`).
3. Check `CMakeLists.txt` against upstream's source and include lists (`library/CMakeLists.txt`,
   `tf-psa-crypto/CMakeLists.txt`, `tf-psa-crypto/drivers/*/CMakeLists.txt`) for new folders.
4. Update the version, the sum and the support date here, in `CMakeLists.txt`, in core's CMake message and in
   [`THIRD_PARTY_NOTICES.md`](../../../../THIRD_PARTY_NOTICES.md).
5. Build on every platform and compiler and run `core-tests --gtest_filter='HostTls*'`.
