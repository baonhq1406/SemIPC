#ifndef SEM_IPC_SYSV_SEM_H
#define SEM_IPC_SYSV_SEM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/ipc.h>
#include <sys/sem.h>
#include <sys/types.h>

/* Portable union semun required by semctl(2) on NetBSD & Linux */
union sysv_semun {
    int val;
    struct semid_ds *buf;
    unsigned short *array;
};

typedef struct {
    int semid;
    key_t key;
    int nsems;
    bool owner;
    char logical_name[128];
} sysv_sem_t;

/* Create/open/destroy System V semaphore sets */
int sysv_sem_create(sysv_sem_t *s, const char *logical_name, int nsems,
                    const unsigned short *init_vals, unsigned short init_default);
int sysv_sem_create_private(sysv_sem_t *s, int nsems,
                            const unsigned short *init_vals, unsigned short init_default);
int sysv_sem_open(sysv_sem_t *s, const char *logical_name, int nsems);
int sysv_sem_destroy(sysv_sem_t *s);

/* Standard single-semaphore operations (with optional SEM_UNDO) */
int sysv_sem_wait(int semid, unsigned short semnum, bool use_undo);
int sysv_sem_trywait(int semid, unsigned short semnum, bool use_undo);
int sysv_sem_timedwait_ms(int semid, unsigned short semnum, uint64_t timeout_ms, bool use_undo);
int sysv_sem_post(int semid, unsigned short semnum, bool use_undo);

/* Exclusive System V features: Wait-For-Zero (sem_op == 0) & Atomic Multi-Op (nsops > 1) */
int sysv_sem_timedwait_zero_ms(int semid, unsigned short semnum, uint64_t timeout_ms);
int sysv_sem_op_batch(int semid, struct sembuf *ops, size_t nops);

/* Value getters/setters */
int sysv_sem_getval(int semid, unsigned short semnum);
int sysv_sem_setval(int semid, unsigned short semnum, int val);

#endif /* SEM_IPC_SYSV_SEM_H */
