/*
 * Demo 3: Multi-Process Readers-Writers Shared Database (Fair vs. Reader-Preference)
 *
 * Demonstrates:
 *   - Concurrent shared access: multiple Reader processes read simultaneously
 *   - Exclusive write access: only 1 Writer modifies shared DB, zero concurrent readers
 *   - Torn-read detection: Writer writes multi-word record + checksum across small pause
 *   - Fairness comparison:
 *       * fair (3 semaphores: turnstile + mutex + rw_lock) -> prevents writer starvation
 *       * reader-pref (2 semaphores: mutex + rw_lock)      -> maximizes reader concurrency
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

#define MAX_RW_WORKERS 20
#define DB_WORDS 8

typedef enum {
    RW_IDLE = 0,
    RW_WAITING,
    RW_READING,
    RW_WRITING,
    RW_DONE
} rw_state_t;

typedef struct {
    /* Shared database record */
    uint64_t version;
    pid_t last_writer_pid;
    uint32_t words[DB_WORDS];
    uint32_t checksum;

    /* Protocol state protected by mutex semaphore */
    int read_count;

    /* Live concurrency invariants & metrics */
    atomic_int active_readers;
    atomic_int active_writers;
    atomic_int peak_readers;
    atomic_int max_concurrent_writers;
    atomic_long overlap_violations;
    atomic_long torn_reads;

    atomic_long total_reads;
    atomic_long total_writes;
    atomic_uint_fast64_t reader_wait_us_sum;
    atomic_uint_fast64_t writer_wait_us_sum;
    atomic_uint_fast64_t writer_wait_us_max;

    int num_workers;
    struct {
        pid_t pid;
        int is_writer;
        int idx;
        atomic_int state;
        atomic_int ops;
        atomic_uint_fast64_t last_ver;
    } workers[MAX_RW_WORKERS];
} rw_shm_t;

static volatile sig_atomic_t g_stop = 0;

static uint32_t db_checksum(uint64_t version, const uint32_t words[DB_WORDS]) {
    uint32_t h = (uint32_t)(version ^ (version >> 32)) * 2654435761U;
    for (int i = 0; i < DB_WORDS; i++) {
        h ^= words[i] + 0x9E3779B9U + (h << 6) + (h >> 2);
    }
    return h;
}

static void init_db(rw_shm_t *shm) {
    shm->version = 1;
    shm->last_writer_pid = getpid();
    for (int i = 0; i < DB_WORDS; i++) {
        shm->words[i] = 1000U + (uint32_t)i;
    }
    shm->checksum = db_checksum(shm->version, shm->words);
}

static void update_max_atomic_int(atomic_int *target, int val) {
    int cur = atomic_load_explicit(target, memory_order_relaxed);
    while (val > cur && !atomic_compare_exchange_weak_explicit(
                            target, &cur, val, memory_order_relaxed, memory_order_relaxed)) {
    }
}

static void update_max_atomic_u64(atomic_uint_fast64_t *target, uint64_t val) {
    uint64_t cur = atomic_load_explicit(target, memory_order_relaxed);
    while (val > cur && !atomic_compare_exchange_weak_explicit(
                            target, &cur, val, memory_order_relaxed, memory_order_relaxed)) {
    }
}

static const char *rw_state_badge(rw_state_t st) {
    switch (st) {
        case RW_IDLE:    return ANSI_DIM     "IDLE    " ANSI_RESET;
        case RW_WAITING: return ANSI_BYELLOW "WAITING " ANSI_RESET;
        case RW_READING: return ANSI_BCYAN   "READING " ANSI_RESET;
        case RW_WRITING: return ANSI_BMAG    "WRITING " ANSI_RESET;
        case RW_DONE:    return ANSI_GREEN   "DONE    " ANSI_RESET;
        default:         return "UNKNOWN ";
    }
}

