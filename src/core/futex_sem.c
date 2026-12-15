#include "futex_sem.h"

#include <assert.h>
#include <errno.h>
#include <linux/futex.h>
#include <stdbool.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

static_assert(sizeof(atomic_uint_fast64_t) == 8, "futex_sem_t requires 64-bit atomics");
static_assert(sizeof(futex_sem_t) == 128, "futex_sem_t must occupy exactly two 64B cache lines");

#define WAITER_ONE (1ULL << 32)
#define VALUE_MASK (0xFFFFFFFFULL)

static inline void cpu_relax(void) {
#if defined(__x86_64__) || defined(__i386__)
    __asm__ __volatile__("pause" ::: "memory");
#elif defined(__aarch64__) || defined(__arm__)
    __asm__ __volatile__("yield" ::: "memory");
#else
    __asm__ __volatile__("" ::: "memory");
#endif
}

static inline uint32_t *futex_val_word(futex_sem_t *sem) {
    /* Linux futex(2) operates on the 32-bit value sub-word inside 64-bit state. */
    uint32_t *words = (uint32_t *)(uintptr_t)&sem->state;
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    return &words[0];
#elif __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    return &words[1];
#else
#error "Unsupported endianness"
#endif
}

static inline int sys_futex(uint32_t *uaddr, int futex_op, uint32_t val,
                            const struct timespec *timeout,
                            uint32_t *uaddr2, uint32_t val3) {
    return (int)syscall(SYS_futex, uaddr, futex_op, val, timeout, uaddr2, val3);
}

static inline bool validate_sem(const futex_sem_t *sem) {
    return sem != NULL && sem->magic == FUTEX_SEM_MAGIC;
}

int futex_sem_init(futex_sem_t *sem, uint32_t initial_value) {
    if (!sem || initial_value > FUTEX_SEM_VALUE_MAX) {
        errno = EINVAL;
        return -1;
    }
    atomic_init(&sem->state, (uint64_t)initial_value);
    sem->magic = FUTEX_SEM_MAGIC;
    sem->_pad0 = 0;
    atomic_init(&sem->fast_acquires, 0);
    atomic_init(&sem->spin_acquires, 0);
    atomic_init(&sem->slow_acquires, 0);
    atomic_init(&sem->wakeups, 0);
    atomic_init(&sem->posts, 0);
    return 0;
}

int futex_sem_trywait(futex_sem_t *sem) {
    if (!validate_sem(sem)) {
        errno = EINVAL;
        return -1;
    }
    uint64_t s = atomic_load_explicit(&sem->state, memory_order_relaxed);
    while ((uint32_t)(s & VALUE_MASK) > 0U) {
        if (atomic_compare_exchange_weak_explicit(
                &sem->state, &s, s - 1ULL,
                memory_order_acquire, memory_order_relaxed)) {
            atomic_fetch_add_explicit(&sem->fast_acquires, 1, memory_order_relaxed);
            return 0;
        }
    }
    errno = EAGAIN;
    return -1;
}

static int futex_sem_wait_internal(futex_sem_t *sem, const struct timespec *abs_mono_deadline) {
    if (!validate_sem(sem)) {
        errno = EINVAL;
        return -1;
    }

    /* Tier 1: Fast path — userspace atomic CAS with ZERO kernel syscalls */
    uint64_t s = atomic_load_explicit(&sem->state, memory_order_relaxed);
    while ((uint32_t)(s & VALUE_MASK) > 0U) {
        if (atomic_compare_exchange_weak_explicit(
                &sem->state, &s, s - 1ULL,
                memory_order_acquire, memory_order_relaxed)) {
            atomic_fetch_add_explicit(&sem->fast_acquires, 1, memory_order_relaxed);
            return 0;
        }
    }

    /*
     * Tier 2: Bounded adaptive userspace spin (x86 PAUSE / ARM YIELD)
     * If no kernel waiters are piled up, spin briefly expecting an imminent
     * release from another CPU core before committing to a kernel sleep trap.
     */
    if ((s >> 32) == 0ULL) {
        for (int spin = 0; spin < FUTEX_SEM_SPIN_ITERS; spin++) {
            cpu_relax();
            s = atomic_load_explicit(&sem->state, memory_order_relaxed);
            if ((uint32_t)(s & VALUE_MASK) > 0U) {
                if (atomic_compare_exchange_weak_explicit(
                        &sem->state, &s, s - 1ULL,
                        memory_order_acquire, memory_order_relaxed)) {
                    atomic_fetch_add_explicit(&sem->spin_acquires, 1, memory_order_relaxed);
                    return 0;
                }
            }
        }
    }

    /* Tier 3: Slow path — register as a waiter in the SAME 64-bit atomic word */
    s = atomic_load_explicit(&sem->state, memory_order_relaxed);
    for (;;) {
        if ((uint32_t)(s & VALUE_MASK) > 0U) {
            if (atomic_compare_exchange_weak_explicit(
                    &sem->state, &s, s - 1ULL,
                    memory_order_acquire, memory_order_relaxed)) {
                atomic_fetch_add_explicit(&sem->spin_acquires, 1, memory_order_relaxed);
                return 0;
            }
        } else {
            if (atomic_compare_exchange_weak_explicit(
                    &sem->state, &s, s + WAITER_ONE,
                    memory_order_acq_rel, memory_order_relaxed)) {
                break;
            }
        }
    }

    uint32_t *val_ptr = futex_val_word(sem);

    for (;;) {
        /* Try to claim a token and atomically unregister our waiter slot */
        s = atomic_load_explicit(&sem->state, memory_order_relaxed);
        while ((uint32_t)(s & VALUE_MASK) > 0U) {
            uint64_t next = (s - 1ULL) - WAITER_ONE;
            if (atomic_compare_exchange_weak_explicit(
                    &sem->state, &s, next,
                    memory_order_acquire, memory_order_relaxed)) {
                atomic_fetch_add_explicit(&sem->slow_acquires, 1, memory_order_relaxed);
                return 0;
            }
        }

        /*
         * Sleep in kernel futex wait queue ONLY if *val_ptr == 0.
         * Non-private FUTEX_WAIT / FUTEX_WAIT_BITSET is mandatory for IPC
         * across independent processes mapping the same physical page.
         */
        int rc;
        if (abs_mono_deadline) {
            rc = sys_futex(val_ptr, FUTEX_WAIT_BITSET, 0U, abs_mono_deadline,
                           NULL, FUTEX_BITSET_MATCH_ANY);
        } else {
            rc = sys_futex(val_ptr, FUTEX_WAIT, 0U, NULL, NULL, 0U);
        }

        if (rc == -1) {
            if (errno == EAGAIN) {
                continue; /* Token appeared concurrently before kernel parked us */
            }
            int saved = errno;
            atomic_fetch_sub_explicit(&sem->state, WAITER_ONE, memory_order_relaxed);
            errno = saved;
            return -1;
        }
    }
}

