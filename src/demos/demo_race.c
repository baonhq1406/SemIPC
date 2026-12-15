/*
 * Demo 1: Race Condition vs. Semaphore Mutual Exclusion (Multi-Process IPC)
 *
 * Spawns N child processes incrementing a shared-memory counter K times each:
 *   Phase A (UNSAFE): No semaphore -> real lost updates & overlapping CS entries.
 *   Phase B (SAFE):   Protected by binary semaphore across all 4 IPC backends:
 *                     System V, POSIX Named, POSIX Unnamed, and Custom Futex.
 */

#include "common.h"
#include "ipc_sem.h"
#include "tui.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
    volatile long counter;
    atomic_int active_in_cs;
    atomic_int max_in_cs;
    atomic_long collisions;
    atomic_int ready_count;
    atomic_int go_flag;
} race_shm_t;

typedef struct {
    const char *label;
    long expected;
    long actual;
    long lost;
    int max_in_cs;
    long collisions;
    double elapsed_ms;
    bool has_futex_stats;
    futex_sem_stats_t fstats;
} race_result_t;

static void record_cs_enter(race_shm_t *shm) {
    int cur = atomic_fetch_add_explicit(&shm->active_in_cs, 1, memory_order_acq_rel) + 1;
    if (cur > 1) {
        atomic_fetch_add_explicit(&shm->collisions, 1, memory_order_relaxed);
    }
    int prev_max = atomic_load_explicit(&shm->max_in_cs, memory_order_relaxed);
    while (cur > prev_max &&
           !atomic_compare_exchange_weak_explicit(&shm->max_in_cs, &prev_max, cur,
                                                  memory_order_relaxed, memory_order_relaxed)) {
    }
}

static void record_cs_exit(race_shm_t *shm) {
    atomic_fetch_sub_explicit(&shm->active_in_cs, 1, memory_order_acq_rel);
}

