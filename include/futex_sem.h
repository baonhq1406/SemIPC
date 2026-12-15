#ifndef SEM_IPC_FUTEX_SEM_H
#define SEM_IPC_FUTEX_SEM_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

#define FUTEX_SEM_MAGIC     0x53454D46U /* "SEMF" */
#define FUTEX_SEM_VALUE_MAX 0x7FFFFFFFU

/*
 * Bounded adaptive userspace spin iterations (with CPU pause hint) before
 * falling back to kernel SYS_futex(FUTEX_WAIT). Eliminates costly context
 * switches under short contended critical sections.
 */
#define FUTEX_SEM_SPIN_ITERS 64

typedef struct {
    uint64_t fast_acquires;   /* Acquired immediately via 0-syscall CAS           */
    uint64_t spin_acquires;   /* Acquired during bounded userspace spin (0 sysc.) */
    uint64_t slow_acquires;   /* Acquired after sleeping via SYS_futex FUTEX_WAIT */
    uint64_t wakeups;         /* SYS_futex FUTEX_WAKE calls issued by posters     */
    uint64_t posts;           /* Total post operations                            */
    uint32_t current_value;   /* Snapshot of current token count                  */
    uint32_t current_waiters; /* Snapshot of sleeping waiter count                */
} futex_sem_stats_t;

/*
 * Dual-cache-line aligned, process-shared counting semaphore built from scratch
 * on C11 64-bit atomics + raw Linux futex(2) syscalls.
 *
 * Design lessons incorporated from glibc NPTL (sem_waitcommon.c / BZ #12674)
 * and PostgreSQL (posix_sema.c SemTPadded):
 *   1. Cache Line 0 (64B): Hot 64-bit atomic state [waiters:32 | value:32]
 *      isolated on its own cache line to eliminate internal false sharing.
 *   2. Cache Line 1 (64B): Cold instrumentation counters (updated safely
 *      before token release on post to respect BZ #12674 lifetime rules).
 *   3. Non-private FUTEX_WAIT / FUTEX_WAIT_BITSET / FUTEX_WAKE hashes on the
 *      shared physical page so independent processes share one wait queue.
 */
typedef struct __attribute__((aligned(64))) {
    /* --- Cache Line 0: Hot synchronization word --- */
    atomic_uint_fast64_t state;
    uint32_t magic;
    uint32_t _pad0;
    unsigned char _cl_pad0[48];

    /* --- Cache Line 1: Isolated instrumentation counters --- */
    atomic_uint_fast64_t fast_acquires;
    atomic_uint_fast64_t spin_acquires;
    atomic_uint_fast64_t slow_acquires;
    atomic_uint_fast64_t wakeups;
    atomic_uint_fast64_t posts;
    unsigned char _cl_pad1[24];
} futex_sem_t;

int futex_sem_init(futex_sem_t *sem, uint32_t initial_value);
int futex_sem_wait(futex_sem_t *sem);
int futex_sem_trywait(futex_sem_t *sem);
int futex_sem_timedwait_ms(futex_sem_t *sem, uint64_t timeout_ms);
int futex_sem_post(futex_sem_t *sem);
int futex_sem_post_n(futex_sem_t *sem, uint32_t count);
int futex_sem_getvalue(const futex_sem_t *sem, int *sval);
uint32_t futex_sem_getwaiters(const futex_sem_t *sem);
void futex_sem_get_stats(const futex_sem_t *sem, futex_sem_stats_t *out);

#endif /* SEM_IPC_FUTEX_SEM_H */
