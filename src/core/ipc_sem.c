#include "ipc_sem.h"
#include "common.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

ipc_sem_t *ipc_sem_create(ipc_backend_t backend, const char *logical_name, unsigned int initial_val) {
    if (!logical_name) {
        errno = EINVAL;
        return NULL;
    }
    ipc_sem_t *s = calloc(1, sizeof(*s));
    if (!s) {
        errno = ENOMEM;
        return NULL;
    }
    s->backend   = backend;
    s->owner     = true;
    s->sysv_undo = false;
    snprintf(s->name, sizeof(s->name), "%s", logical_name);

    int rc = -1;
    switch (backend) {
        case IPC_BACKEND_SYSV:
            rc = sysv_sem_create(&s->impl.sysv, logical_name, 1, NULL, (unsigned short)initial_val);
            break;
        case IPC_BACKEND_POSIX_NAMED:
            rc = posix_named_sem_create(&s->impl.pnamed, logical_name, initial_val);
            break;
        case IPC_BACKEND_POSIX_UNNAMED:
            rc = posix_unnamed_sem_create(&s->impl.punnamed, logical_name, initial_val);
            break;
        default:
            errno = EINVAL;
            break;
    }

    if (rc != 0) {
        int saved = errno;
        free(s);
        errno = saved;
        return NULL;
    }
    return s;
}

ipc_sem_t *ipc_sem_open_existing(ipc_backend_t backend, const char *logical_name) {
    if (!logical_name) {
        errno = EINVAL;
        return NULL;
    }
    ipc_sem_t *s = calloc(1, sizeof(*s));
    if (!s) {
        errno = ENOMEM;
        return NULL;
    }
    s->backend   = backend;
    s->owner     = false;
    s->sysv_undo = false;
    snprintf(s->name, sizeof(s->name), "%s", logical_name);

    int rc = -1;
    switch (backend) {
        case IPC_BACKEND_SYSV:
            rc = sysv_sem_open(&s->impl.sysv, logical_name, 1);
            break;
        case IPC_BACKEND_POSIX_NAMED:
            rc = posix_named_sem_open(&s->impl.pnamed, logical_name);
            break;
        case IPC_BACKEND_POSIX_UNNAMED:
            rc = posix_unnamed_sem_open(&s->impl.punnamed, logical_name);
            break;
        default:
            errno = EINVAL;
            break;
    }

    if (rc != 0) {
        int saved = errno;
        free(s);
        errno = saved;
        return NULL;
    }
    return s;
}

int ipc_sem_wait(ipc_sem_t *s) {
    if (!s) { errno = EINVAL; return -1; }
    switch (s->backend) {
        case IPC_BACKEND_SYSV:          return sysv_sem_wait(s->impl.sysv.semid, 0, s->sysv_undo);
        case IPC_BACKEND_POSIX_NAMED:   return posix_named_sem_wait(&s->impl.pnamed);
        case IPC_BACKEND_POSIX_UNNAMED: return posix_unnamed_sem_wait(&s->impl.punnamed);
        default: errno = EINVAL; return -1;
    }
}

int ipc_sem_trywait(ipc_sem_t *s) {
    if (!s) { errno = EINVAL; return -1; }
    switch (s->backend) {
        case IPC_BACKEND_SYSV:          return sysv_sem_trywait(s->impl.sysv.semid, 0, s->sysv_undo);
        case IPC_BACKEND_POSIX_NAMED:   return posix_named_sem_trywait(&s->impl.pnamed);
        case IPC_BACKEND_POSIX_UNNAMED: return posix_unnamed_sem_trywait(&s->impl.punnamed);
        default: errno = EINVAL; return -1;
    }
}

int ipc_sem_timedwait_ms(ipc_sem_t *s, uint64_t timeout_ms) {
    if (!s) { errno = EINVAL; return -1; }
    switch (s->backend) {
        case IPC_BACKEND_SYSV:
            return sysv_sem_timedwait_ms(s->impl.sysv.semid, 0, timeout_ms, s->sysv_undo);
        case IPC_BACKEND_POSIX_NAMED:
            return posix_named_sem_timedwait_ms(&s->impl.pnamed, timeout_ms);
        case IPC_BACKEND_POSIX_UNNAMED:
            return posix_unnamed_sem_timedwait_ms(&s->impl.punnamed, timeout_ms);
        default: errno = EINVAL; return -1;
    }
}

int ipc_sem_post(ipc_sem_t *s) {
    if (!s) { errno = EINVAL; return -1; }
    switch (s->backend) {
        case IPC_BACKEND_SYSV:          return sysv_sem_post(s->impl.sysv.semid, 0, s->sysv_undo);
        case IPC_BACKEND_POSIX_NAMED:   return posix_named_sem_post(&s->impl.pnamed);
        case IPC_BACKEND_POSIX_UNNAMED: return posix_unnamed_sem_post(&s->impl.punnamed);
        default: errno = EINVAL; return -1;
    }
}

