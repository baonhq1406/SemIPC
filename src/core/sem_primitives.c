#include "sem_primitives.h"
#include "common.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

/* ===================== 1. Reusable IPC Barrier ===================== */

typedef struct {
    int parties;
    int count;
    atomic_uint_fast64_t generation;
} barrier_shm_t;

int ipc_barrier_create(ipc_barrier_t *b, ipc_backend_t backend, const char *name, int parties) {
    if (!b || !name || parties < 1) {
        errno = EINVAL;
        return -1;
    }
    memset(b, 0, sizeof(*b));
    b->backend = backend;
    b->owner = true;
    snprintf(b->name, sizeof(b->name), "%s", name);

    char n_shm[128], n_mtx[128], n_t1[128], n_t2[128];
    snprintf(n_shm, sizeof(n_shm), "bar_shm_%s", name);
    snprintf(n_mtx, sizeof(n_mtx), "bar_mtx_%s", name);
    snprintf(n_t1,  sizeof(n_t1),  "bar_t1_%s",  name);
    snprintf(n_t2,  sizeof(n_t2),  "bar_t2_%s",  name);

    if (ipc_shm_create(&b->shm, n_shm, sizeof(barrier_shm_t)) != 0) return -1;
    barrier_shm_t *st = (barrier_shm_t *)b->shm.addr;
    st->parties = parties;
    st->count = 0;
    atomic_init(&st->generation, 0);

    b->mutex      = ipc_sem_create(backend, n_mtx, 1);
    b->turnstile1 = ipc_sem_create(backend, n_t1,  0);
    b->turnstile2 = ipc_sem_create(backend, n_t2,  1);
    if (!b->mutex || !b->turnstile1 || !b->turnstile2) {
        ipc_barrier_destroy(b);
        return -1;
    }
    return 0;
}

int ipc_barrier_open(ipc_barrier_t *b, ipc_backend_t backend, const char *name) {
    if (!b || !name) {
        errno = EINVAL;
        return -1;
    }
    memset(b, 0, sizeof(*b));
    b->backend = backend;
    b->owner = false;
    snprintf(b->name, sizeof(b->name), "%s", name);

    char n_shm[128], n_mtx[128], n_t1[128], n_t2[128];
    snprintf(n_shm, sizeof(n_shm), "bar_shm_%s", name);
    snprintf(n_mtx, sizeof(n_mtx), "bar_mtx_%s", name);
    snprintf(n_t1,  sizeof(n_t1),  "bar_t1_%s",  name);
    snprintf(n_t2,  sizeof(n_t2),  "bar_t2_%s",  name);

    if (ipc_shm_open(&b->shm, n_shm, sizeof(barrier_shm_t)) != 0) return -1;
    b->mutex      = ipc_sem_open_existing(backend, n_mtx);
    b->turnstile1 = ipc_sem_open_existing(backend, n_t1);
    b->turnstile2 = ipc_sem_open_existing(backend, n_t2);
    if (!b->mutex || !b->turnstile1 || !b->turnstile2) {
        ipc_barrier_close(b);
        return -1;
    }
    return 0;
}

int ipc_barrier_wait(ipc_barrier_t *b) {
    if (!b || !b->shm.addr) { errno = EINVAL; return -1; }
    barrier_shm_t *st = (barrier_shm_t *)b->shm.addr;

    /* Phase 1: Arrival turnstile */
    while (ipc_sem_wait(b->mutex) == -1 && errno == EINTR) {}
    st->count++;
    if (st->count == st->parties) {
        while (ipc_sem_wait(b->turnstile2) == -1 && errno == EINTR) {}
        ipc_sem_post(b->turnstile1);
    }
    ipc_sem_post(b->mutex);

    while (ipc_sem_wait(b->turnstile1) == -1 && errno == EINTR) {}
    ipc_sem_post(b->turnstile1);

    /* Phase 2: Departure turnstile (resets barrier cleanly for reuse) */
    while (ipc_sem_wait(b->mutex) == -1 && errno == EINTR) {}
    st->count--;
    if (st->count == 0) {
        while (ipc_sem_wait(b->turnstile1) == -1 && errno == EINTR) {}
        atomic_fetch_add_explicit(&st->generation, 1, memory_order_release);
        ipc_sem_post(b->turnstile2);
    }
    ipc_sem_post(b->mutex);

    while (ipc_sem_wait(b->turnstile2) == -1 && errno == EINTR) {}
    ipc_sem_post(b->turnstile2);
    return 0;
}

