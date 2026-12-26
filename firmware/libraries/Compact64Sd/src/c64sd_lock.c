// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The SD card lock (c64sd_lock.h) and FatFs's synchronisation hooks
// (FF_FS_REENTRANT). On the RP2350 a recursive mutex of the Pico SDK, which
// belongs to a core; on the host (tests) a recursive POSIX mutex, which
// belongs to a thread.

#if !(defined(ARDUINO_ARCH_RP2040) || defined(PICO_PLATFORM))
#define _XOPEN_SOURCE 700  // recursive and timed POSIX mutexes
#endif

#include "c64sd_lock.h"

#include "fatfs/ff.h"

#if defined(ARDUINO_ARCH_RP2040) || defined(PICO_PLATFORM)

#include "pico.h"
#include "pico/mutex.h"

auto_init_recursive_mutex(c64sd_mutex);

static bool in_irq(void) {
    return __get_current_exception() != 0;
}

bool c64sd_lock_try(void) {
    return !in_irq() && recursive_mutex_try_enter(&c64sd_mutex, NULL);
}

bool c64sd_lock_wait(uint32_t ms) {
    return !in_irq() && recursive_mutex_enter_timeout_ms(&c64sd_mutex, ms);
}

void c64sd_lock(void) {
    recursive_mutex_enter_blocking(&c64sd_mutex);
}

void c64sd_unlock(void) {
    recursive_mutex_exit(&c64sd_mutex);
}

#else

#include <pthread.h>
#include <time.h>

static pthread_mutex_t c64sd_mutex;
static pthread_once_t once = PTHREAD_ONCE_INIT;

static void init(void) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&c64sd_mutex, &a);
    pthread_mutexattr_destroy(&a);
}

bool c64sd_lock_try(void) {
    pthread_once(&once, init);
    return pthread_mutex_trylock(&c64sd_mutex) == 0;
}

bool c64sd_lock_wait(uint32_t ms) {
    pthread_once(&once, init);
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_sec += ms / 1000u;
    t.tv_nsec += (long)(ms % 1000u) * 1000000L;
    if (t.tv_nsec >= 1000000000L) {
        t.tv_sec++;
        t.tv_nsec -= 1000000000L;
    }
    return pthread_mutex_timedlock(&c64sd_mutex, &t) == 0;
}

void c64sd_lock(void) {
    pthread_once(&once, init);
    pthread_mutex_lock(&c64sd_mutex);
}

void c64sd_unlock(void) {
    pthread_mutex_unlock(&c64sd_mutex);
}

#endif

// ---- FatFs (FF_FS_REENTRANT) ------------------------------------------------------
// One volume (FF_VOLUMES 1), so one lock: the card's. With FF_FS_LOCK 0
// FatFs never asks for the system lock (vol == FF_VOLUMES).

#if FF_FS_REENTRANT
#if FF_VOLUMES != 1
#error "c64sd_lock: one lock for one volume"
#endif

int ff_mutex_create(int vol) {
    (void)vol;
    return 1;
}

void ff_mutex_delete(int vol) {
    (void)vol;
}

int ff_mutex_take(int vol) {
    (void)vol;
    return c64sd_lock_wait(FF_FS_TIMEOUT);
}

void ff_mutex_give(int vol) {
    (void)vol;
    c64sd_unlock();
}
#endif
