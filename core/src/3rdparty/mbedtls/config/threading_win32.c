/* Mbed TLS's threading layer on Windows (threading_alt.h): slim reader/writer locks, held exclusively, and
 * condition variables. Neither needs a destructor. */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "mbedtls/threading.h"

typedef char unreal_mutex_fits[sizeof(mbedtls_platform_mutex_t) >= sizeof(SRWLOCK) ? 1 : -1];
typedef char unreal_cond_fits[sizeof(mbedtls_platform_condition_variable_t) >= sizeof(CONDITION_VARIABLE) ? 1 : -1];

static SRWLOCK* Lock(mbedtls_platform_mutex_t* mutex)
{
    return (SRWLOCK*) mutex;
}

static CONDITION_VARIABLE* Cond(mbedtls_platform_condition_variable_t* cond)
{
    return (CONDITION_VARIABLE*) cond;
}

static int MutexInit(mbedtls_platform_mutex_t* mutex)
{
    InitializeSRWLock(Lock(mutex));
    return 0;
}

static void MutexDestroy(mbedtls_platform_mutex_t* mutex)
{
    (void) mutex;
}

static int MutexLock(mbedtls_platform_mutex_t* mutex)
{
    AcquireSRWLockExclusive(Lock(mutex));
    return 0;
}

static int MutexUnlock(mbedtls_platform_mutex_t* mutex)
{
    ReleaseSRWLockExclusive(Lock(mutex));
    return 0;
}

static int CondInit(mbedtls_platform_condition_variable_t* cond)
{
    InitializeConditionVariable(Cond(cond));
    return 0;
}

static void CondDestroy(mbedtls_platform_condition_variable_t* cond)
{
    (void) cond;
}

static int CondSignal(mbedtls_platform_condition_variable_t* cond)
{
    WakeConditionVariable(Cond(cond));
    return 0;
}

static int CondBroadcast(mbedtls_platform_condition_variable_t* cond)
{
    WakeAllConditionVariable(Cond(cond));
    return 0;
}

static int CondWait(mbedtls_platform_condition_variable_t* cond, mbedtls_platform_mutex_t* mutex)
{
    return SleepConditionVariableSRW(Cond(cond), Lock(mutex), INFINITE, 0) ? 0 : -1;
}

void unreal_mbedtls_threading_setup(void)
{
    mbedtls_threading_set_alt(MutexInit, MutexDestroy, MutexLock, MutexUnlock, CondInit, CondDestroy, CondSignal,
                              CondBroadcast, CondWait);
}