uint64_t ipc_barrier_generation(const ipc_barrier_t *b) {
    if (!b || !b->shm.addr) return 0;
    const barrier_shm_t *st = (const barrier_shm_t *)b->shm.addr;
    return atomic_load_explicit(&st->generation, memory_order_acquire);
}

void ipc_barrier_close(ipc_barrier_t *b) {
    if (!b) return;
    ipc_sem_close(b->mutex);
    ipc_sem_close(b->turnstile1);
    ipc_sem_close(b->turnstile2);
    b->mutex = b->turnstile1 = b->turnstile2 = NULL;
    ipc_shm_close(&b->shm);
}

void ipc_barrier_destroy(ipc_barrier_t *b) {
    if (!b) return;
    ipc_sem_destroy(b->mutex);
    ipc_sem_destroy(b->turnstile1);
    ipc_sem_destroy(b->turnstile2);
    b->mutex = b->turnstile1 = b->turnstile2 = NULL;
    ipc_shm_destroy(&b->shm);
}

/* ===================== 2. Fair IPC RWLock ===================== */

typedef struct {
    int readers;
    atomic_int active_readers_view;
} rwlock_shm_t;

int ipc_rwlock_create(ipc_rwlock_t *rw, ipc_backend_t backend, const char *name) {
    if (!rw || !name) { errno = EINVAL; return -1; }
    memset(rw, 0, sizeof(*rw));
    rw->backend = backend;
    rw->owner = true;
    snprintf(rw->name, sizeof(rw->name), "%s", name);

    char n_shm[128], n_turn[128], n_mtx[128], n_room[128];
    snprintf(n_shm,  sizeof(n_shm),  "rwl_shm_%s",  name);
    snprintf(n_turn, sizeof(n_turn), "rwl_turn_%s", name);
    snprintf(n_mtx,  sizeof(n_mtx),  "rwl_mtx_%s",  name);
    snprintf(n_room, sizeof(n_room), "rwl_room_%s", name);

    if (ipc_shm_create(&rw->shm, n_shm, sizeof(rwlock_shm_t)) != 0) return -1;
    rwlock_shm_t *st = (rwlock_shm_t *)rw->shm.addr;
    st->readers = 0;
    atomic_init(&st->active_readers_view, 0);

    rw->turnstile  = ipc_sem_create(backend, n_turn, 1);
    rw->mutex      = ipc_sem_create(backend, n_mtx,  1);
    rw->room_empty = ipc_sem_create(backend, n_room, 1);
    if (!rw->turnstile || !rw->mutex || !rw->room_empty) {
        ipc_rwlock_destroy(rw);
        return -1;
    }
    return 0;
}

int ipc_rwlock_open(ipc_rwlock_t *rw, ipc_backend_t backend, const char *name) {
    if (!rw || !name) { errno = EINVAL; return -1; }
    memset(rw, 0, sizeof(*rw));
    rw->backend = backend;
    rw->owner = false;
    snprintf(rw->name, sizeof(rw->name), "%s", name);

    char n_shm[128], n_turn[128], n_mtx[128], n_room[128];
    snprintf(n_shm,  sizeof(n_shm),  "rwl_shm_%s",  name);
    snprintf(n_turn, sizeof(n_turn), "rwl_turn_%s", name);
    snprintf(n_mtx,  sizeof(n_mtx),  "rwl_mtx_%s",  name);
    snprintf(n_room, sizeof(n_room), "rwl_room_%s", name);

    if (ipc_shm_open(&rw->shm, n_shm, sizeof(rwlock_shm_t)) != 0) return -1;
    rw->turnstile  = ipc_sem_open_existing(backend, n_turn);
    rw->mutex      = ipc_sem_open_existing(backend, n_mtx);
    rw->room_empty = ipc_sem_open_existing(backend, n_room);
    if (!rw->turnstile || !rw->mutex || !rw->room_empty) {
        ipc_rwlock_close(rw);
        return -1;
    }
    return 0;
}