static int run_phase(bool use_sem, ipc_backend_t backend, int nprocs, long iters,
                     race_result_t *res) {
    char shm_name[64];
    char sem_name[64];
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

    for (int p = 0; p < nprocs; p++) {
        pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            break;
        }
        if (pid == 0) {
            ipc_sem_t *csem = NULL;
            if (use_sem) {
                csem = ipc_sem_open_existing(backend, sem_name);
                if (!csem) {
                    perror("child ipc_sem_open_existing");
                    _exit(2);
                }
            }

            /* Synchronized start so all children collide simultaneously */
            atomic_fetch_add_explicit(&shm->ready_count, 1, memory_order_release);
            while (atomic_load_explicit(&shm->go_flag, memory_order_acquire) == 0) {
                /* spin briefly */
            }

            for (long i = 0; i < iters; i++) {
                if (csem) {
                    while (ipc_sem_wait(csem) == -1 && errno == EINTR) {}
                }

                record_cs_enter(shm);

                /* Non-atomic load -> modify -> store to expose race conditions clearly */
                long v = shm->counter;
                if (!use_sem && (i & 31) == 0) {
                    /* Tiny pause every 32 iters widens the race window visibly */
                    for (volatile int spin = 0; spin < 40; spin++) {}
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
        pids[p] = pid;
    }

    /* Wait until all child processes are ready, then fire start signal */
    while (atomic_load_explicit(&shm->ready_count, memory_order_acquire) < nprocs) {
        ipc_sleep_us(200);
    }

    uint64_t t0 = ipc_now_ns();
    atomic_store_explicit(&shm->go_flag, 1, memory_order_release);

    for (int p = 0; p < nprocs; p++) {
        if (pids[p] > 0) {
            waitpid(pids[p], NULL, 0);
        }
    }
    uint64_t t1 = ipc_now_ns();

    res->label = use_sem ? ipc_backend_name(backend) : "UNSAFE (No Semaphore / Data Race)";
    res->expected = (long)nprocs * iters;
    res->actual = shm->counter;
    res->lost = res->expected - res->actual;
    res->max_in_cs = atomic_load(&shm->max_in_cs);
    res->collisions = atomic_load(&shm->collisions);
    res->elapsed_ms = (double)(t1 - t0) / 1e6;
    res->has_futex_stats = false;

    if (use_sem && backend == IPC_BACKEND_CUSTOM_FUTEX) {
        if (ipc_sem_get_futex_stats(sem, &res->fstats) == 0) {
            res->has_futex_stats = true;
        }
    }

    free(pids);
    if (sem) ipc_sem_destroy(sem);
    ipc_shm_destroy(&shm_obj);
    return 0;
}

static void usage(const char *prog) {
    printf("Usage: %s [--procs N] [--iters K] [--backend all|sysv|posix-named|posix-unnamed|futex]\n", prog);
}

int main(int argc, char **argv) {
    int nprocs = 8;
    long iters = 25000;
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
                fprintf(stderr, "Unknown backend: %s\n", b);
                return 1;
            }
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        }
    }

    if (nprocs < 2) nprocs = 2;
    if (nprocs > 32) nprocs = 32;
    if (iters < 100) iters = 100;

    tui_frame_t f;
    tui_frame_init(&f, 8192);
    char subtitle[128];
    snprintf(subtitle, sizeof(subtitle),
             "Processes: %d | Iterations/proc: %ld | Expected Counter: %ld",
             nprocs, iters, (long)nprocs * iters);
    tui_append_banner(&f, "DEMO 1: RACE CONDITION vs. IPC SEMAPHORE MUTUAL EXCLUSION", subtitle, 86);
    tui_frame_flush(&f, false);
    tui_frame_free(&f);

    race_result_t results[5];
    int count = 0;

    printf("\n" ANSI_BYELLOW ">>> Running Phase A: UNSAFE concurrent processes (NO semaphore)..." ANSI_RESET "\n");
    if (run_phase(false, IPC_BACKEND_SYSV, nprocs, iters, &results[count++]) != 0) {
        return 1;
    }

    if (run_all) {
        for (int b = 0; b < IPC_BACKEND_COUNT; b++) {
            printf(ANSI_BCYAN ">>> Running Phase B.%d: %s..." ANSI_RESET "\n",
                   b + 1, ipc_backend_name((ipc_backend_t)b));
            if (run_phase(true, (ipc_backend_t)b, nprocs, iters, &results[count++]) != 0) {
                return 1;
            }
        }
    } else {
        printf(ANSI_BCYAN ">>> Running Phase B: %s..." ANSI_RESET "\n", ipc_backend_name(selected));
        if (run_phase(true, selected, nprocs, iters, &results[count++]) != 0) {
            return 1;
        }
    }

    printf("\n");
    printf(ANSI_BOLD "%-48s | %10s | %10s | %6s | %9s | %s\n" ANSI_RESET,
           "Mode / Semaphore Backend", "Actual", "Lost Upd.", "MaxCS", "Time (ms)", "Status");
    printf("─────────────────────────────────────────────────┼────────────┼────────────┼────────┼───────────┼────────\n");

    int failures = 0;
    for (int i = 0; i < count; i++) {
        race_result_t *r = &results[i];
        bool ok = (r->actual == r->expected && r->max_in_cs == 1 && r->collisions == 0);
        const char *color = (i == 0) ? (ok ? ANSI_YELLOW : ANSI_BRED) : (ok ? ANSI_BGREEN : ANSI_BRED);
        const char *status = (i == 0) ? (ok ? "NO RACE?" : "CORRUPT!") : (ok ? "PASS" : "FAIL");
        if (i > 0 && !ok) failures++;

        printf("%-48s | %10ld | %s%10ld" ANSI_RESET " | %6d | %9.2f | %s%s" ANSI_RESET "\n",
               r->label, r->actual,
               (r->lost > 0 ? ANSI_BRED : ANSI_GREEN), r->lost,
               r->max_in_cs, r->elapsed_ms, color, status);

        if (r->has_futex_stats) {
            uint64_t userspace_acq = r->fstats.fast_acquires + r->fstats.spin_acquires;
            uint64_t total_acq = userspace_acq + r->fstats.slow_acquires;
            double fast_pct = total_acq > 0 ? (100.0 * (double)userspace_acq / (double)total_acq) : 0.0;
            printf(ANSI_DIM "    └─ Custom Futex Internals: 0-syscall=%llu (fast=%llu + spin=%llu, %.1f%%) | "
                   "FUTEX_WAIT=%llu | FUTEX_WAKE=%llu\n" ANSI_RESET,
                   (unsigned long long)userspace_acq,
                   (unsigned long long)r->fstats.fast_acquires,
                   (unsigned long long)r->fstats.spin_acquires, fast_pct,
                   (unsigned long long)r->fstats.slow_acquires,
                   (unsigned long long)r->fstats.wakeups);
        }
    }

    printf("\n" ANSI_BWHITE "Key Takeaway:" ANSI_RESET "\n");
    printf("  • Without synchronization, %ld updates were LOST (%.1f%% corruption) with up to %d processes\n"
           "    simultaneously inside the critical section (%ld overlapping collisions).\n",
           results[0].lost,
           100.0 * (double)results[0].lost / (double)results[0].expected,
           results[0].max_in_cs, results[0].collisions);
    printf("  • With a binary IPC semaphore (init=1), MaxCS is strictly 1 and 100%% of updates are preserved.\n\n");

    return failures == 0 ? 0 : 1;
}
