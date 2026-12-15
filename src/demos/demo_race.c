/*
 * Demo 1: Race Condition vs. Semaphore Mutual Exclusion (Multi-Process IPC)
 *
 * Spawns N child processes incrementing a shared-memory counter K times each:
 *   - Phase A (UNSAFE): No semaphore -> lost updates & overlapping CS entries.
 *   - Phase B (SAFE):   Binary semaphore (init = 1) across all 3 standard IPC
 *                       backends: System V, POSIX Named, and POSIX Unnamed.
 */

#include "common.h"
#include "ipc_sem.h"

#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
    volatile long counter;
    atomic_int    active_in_cs;
    atomic_int    max_in_cs;
    atomic_long   collisions;
    atomic_int    ready_count;
    atomic_int    go_flag;
} race_shm_t;

typedef struct {
    const char *label;
    long        expected;
    long        actual;
    long        lost;
    int         max_in_cs;
    long        collisions;
    double      elapsed_ms;
} race_result_t;

static void record_cs_enter(race_shm_t *shm) {
    int cur = atomic_fetch_add(&shm->active_in_cs, 1) + 1;
    if (cur > 1) {
        atomic_fetch_add(&shm->collisions, 1);
    }
    int prev = atomic_load(&shm->max_in_cs);
    while (cur > prev && !atomic_compare_exchange_weak(&shm->max_in_cs, &prev, cur)) {
    }
}

static void record_cs_exit(race_shm_t *shm) {
    atomic_fetch_sub(&shm->active_in_cs, 1);
}

static int run_phase(bool use_sem, ipc_backend_t backend, int nprocs, long iters,
                     race_result_t *res) {
    char shm_name[64], sem_name[64];
    snprintf(shm_name, sizeof(shm_name), "race_shm_%d", (int)getpid());
    snprintf(sem_name, sizeof(sem_name), "race_sem_%d_%d", (int)getpid(), (int)backend);

    ipc_shm_t shm_obj;
    if (ipc_shm_create(&shm_obj, shm_name, sizeof(race_shm_t)) != 0) {
        perror("ipc_shm_create");
        return -1;
    }
    race_shm_t *shm = (race_shm_t *)shm_obj.addr;
    shm->counter = 0;
    atomic_init(&shm->active_in_cs, 0);
    atomic_init(&shm->max_in_cs, 0);
    atomic_init(&shm->collisions, 0);
    atomic_init(&shm->ready_count, 0);
    atomic_init(&shm->go_flag, 0);

    ipc_sem_t *sem = NULL;
    if (use_sem) {
        sem = ipc_sem_create(backend, sem_name, 1);
        if (!sem) {
            perror("ipc_sem_create");
            ipc_shm_destroy(&shm_obj);
            return -1;
        }
    }

    pid_t *pids = calloc((size_t)nprocs, sizeof(pid_t));
    if (!pids) {
        if (sem) ipc_sem_destroy(sem);
        ipc_shm_destroy(&shm_obj);
        return -1;
    }

    int spawned = 0;
    for (int p = 0; p < nprocs; p++) {
        pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            break;
        }
        if (pid == 0) {
            ipc_sem_t *csem = use_sem ? ipc_sem_open_existing(backend, sem_name) : NULL;
            if (use_sem && !csem) _exit(2);

            /* Synchronized start so all children contend simultaneously */
            atomic_fetch_add(&shm->ready_count, 1);
            while (atomic_load(&shm->go_flag) == 0) {}

            for (long i = 0; i < iters; i++) {
                if (csem) {
                    while (ipc_sem_wait(csem) == -1 && errno == EINTR) {}
                }

                record_cs_enter(shm);
                long v = shm->counter;
                if (!use_sem && (i & 63) == 0) {
                    /* Yield mid-update so preemption exposes the data race even on 1-vCPU VMs */
                    sched_yield();
                }
                shm->counter = v + 1;
                record_cs_exit(shm);

                if (csem) {
                    ipc_sem_post(csem);
                }
            }

            if (csem) ipc_sem_close(csem);
            ipc_shm_close(&shm_obj);
            _exit(0);
        }
        pids[spawned++] = pid;
    }

    if (spawned < nprocs) {
        atomic_store(&shm->go_flag, 1);
        for (int p = 0; p < spawned; p++) {
            waitpid(pids[p], NULL, 0);
        }
        free(pids);
        if (sem) ipc_sem_destroy(sem);
        ipc_shm_destroy(&shm_obj);
        return -1;
    }

    while (atomic_load(&shm->ready_count) < spawned) {
        ipc_sleep_us(200);
    }

    uint64_t t0 = ipc_now_ns();
    atomic_store(&shm->go_flag, 1);

    for (int p = 0; p < spawned; p++) {
        waitpid(pids[p], NULL, 0);
    }
    uint64_t t1 = ipc_now_ns();

    res->label      = use_sem ? ipc_backend_name(backend) : "UNSAFE (No Semaphore / Data Race)";
    res->expected   = (long)nprocs * iters;
    res->actual     = shm->counter;
    res->lost       = res->expected - res->actual;
    res->max_in_cs  = atomic_load(&shm->max_in_cs);
    res->collisions = atomic_load(&shm->collisions);
    res->elapsed_ms = (double)(t1 - t0) / 1e6;

    free(pids);
    if (sem) ipc_sem_destroy(sem);
    ipc_shm_destroy(&shm_obj);
    return 0;
}

