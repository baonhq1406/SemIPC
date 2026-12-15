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

static void format_shm_name(const char *prefix, const char *logical_name,
                            char *out, size_t cap) {
    char clean[96];
    size_t j = 0;
    for (size_t i = 0; logical_name[i] != '\0' && j + 1 < sizeof(clean); i++) {
        char c = logical_name[i];
        clean[j++] = (c == '/') ? '_' : c;
    }
    clean[j] = '\0';
    snprintf(out, cap, "/%s%s", prefix, clean);
}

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
    s->backend = backend;
    s->owner = true;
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
        case IPC_BACKEND_CUSTOM_FUTEX: {
            s->impl.futex.shm_fd = -1;
            format_shm_name("ltht_fsem_", logical_name,
                            s->impl.futex.shm_name, sizeof(s->impl.futex.shm_name));
            shm_unlink(s->impl.futex.shm_name);
            int fd = shm_open(s->impl.futex.shm_name, O_CREAT | O_EXCL | O_RDWR, 0666);
            if (fd != -1) {
                if (ftruncate(fd, (off_t)sizeof(futex_sem_t)) == 0) {
                    void *ptr = mmap(NULL, sizeof(futex_sem_t),
                                     PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
                    if (ptr != MAP_FAILED) {
                        s->impl.futex.sem = (futex_sem_t *)ptr;
                        s->impl.futex.shm_fd = fd;
                        rc = futex_sem_init(s->impl.futex.sem, initial_val);
                    } else {
                        close(fd);
                        shm_unlink(s->impl.futex.shm_name);
                    }
                } else {
                    close(fd);
                    shm_unlink(s->impl.futex.shm_name);
                }
            }
            break;
        }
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
    s->backend = backend;
    s->owner = false;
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
        case IPC_BACKEND_CUSTOM_FUTEX: {
            s->impl.futex.shm_fd = -1;
            format_shm_name("ltht_fsem_", logical_name,
                            s->impl.futex.shm_name, sizeof(s->impl.futex.shm_name));
            int fd = shm_open(s->impl.futex.shm_name, O_RDWR, 0666);
            if (fd != -1) {
                void *ptr = mmap(NULL, sizeof(futex_sem_t),
                                 PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
                if (ptr != MAP_FAILED) {
                    s->impl.futex.sem = (futex_sem_t *)ptr;
                    s->impl.futex.shm_fd = fd;
                    rc = (s->impl.futex.sem->magic == FUTEX_SEM_MAGIC) ? 0 : -1;
                    if (rc != 0) errno = EINVAL;
                } else {
                    close(fd);
                }
            }
            break;
        }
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
        case IPC_BACKEND_SYSV:
            return sysv_sem_wait(s->impl.sysv.semid, 0, s->sysv_undo);
        case IPC_BACKEND_POSIX_NAMED:
            return posix_named_sem_wait(&s->impl.pnamed);
        case IPC_BACKEND_POSIX_UNNAMED:
            return posix_unnamed_sem_wait(&s->impl.punnamed);
        case IPC_BACKEND_CUSTOM_FUTEX:
            return futex_sem_wait(s->impl.futex.sem);
        default:
            errno = EINVAL;
            return -1;
    }
}

int ipc_sem_trywait(ipc_sem_t *s) {
    if (!s) { errno = EINVAL; return -1; }
    switch (s->backend) {
        case IPC_BACKEND_SYSV:
            return sysv_sem_trywait(s->impl.sysv.semid, 0, s->sysv_undo);
        case IPC_BACKEND_POSIX_NAMED:
            return posix_named_sem_trywait(&s->impl.pnamed);
        case IPC_BACKEND_POSIX_UNNAMED:
            return posix_unnamed_sem_trywait(&s->impl.punnamed);
        case IPC_BACKEND_CUSTOM_FUTEX:
            return futex_sem_trywait(s->impl.futex.sem);
        default:
            errno = EINVAL;
            return -1;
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
        case IPC_BACKEND_CUSTOM_FUTEX:
            return futex_sem_timedwait_ms(s->impl.futex.sem, timeout_ms);
        default:
            errno = EINVAL;
            return -1;
    }
}

int ipc_sem_post(ipc_sem_t *s) {
    if (!s) { errno = EINVAL; return -1; }
    switch (s->backend) {
        case IPC_BACKEND_SYSV:
            return sysv_sem_post(s->impl.sysv.semid, 0, s->sysv_undo);
        case IPC_BACKEND_POSIX_NAMED:
            return posix_named_sem_post(&s->impl.pnamed);
        case IPC_BACKEND_POSIX_UNNAMED:
            return posix_unnamed_sem_post(&s->impl.punnamed);
        case IPC_BACKEND_CUSTOM_FUTEX:
            return futex_sem_post(s->impl.futex.sem);
        default:
            errno = EINVAL;
            return -1;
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
        case IPC_BACKEND_POSIX_NAMED:
            return posix_named_sem_getvalue(&s->impl.pnamed, val);
        case IPC_BACKEND_POSIX_UNNAMED:
            return posix_unnamed_sem_getvalue(&s->impl.punnamed, val);
        case IPC_BACKEND_CUSTOM_FUTEX:
            return futex_sem_getvalue(s->impl.futex.sem, val);
        default:
            errno = EINVAL;
            return -1;
    }
}

