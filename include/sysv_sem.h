#ifndef SEM_IPC_SYSV_SEM_H
#define SEM_IPC_SYSV_SEM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/ipc.h>
#include <sys/sem.h>
#include <sys/types.h>
#include <time.h>

/* Portable union semun required by semctl(2) on Linux */
union sysv_semun {
    int val;
    struct semid_ds *buf;
    unsigned short *array;
    struct seminfo *__buf;
};

typedef struct {
    int semid;
    key_t key;
    int nsems;
    bool owner;
    char logical_name[128];
} sysv_sem_t;

typedef struct {
    int semid;
    key_t key;
    int semnum;
    int semval;    /* Current semaphore value */
    int semncnt;   /* Processes waiting for semval to increase */
    int semzcnt;   /* Processes waiting for semval to become zero */
    pid_t sempid;  /* PID of last process performing semop */
    int nsems;     /* Number of semaphores in set */
    uid_t uid;
    gid_t gid;
    unsigned short mode;
    time_t sem_otime;
    time_t sem_ctime;
} sysv_sem_meta_t;

/* Create a new System V semaphore set (of nsems) initialized with init_vals[] (or all init_default if NULL) */
int sysv_sem_create(sysv_sem_t *s, const char *logical_name, int nsems,
                    const unsigned short *init_vals, unsigned short init_default);

/* Create an IPC_PRIVATE System V semaphore set (for related forked processes) */
int sysv_sem_create_private(sysv_sem_t *s, int nsems,
                            const unsigned short *init_vals, unsigned short init_default);

/* Open an existing System V semaphore set by logical name */
int sysv_sem_open(sysv_sem_t *s, const char *logical_name, int nsems);

/*
 * TLPI Chapter 47.7 Safe Race-Free Open-or-Create Handshake (sem_otime != 0):
 * Eliminates the classic System V initialization race when multiple unrelated
 * processes race concurrently to create & initialize the same semaphore key.
 *   - Winner (IPC_CREAT|IPC_EXCL) runs SETVAL/SETALL then executes a no-op
 *     semop (+0 on a reserved sentinel or init op) so the kernel sets sem_otime != 0.
 *   - Racing peers (EEXIST) poll IPC_STAT until sem_otime != 0 (up to timeout_ms).
 * Sets *created_out = true for the winning creator process.
 */
int sysv_sem_open_or_create_safe(sysv_sem_t *s, const char *logical_name,
                                 unsigned short init_val, uint64_t wait_init_ms,
                                 bool *created_out);

/* Remove semaphore set from kernel (IPC_RMID) and clean ftok backing file */
int sysv_sem_destroy(sysv_sem_t *s);

/* Single-semaphore operations */
int sysv_sem_wait(int semid, unsigned short semnum, bool use_undo);
int sysv_sem_trywait(int semid, unsigned short semnum, bool use_undo);
int sysv_sem_timedwait_ms(int semid, unsigned short semnum, uint64_t timeout_ms, bool use_undo);
int sysv_sem_post(int semid, unsigned short semnum, bool use_undo);
int sysv_sem_add(int semid, unsigned short semnum, short delta, bool use_undo);
int sysv_sem_wait_zero(int semid, unsigned short semnum);
int sysv_sem_timedwait_zero_ms(int semid, unsigned short semnum, uint64_t timeout_ms);

/* Atomic multi-semaphore batch operations (exclusive System V capability) */
int sysv_sem_op_batch(int semid, struct sembuf *ops, size_t nops);
int sysv_sem_timedop_batch_ms(int semid, struct sembuf *ops, size_t nops, uint64_t timeout_ms);

/* Inspection helpers */
int sysv_sem_getval(int semid, unsigned short semnum);
int sysv_sem_setval(int semid, unsigned short semnum, int val);
int sysv_sem_get_meta(int semid, unsigned short semnum, sysv_sem_meta_t *out);

#endif /* SEM_IPC_SYSV_SEM_H */