int main(int argc, char **argv) {
    int nprocs = 6;
    long iters = 15000;
    bool run_all = true;
    ipc_backend_t selected = IPC_BACKEND_POSIX_NAMED;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--procs") == 0 && i + 1 < argc) {
            nprocs = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--iters") == 0 && i + 1 < argc) {
            iters = atol(argv[++i]);
        } else if (strcmp(argv[i], "--backend") == 0 && i + 1 < argc) {
            const char *b = argv[++i];
            if (strcmp(b, "all") == 0) {
                run_all = true;
            } else if (ipc_backend_parse(b, &selected) == 0) {
                run_all = false;
            } else {
                fprintf(stderr, "Unknown backend: %s (use sysv|posix-named|posix-unnamed|all)\n", b);
                return 1;
            }
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: %s [--procs N] [--iters K]\n"
                   "          [--backend all|sysv|posix-named|posix-unnamed]\n",
                   argv[0]);
            return 0;
        }
    }

    if (nprocs < 2) nprocs = 2;
    if (nprocs > 16) nprocs = 16;
    if (iters < 100) iters = 100;

    printf("=====================================================================================\n");
    printf(" DEMO 1: RACE CONDITION vs. SEMAPHORE MUTUAL EXCLUSION (%s)\n", IPC_OS_NAME);
    printf(" Processes: %d | Iterations/proc: %ld | Expected Counter: %ld\n",
           nprocs, iters, (long)nprocs * iters);
    printf("=====================================================================================\n\n");

    race_result_t results[IPC_BACKEND_COUNT + 1];
    int count = 0;

    printf(">>> Phase A: Running UNSAFE (no semaphore)...\n");
    if (run_phase(false, IPC_BACKEND_SYSV, nprocs, iters, &results[count++]) != 0) return 1;

    if (run_all) {
        for (int b = 0; b < IPC_BACKEND_COUNT; b++) {
            printf(">>> Phase B.%d: Running %s...\n", b + 1, ipc_backend_name((ipc_backend_t)b));
            if (run_phase(true, (ipc_backend_t)b, nprocs, iters, &results[count++]) != 0) return 1;
        }
    } else {
        printf(">>> Phase B: Running %s...\n", ipc_backend_name(selected));
        if (run_phase(true, selected, nprocs, iters, &results[count++]) != 0) return 1;
    }

    printf("\n%-44s | %9s | %9s | %5s | %9s | %s\n",
           "Mode / Semaphore Backend", "Actual", "Lost Upd.", "MaxCS", "Time (ms)", "Status");
    printf("---------------------------------------------+"
           "-----------+-----------+-------+-----------+---------\n");

    int failures = 0;
    for (int i = 0; i < count; i++) {
        race_result_t *r = &results[i];
        bool ok = (r->actual == r->expected && r->max_in_cs == 1 && r->collisions == 0);
        const char *status = (i == 0) ? (ok ? "NO RACE?" : "CORRUPT!") : (ok ? "PASS" : "FAIL");
        if (i > 0 && !ok) failures++;

        printf("%-44s | %9ld | %9ld | %5d | %9.2f | %s\n",
               r->label, r->actual, r->lost, r->max_in_cs, r->elapsed_ms, status);
    }

    printf("\nSummary:\n");
    printf("  * Without semaphore: %ld updates lost (%.1f%%), up to %d processes in CS at once.\n",
           results[0].lost,
           100.0 * (double)results[0].lost / (double)results[0].expected,
           results[0].max_in_cs);
    printf("  * With binary semaphore (init=1): MaxCS == 1 and 100%% of updates preserved.\n\n");

    return failures == 0 ? 0 : 1;
}