void ipc_sem_close(ipc_sem_t *s) {
    if (!s) return;
    switch (s->backend) {
        case IPC_BACKEND_SYSV:
            break; /* System V IDs do not need per-process close */
        case IPC_BACKEND_POSIX_NAMED:
            posix_named_sem_close(&s->impl.pnamed);
            break;
        case IPC_BACKEND_POSIX_UNNAMED:
            posix_unnamed_sem_close(&s->impl.punnamed);
            break;
        case IPC_BACKEND_CUSTOM_FUTEX:
            if (s->impl.futex.sem && s->impl.futex.sem != MAP_FAILED) {
                munmap(s->impl.futex.sem, sizeof(futex_sem_t));
            }
            if (s->impl.futex.shm_fd >= 0) {
                close(s->impl.futex.shm_fd);
            }
            break;
        default:
            break;
    }
    free(s);
}

void ipc_sem_destroy(ipc_sem_t *s) {
    if (!s) return;
    switch (s->backend) {
        case IPC_BACKEND_SYSV:
            sysv_sem_destroy(&s->impl.sysv);
            break;
        case IPC_BACKEND_POSIX_NAMED:
            posix_named_sem_destroy(&s->impl.pnamed);
            break;
        case IPC_BACKEND_POSIX_UNNAMED:
            posix_unnamed_sem_destroy(&s->impl.punnamed);
            break;
        case IPC_BACKEND_CUSTOM_FUTEX:
            if (s->impl.futex.sem && s->impl.futex.sem != MAP_FAILED) {
                munmap(s->impl.futex.sem, sizeof(futex_sem_t));
            }
            if (s->impl.futex.shm_fd >= 0) {
                close(s->impl.futex.shm_fd);
            }
            if (s->impl.futex.shm_name[0] != '\0') {
                shm_unlink(s->impl.futex.shm_name);
            }
            break;
        default:
            break;
    }
    free(s);
}

int ipc_sem_get_futex_stats(ipc_sem_t *s, futex_sem_stats_t *out) {
    if (!s || !out || s->backend != IPC_BACKEND_CUSTOM_FUTEX) {
        return -1;
    }
    futex_sem_get_stats(s->impl.futex.sem, out);
    return 0;
}

const char *ipc_backend_name(ipc_backend_t backend) {
    switch (backend) {
        case IPC_BACKEND_SYSV:          return "System V Semaphore (semget/semop)";
        case IPC_BACKEND_POSIX_NAMED:   return "POSIX Named Semaphore (sem_open)";
        case IPC_BACKEND_POSIX_UNNAMED: return "POSIX Unnamed Shared (sem_init pshared=1)";
        case IPC_BACKEND_CUSTOM_FUTEX:  return "Custom Futex Semaphore (C11 atomic + SYS_futex)";
        default:                        return "Unknown";
    }
}

const char *ipc_backend_short_name(ipc_backend_t backend) {
    switch (backend) {
        case IPC_BACKEND_SYSV:          return "sysv";
        case IPC_BACKEND_POSIX_NAMED:   return "posix-named";
        case IPC_BACKEND_POSIX_UNNAMED: return "posix-unnamed";
        case IPC_BACKEND_CUSTOM_FUTEX:  return "futex";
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
    if (strcmp(str, "futex") == 0 || strcmp(str, "custom") == 0) {
        *out = IPC_BACKEND_CUSTOM_FUTEX;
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
    format_shm_name("ltht_shm_", logical_name, shm->name, sizeof(shm->name));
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
    shm->addr = ptr;
    shm->size = size;
    shm->fd = fd;
    shm->owner = true;
    return 0;
}

int ipc_shm_open(ipc_shm_t *shm, const char *logical_name, size_t size) {
    if (!shm || !logical_name || size == 0) {
        errno = EINVAL;
        return -1;
    }
    memset(shm, 0, sizeof(*shm));
    shm->fd = -1;
    format_shm_name("ltht_shm_", logical_name, shm->name, sizeof(shm->name));

    int fd = shm_open(shm->name, O_RDWR, 0666);
    if (fd == -1) return -1;

    void *ptr = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }

    shm->addr = ptr;
    shm->size = size;
    shm->fd = fd;
    shm->owner = false;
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
