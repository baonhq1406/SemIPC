/*
 * Tool 1: sem_pool — Unrelated Processes IPC Resource Pool / Connection Limiter
 *
 * Designed to run across COMPLETELY INDEPENDENT processes (separate terminals,
 * no fork() parent-child relationship!) using POSIX Named, System V (ftok),
 * POSIX Unnamed (shm), or Custom Futex semaphores!
 *
 * Commands:
 *   sem_pool init    [--pool NAME] [--slots K] [--backend posix-named|sysv|posix-unnamed|futex]
 *   sem_pool worker  [--pool NAME] [--backend ...] [--id LABEL] [--hold MS] [--try] [--timeout MS]
 *   sem_pool monitor [--pool NAME] [--backend ...] [--once]
 *   sem_pool destroy [--pool NAME] [--backend ...]
 */

#include "common.h"
#include "ipc_sem.h"
#include "tui.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define POOL_MAX_SLOTS 16
#define POOL_MAGIC     0x504F4F4CU

typedef struct {
    int occupied;
    pid_t pid;
    char worker_id[32];
    uint64_t acquired_at_ms;
    uint64_t hold_ms;
} pool_slot_t;

typedef struct {
    uint32_t magic;
    int capacity;
    ipc_backend_t backend;
    atomic_int waiting_count;
    atomic_long total_acquired;
    atomic_long total_rejected;
    atomic_long total_timeouts;
    pool_slot_t slots[POOL_MAX_SLOTS];
} pool_shm_t;

static volatile sig_atomic_t g_stop = 0;

static void make_names(const char *pool, char *shm_n, size_t cap1,
                       char *slots_n, size_t cap2, char *mtx_n, size_t cap3) {
    snprintf(shm_n,   cap1, "pool_shm_%s",   pool);
    snprintf(slots_n, cap2, "pool_slots_%s", pool);
    snprintf(mtx_n,   cap3, "pool_mtx_%s",   pool);
}

static int cmd_init(const char *pool, int slots, ipc_backend_t backend) {
    if (slots < 1) slots = 1;
    if (slots > POOL_MAX_SLOTS) slots = POOL_MAX_SLOTS;

    char shm_n[96], slots_n[96], mtx_n[96];
    make_names(pool, shm_n, sizeof(shm_n), slots_n, sizeof(slots_n), mtx_n, sizeof(mtx_n));

    ipc_shm_t shm_obj;
    if (ipc_shm_create(&shm_obj, shm_n, sizeof(pool_shm_t)) != 0) {
        perror("ipc_shm_create");
        return 1;
    }
    pool_shm_t *shm = (pool_shm_t *)shm_obj.addr;
    shm->magic = POOL_MAGIC;
    shm->capacity = slots;
    shm->backend = backend;
    atomic_init(&shm->waiting_count, 0);
    atomic_init(&shm->total_acquired, 0);
    atomic_init(&shm->total_rejected, 0);
    atomic_init(&shm->total_timeouts, 0);

    ipc_sem_t *s_slots = ipc_sem_create(backend, slots_n, (unsigned int)slots);
    ipc_sem_t *s_mtx   = ipc_sem_create(backend, mtx_n, 1);
    if (!s_slots || !s_mtx) {
        perror("ipc_sem_create");
        ipc_sem_destroy(s_slots);
        ipc_sem_destroy(s_mtx);
        ipc_shm_destroy(&shm_obj);
        return 1;
    }

    printf(ANSI_BGREEN "Initialized IPC Resource Pool '%s'" ANSI_RESET "\n", pool);
    printf("  Capacity (Slots) : %d\n", slots);
    printf("  Backend          : %s\n", ipc_backend_name(backend));
    printf("  Shared Memory    : /dev/shm%s\n", shm_obj.name);
    if (backend == IPC_BACKEND_SYSV) {
        printf("  Kernel Inspect   : ipcs -s  (semid slots=%d, mutex=%d) or ./bin/sem_inspect\n",
               s_slots->impl.sysv.semid, s_mtx->impl.sysv.semid);
    } else if (backend == IPC_BACKEND_POSIX_NAMED) {
        printf("  Kernel Inspect   : ls -la /dev/shm/sem.ltht_* or ./bin/sem_inspect\n");
    } else {
        printf("  Kernel Inspect   : ls -la /dev/shm/ltht_* or ./bin/sem_inspect\n");
    }
    printf("\nNext: run workers in separate terminals:\n");
    printf("  ./bin/sem_pool worker --pool %s --backend %s --id Worker-1 --hold 4000\n",
           pool, ipc_backend_short_name(backend));
    printf("  ./bin/sem_pool monitor --pool %s --backend %s\n",
           pool, ipc_backend_short_name(backend));
    printf("  ./bin/sem_pool destroy --pool %s --backend %s\n",
           pool, ipc_backend_short_name(backend));

    /* Close local handles WITHOUT destroying so unrelated processes can connect */
    ipc_sem_close(s_slots);
    ipc_sem_close(s_mtx);
    ipc_shm_close(&shm_obj);
    return 0;
}

