/*
 * Tool 2: sem_inspect — Live Linux Kernel IPC Semaphore Inspector
 *
 * Inspects active semaphores directly via Linux kernel APIs:
 *   1. System V Semaphore Arrays via semctl(SEM_INFO / SEM_STAT / GETVAL / GETNCNT / GETZCNT / GETPID)
 *   2. POSIX Named Semaphores in /dev/shm/sem.* (live value via sem_open + sem_getvalue)
 *   3. Project Shared Memory & Custom Futex Semaphores in /dev/shm/ltht_*
 *   4. Optional --clean-ltht flag to safely remove stale project IPC artifacts
 */

#include "common.h"
#include "futex_sem.h"
#include "sysv_sem.h"
#include "tui.h"

#include <dirent.h>
#include <fcntl.h>
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static void inspect_sysv(void) {
    printf("\n" ANSI_BCYAN " [1] System V Semaphore Arrays (Linux Kernel semctl SEM_INFO / SEM_STAT)" ANSI_RESET "\n");
    struct seminfo info;
    union sysv_semun arg;
    arg.__buf = &info;
    int maxid = semctl(0, 0, SEM_INFO, arg);
    if (maxid < 0) {
        printf("   (Unable to query SEM_INFO: %s)\n", strerror(errno));
        return;
    }

    printf("   Kernel limits: semmni=%d sets, semmns=%d total sems, semmsl=%d sems/set\n",
           info.semmni, info.semmns, info.semmsl);
    printf("   Active arrays: %d | Active semaphores: %d\n\n", info.semusz, info.semaem);

    printf(ANSI_BOLD "   %-8s %-12s %-6s %-6s %-6s | Per-Semaphore State (idx:val,ncnt,zcnt,pid)\n" ANSI_RESET,
           "SEMID", "KEY", "UID", "PERMS", "NSEMS");
    printf("   ──────── ──────────── ────── ────── ──────┼───────────────────────────────────────────\n");

    int found = 0;
    for (int id = 0; id <= maxid; id++) {
        struct semid_ds ds;
        arg.buf = &ds;
        int semid = semctl(id, 0, SEM_STAT, arg);
        if (semid < 0) continue;

        found++;
        printf("   %-8d 0x%08x   %-6u %04o   %-6lu | ",
               semid, (unsigned int)ds.sem_perm.__key,
               (unsigned int)ds.sem_perm.uid,
               (unsigned int)(ds.sem_perm.mode & 0777),
               (unsigned long)ds.sem_nsems);

        unsigned long show = ds.sem_nsems > 6 ? 6 : ds.sem_nsems;
        for (unsigned long i = 0; i < show; i++) {
            int v = semctl(semid, (int)i, GETVAL);
            int nc = semctl(semid, (int)i, GETNCNT);
            int zc = semctl(semid, (int)i, GETZCNT);
            int pid = semctl(semid, (int)i, GETPID);
            if (v >= 0) {
                printf("[%lu:v=%d,n=%d,z=%d,p=%d] ", i, v, nc, zc, pid);
            } else {
                printf("[%lu:EACCES] ", i);
            }
        }
        if (ds.sem_nsems > show) printf("...(+%lu)", ds.sem_nsems - show);
        printf("\n");
    }

    if (found == 0) {
        printf(ANSI_DIM "   (No active System V semaphore arrays)\n" ANSI_RESET);
    }
}

static void inspect_dev_shm(bool clean_ltht) {
    printf("\n" ANSI_BCYAN " [2] POSIX Named Semaphores & Shared Memory in /dev/shm" ANSI_RESET "\n");
    DIR *dir = opendir("/dev/shm");
    if (!dir) {
        perror("opendir /dev/shm");
        return;
    }

    int named_count = 0;
    int futex_count = 0;
    int shm_count = 0;
    int cleaned = 0;

    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (de->d_name[0] == '.') continue;

        char full[512];
        snprintf(full, sizeof(full), "/dev/shm/%s", de->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;

        if (strncmp(de->d_name, "sem.", 4) == 0) {
            named_count++;
            char posix_name[264];
            snprintf(posix_name, sizeof(posix_name), "/%s", de->d_name + 4);

            if (clean_ltht && strncmp(de->d_name + 4, "ltht_", 5) == 0) {
                sem_unlink(posix_name);
                cleaned++;
                continue;
            }

            sem_t *s = sem_open(posix_name, 0);
            int val = -1;
            if (s != SEM_FAILED) {
                sem_getvalue(s, &val);
                sem_close(s);
            }
            printf("   [POSIX NAMED]   %-34s | size=%-5lld | perms=%04o | val=%d\n",
                   posix_name, (long long)st.st_size, (unsigned int)(st.st_mode & 0777), val);
        } else if (strncmp(de->d_name, "ltht_fsem_", 10) == 0) {
            futex_count++;
            char shm_name[264];
            snprintf(shm_name, sizeof(shm_name), "/%s", de->d_name);
            if (clean_ltht) {
                shm_unlink(shm_name);
                cleaned++;
                continue;
            }
            int fd = shm_open(shm_name, O_RDONLY, 0);
            if (fd >= 0) {
                void *ptr = mmap(NULL, sizeof(futex_sem_t), PROT_READ, MAP_SHARED, fd, 0);
                if (ptr != MAP_FAILED) {
                    futex_sem_stats_t fs;
                    futex_sem_get_stats((const futex_sem_t *)ptr, &fs);
                    printf("   [CUSTOM FUTEX]  %-34s | val=%u | waiters=%u | fast=%llu | spin=%llu | slow=%llu\n",
                           shm_name, fs.current_value, fs.current_waiters,
                           (unsigned long long)fs.fast_acquires,
                           (unsigned long long)fs.spin_acquires,
                           (unsigned long long)fs.slow_acquires);
                    munmap(ptr, sizeof(futex_sem_t));
                }
                close(fd);
            }
        } else if (strncmp(de->d_name, "ltht_", 5) == 0) {
            shm_count++;
            char shm_name[264];
            snprintf(shm_name, sizeof(shm_name), "/%s", de->d_name);
            if (clean_ltht) {
                shm_unlink(shm_name);
                cleaned++;
                continue;
            }
            printf("   [PROJECT SHM]   %-34s | size=%-5lld | perms=%04o\n",
                   shm_name, (long long)st.st_size, (unsigned int)(st.st_mode & 0777));
        }
    }
    closedir(dir);

    if (clean_ltht) {
        printf(ANSI_GREEN "   Cleaned %d leftover project objects from /dev/shm.\n" ANSI_RESET, cleaned);
    } else if (named_count == 0 && futex_count == 0 && shm_count == 0) {
        printf(ANSI_DIM "   (No active POSIX named semaphores or ltht_* shared objects in /dev/shm)\n" ANSI_RESET);
    }
}

int main(int argc, char **argv) {
    bool clean_ltht = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--clean-ltht") == 0) clean_ltht = true;
        else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: %s [--clean-ltht]\n", argv[0]);
            return 0;
        }
    }

    tui_frame_t f;
    tui_frame_init(&f, 4096);
    tui_append_banner(&f, "LINUX IPC SEMAPHORE INSPECTOR (SysV Kernel + /dev/shm POSIX + Futex)",
                      "Direct kernel semctl(SEM_INFO/SEM_STAT) and /dev/shm inspection", 86);
    tui_frame_flush(&f, false);
    tui_frame_free(&f);

    inspect_sysv();
    inspect_dev_shm(clean_ltht);
    printf("\n");
    return 0;
}
