#include "posix_sem.h"
#include "common.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static int sem_timedwait_ms_impl(sem_t *sem, uint64_t timeout_ms) {
    if (!sem) {
        errno = EINVAL;
        return -1;
    }
    if (timeout_ms == 0) {
        int rc = sem_trywait(sem);
        if (rc == -1 && errno == EAGAIN) {
            errno = ETIMEDOUT;
        }
        return rc;
    }
    struct timespec abs_ts;
    ipc_abs_realtime_after_ms(timeout_ms, &abs_ts);
    return sem_timedwait(sem, &abs_ts);
}

/* ================= POSIX Named Semaphores ================= */

int posix_named_sem_create(posix_named_sem_t *s, const char *logical_name, unsigned int initial_val) {
    if (!s || !logical_name) {
        errno = EINVAL;
        return -1;
    }
    memset(s, 0, sizeof(*s));
    ipc_format_posix_name(LTHT_PREFIX, logical_name, s->name, sizeof(s->name));

    sem_unlink(s->name);
    sem_t *sem = sem_open(s->name, O_CREAT | O_EXCL, 0666, initial_val);
    if (sem == SEM_FAILED) {
        return -1;
    }
    s->sem   = sem;
    s->owner = true;
    return 0;
}

int posix_named_sem_open(posix_named_sem_t *s, const char *logical_name) {
    if (!s || !logical_name) {
        errno = EINVAL;
        return -1;
    }
    memset(s, 0, sizeof(*s));
    ipc_format_posix_name(LTHT_PREFIX, logical_name, s->name, sizeof(s->name));

    sem_t *sem = sem_open(s->name, 0);
    if (sem == SEM_FAILED) {
        return -1;
    }
    s->sem   = sem;
    s->owner = false;
    return 0;
}

int posix_named_sem_wait(posix_named_sem_t *s) {
    if (!s || !s->sem) { errno = EINVAL; return -1; }
    return sem_wait(s->sem);
}

int posix_named_sem_trywait(posix_named_sem_t *s) {
    if (!s || !s->sem) { errno = EINVAL; return -1; }
    return sem_trywait(s->sem);
}

int posix_named_sem_timedwait_ms(posix_named_sem_t *s, uint64_t timeout_ms) {
    if (!s) { errno = EINVAL; return -1; }
    return sem_timedwait_ms_impl(s->sem, timeout_ms);
}

int posix_named_sem_post(posix_named_sem_t *s) {
    if (!s || !s->sem) { errno = EINVAL; return -1; }
    return sem_post(s->sem);
}

int posix_named_sem_getvalue(posix_named_sem_t *s, int *val) {
    if (!s || !s->sem || !val) { errno = EINVAL; return -1; }
    return sem_getvalue(s->sem, val);
}

void posix_named_sem_close(posix_named_sem_t *s) {
    if (s && s->sem && s->sem != SEM_FAILED) {
        sem_close(s->sem);
        s->sem = NULL;
    }
}

void posix_named_sem_destroy(posix_named_sem_t *s) {
    if (!s) return;
    posix_named_sem_close(s);
    if (s->name[0] != '\0') {
        sem_unlink(s->name);
    }
}

/* ============== POSIX Unnamed Process-Shared Semaphores ============== */

int posix_unnamed_sem_create(posix_unnamed_sem_t *s, const char *logical_name, unsigned int initial_val) {
    if (!s || !logical_name) {
        errno = EINVAL;
        return -1;
    }
    memset(s, 0, sizeof(*s));
    s->shm_fd = -1;
    ipc_format_posix_name("ltht_pusem_", logical_name, s->shm_name, sizeof(s->shm_name));

    shm_unlink(s->shm_name);
    int fd = shm_open(s->shm_name, O_CREAT | O_EXCL | O_RDWR, 0666);
    if (fd == -1) {
        return -1;
    }
    if (ftruncate(fd, (off_t)sizeof(sem_t)) == -1) {
        int saved = errno;
        close(fd);
        shm_unlink(s->shm_name);
        errno = saved;
        return -1;
    }
    void *ptr = mmap(NULL, sizeof(sem_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) {
        int saved = errno;
        close(fd);
        shm_unlink(s->shm_name);
        errno = saved;
        return -1;
    }

    sem_t *sem = (sem_t *)ptr;
    /* pshared = 1 enables sharing across independent processes via MAP_SHARED */
    if (sem_init(sem, 1, initial_val) == -1) {
        int saved = errno;
        munmap(ptr, sizeof(sem_t));
        close(fd);
        shm_unlink(s->shm_name);
        errno = saved;
        return -1;
    }

    s->sem    = sem;
    s->shm_fd = fd;
    s->owner  = true;
    return 0;
}

int posix_unnamed_sem_open(posix_unnamed_sem_t *s, const char *logical_name) {
    if (!s || !logical_name) {
        errno = EINVAL;
        return -1;
    }
    memset(s, 0, sizeof(*s));
    s->shm_fd = -1;
    ipc_format_posix_name("ltht_pusem_", logical_name, s->shm_name, sizeof(s->shm_name));

    int fd = shm_open(s->shm_name, O_RDWR, 0666);
    if (fd == -1) {
        return -1;
    }
    void *ptr = mmap(NULL, sizeof(sem_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    s->sem    = (sem_t *)ptr;
    s->shm_fd = fd;
    s->owner  = false;
    return 0;
}

int posix_unnamed_sem_wait(posix_unnamed_sem_t *s) {
    if (!s || !s->sem) { errno = EINVAL; return -1; }
    return sem_wait(s->sem);
}

int posix_unnamed_sem_trywait(posix_unnamed_sem_t *s) {
    if (!s || !s->sem) { errno = EINVAL; return -1; }
    return sem_trywait(s->sem);
}

int posix_unnamed_sem_timedwait_ms(posix_unnamed_sem_t *s, uint64_t timeout_ms) {
    if (!s) { errno = EINVAL; return -1; }
    return sem_timedwait_ms_impl(s->sem, timeout_ms);
}

int posix_unnamed_sem_post(posix_unnamed_sem_t *s) {
    if (!s || !s->sem) { errno = EINVAL; return -1; }
    return sem_post(s->sem);
}

int posix_unnamed_sem_getvalue(posix_unnamed_sem_t *s, int *val) {
    if (!s || !s->sem || !val) { errno = EINVAL; return -1; }
    return sem_getvalue(s->sem, val);
}

void posix_unnamed_sem_close(posix_unnamed_sem_t *s) {
    if (!s) return;
    if (s->sem && s->sem != MAP_FAILED) {
        munmap(s->sem, sizeof(sem_t));
        s->sem = NULL;
    }
    if (s->shm_fd >= 0) {
        close(s->shm_fd);
        s->shm_fd = -1;
    }
}

void posix_unnamed_sem_destroy(posix_unnamed_sem_t *s) {
    if (!s) return;
    if (s->sem && s->sem != MAP_FAILED) {
        sem_destroy(s->sem);
        munmap(s->sem, sizeof(sem_t));
        s->sem = NULL;
    }
    if (s->shm_fd >= 0) {
        close(s->shm_fd);
        s->shm_fd = -1;
    }
    if (s->shm_name[0] != '\0') {
        shm_unlink(s->shm_name);
    }
}
