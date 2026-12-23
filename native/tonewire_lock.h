// SPDX-License-Identifier: MIT
#ifndef TONEWIRE_LOCK_H
#define TONEWIRE_LOCK_H

/*
 * A plain lock. The engine's is kept off the audio thread by design: it serialises the
 * producers of the event and command rings, which the audio thread reads lock-free. The
 * audio thread may only ever try one (tonewire_lock_try). A header of its own only
 * because Windows has no pthreads.
 */

#ifdef _WIN32
#include <windows.h>
typedef SRWLOCK tonewire_lock;
static inline void tonewire_lock_init(tonewire_lock *l) { InitializeSRWLock(l); }
static inline void tonewire_lock_destroy(tonewire_lock *l) { (void)l; }
static inline void tonewire_lock_acquire(tonewire_lock *l) { AcquireSRWLockExclusive(l); }
static inline void tonewire_lock_release(tonewire_lock *l) { ReleaseSRWLockExclusive(l); }
/* Never blocks: for the audio thread, which must not wait. Non-zero when taken. */
static inline int tonewire_lock_try(tonewire_lock *l) { return TryAcquireSRWLockExclusive(l) != 0; }
#else
#include <pthread.h>
typedef pthread_mutex_t tonewire_lock;
static inline void tonewire_lock_init(tonewire_lock *l) { pthread_mutex_init(l, NULL); }
static inline void tonewire_lock_destroy(tonewire_lock *l) { pthread_mutex_destroy(l); }
static inline void tonewire_lock_acquire(tonewire_lock *l) { pthread_mutex_lock(l); }
static inline void tonewire_lock_release(tonewire_lock *l) { pthread_mutex_unlock(l); }
/* Never blocks: for the audio thread, which must not wait. Non-zero when taken. */
static inline int tonewire_lock_try(tonewire_lock *l) { return pthread_mutex_trylock(l) == 0; }
#endif

#endif