static int cmd_worker(const char *pool, ipc_backend_t backend, const char *worker_id,
                      uint64_t hold_ms, bool try_only, int64_t timeout_ms) {
    ipc_install_stop_handler(&g_stop);

    char shm_n[96], slots_n[96], mtx_n[96];
    make_names(pool, shm_n, sizeof(shm_n), slots_n, sizeof(slots_n), mtx_n, sizeof(mtx_n));

    ipc_shm_t shm_obj;
    if (ipc_shm_open(&shm_obj, shm_n, sizeof(pool_shm_t)) != 0) {
        fprintf(stderr, "Pool '%s' not found! Run: ./bin/sem_pool init --pool %s --backend %s\n",
                pool, pool, ipc_backend_short_name(backend));
        return 1;
    }
    pool_shm_t *shm = (pool_shm_t *)shm_obj.addr;
    if (shm->magic != POOL_MAGIC) {
        fprintf(stderr, "Invalid pool shared memory.\n");
        ipc_shm_close(&shm_obj);
        return 1;
    }
    backend = shm->backend; /* Auto-match initialized backend! */

    ipc_sem_t *s_slots = ipc_sem_open_existing(backend, slots_n);
    ipc_sem_t *s_mtx   = ipc_sem_open_existing(backend, mtx_n);
    if (!s_slots || !s_mtx) {
        perror("ipc_sem_open_existing");
        ipc_sem_close(s_slots);
        ipc_sem_close(s_mtx);
        ipc_shm_close(&shm_obj);
        return 1;
    }

    int cur_val = 0;
    ipc_sem_getvalue(s_slots, &cur_val);
    printf("[Worker %s | PID %d] Requesting slot from pool '%s' (backend=%s, free=%d/%d)...\n",
           worker_id, (int)getpid(), pool, ipc_backend_short_name(backend), cur_val, shm->capacity);
    fflush(stdout);

    atomic_fetch_add(&shm->waiting_count, 1);
    uint64_t t0 = ipc_now_ms();
    int rc;
    if (try_only) {
        rc = ipc_sem_trywait(s_slots);
    } else if (timeout_ms >= 0) {
        rc = ipc_sem_timedwait_ms(s_slots, (uint64_t)timeout_ms);
    } else {
        while ((rc = ipc_sem_wait(s_slots)) == -1 && errno == EINTR && !g_stop) {}
    }
    atomic_fetch_sub(&shm->waiting_count, 1);

    if (rc != 0) {
        if (try_only && errno == EAGAIN) {
            atomic_fetch_add(&shm->total_rejected, 1);
            printf(ANSI_BYELLOW "[Worker %s | PID %d] POOL FULL -> rejected immediately (--try / EAGAIN)\n" ANSI_RESET,
                   worker_id, (int)getpid());
        } else if (errno == ETIMEDOUT) {
            atomic_fetch_add(&shm->total_timeouts, 1);
            printf(ANSI_BRED "[Worker %s | PID %d] TIMED OUT waiting for a slot after %lld ms\n" ANSI_RESET,
                   worker_id, (int)getpid(), (long long)timeout_ms);
        } else {
            printf(ANSI_YELLOW "[Worker %s | PID %d] Interrupted before acquiring slot.\n" ANSI_RESET,
                   worker_id, (int)getpid());
        }
        ipc_sem_close(s_slots);
        ipc_sem_close(s_mtx);
        ipc_shm_close(&shm_obj);
        return 2;
    }

    uint64_t waited = ipc_now_ms() - t0;

    /* Claim a visual slot in shared memory under mutex */
    int my_slot = -1;
    while (ipc_sem_wait(s_mtx) == -1 && errno == EINTR) {}
    for (int i = 0; i < shm->capacity; i++) {
        if (!shm->slots[i].occupied) {
            shm->slots[i].occupied = 1;
            shm->slots[i].pid = getpid();
            snprintf(shm->slots[i].worker_id, sizeof(shm->slots[i].worker_id), "%s", worker_id);
            shm->slots[i].acquired_at_ms = ipc_now_ms();
            shm->slots[i].hold_ms = hold_ms;
            my_slot = i;
            break;
        }
    }
    atomic_fetch_add(&shm->total_acquired, 1);
    ipc_sem_post(s_mtx);

    printf(ANSI_BGREEN "[Worker %s | PID %d] ACQUIRED Slot #%d (waited %llu ms). Working for %llu ms...\n" ANSI_RESET,
           worker_id, (int)getpid(), my_slot, (unsigned long long)waited, (unsigned long long)hold_ms);
    fflush(stdout);

    uint64_t end_ms = ipc_now_ms() + hold_ms;
    while (!g_stop && ipc_now_ms() < end_ms) {
        ipc_sleep_ms(30);
    }

    /* Release slot cleanly */
    while (ipc_sem_wait(s_mtx) == -1 && errno == EINTR) {}
    if (my_slot >= 0) {
        shm->slots[my_slot].occupied = 0;
        shm->slots[my_slot].pid = 0;
        shm->slots[my_slot].worker_id[0] = '\0';
    }
    ipc_sem_post(s_mtx);
    ipc_sem_post(s_slots);

    printf(ANSI_CYAN "[Worker %s | PID %d] RELEASED Slot #%d cleanly.\n" ANSI_RESET,
           worker_id, (int)getpid(), my_slot);

    ipc_sem_close(s_slots);
    ipc_sem_close(s_mtx);
    ipc_shm_close(&shm_obj);
    return 0;
}