static void render_rw_tui(tui_frame_t *f, rw_shm_t *shm, ipc_backend_t backend,
                          bool fair_mode, int n_readers, uint64_t start_ms) {
    tui_frame_reset(f);
    char sub[128];
    snprintf(sub, sizeof(sub), "Backend: %s | Policy: %s | Elapsed: %.1fs",
             ipc_backend_short_name(backend),
             fair_mode ? "FAIR (Turnstile - No Writer Starvation)" : "READER-PREFERENCE",
             (double)(ipc_now_ms() - start_ms) / 1000.0);
    tui_append_banner(f, "DEMO 3: MULTI-PROCESS READERS-WRITERS SHARED DATABASE", sub, 86);

    int ar = atomic_load(&shm->active_readers);
    int aw = atomic_load(&shm->active_writers);

    tui_frame_printf(f, "\n" ANSI_BWHITE " [1] Live Concurrency State" ANSI_RESET "\n");
    tui_frame_printf(f, "   Active Readers : %2d/%-2d ", ar, n_readers);
    tui_append_bar(f, ar, n_readers, 20, ANSI_CYAN);
    tui_frame_printf(f, "   Peak Concurrent Readers: %d\n", atomic_load(&shm->peak_readers));
    tui_frame_printf(f, "   Active Writer  : %2d/1  ", aw);
    tui_frame_printf(f, "%s   DB Version: v%llu (Last Writer PID: %d)\n",
                     aw > 0 ? ANSI_BMAG "[EXCLUSIVE WRITE]" ANSI_RESET : ANSI_DIM "[NO WRITER]      " ANSI_RESET,
                     (unsigned long long)shm->version, (int)shm->last_writer_pid);
    tui_frame_printf(f, "   Integrity      : Torn Reads = %s%ld" ANSI_RESET
                     " | RW Overlap Violations = %s%ld" ANSI_RESET "\n",
                     atomic_load(&shm->torn_reads) == 0 ? ANSI_GREEN : ANSI_BRED,
                     atomic_load(&shm->torn_reads),
                     atomic_load(&shm->overlap_violations) == 0 ? ANSI_GREEN : ANSI_BRED,
                     atomic_load(&shm->overlap_violations));

    tui_append_rule(f, 86);
    tui_frame_printf(f, ANSI_BWHITE " [2] Worker Processes" ANSI_RESET "\n");
    for (int i = 0; i < shm->num_workers; i++) {
        rw_state_t st = (rw_state_t)atomic_load(&shm->workers[i].state);
        tui_frame_printf(f, "   %s-%d (PID %-6d) | State: %s | Ops: %-3d | Last DB Ver: v%llu\n",
                         shm->workers[i].is_writer ? ANSI_BMAG "WRITER" ANSI_RESET : ANSI_CYAN "READER" ANSI_RESET,
                         shm->workers[i].idx + 1, (int)shm->workers[i].pid,
                         rw_state_badge(st),
                         atomic_load(&shm->workers[i].ops),
                         (unsigned long long)atomic_load(&shm->workers[i].last_ver));
    }

    long tr = atomic_load(&shm->total_reads);
    long tw = atomic_load(&shm->total_writes);
    double r_avg = tr > 0 ? (double)atomic_load(&shm->reader_wait_us_sum) / (double)tr / 1000.0 : 0.0;
    double w_avg = tw > 0 ? (double)atomic_load(&shm->writer_wait_us_sum) / (double)tw / 1000.0 : 0.0;
    tui_append_rule(f, 86);
    tui_frame_printf(f, "   Totals: Reads=%ld (avg wait %.1f ms) | Writes=%ld (avg wait %.1f ms, max %.1f ms)\n",
                     tr, r_avg, tw, w_avg, (double)atomic_load(&shm->writer_wait_us_max) / 1000.0);

    tui_frame_flush(f, true);
}