int ipc_rwlock_rdlock(ipc_rwlock_t *rw) {
    if (!rw || !rw->shm.addr) { errno = EINVAL; return -1; }
    rwlock_shm_t *st = (rwlock_shm_t *)rw->shm.addr;

    while (ipc_sem_wait(rw->turnstile) == -1 && errno == EINTR) {}
    ipc_sem_post(rw->turnstile);

    while (ipc_sem_wait(rw->mutex) == -1 && errno == EINTR) {}
    st->readers++;
    if (st->readers == 1) {
        while (ipc_sem_wait(rw->room_empty) == -1 && errno == EINTR) {}
    }
    atomic_store_explicit(&st->active_readers_view, st->readers, memory_order_release);
    ipc_sem_post(rw->mutex);
    return 0;
}

int ipc_rwlock_rdunlock(ipc_rwlock_t *rw) {
    if (!rw || !rw->shm.addr) { errno = EINVAL; return -1; }
    rwlock_shm_t *st = (rwlock_shm_t *)rw->shm.addr;

    while (ipc_sem_wait(rw->mutex) == -1 && errno == EINTR) {}
    st->readers--;
    atomic_store_explicit(&st->active_readers_view, st->readers, memory_order_release);
    if (st->readers == 0) {
        ipc_sem_post(rw->room_empty);
    }
    ipc_sem_post(rw->mutex);
    return 0;
}

int ipc_rwlock_wrlock(ipc_rwlock_t *rw) {
    if (!rw || !rw->shm.addr) { errno = EINVAL; return -1; }
    while (ipc_sem_wait(rw->turnstile) == -1 && errno == EINTR) {}
    while (ipc_sem_wait(rw->room_empty) == -1 && errno == EINTR) {}
    return 0;
}

int ipc_rwlock_wrunlock(ipc_rwlock_t *rw) {
    if (!rw || !rw->shm.addr) { errno = EINVAL; return -1; }
    ipc_sem_post(rw->room_empty);
    ipc_sem_post(rw->turnstile);
    return 0;
}

int ipc_rwlock_active_readers(const ipc_rwlock_t *rw) {
    if (!rw || !rw->shm.addr) return 0;
    const rwlock_shm_t *st = (const rwlock_shm_t *)rw->shm.addr;
    return atomic_load_explicit(&st->active_readers_view, memory_order_acquire);
}

void ipc_rwlock_close(ipc_rwlock_t *rw) {
    if (!rw) return;
    ipc_sem_close(rw->turnstile);
    ipc_sem_close(rw->mutex);
    ipc_sem_close(rw->room_empty);
    rw->turnstile = rw->mutex = rw->room_empty = NULL;
    ipc_shm_close(&rw->shm);
}

void ipc_rwlock_destroy(ipc_rwlock_t *rw) {
    if (!rw) return;
    ipc_sem_destroy(rw->turnstile);
    ipc_sem_destroy(rw->mutex);
    ipc_sem_destroy(rw->room_empty);
    rw->turnstile = rw->mutex = rw->room_empty = NULL;
    ipc_shm_destroy(&rw->shm);
}

/* ===================== 3. IPC Bounded Ring Buffer ===================== */

#define RINGBUF_MAGIC 0x52425546U

typedef struct {
    uint32_t magic;
    uint32_t capacity;
    uint32_t elem_size;
    uint32_t head;
    uint32_t tail;
    atomic_uint count;
    atomic_uint_fast64_t total_pushed;
    atomic_uint_fast64_t total_popped;
    unsigned char data[IPC_RINGBUF_MAX_SLOTS * IPC_RINGBUF_MAX_ELEM];
} ringbuf_shm_t;

