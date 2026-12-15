#include "sysv_sem.h"
#include "common.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int init_sem_array(int semid, int nsems,
                          const unsigned short *init_vals, unsigned short init_default) {
    unsigned short *arr = calloc((size_t)nsems, sizeof(unsigned short));
    if (!arr) {
        errno = ENOMEM;
        return -1;
    }
    for (int i = 0; i < nsems; i++) {
        arr[i] = init_vals ? init_vals[i] : init_default;
    }
    union sysv_semun arg;
    arg.array = arr;
    int rc = semctl(semid, 0, SETALL, arg);
    int saved = errno;
    free(arr);
    errno = saved;
    return rc;
}

int sysv_sem_create(sysv_sem_t *s, const char *logical_name, int nsems,
                    const unsigned short *init_vals, unsigned short init_default) {
    if (!s || !logical_name || nsems <= 0) {
        errno = EINVAL;
        return -1;
    }
    memset(s, 0, sizeof(*s));
    snprintf(s->logical_name, sizeof(s->logical_name), "%s", logical_name);

    key_t key = ipc_make_ftok_key(logical_name, NULL, 0);
    if (key == (key_t)-1) {
        return -1;
    }

    /* Clean any stale semaphore array on the same key before creating exclusively */
    int old_id = semget(key, 0, 0);
    if (old_id != -1) {
        semctl(old_id, 0, IPC_RMID);
    }

    int semid = semget(key, nsems, IPC_CREAT | IPC_EXCL | 0666);
    if (semid == -1) {
        return -1;
    }

    if (init_sem_array(semid, nsems, init_vals, init_default) == -1) {
        int saved = errno;
        semctl(semid, 0, IPC_RMID);
        errno = saved;
        return -1;
    }

    s->semid = semid;
    s->key = key;
    s->nsems = nsems;
    s->owner = true;
    return 0;
}

int sysv_sem_create_private(sysv_sem_t *s, int nsems,
                            const unsigned short *init_vals, unsigned short init_default) {
    if (!s || nsems <= 0) {
        errno = EINVAL;
        return -1;
    }
    memset(s, 0, sizeof(*s));
    int semid = semget(IPC_PRIVATE, nsems, IPC_CREAT | 0666);
    if (semid == -1) {
        return -1;
    }
    if (init_sem_array(semid, nsems, init_vals, init_default) == -1) {
        int saved = errno;
        semctl(semid, 0, IPC_RMID);
        errno = saved;
        return -1;
    }
    s->semid = semid;
    s->key = IPC_PRIVATE;
    s->nsems = nsems;
    s->owner = true;
    return 0;
}

int sysv_sem_open(sysv_sem_t *s, const char *logical_name, int nsems) {
    if (!s || !logical_name || nsems < 0) {
        errno = EINVAL;
        return -1;
    }
    memset(s, 0, sizeof(*s));
    snprintf(s->logical_name, sizeof(s->logical_name), "%s", logical_name);

    key_t key = ipc_make_ftok_key(logical_name, NULL, 0);
    if (key == (key_t)-1) {
        return -1;
    }

    int semid = semget(key, nsems, 0666);
    if (semid == -1) {
        return -1;
    }

    struct semid_ds ds;
    union sysv_semun arg;
    arg.buf = &ds;
    int actual_nsems = nsems;
    if (semctl(semid, 0, IPC_STAT, arg) == 0) {
        actual_nsems = (int)ds.sem_nsems;
    }

    s->semid = semid;
    s->key = key;
    s->nsems = actual_nsems;
    s->owner = false;
    return 0;
}

/*
 * TLPI Chapter 47.7 Safe Race-Free Initialization Protocol:
 * Allocates a 2-semaphore set:
 *   sem[0] = user semaphore initialized to `init_val`
 *   sem[1] = initialization sentinel (initialized to 0); creator executes
 *            semop(sem_num=1, sem_op=0) which immediately succeeds and causes
 *            the Linux kernel to stamp ds.sem_otime != 0 atomically AFTER
 *            SETALL has finished! Racing peers poll IPC_STAT until sem_otime != 0.
 */
int sysv_sem_open_or_create_safe(sysv_sem_t *s, const char *logical_name,
                                 unsigned short init_val, uint64_t wait_init_ms,
                                 bool *created_out) {
    if (!s || !logical_name) {
        errno = EINVAL;
        return -1;
    }
    memset(s, 0, sizeof(*s));
    snprintf(s->logical_name, sizeof(s->logical_name), "%s", logical_name);
    if (created_out) *created_out = false;

    key_t key = ipc_make_ftok_key(logical_name, NULL, 0);
    if (key == (key_t)-1) return -1;

    int semid = semget(key, 2, IPC_CREAT | IPC_EXCL | 0666);
    if (semid != -1) {
        /* We won the creation race: initialize values then stamp sem_otime != 0 */
        unsigned short vals[2] = { init_val, 0 };
        if (init_sem_array(semid, 2, vals, 0) == -1) {
            int saved = errno;
            semctl(semid, 0, IPC_RMID);
            errno = saved;
            return -1;
        }
        /* Wait-for-zero on sentinel sem[1] (already 0) stamps kernel sem_otime != 0 */
        struct sembuf stamp = { .sem_num = 1, .sem_op = 0, .sem_flg = 0 };
        if (semop(semid, &stamp, 1) == -1) {
            int saved = errno;
            semctl(semid, 0, IPC_RMID);
            errno = saved;
            return -1;
        }
        s->semid = semid;
        s->key = key;
        s->nsems = 2;
        s->owner = true;
        if (created_out) *created_out = true;
        return 0;
    }

    if (errno != EEXIST) return -1;

    /* Another process created the set first: open and wait until sem_otime != 0 */
    semid = semget(key, 2, 0666);
    if (semid == -1) return -1;

    uint64_t deadline = ipc_now_ms() + (wait_init_ms > 0 ? wait_init_ms : 2000ULL);
    struct semid_ds ds;
    union sysv_semun arg;
    arg.buf = &ds;

    for (;;) {
        if (semctl(semid, 0, IPC_STAT, arg) == -1) return -1;
        if (ds.sem_otime != 0) {
            /* Creator has finished SETALL + stamp semop -> safe to use! */
            s->semid = semid;
            s->key = key;
            s->nsems = 2;
            s->owner = false;
            return 0;
        }
        if (ipc_now_ms() >= deadline) {
            errno = ETIMEDOUT;
            return -1;
        }
        ipc_sleep_us(500);
    }
}