static void run_reader(rw_shm_t *shm, int slot, int ops, bool fair_mode,
                       ipc_backend_t backend, const char *s_turn, const char *s_mutex,
                       const char *s_rw, int work_ms) {
    ipc_sem_t *turn  = fair_mode ? ipc_sem_open_existing(backend, s_turn) : NULL;
    ipc_sem_t *mutex = ipc_sem_open_existing(backend, s_mutex);
    ipc_sem_t *rw    = ipc_sem_open_existing(backend, s_rw);
    if ((fair_mode && !turn) || !mutex || !rw) _exit(2);

    uint32_t rng = (uint32_t)(getpid() * 31337U + (uint32_t)slot);

    for (int k = 0; k < ops && !g_stop; k++) {
        atomic_store(&shm->workers[slot].state, RW_WAITING);
        uint64_t w0 = ipc_now_ns();

        if (fair_mode) {
            while (ipc_sem_wait(turn) == -1) {
                if (errno == EINTR && !g_stop) continue;
                goto done;
            }
        }
        while (ipc_sem_wait(mutex) == -1) {
            if (errno == EINTR && !g_stop) continue;
            if (fair_mode) ipc_sem_post(turn);
            goto done;
        }
        shm->read_count++;
        if (shm->read_count == 1) {
            while (ipc_sem_wait(rw) == -1) {
                if (errno == EINTR && !g_stop) continue;
                shm->read_count--;
                ipc_sem_post(mutex);
                if (fair_mode) ipc_sem_post(turn);
                goto done;
            }
        }
        ipc_sem_post(mutex);
        if (fair_mode) ipc_sem_post(turn);

        uint64_t wait_us = (ipc_now_ns() - w0) / 1000ULL;
        atomic_fetch_add(&shm->reader_wait_us_sum, wait_us);

        /* --- CRITICAL READ SECTION (Concurrent with other Readers) --- */
        atomic_store(&shm->workers[slot].state, RW_READING);
        int cur_r = atomic_fetch_add(&shm->active_readers, 1) + 1;
        update_max_atomic_int(&shm->peak_readers, cur_r);
        if (atomic_load(&shm->active_writers) > 0) {
            atomic_fetch_add(&shm->overlap_violations, 1);
        }

        uint64_t ver = shm->version;
        uint32_t snap[DB_WORDS];
        for (int i = 0; i < DB_WORDS; i++) snap[i] = shm->words[i];
        uint32_t csum = shm->checksum;
        if (work_ms > 0) ipc_sleep_ms((uint64_t)(work_ms + (int)(ipc_rand_next(&rng) % (uint32_t)work_ms)));

        if (db_checksum(ver, snap) != csum) {
            atomic_fetch_add(&shm->torn_reads, 1);
        }

        atomic_fetch_sub(&shm->active_readers, 1);
        atomic_fetch_add(&shm->total_reads, 1);
        atomic_fetch_add(&shm->workers[slot].ops, 1);
        atomic_store(&shm->workers[slot].last_ver, ver);

        /* Exit protocol */
        while (ipc_sem_wait(mutex) == -1 && errno == EINTR) {}
        shm->read_count--;
        if (shm->read_count == 0) {
            ipc_sem_post(rw);
        }
        ipc_sem_post(mutex);

        atomic_store(&shm->workers[slot].state, RW_IDLE);
        if (work_ms > 0) ipc_sleep_ms((uint64_t)(work_ms / 2));
    }

done:
    atomic_store(&shm->workers[slot].state, RW_DONE);
    if (turn) ipc_sem_close(turn);
    ipc_sem_close(mutex);
    ipc_sem_close(rw);
    _exit(0);
}

static void run_writer(rw_shm_t *shm, int slot, int ops, bool fair_mode,
                       ipc_backend_t backend, const char *s_turn, const char *s_rw,
                       int work_ms) {
    ipc_sem_t *turn = fair_mode ? ipc_sem_open_existing(backend, s_turn) : NULL;
    ipc_sem_t *rw   = ipc_sem_open_existing(backend, s_rw);
    if ((fair_mode && !turn) || !rw) _exit(2);

    uint32_t rng = (uint32_t)(getpid() * 99991U + (uint32_t)slot);

    for (int k = 0; k < ops && !g_stop; k++) {
        if (work_ms > 0) {
            ipc_sleep_ms((uint64_t)(work_ms + (int)(ipc_rand_next(&rng) % (uint32_t)work_ms)));
        }

        atomic_store(&shm->workers[slot].state, RW_WAITING);
        uint64_t w0 = ipc_now_ns();

        if (fair_mode) {
            while (ipc_sem_wait(turn) == -1) {
                if (errno == EINTR && !g_stop) continue;
                goto done;
            }
        }
        while (ipc_sem_wait(rw) == -1) {
            if (errno == EINTR && !g_stop) continue;
            if (fair_mode) ipc_sem_post(turn);
            goto done;
        }

        uint64_t wait_us = (ipc_now_ns() - w0) / 1000ULL;
        atomic_fetch_add(&shm->writer_wait_us_sum, wait_us);
        update_max_atomic_u64(&shm->writer_wait_us_max, wait_us);

        /* --- EXCLUSIVE WRITE SECTION --- */
        atomic_store(&shm->workers[slot].state, RW_WRITING);
        int cur_w = atomic_fetch_add(&shm->active_writers, 1) + 1;
        update_max_atomic_int(&shm->max_concurrent_writers, cur_w);
        if (cur_w > 1 || atomic_load(&shm->active_readers) > 0) {
            atomic_fetch_add(&shm->overlap_violations, 1);
        }

        uint64_t next_ver = shm->version + 1;
        shm->version = next_ver;
        shm->last_writer_pid = getpid();
        for (int i = 0; i < DB_WORDS; i++) {
            shm->words[i] = (uint32_t)(next_ver * 17ULL + (uint64_t)i * 31ULL);
            if (work_ms > 0 && i == DB_WORDS / 2) {
                ipc_sleep_ms((uint64_t)work_ms);
            }
        }
        shm->checksum = db_checksum(next_ver, shm->words);

        atomic_fetch_sub(&shm->active_writers, 1);
        atomic_fetch_add(&shm->total_writes, 1);
        atomic_fetch_add(&shm->workers[slot].ops, 1);
        atomic_store(&shm->workers[slot].last_ver, next_ver);

        ipc_sem_post(rw);
        if (fair_mode) ipc_sem_post(turn);

        atomic_store(&shm->workers[slot].state, RW_IDLE);
    }

done:
    atomic_store(&shm->workers[slot].state, RW_DONE);
    if (turn) ipc_sem_close(turn);
    ipc_sem_close(rw);
    _exit(0);
}

