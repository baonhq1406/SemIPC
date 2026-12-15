#ifndef SEM_IPC_PRIMITIVES_H
#define SEM_IPC_PRIMITIVES_H

#include "ipc_sem.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* =========================================================================
 * 1. Reusable Two-Phase Multi-Process Barrier (Works on ALL 4 Backends)
 *    Implements Allen Downey's 2-turnstile reusable barrier using 3 semaphores.
 * ========================================================================= */
typedef struct {
    ipc_backend_t backend;
    char name[96];
    bool owner;
    ipc_shm_t shm;
    ipc_sem_t *mutex;
    ipc_sem_t *turnstile1;
    ipc_sem_t *turnstile2;
} ipc_barrier_t;

int ipc_barrier_create(ipc_barrier_t *b, ipc_backend_t backend, const char *name, int parties);
int ipc_barrier_open(ipc_barrier_t *b, ipc_backend_t backend, const char *name);
int ipc_barrier_wait(ipc_barrier_t *b);
uint64_t ipc_barrier_generation(const ipc_barrier_t *b);
void ipc_barrier_close(ipc_barrier_t *b);
void ipc_barrier_destroy(ipc_barrier_t *b);

/* =========================================================================
 * 2. Fair Starvation-Free Multi-Process Readers-Writers Lock (3 Semaphores)
 *    Uses turnstile + mutex + room_empty so waiting writers are never starved.
 * ========================================================================= */
typedef struct {
    ipc_backend_t backend;
    char name[96];
    bool owner;
    ipc_shm_t shm;
    ipc_sem_t *turnstile;
    ipc_sem_t *mutex;
    ipc_sem_t *room_empty;
} ipc_rwlock_t;

int ipc_rwlock_create(ipc_rwlock_t *rw, ipc_backend_t backend, const char *name);
int ipc_rwlock_open(ipc_rwlock_t *rw, ipc_backend_t backend, const char *name);
int ipc_rwlock_rdlock(ipc_rwlock_t *rw);
int ipc_rwlock_rdunlock(ipc_rwlock_t *rw);
int ipc_rwlock_wrlock(ipc_rwlock_t *rw);
int ipc_rwlock_wrunlock(ipc_rwlock_t *rw);
int ipc_rwlock_active_readers(const ipc_rwlock_t *rw);
void ipc_rwlock_close(ipc_rwlock_t *rw);
void ipc_rwlock_destroy(ipc_rwlock_t *rw);

/* =========================================================================
 * 3. Multi-Process Bounded Shared-Memory Ring-Buffer Channel (3 Semaphores)
 *    Supports blocking, non-blocking (--try), and timed push/pop across
 *    unrelated processes with built-in telemetry counters.
 * ========================================================================= */
#define IPC_RINGBUF_MAX_SLOTS 64
#define IPC_RINGBUF_MAX_ELEM  512

typedef struct {
    ipc_backend_t backend;
    char name[96];
    bool owner;
    ipc_shm_t shm;
    ipc_sem_t *empty;
    ipc_sem_t *full;
    ipc_sem_t *mutex;
} ipc_ringbuf_t;

typedef struct {
    uint32_t capacity;
    uint32_t elem_size;
    uint32_t head;
    uint32_t tail;
    uint32_t count;
    uint64_t total_pushed;
    uint64_t total_popped;
} ipc_ringbuf_stats_t;

int ipc_ringbuf_create(ipc_ringbuf_t *rb, ipc_backend_t backend, const char *name,
                       uint32_t capacity, uint32_t elem_size);
int ipc_ringbuf_open(ipc_ringbuf_t *rb, ipc_backend_t backend, const char *name);
int ipc_ringbuf_push(ipc_ringbuf_t *rb, const void *elem);
int ipc_ringbuf_try_push(ipc_ringbuf_t *rb, const void *elem);
int ipc_ringbuf_timed_push_ms(ipc_ringbuf_t *rb, const void *elem, uint64_t timeout_ms);
int ipc_ringbuf_pop(ipc_ringbuf_t *rb, void *out_elem);
int ipc_ringbuf_try_pop(ipc_ringbuf_t *rb, void *out_elem);
int ipc_ringbuf_timed_pop_ms(ipc_ringbuf_t *rb, void *out_elem, uint64_t timeout_ms);
int ipc_ringbuf_stats(const ipc_ringbuf_t *rb, ipc_ringbuf_stats_t *out);
void ipc_ringbuf_close(ipc_ringbuf_t *rb);
void ipc_ringbuf_destroy(ipc_ringbuf_t *rb);

#endif /* SEM_IPC_PRIMITIVES_H */