int futex_sem_wait(futex_sem_t *sem) {
    return futex_sem_wait_internal(sem, NULL);
}

int futex_sem_timedwait_ms(futex_sem_t *sem, uint64_t timeout_ms) {
    if (!validate_sem(sem)) {
        errno = EINVAL;
        return -1;
    }
    if (timeout_ms == 0) {
        if (futex_sem_trywait(sem) == 0) {
            return 0;
        }
        if (errno == EAGAIN) {
            errno = ETIMEDOUT;
        }
        return -1;
    }

    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    uint64_t ns = (uint64_t)deadline.tv_nsec + (timeout_ms % 1000ULL) * 1000000ULL;
    deadline.tv_sec += (time_t)(timeout_ms / 1000ULL + ns / 1000000000ULL);
    deadline.tv_nsec = (long)(ns % 1000000000ULL);

    return futex_sem_wait_internal(sem, &deadline);
}

int futex_sem_post_n(futex_sem_t *sem, uint32_t count) {
    if (!validate_sem(sem) || count == 0) {
        errno = EINVAL;
        return -1;
    }

    /*
     * Update cold stats BEFORE releasing tokens (glibc BZ #12674 discipline:
     * once the token release CAS succeeds, a woken process might legally
     * destroy/unmap the semaphore before post returns).
     */
    atomic_fetch_add_explicit(&sem->posts, (uint64_t)count, memory_order_relaxed);

    uint64_t s = atomic_load_explicit(&sem->state, memory_order_relaxed);
    for (;;) {
        uint32_t val = (uint32_t)(s & VALUE_MASK);
        if (val > FUTEX_SEM_VALUE_MAX - count) {
            errno = EOVERFLOW;
            return -1;
        }
        if (atomic_compare_exchange_weak_explicit(
                &sem->state, &s, s + (uint64_t)count,
                memory_order_acq_rel, memory_order_relaxed)) {
            break;
        }
    }

    /* Only invoke kernel FUTEX_WAKE syscall if sleeping waiters existed */
    uint32_t waiters = (uint32_t)(s >> 32);
    if (waiters > 0U) {
        uint32_t to_wake = count < waiters ? count : waiters;
        atomic_fetch_add_explicit(&sem->wakeups, 1, memory_order_relaxed);
        uint32_t *val_ptr = futex_val_word(sem);
        sys_futex(val_ptr, FUTEX_WAKE, to_wake, NULL, NULL, 0U);
    }

    return 0;
}

int futex_sem_post(futex_sem_t *sem) {
    return futex_sem_post_n(sem, 1U);
}

int futex_sem_getvalue(const futex_sem_t *sem, int *sval) {
    if (!validate_sem(sem) || !sval) {
        errno = EINVAL;
        return -1;
    }
    uint64_t s = atomic_load_explicit(&sem->state, memory_order_acquire);
    *sval = (int)(s & VALUE_MASK);
    return 0;
}

uint32_t futex_sem_getwaiters(const futex_sem_t *sem) {
    if (!validate_sem(sem)) {
        return 0;
    }
    uint64_t s = atomic_load_explicit(&sem->state, memory_order_acquire);
    return (uint32_t)(s >> 32);
}

void futex_sem_get_stats(const futex_sem_t *sem, futex_sem_stats_t *out) {
    if (!validate_sem(sem) || !out) {
        return;
    }
    uint64_t s = atomic_load_explicit(&sem->state, memory_order_acquire);
    out->current_value = (uint32_t)(s & VALUE_MASK);
    out->current_waiters = (uint32_t)(s >> 32);
    out->fast_acquires = atomic_load_explicit(&sem->fast_acquires, memory_order_relaxed);
    out->spin_acquires = atomic_load_explicit(&sem->spin_acquires, memory_order_relaxed);
    out->slow_acquires = atomic_load_explicit(&sem->slow_acquires, memory_order_relaxed);
    out->wakeups = atomic_load_explicit(&sem->wakeups, memory_order_relaxed);
    out->posts = atomic_load_explicit(&sem->posts, memory_order_relaxed);
}