static void usage(const char *prog) {
    printf("Usage: %s [--readers R] [--writers W] [--ops N] [--mode fair|reader-pref]\n"
           "          [--backend sysv|posix-named|posix-unnamed|futex] [--speed fast|normal] [--plain]\n", prog);
}

int main(int argc, char **argv) {
    int n_readers = 5;
    int n_writers = 2;
    int ops = 10;
    bool fair_mode = true;
    ipc_backend_t backend = IPC_BACKEND_POSIX_NAMED;
    int work_ms = 90;
    bool plain = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--readers") == 0 && i + 1 < argc) n_readers = atoi(argv[++i]);
        else if (strcmp(argv[i], "--writers") == 0 && i + 1 < argc) n_writers = atoi(argv[++i]);
        else if (strcmp(argv[i], "--ops") == 0 && i + 1 < argc) ops = atoi(argv[++i]);
        else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
            const char *m = argv[++i];
            if (strcmp(m, "fair") == 0) fair_mode = true;
            else if (strcmp(m, "reader-pref") == 0) fair_mode = false;
        } else if (strcmp(argv[i], "--backend") == 0 && i + 1 < argc) {
            if (ipc_backend_parse(argv[++i], &backend) != 0) {
                fprintf(stderr, "Invalid backend.\n");
                return 1;
            }
        } else if (strcmp(argv[i], "--speed") == 0 && i + 1 < argc) {
            if (strcmp(argv[++i], "fast") == 0) work_ms = 2;
            else work_ms = 90;
        } else if (strcmp(argv[i], "--plain") == 0) {
            plain = true;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        }
    }

    if (n_readers < 2) n_readers = 2;
    if (n_writers < 1) n_writers = 1;
    if (n_readers + n_writers > MAX_RW_WORKERS) { n_readers = 5; n_writers = 2; }
    if (!tui_is_tty()) plain = true;

    ipc_install_stop_handler(&g_stop);

    pid_t mypid = getpid();
    char shm_name[64], s_turn[64], s_mutex[64], s_rw[64];
    snprintf(shm_name, sizeof(shm_name), "rw_shm_%d", (int)mypid);
    snprintf(s_turn,  sizeof(s_turn),  "rw_turn_%d",  (int)mypid);
    snprintf(s_mutex, sizeof(s_mutex), "rw_mutex_%d", (int)mypid);
    snprintf(s_rw,    sizeof(s_rw),    "rw_lock_%d",  (int)mypid);

    ipc_shm_t shm_obj;
    if (ipc_shm_create(&shm_obj, shm_name, sizeof(rw_shm_t)) != 0) {
        perror("ipc_shm_create");
        return 1;
    }
    rw_shm_t *shm = (rw_shm_t *)shm_obj.addr;
    init_db(shm);
    shm->num_workers = n_readers + n_writers;

    ipc_sem_t *sem_turn  = fair_mode ? ipc_sem_create(backend, s_turn, 1) : NULL;
    ipc_sem_t *sem_mutex = ipc_sem_create(backend, s_mutex, 1);
    ipc_sem_t *sem_rw    = ipc_sem_create(backend, s_rw, 1);
    if ((fair_mode && !sem_turn) || !sem_mutex || !sem_rw) {
        perror("ipc_sem_create");
        ipc_sem_destroy(sem_turn);
        ipc_sem_destroy(sem_mutex);
        ipc_sem_destroy(sem_rw);
        ipc_shm_destroy(&shm_obj);
        return 1;
    }

    pid_t pids[MAX_RW_WORKERS] = {0};
    int slot = 0;

    for (int r = 0; r < n_readers; r++) {
        shm->workers[slot].is_writer = 0;
        shm->workers[slot].idx = r;
        pid_t pid = fork();
        if (pid == 0) {
            run_reader(shm, slot, ops, fair_mode, backend, s_turn, s_mutex, s_rw, work_ms);
        }
        shm->workers[slot].pid = pid;
        pids[slot] = pid;
        slot++;
    }

    for (int w = 0; w < n_writers; w++) {
        shm->workers[slot].is_writer = 1;
        shm->workers[slot].idx = w;
        pid_t pid = fork();
        if (pid == 0) {
            run_writer(shm, slot, ops, fair_mode, backend, s_turn, s_rw, work_ms);
        }
        shm->workers[slot].pid = pid;
        pids[slot] = pid;
        slot++;
    }

    tui_frame_t frame;
    tui_frame_init(&frame, 16384);
    if (!plain) tui_enter_live();

    uint64_t t0 = ipc_now_ms();
    int alive = shm->num_workers;
    while (alive > 0 && !g_stop) {
        for (int i = 0; i < shm->num_workers; i++) {
            if (pids[i] > 0 && waitpid(pids[i], NULL, WNOHANG) > 0) {
                pids[i] = 0;
                alive--;
            }
        }
        if (!plain) {
            render_rw_tui(&frame, shm, backend, fair_mode, n_readers, t0);
            ipc_sleep_ms(60);
        } else {
            ipc_sleep_ms(5);
        }
    }

    if (g_stop) {
        for (int i = 0; i < shm->num_workers; i++) if (pids[i] > 0) kill(pids[i], SIGTERM);
    }
    for (int i = 0; i < shm->num_workers; i++) if (pids[i] > 0) waitpid(pids[i], NULL, 0);

    if (!plain) {
        render_rw_tui(&frame, shm, backend, fair_mode, n_readers, t0);
        tui_exit_live();
    }

    bool ok = !g_stop &&
              (atomic_load(&shm->torn_reads) == 0) &&
              (atomic_load(&shm->overlap_violations) == 0) &&
              (atomic_load(&shm->max_concurrent_writers) <= 1) &&
              (atomic_load(&shm->total_reads) == (long)n_readers * ops) &&
              (atomic_load(&shm->total_writes) == (long)n_writers * ops);

    long tr = atomic_load(&shm->total_reads);
    long tw = atomic_load(&shm->total_writes);
    printf("\n" ANSI_BOLD "=== READERS-WRITERS SUMMARY ===" ANSI_RESET "\n");
    printf("  Backend / Policy      : %s | %s\n",
           ipc_backend_name(backend), fair_mode ? "Fair (Turnstile)" : "Reader-Preference");
    printf("  Completed Operations  : %ld Reads, %ld Writes (Final DB v%llu)\n",
           tr, tw, (unsigned long long)shm->version);
    printf("  Peak Concurrent Read  : %d / %d readers overlapped simultaneously\n",
           atomic_load(&shm->peak_readers), n_readers);
    printf("  Max Concurrent Write  : %d (must be <= 1)\n", atomic_load(&shm->max_concurrent_writers));
    printf("  Avg Wait Latency      : Reader=%.2f ms | Writer=%.2f ms (Max Writer=%.2f ms)\n",
           tr > 0 ? (double)atomic_load(&shm->reader_wait_us_sum) / (double)tr / 1000.0 : 0.0,
           tw > 0 ? (double)atomic_load(&shm->writer_wait_us_sum) / (double)tw / 1000.0 : 0.0,
           (double)atomic_load(&shm->writer_wait_us_max) / 1000.0);
    printf("  Torn Reads / Overlaps : %ld / %ld\n",
           atomic_load(&shm->torn_reads), atomic_load(&shm->overlap_violations));
    printf("  Overall Result        : %s\n\n",
           ok ? ANSI_BGREEN "PASS (0 torn reads, 0 RW overlaps)" ANSI_RESET
              : (g_stop ? ANSI_YELLOW "STOPPED BY USER" ANSI_RESET : ANSI_BRED "FAIL" ANSI_RESET));

    tui_frame_free(&frame);
    ipc_sem_destroy(sem_turn);
    ipc_sem_destroy(sem_mutex);
    ipc_sem_destroy(sem_rw);
    ipc_shm_destroy(&shm_obj);

    return (ok || g_stop) ? 0 : 1;
}