static int cmd_monitor(const char *pool, bool once) {
    ipc_install_stop_handler(&g_stop);

    char shm_n[96], slots_n[96], mtx_n[96];
    make_names(pool, shm_n, sizeof(shm_n), slots_n, sizeof(slots_n), mtx_n, sizeof(mtx_n));

    ipc_shm_t shm_obj;
    if (ipc_shm_open(&shm_obj, shm_n, sizeof(pool_shm_t)) != 0) {
        fprintf(stderr, "Pool '%s' not found. Initialize it first with 'sem_pool init'.\n", pool);
        return 1;
    }
    pool_shm_t *shm = (pool_shm_t *)shm_obj.addr;
    ipc_backend_t backend = shm->backend;

    ipc_sem_t *s_slots = ipc_sem_open_existing(backend, slots_n);
    if (!s_slots) {
        perror("ipc_sem_open_existing");
        ipc_shm_close(&shm_obj);
        return 1;
    }

    bool live = !once && tui_is_tty();
    tui_frame_t frame;
    tui_frame_init(&frame, 8192);
    if (live) tui_enter_live();

    do {
        int free_slots = 0;
        ipc_sem_getvalue(s_slots, &free_slots);
        int used = shm->capacity - free_slots;
        if (used < 0) used = 0;

        tui_frame_reset(&frame);
        char sub[128];
        snprintf(sub, sizeof(sub), "Pool: '%s' | Backend: %s | Press Ctrl+C to exit monitor",
                 pool, ipc_backend_name(backend));
        tui_append_banner(&frame, "IPC RESOURCE POOL LIVE MONITOR (UNRELATED PROCESSES)", sub, 86);

        tui_frame_printf(&frame, "\n   Occupancy : %d / %d slots in use ", used, shm->capacity);
        tui_append_bar(&frame, used, shm->capacity, 24, used >= shm->capacity ? ANSI_BRED : ANSI_BGREEN);
        tui_frame_printf(&frame, "   SemVal(free)=%d  Waiting=%d\n",
                         free_slots, atomic_load(&shm->waiting_count));
        tui_frame_printf(&frame, "   Counters  : Served=%ld | Rejected(--try)=%ld | Timeouts=%ld\n",
                         atomic_load(&shm->total_acquired),
                         atomic_load(&shm->total_rejected),
                         atomic_load(&shm->total_timeouts));

        tui_append_rule(&frame, 86);
        uint64_t now = ipc_now_ms();
        for (int i = 0; i < shm->capacity; i++) {
            if (shm->slots[i].occupied) {
                uint64_t held = now >= shm->slots[i].acquired_at_ms ? now - shm->slots[i].acquired_at_ms : 0;
                tui_frame_printf(&frame, "   Slot #%02d : " ANSI_BGREEN "ACTIVE" ANSI_RESET
                                 " | Worker %-14s (PID %-6d) | Held: %llu / %llu ms\n",
                                 i, shm->slots[i].worker_id, (int)shm->slots[i].pid,
                                 (unsigned long long)held, (unsigned long long)shm->slots[i].hold_ms);
            } else {
                tui_frame_printf(&frame, "   Slot #%02d : " ANSI_DIM "FREE" ANSI_RESET "\n", i);
            }
        }
        tui_frame_flush(&frame, live);
        if (once) break;
        ipc_sleep_ms(100);
    } while (!g_stop);

    if (live) tui_exit_live();
    tui_frame_free(&frame);
    ipc_sem_close(s_slots);
    ipc_shm_close(&shm_obj);
    return 0;
}