int ipc_sem_getvalue(ipc_sem_t *s, int *val) {
    if (!s || !val) { errno = EINVAL; return -1; }
    switch (s->backend) {
        case IPC_BACKEND_SYSV: {
            int v = sysv_sem_getval(s->impl.sysv.semid, 0);
            if (v == -1) return -1;
            *val = v;
            return 0;
        }
        case IPC_BACKEND_POSIX_NAMED:   return posix_named_sem_getvalue(&s->impl.pnamed, val);
        case IPC_BACKEND_POSIX_UNNAMED: return posix_unnamed_sem_getvalue(&s->impl.punnamed, val);
        default: errno = EINVAL; return -1;
    }
}

void ipc_sem_close(ipc_sem_t *s) {
    if (!s) return;
    switch (s->backend) {
        case IPC_BACKEND_SYSV:          break;
        case IPC_BACKEND_POSIX_NAMED:   posix_named_sem_close(&s->impl.pnamed); break;
        case IPC_BACKEND_POSIX_UNNAMED: posix_unnamed_sem_close(&s->impl.punnamed); break;
        default: break;
    }
    free(s);
}

void ipc_sem_destroy(ipc_sem_t *s) {
    if (!s) return;
    switch (s->backend) {
        case IPC_BACKEND_SYSV:          sysv_sem_destroy(&s->impl.sysv); break;
        case IPC_BACKEND_POSIX_NAMED:   posix_named_sem_destroy(&s->impl.pnamed); break;
        case IPC_BACKEND_POSIX_UNNAMED: posix_unnamed_sem_destroy(&s->impl.punnamed); break;
        default: break;
    }
    free(s);
}

const char *ipc_backend_name(ipc_backend_t backend) {
    switch (backend) {
        case IPC_BACKEND_SYSV:          return "System V Semaphore (semget/semop)";
        case IPC_BACKEND_POSIX_NAMED:   return "POSIX Named Semaphore (sem_open)";
        case IPC_BACKEND_POSIX_UNNAMED: return "POSIX Unnamed Shared (sem_init pshared=1)";
        default:                        return "Unknown";
    }
}

const char *ipc_backend_short_name(ipc_backend_t backend) {
    switch (backend) {
        case IPC_BACKEND_SYSV:          return "sysv";
        case IPC_BACKEND_POSIX_NAMED:   return "posix-named";
        case IPC_BACKEND_POSIX_UNNAMED: return "posix-unnamed";
        default:                        return "unknown";
    }
}

int ipc_backend_parse(const char *str, ipc_backend_t *out) {
    if (!str || !out) return -1;
    if (strcmp(str, "sysv") == 0 || strcmp(str, "systemv") == 0) {
        *out = IPC_BACKEND_SYSV;
        return 0;
    }
    if (strcmp(str, "posix") == 0 || strcmp(str, "posix-named") == 0 || strcmp(str, "named") == 0) {
        *out = IPC_BACKEND_POSIX_NAMED;
        return 0;
    }
    if (strcmp(str, "posix-unnamed") == 0 || strcmp(str, "unnamed") == 0 || strcmp(str, "pshared") == 0) {
        *out = IPC_BACKEND_POSIX_UNNAMED;
        return 0;
    }
    return -1;
}

/* ================= POSIX Shared Memory Helper ================= */

int ipc_shm_create(ipc_shm_t *shm, const char *logical_name, size_t size) {
    if (!shm || !logical_name || size == 0) {
        errno = EINVAL;
        return -1;
    }
    memset(shm, 0, sizeof(*shm));
    shm->fd = -1;
    ipc_format_posix_name("ltht_shm_", logical_name, shm->name, sizeof(shm->name));
    shm_unlink(shm->name);

    int fd = shm_open(shm->name, O_CREAT | O_EXCL | O_RDWR, 0666);
    if (fd == -1) return -1;

    if (ftruncate(fd, (off_t)size) == -1) {
        int saved = errno;
        close(fd);
        shm_unlink(shm->name);
        errno = saved;
        return -1;
    }

    void *ptr = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) {
        int saved = errno;
        close(fd);
        shm_unlink(shm->name);
        errno = saved;
        return -1;
    }

    memset(ptr, 0, size);
    shm->addr  = ptr;
    shm->size  = size;
    shm->fd    = fd;
    shm->owner = true;
    return 0;
}

void ipc_shm_close(ipc_shm_t *shm) {
    if (!shm) return;
    if (shm->addr && shm->addr != MAP_FAILED) {
        munmap(shm->addr, shm->size);
        shm->addr = NULL;
    }
    if (shm->fd >= 0) {
        close(shm->fd);
        shm->fd = -1;
    }
}

void ipc_shm_destroy(ipc_shm_t *shm) {
    if (!shm) return;
    ipc_shm_close(shm);
    if (shm->name[0] != '\0') {
        shm_unlink(shm->name);
    }
}
