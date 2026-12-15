#ifndef SEM_IPC_UNIFIED_H
#define SEM_IPC_UNIFIED_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "futex_sem.h"
#include "posix_sem.h"
#include "sysv_sem.h"

typedef enum {
    IPC_BACKEND_SYSV = 0,
    IPC_BACKEND_POSIX_NAMED = 1,
    IPC_BACKEND_POSIX_UNNAMED = 2,
    IPC_BACKEND_CUSTOM_FUTEX = 3,
    IPC_BACKEND_COUNT = 4
} ipc_backend_t;

typedef struct {
    ipc_backend_t backend;
    char name[128];
    bool owner;
    bool sysv_undo;
    union {
        sysv_sem_t sysv;
        posix_named_sem_t pnamed;
        posix_unnamed_sem_t punnamed;
        struct {
            futex_sem_t *sem;
            int shm_fd;
            char shm_name[128];
        } futex;
    } impl;
} ipc_sem_t;

/* Polymorphic Semaphore API */
ipc_sem_t *ipc_sem_create(ipc_backend_t backend, const char *logical_name, unsigned int initial_val);
ipc_sem_t *ipc_sem_open_existing(ipc_backend_t backend, const char *logical_name);
int ipc_sem_wait(ipc_sem_t *s);
int ipc_sem_trywait(ipc_sem_t *s);
int ipc_sem_timedwait_ms(ipc_sem_t *s, uint64_t timeout_ms);
int ipc_sem_post(ipc_sem_t *s);
int ipc_sem_getvalue(ipc_sem_t *s, int *val);
void ipc_sem_close(ipc_sem_t *s);
void ipc_sem_destroy(ipc_sem_t *s);

/* Optional stats query for Custom Futex backend (returns 0 on success, -1 if not futex) */
int ipc_sem_get_futex_stats(ipc_sem_t *s, futex_sem_stats_t *out);

/* Backend name & CLI parser ("sysv", "posix-named", "posix-unnamed", "futex") */
const char *ipc_backend_name(ipc_backend_t backend);
const char *ipc_backend_short_name(ipc_backend_t backend);
int ipc_backend_parse(const char *str, ipc_backend_t *out);

/* Convenient POSIX Shared Memory Region Helper */
typedef struct {
    void *addr;
    size_t size;
    int fd;
    char name[128];
    bool owner;
} ipc_shm_t;

int ipc_shm_create(ipc_shm_t *shm, const char *logical_name, size_t size);
int ipc_shm_open(ipc_shm_t *shm, const char *logical_name, size_t size);
void ipc_shm_close(ipc_shm_t *shm);
void ipc_shm_destroy(ipc_shm_t *shm);

#endif /* SEM_IPC_UNIFIED_H */
