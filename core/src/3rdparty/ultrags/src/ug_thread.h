/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Thread-local storage for the little that is not per card (the current-card pointer and OPL scratch). */
#pragma once
#ifdef __cplusplus
#define UG_THREAD_LOCAL thread_local
#elif defined(_MSC_VER)
#define UG_THREAD_LOCAL __declspec(thread)
#else
#define UG_THREAD_LOCAL _Thread_local
#endif
