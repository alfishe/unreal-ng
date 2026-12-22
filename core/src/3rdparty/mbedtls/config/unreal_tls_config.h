/* Unreal-NG additions to Mbed TLS's default configuration (include/mbedtls/mbedtls_config.h), read after it through
 * MBEDTLS_USER_CONFIG_FILE (CMakeLists.txt).
 *
 * No sockets layer: the host bridge moves the ciphertext with its own non-blocking sockets and hands it to the
 * session through callbacks (hosttls.cpp), so net_sockets.c (and Winsock with it) stays out. */
#ifndef UNREAL_TLS_CONFIG_H
#define UNREAL_TLS_CONFIG_H

#undef MBEDTLS_NET_C

#endif /* UNREAL_TLS_CONFIG_H */