int ipc_ringbuf_create(ipc_ringbuf_t *rb, ipc_backend_t backend, const char *name,
                       uint32_t capacity, uint32_t elem_size) {
    if (!rb || !name || capacity == 0 || capacity > IPC_RINGBUF_MAX_SLOTS ||
        elem_size == 0 || elem_size > IPC_RINGBUF_MAX_ELEM) {
        errno = EINVAL;
        return -1;
    }
    memset(rb, 0, sizeof(*rb));
    rb->backend = backend;
    rb->owner = true;
    snprintf(rb->name, sizeof(rb->name), "%s", name);

    char n_shm[128], n_emp[128], n_ful[128], n_mtx[128];
    snprintf(n_shm, sizeof(n_shm), "rb_shm_%s", name);
    snprintf(n_emp, sizeof(n_emp), "rb_emp_%s", name);
    snprintf(n_ful, sizeof(n_ful), "rb_ful_%s", name);
    snprintf(n_mtx, sizeof(n_mtx), "rb_mtx_%s", name);

    if (ipc_shm_create(&rb->shm, n_shm, sizeof(ringbuf_shm_t)) != 0) return -1;
    ringbuf_shm_t *st = (ringbuf_shm_t *)rb->shm.addr;
    st->magic = RINGBUF_MAGIC;
    st->capacity = capacity;
    st->elem_size = elem_size;
    st->head = 0;
    st->tail = 0;
    atomic_init(&st->count, 0);
    atomic_init(&st->total_pushed, 0);
    atomic_init(&st->total_popped, 0);

    rb->empty = ipc_sem_create(backend, n_emp, capacity);
    rb->full  = ipc_sem_create(backend, n_ful, 0);
    rb->mutex = ipc_sem_create(backend, n_mtx, 1);
    if (!rb->empty || !rb->full || !rb->mutex) {
        ipc_ringbuf_destroy(rb);
        return -1;
    }
    return 0;
}

int ipc_ringbuf_open(ipc_ringbuf_t *rb, ipc_backend_t backend, const char *name) {
    if (!rb || !name) { errno = EINVAL; return -1; }
    memset(rb, 0, sizeof(*rb));
    rb->backend = backend;
    rb->owner = false;
    snprintf(rb->name, sizeof(rb->name), "%s", name);

    char n_shm[128], n_emp[128], n_ful[128], n_mtx[128];
    snprintf(n_shm, sizeof(n_shm), "rb_shm_%s", name);
    snprintf(n_emp, sizeof(n_emp), "rb_emp_%s", name);
    snprintf(n_ful, sizeof(n_ful), "rb_ful_%s", name);
    snprintf(n_mtx, sizeof(n_mtx), "rb_mtx_%s", name);

    if (ipc_shm_open(&rb->shm, n_shm, sizeof(ringbuf_shm_t)) != 0) return -1;
    ringbuf_shm_t *st = (ringbuf_shm_t *)rb->shm.addr;
    if (st->magic != RINGBUF_MAGIC) {
        ipc_shm_close(&rb->shm);
        errno = EINVAL;
        return -1;
    }
    rb->empty = ipc_sem_open_existing(backend, n_emp);
    rb->full  = ipc_sem_open_existing(backend, n_ful);
    rb->mutex = ipc_sem_open_existing(backend, n_mtx);
    if (!rb->empty || !rb->full || !rb->mutex) {
        ipc_ringbuf_close(rb);
        return -1;
    }
    return 0;
}

static void ringbuf_commit_push(ipc_ringbuf_t *rb, const void *elem) {
    ringbuf_shm_t *st = (ringbuf_shm_t *)rb->shm.addr;
    while (ipc_sem_wait(rb->mutex) == -1 && errno == EINTR) {}
    unsigned char *dst = st->data + (size_t)st->tail * st->elem_size;
    memcpy(dst, elem, st->elem_size);
    st->tail = (st->tail + 1U) % st->capacity;
    atomic_fetch_add_explicit(&st->count, 1, memory_order_release);
    atomic_fetch_add_explicit(&st->total_pushed, 1, memory_order_relaxed);
    ipc_sem_post(rb->mutex);
    ipc_sem_post(rb->full);
}

