#ifndef SEM_IPC_POSIX_SEM_H
#define SEM_IPC_POSIX_SEM_H

#include <stdbool.h>
#include <stdint.h>
#include <semaphore.h>

/* POSIX Named Semaphore (NetBSD kernel _ksem / Linux /dev/shm/sem.<name>) */
typedef struct {
    sem_t *sem;
    char name[128]; /* Leading '/' included */
    bool owner;
} posix_named_sem_t;

int posix_named_sem_create(posix_named_sem_t *s, const char *logical_name, unsigned int initial_val);
int posix_named_sem_open(posix_named_sem_t *s, const char *logical_name);
int posix_named_sem_wait(posix_named_sem_t *s);
int posix_named_sem_trywait(posix_named_sem_t *s);
int posix_named_sem_timedwait_ms(posix_named_sem_t *s, uint64_t timeout_ms);
int posix_named_sem_post(posix_named_sem_t *s);
int posix_named_sem_getvalue(posix_named_sem_t *s, int *val);
void posix_named_sem_close(posix_named_sem_t *s);
void posix_named_sem_destroy(posix_named_sem_t *s);

/* POSIX Unnamed Process-Shared Semaphore (sem_init(pshared=1) backed by POSIX shm + mmap) */
typedef struct {
    sem_t *sem; /* Points into mapped shared memory */
    int shm_fd;
    char shm_name[128];
    bool owner;
} posix_unnamed_sem_t;

int posix_unnamed_sem_create(posix_unnamed_sem_t *s, const char *logical_name, unsigned int initial_val);
int posix_unnamed_sem_open(posix_unnamed_sem_t *s, const char *logical_name);
int posix_unnamed_sem_wait(posix_unnamed_sem_t *s);
int posix_unnamed_sem_trywait(posix_unnamed_sem_t *s);
int posix_unnamed_sem_timedwait_ms(posix_unnamed_sem_t *s, uint64_t timeout_ms);
int posix_unnamed_sem_post(posix_unnamed_sem_t *s);
int posix_unnamed_sem_getvalue(posix_unnamed_sem_t *s, int *val);
void posix_unnamed_sem_close(posix_unnamed_sem_t *s);
void posix_unnamed_sem_destroy(posix_unnamed_sem_t *s);

#endif /* SEM_IPC_POSIX_SEM_H */
