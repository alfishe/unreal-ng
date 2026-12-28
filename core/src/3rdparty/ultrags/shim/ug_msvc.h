/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Force-included for MSVC only (CMakeLists.txt): the GCC builtins the vendored sources use. A card is used by
 * one thread at a time, so the "atomics" are plain accesses; upstream needs them for its two CPU cores. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define __attribute__(x)
#define __builtin_expect(value, expected) (value)
#define __inline__ __inline

#define __ATOMIC_RELAXED 0
#define __ATOMIC_ACQUIRE 2
#define __ATOMIC_RELEASE 3
#define __ATOMIC_ACQ_REL 4

static __inline uint32_t ug_plain_load(const void *p, size_t n) {
    uint32_t v = 0;
    memcpy(&v, p, n); /* little-endian hosts only */
    return v;
}
static __inline uint32_t ug_plain_exchange(void *p, uint32_t v, size_t n) {
    uint32_t old = ug_plain_load(p, n);
    memcpy(p, &v, n);
    return old;
}
static __inline bool ug_plain_cas(void *p, void *expected, uint32_t desired, size_t n) {
    if (memcmp(p, expected, n)) { memcpy(expected, p, n); return false; }
    memcpy(p, &desired, n);
    return true;
}

#define __atomic_load_n(p, order) (*(p))
#define __atomic_store_n(p, v, order) ((void)(*(p) = (v)))
#define __atomic_exchange_n(p, v, order) ug_plain_exchange((p), (uint32_t)(v), sizeof(*(p)))
#define __atomic_fetch_or(p, v, order) ug_plain_exchange((p), ug_plain_load((p), sizeof(*(p))) | (uint32_t)(v), sizeof(*(p)))
#define __atomic_fetch_and(p, v, order) ug_plain_exchange((p), ug_plain_load((p), sizeof(*(p))) & (uint32_t)(v), sizeof(*(p)))
#define __atomic_fetch_add(p, v, order) ug_plain_exchange((p), ug_plain_load((p), sizeof(*(p))) + (uint32_t)(v), sizeof(*(p)))
#define __atomic_compare_exchange_n(p, expected, desired, weak, success, failure) \
    ug_plain_cas((p), (expected), (uint32_t)(desired), sizeof(*(p)))