static void ringbuf_commit_pop(ipc_ringbuf_t *rb, void *out_elem) {
    ringbuf_shm_t *st = (ringbuf_shm_t *)rb->shm.addr;
    while (ipc_sem_wait(rb->mutex) == -1 && errno == EINTR) {}
    const unsigned char *src = st->data + (size_t)st->head * st->elem_size;
    memcpy(out_elem, src, st->elem_size);
    st->head = (st->head + 1U) % st->capacity;
    atomic_fetch_sub_explicit(&st->count, 1, memory_order_release);
    atomic_fetch_add_explicit(&st->total_popped, 1, memory_order_relaxed);
    ipc_sem_post(rb->mutex);
    ipc_sem_post(rb->empty);
}

int ipc_ringbuf_push(ipc_ringbuf_t *rb, const void *elem) {
    if (!rb || !elem) { errno = EINVAL; return -1; }
    if (ipc_sem_wait(rb->empty) != 0) return -1;
    ringbuf_commit_push(rb, elem);
    return 0;
}

int ipc_ringbuf_try_push(ipc_ringbuf_t *rb, const void *elem) {
    if (!rb || !elem) { errno = EINVAL; return -1; }
    if (ipc_sem_trywait(rb->empty) != 0) return -1;
    ringbuf_commit_push(rb, elem);
    return 0;
}

int ipc_ringbuf_timed_push_ms(ipc_ringbuf_t *rb, const void *elem, uint64_t timeout_ms) {
    if (!rb || !elem) { errno = EINVAL; return -1; }
    if (ipc_sem_timedwait_ms(rb->empty, timeout_ms) != 0) return -1;
    ringbuf_commit_push(rb, elem);
    return 0;
}

int ipc_ringbuf_pop(ipc_ringbuf_t *rb, void *out_elem) {
    if (!rb || !out_elem) { errno = EINVAL; return -1; }
    if (ipc_sem_wait(rb->full) != 0) return -1;
    ringbuf_commit_pop(rb, out_elem);
    return 0;
}

int ipc_ringbuf_try_pop(ipc_ringbuf_t *rb, void *out_elem) {
    if (!rb || !out_elem) { errno = EINVAL; return -1; }
    if (ipc_sem_trywait(rb->full) != 0) return -1;
    ringbuf_commit_pop(rb, out_elem);
    return 0;
}

int ipc_ringbuf_timed_pop_ms(ipc_ringbuf_t *rb, void *out_elem, uint64_t timeout_ms) {
    if (!rb || !out_elem) { errno = EINVAL; return -1; }
    if (ipc_sem_timedwait_ms(rb->full, timeout_ms) != 0) return -1;
    ringbuf_commit_pop(rb, out_elem);
    return 0;
}

int ipc_ringbuf_stats(const ipc_ringbuf_t *rb, ipc_ringbuf_stats_t *out) {
    if (!rb || !rb->shm.addr || !out) { errno = EINVAL; return -1; }
    const ringbuf_shm_t *st = (const ringbuf_shm_t *)rb->shm.addr;
    out->capacity = st->capacity;
    out->elem_size = st->elem_size;
    out->head = st->head;
    out->tail = st->tail;
    out->count = atomic_load_explicit(&st->count, memory_order_acquire);
    out->total_pushed = atomic_load_explicit(&st->total_pushed, memory_order_relaxed);
    out->total_popped = atomic_load_explicit(&st->total_popped, memory_order_relaxed);
    return 0;
}

void ipc_ringbuf_close(ipc_ringbuf_t *rb) {
    if (!rb) return;
    ipc_sem_close(rb->empty);
    ipc_sem_close(rb->full);
    ipc_sem_close(rb->mutex);
    rb->empty = rb->full = rb->mutex = NULL;
    ipc_shm_close(&rb->shm);
}

void ipc_ringbuf_destroy(ipc_ringbuf_t *rb) {
    if (!rb) return;
    ipc_sem_destroy(rb->empty);
    ipc_sem_destroy(rb->full);
    ipc_sem_destroy(rb->mutex);
    rb->empty = rb->full = rb->mutex = NULL;
    ipc_shm_destroy(&rb->shm);
}