static int cmd_destroy(const char *pool, ipc_backend_t backend) {
    char shm_n[96], slots_n[96], mtx_n[96];
    make_names(pool, shm_n, sizeof(shm_n), slots_n, sizeof(slots_n), mtx_n, sizeof(mtx_n));

    ipc_shm_t shm_obj;
    if (ipc_shm_open(&shm_obj, shm_n, sizeof(pool_shm_t)) == 0) {
        pool_shm_t *shm = (pool_shm_t *)shm_obj.addr;
        if (shm->magic == POOL_MAGIC) {
            backend = shm->backend;
        }
        ipc_shm_destroy(&shm_obj);
    }

    ipc_sem_t *s_slots = ipc_sem_open_existing(backend, slots_n);
    if (s_slots) ipc_sem_destroy(s_slots);

    ipc_sem_t *s_mtx = ipc_sem_open_existing(backend, mtx_n);
    if (s_mtx) ipc_sem_destroy(s_mtx);

    printf(ANSI_GREEN "Destroyed IPC Resource Pool '%s' (backend=%s) and unlinked all IPC objects.\n" ANSI_RESET,
           pool, ipc_backend_short_name(backend));
    return 0;
}

static void usage(const char *prog) {
    printf("Usage:\n"
           "  %s init    [--pool NAME] [--slots K] [--backend sysv|posix-named|posix-unnamed|futex]\n"
           "  %s worker  [--pool NAME] [--id LABEL] [--hold MS] [--try] [--timeout MS]\n"
           "  %s monitor [--pool NAME] [--once]\n"
           "  %s destroy [--pool NAME] [--backend ...]\n", prog, prog, prog, prog);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        usage(argv[0]);
        return 1;
    }

    const char *cmd = argv[1];
    const char *pool = "default";
    const char *worker_id = "Worker";
    int slots = 3;
    uint64_t hold_ms = 2500;
    bool try_only = false;
    int64_t timeout_ms = -1;
    bool once = false;
    ipc_backend_t backend = IPC_BACKEND_POSIX_NAMED;

    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--pool") == 0 && i + 1 < argc) pool = argv[++i];
        else if (strcmp(argv[i], "--slots") == 0 && i + 1 < argc) slots = atoi(argv[++i]);
        else if (strcmp(argv[i], "--id") == 0 && i + 1 < argc) worker_id = argv[++i];
        else if (strcmp(argv[i], "--hold") == 0 && i + 1 < argc) hold_ms = (uint64_t)strtoull(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--try") == 0) try_only = true;
        else if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) timeout_ms = strtoll(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--once") == 0) once = true;
        else if (strcmp(argv[i], "--backend") == 0 && i + 1 < argc) {
            if (ipc_backend_parse(argv[++i], &backend) != 0) {
                fprintf(stderr, "Invalid backend.\n");
                return 1;
            }
        }
    }

    if (strcmp(cmd, "init") == 0)    return cmd_init(pool, slots, backend);
    if (strcmp(cmd, "worker") == 0)  return cmd_worker(pool, backend, worker_id, hold_ms, try_only, timeout_ms);
    if (strcmp(cmd, "monitor") == 0) return cmd_monitor(pool, once);
    if (strcmp(cmd, "destroy") == 0) return cmd_destroy(pool, backend);

    usage(argv[0]);
    return 1;
}
