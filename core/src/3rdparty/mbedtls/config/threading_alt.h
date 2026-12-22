/* Windows mutexes and condition variables for Mbed TLS's threading layer (MBEDTLS_THREADING_ALT,
 * unreal_crypto_config.h). An SRWLOCK and a CONDITION_VARIABLE are each one pointer, kept here as opaque storage so
 * that every Mbed TLS source does not include <windows.h>; threading_win32.c checks the sizes. */
#ifndef UNREAL_MBEDTLS_THREADING_ALT_H
#define UNREAL_MBEDTLS_THREADING_ALT_H

typedef struct
{
    void* opaque;   /* SRWLOCK */
} mbedtls_platform_mutex_t;

typedef struct
{
    void* opaque;   /* CONDITION_VARIABLE */
} mbedtls_platform_condition_variable_t;

#ifdef __cplusplus
extern "C" {
#endif

/* Installs the functions with mbedtls_threading_set_alt(); call once, before psa_crypto_init() */
void unreal_mbedtls_threading_setup(void);

#ifdef __cplusplus
}
#endif

#endif /* UNREAL_MBEDTLS_THREADING_ALT_H */
