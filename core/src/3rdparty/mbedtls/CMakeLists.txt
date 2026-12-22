# Mbed TLS 4.1.2 (4.1 LTS, supported until March 2029; Apache-2.0): the host-side TLS of the emulated network
# modules (core/src/common/network/hosttls.cpp) and the loopback TLS server of its test. Vendored so that no build
# needs a system TLS library (OpenSSL from vcpkg, MSYS2, Homebrew or the distribution) and every package links the
# same pinned code. Only the library's C sources and headers are here; see README.md for the update procedure.
# Upstream's CMake is not used: it needs the `framework` submodule (tests and generators) the build has no use for.
cmake_minimum_required(VERSION 3.16)
project(unreal_mbedtls LANGUAGES C)

set(MBEDTLS_DIR ${CMAKE_CURRENT_SOURCE_DIR})
set(CRYPTO_DIR ${MBEDTLS_DIR}/tf-psa-crypto)

# TLS and X.509 (library/), PSA crypto with its built-in drivers (tf-psa-crypto/). The optional Everest and p256-m
# drivers are compiled too: their sources are empty unless the configuration turns them on (it does not). Everest
# is built from its two entry files only, like upstream: Hacl_Curve25519_joined.c includes the right Curve25519 code
# (the 128-bit one needs __int128, which MSVC lacks) and the kremlib helpers
file(GLOB UNREAL_MBEDTLS_SOURCES CONFIGURE_DEPENDS
    ${MBEDTLS_DIR}/library/*.c
    ${CRYPTO_DIR}/core/*.c
    ${CRYPTO_DIR}/extras/*.c
    ${CRYPTO_DIR}/platform/*.c
    ${CRYPTO_DIR}/utilities/*.c
    ${CRYPTO_DIR}/drivers/builtin/src/*.c
    ${CRYPTO_DIR}/drivers/everest/library/x25519.c
    ${CRYPTO_DIR}/drivers/everest/library/Hacl_Curve25519_joined.c
    ${CRYPTO_DIR}/drivers/p256-m/*.c
    ${CRYPTO_DIR}/drivers/p256-m/p256-m/*.c)
if (WIN32)
    # Mutexes and condition variables of Windows (threading_alt.h): MSVC has no pthreads, MinGW uses the same code
    list(APPEND UNREAL_MBEDTLS_SOURCES ${MBEDTLS_DIR}/config/threading_win32.c)
endif()

add_library(unreal_mbedtls STATIC ${UNREAL_MBEDTLS_SOURCES})
set_target_properties(unreal_mbedtls PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 99)
target_include_directories(unreal_mbedtls
    PUBLIC
        ${MBEDTLS_DIR}/config
        ${MBEDTLS_DIR}/include
        ${CRYPTO_DIR}/include
        ${CRYPTO_DIR}/drivers/builtin/include
        ${CRYPTO_DIR}/drivers/everest/include
        ${CRYPTO_DIR}/drivers/p256-m
    PRIVATE
        ${MBEDTLS_DIR}/library
        ${CRYPTO_DIR}/core
        ${CRYPTO_DIR}/dispatch
        ${CRYPTO_DIR}/extras
        ${CRYPTO_DIR}/platform
        ${CRYPTO_DIR}/utilities
        ${CRYPTO_DIR}/drivers/builtin/src
        ${CRYPTO_DIR}/drivers/everest/include/tf-psa-crypto/private/everest
        ${CRYPTO_DIR}/drivers/everest/include/tf-psa-crypto/private/everest/kremlib)
# Our additions to the default configurations (config/): thread safety, no sockets layer. PUBLIC: every user of the
# headers must see the same configuration as the library
target_compile_definitions(unreal_mbedtls PUBLIC
    TF_PSA_CRYPTO_USER_CONFIG_FILE="unreal_crypto_config.h"
    MBEDTLS_USER_CONFIG_FILE="unreal_tls_config.h")
if (WIN32)
    target_link_libraries(unreal_mbedtls PUBLIC bcrypt)   # the PSA entropy source (BCryptGenRandom)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(unreal_mbedtls PUBLIC Threads::Threads)
endif()
# Third-party code: its warnings are not ours to fix (the project builds with zero warnings of its own)
if (MSVC)
    target_compile_options(unreal_mbedtls PRIVATE /W0)
else()
    target_compile_options(unreal_mbedtls PRIVATE -w)
endif()