int sysv_sem_destroy(sysv_sem_t *s) {
    if (!s) {
        return -1;
    }
    int rc = 0;
    if (s->semid >= 0) {
        rc = semctl(s->semid, 0, IPC_RMID);
        s->semid = -1;
    }
    if (s->logical_name[0] != '\0') {
        ipc_remove_ftok_file(s->logical_name);
    }
    return rc;
}

int sysv_sem_wait(int semid, unsigned short semnum, bool use_undo) {
    struct sembuf op = {
        .sem_num = semnum,
        .sem_op = -1,
        .sem_flg = use_undo ? SEM_UNDO : 0
    };
    return semop(semid, &op, 1);
}

int sysv_sem_trywait(int semid, unsigned short semnum, bool use_undo) {
    struct sembuf op = {
        .sem_num = semnum,
        .sem_op = -1,
        .sem_flg = (short)(IPC_NOWAIT | (use_undo ? SEM_UNDO : 0))
    };
    return semop(semid, &op, 1);
}

int sysv_sem_timedwait_ms(int semid, unsigned short semnum, uint64_t timeout_ms, bool use_undo) {
    struct sembuf op = {
        .sem_num = semnum,
        .sem_op = -1,
        .sem_flg = use_undo ? SEM_UNDO : 0
    };
    struct timespec ts;
    ipc_rel_timespec_from_ms(timeout_ms, &ts);
    int rc = semtimedop(semid, &op, 1, &ts);
    if (rc == -1 && errno == EAGAIN) {
        /* Normalize semtimedop's EAGAIN timeout code to POSIX ETIMEDOUT */
        errno = ETIMEDOUT;
    }
    return rc;
}

int sysv_sem_post(int semid, unsigned short semnum, bool use_undo) {
    struct sembuf op = {
        .sem_num = semnum,
        .sem_op = 1,
        .sem_flg = use_undo ? SEM_UNDO : 0
    };
    return semop(semid, &op, 1);
}

int sysv_sem_add(int semid, unsigned short semnum, short delta, bool use_undo) {
    struct sembuf op = {
        .sem_num = semnum,
        .sem_op = delta,
        .sem_flg = use_undo ? SEM_UNDO : 0
    };
    return semop(semid, &op, 1);
}

int sysv_sem_wait_zero(int semid, unsigned short semnum) {
    struct sembuf op = {
        .sem_num = semnum,
        .sem_op = 0,
        .sem_flg = 0
    };
    return semop(semid, &op, 1);
}

int sysv_sem_timedwait_zero_ms(int semid, unsigned short semnum, uint64_t timeout_ms) {
    struct sembuf op = {
        .sem_num = semnum,
        .sem_op = 0,
        .sem_flg = 0
    };
    struct timespec ts;
    ipc_rel_timespec_from_ms(timeout_ms, &ts);
    int rc = semtimedop(semid, &op, 1, &ts);
    if (rc == -1 && errno == EAGAIN) {
        errno = ETIMEDOUT;
    }
    return rc;
}

int sysv_sem_op_batch(int semid, struct sembuf *ops, size_t nops) {
    return semop(semid, ops, nops);
}

int sysv_sem_timedop_batch_ms(int semid, struct sembuf *ops, size_t nops, uint64_t timeout_ms) {
    struct timespec ts;
    ipc_rel_timespec_from_ms(timeout_ms, &ts);
    int rc = semtimedop(semid, ops, nops, &ts);
    if (rc == -1 && errno == EAGAIN) {
        errno = ETIMEDOUT;
    }
    return rc;
}

int sysv_sem_getval(int semid, unsigned short semnum) {
    return semctl(semid, semnum, GETVAL);
}

int sysv_sem_setval(int semid, unsigned short semnum, int val) {
    union sysv_semun arg;
    arg.val = val;
    return semctl(semid, semnum, SETVAL, arg);
}

int sysv_sem_get_meta(int semid, unsigned short semnum, sysv_sem_meta_t *out) {
    if (!out || semid < 0) {
        errno = EINVAL;
        return -1;
    }
    memset(out, 0, sizeof(*out));
    struct semid_ds ds;
    union sysv_semun arg;
    arg.buf = &ds;
    if (semctl(semid, 0, IPC_STAT, arg) == -1) {
        return -1;
    }
    out->semid = semid;
    out->key = ds.sem_perm.__key;
    out->semnum = semnum;
    out->semval = semctl(semid, semnum, GETVAL);
    out->semncnt = semctl(semid, semnum, GETNCNT);
    out->semzcnt = semctl(semid, semnum, GETZCNT);
    out->sempid = (pid_t)semctl(semid, semnum, GETPID);
    out->nsems = (int)ds.sem_nsems;
    out->uid = ds.sem_perm.uid;
    out->gid = ds.sem_perm.gid;
    out->mode = ds.sem_perm.mode;
    out->sem_otime = ds.sem_otime;
    out->sem_ctime = ds.sem_ctime;
    return 0;
}
