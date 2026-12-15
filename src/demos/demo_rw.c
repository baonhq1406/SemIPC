/*
 * Demo 3: Multi-Process Readers-Writers (Reader-Preference vs. Fair Turnstile)
 *
 * Compares the two classic semaphore protocols on a shared database record:
 *   1. Reader-Preference (2 semaphores: mutex + rw_lock)
 *      -> Readers can continuously jump ahead of waiting Writers (starvation).
 *   2. Fair Turnstile    (3 semaphores: turnstile + mutex + rw_lock)
 *      -> A waiting Writer locks the turnstile so later Readers queue behind it.
 *
 * Verifies 0 Torn Reads (multi-word record + checksum) & 0 RW Overlap violations.
 */

#include "common.h"
#include "ipc_sem.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define DB_WORDS 8

typedef struct {
    uint64_t version;
    uint32_t words[DB_WORDS];
    uint32_t checksum;
    int      read_count;

    atomic_int           active_readers;
    atomic_int           active_writers;
    atomic_int           peak_readers;
    atomic_long          overlap_violations;
    atomic_long          torn_reads;
    atomic_long          total_reads;
    atomic_long          total_writes;
    atomic_uint_fast64_t reader_wait_us;
    atomic_uint_fast64_t writer_wait_us;
    atomic_uint_fast64_t writer_wait_max_us;
} rw_shm_t;

typedef struct {
    const char *policy;
    long        reads;
    long        writes;
    int         peak_readers;
    long        torn_reads;
    long        overlaps;
    double      avg_reader_ms;
    double      avg_writer_ms;
    double      max_writer_ms;
} rw_summary_t;

static uint32_t db_checksum(uint64_t version, const uint32_t words[DB_WORDS]) {
    uint32_t h = (uint32_t)(version ^ (version >> 32)) * 2654435761U;
    for (int i = 0; i < DB_WORDS; i++) {
        h ^= words[i] + 0x9E3779B9U + (h << 6) + (h >> 2);
    }
    return h;
}

static void update_max_int(atomic_int *dst, int val) {
    int cur = atomic_load(dst);
    while (val > cur && !atomic_compare_exchange_weak(dst, &cur, val)) {}
}

static void update_max_u64(atomic_uint_fast64_t *dst, uint64_t val) {
    uint64_t cur = atomic_load(dst);
    while (val > cur && !atomic_compare_exchange_weak(dst, &cur, val)) {}
}

static void run_reader(rw_shm_t *shm, int ops, bool fair, ipc_backend_t backend,
                       const char *s_turn, const char *s_mutex, const char *s_rw, int work_ms) {
    ipc_sem_t *turn  = fair ? ipc_sem_open_existing(backend, s_turn) : NULL;
    ipc_sem_t *mutex = ipc_sem_open_existing(backend, s_mutex);
    ipc_sem_t *rw    = ipc_sem_open_existing(backend, s_rw);
    if ((fair && !turn) || !mutex || !rw) _exit(2);

    for (int k = 0; k < ops; k++) {
        uint64_t w0 = ipc_now_ns();

        if (fair) {
            while (ipc_sem_wait(turn) == -1 && errno == EINTR) {}
        }
        while (ipc_sem_wait(mutex) == -1 && errno == EINTR) {}
        shm->read_count++;
        if (shm->read_count == 1) {
            while (ipc_sem_wait(rw) == -1 && errno == EINTR) {}
        }
        ipc_sem_post(mutex);
        if (fair) ipc_sem_post(turn);

        atomic_fetch_add(&shm->reader_wait_us, (ipc_now_ns() - w0) / 1000ULL);

        /* Concurrent Read Section */
        int ar = atomic_fetch_add(&shm->active_readers, 1) + 1;
        update_max_int(&shm->peak_readers, ar);
        if (atomic_load(&shm->active_writers) > 0) {
            atomic_fetch_add(&shm->overlap_violations, 1);
        }

        uint64_t ver = shm->version;
        uint32_t snap[DB_WORDS];
        for (int i = 0; i < DB_WORDS; i++) snap[i] = shm->words[i];
        uint32_t csum = shm->checksum;
        if (work_ms > 0) ipc_sleep_ms((uint64_t)work_ms);
        if (db_checksum(ver, snap) != csum) {
            atomic_fetch_add(&shm->torn_reads, 1);
        }

        atomic_fetch_sub(&shm->active_readers, 1);
        atomic_fetch_add(&shm->total_reads, 1);

        while (ipc_sem_wait(mutex) == -1 && errno == EINTR) {}
        shm->read_count--;
        if (shm->read_count == 0) {
            ipc_sem_post(rw);
        }
        ipc_sem_post(mutex);
    }

    if (turn) ipc_sem_close(turn);
    ipc_sem_close(mutex);
    ipc_sem_close(rw);
    _exit(0);
}

static void run_writer(rw_shm_t *shm, int ops, bool fair, ipc_backend_t backend,
                       const char *s_turn, const char *s_rw, int work_ms) {
    ipc_sem_t *turn = fair ? ipc_sem_open_existing(backend, s_turn) : NULL;
    ipc_sem_t *rw   = ipc_sem_open_existing(backend, s_rw);
    if ((fair && !turn) || !rw) _exit(2);

    for (int k = 0; k < ops; k++) {
        if (work_ms > 0) ipc_sleep_ms((uint64_t)(work_ms / 2));

        uint64_t w0 = ipc_now_ns();
        if (fair) {
            while (ipc_sem_wait(turn) == -1 && errno == EINTR) {}
        }
        while (ipc_sem_wait(rw) == -1 && errno == EINTR) {}

        uint64_t wait_us = (ipc_now_ns() - w0) / 1000ULL;
        atomic_fetch_add(&shm->writer_wait_us, wait_us);
        update_max_u64(&shm->writer_wait_max_us, wait_us);

        /* Exclusive Write Section */
        int aw = atomic_fetch_add(&shm->active_writers, 1) + 1;
        if (aw > 1 || atomic_load(&shm->active_readers) > 0) {
            atomic_fetch_add(&shm->overlap_violations, 1);
        }

        uint64_t next_ver = shm->version + 1;
        shm->version = next_ver;
        for (int i = 0; i < DB_WORDS; i++) {
            shm->words[i] = (uint32_t)(next_ver * UINT64_C(17) + (uint64_t)i * UINT64_C(31));
            if (work_ms > 0 && i == DB_WORDS / 2) ipc_sleep_ms((uint64_t)work_ms);
        }
        shm->checksum = db_checksum(next_ver, shm->words);

        atomic_fetch_sub(&shm->active_writers, 1);
        atomic_fetch_add(&shm->total_writes, 1);

        ipc_sem_post(rw);
        if (fair) ipc_sem_post(turn);
    }

    if (turn) ipc_sem_close(turn);
    ipc_sem_close(rw);
    _exit(0);
}

static int run_policy(bool fair, ipc_backend_t backend, int n_readers, int n_writers,
                      int ops, int work_ms, rw_summary_t *out) {
    pid_t me = getpid();
    char n_shm[64], n_turn[64], n_mutex[64], n_rw[64];
    snprintf(n_shm,   sizeof(n_shm),   "rw_shm_%d_%d",  (int)me, fair ? 1 : 0);
    snprintf(n_turn,  sizeof(n_turn),  "rw_turn_%d_%d", (int)me, fair ? 1 : 0);
    snprintf(n_mutex, sizeof(n_mutex), "rw_mtx_%d_%d",  (int)me, fair ? 1 : 0);
    snprintf(n_rw,    sizeof(n_rw),    "rw_lock_%d_%d", (int)me, fair ? 1 : 0);

    ipc_shm_t shm_obj;
    if (ipc_shm_create(&shm_obj, n_shm, sizeof(rw_shm_t)) != 0) return -1;
    rw_shm_t *shm = (rw_shm_t *)shm_obj.addr;
    shm->version = 1;
    for (int i = 0; i < DB_WORDS; i++) shm->words[i] = 1000U + (uint32_t)i;
    shm->checksum = db_checksum(shm->version, shm->words);

    ipc_sem_t *turn  = fair ? ipc_sem_create(backend, n_turn, 1) : NULL;
    ipc_sem_t *mutex = ipc_sem_create(backend, n_mutex, 1);
    ipc_sem_t *rw    = ipc_sem_create(backend, n_rw, 1);
    if ((fair && !turn) || !mutex || !rw) {
        if (turn) ipc_sem_destroy(turn);
        ipc_sem_destroy(mutex);
        ipc_sem_destroy(rw);
        ipc_shm_destroy(&shm_obj);
        return -1;
    }

    pid_t pids[16] = {0};
    int np = 0;
    for (int i = 0; i < n_readers; i++) {
        pid_t pid = fork();
        if (pid < 0) {
            perror("fork reader");
            continue;
        }
        if (pid == 0) run_reader(shm, ops, fair, backend, n_turn, n_mutex, n_rw, work_ms);
        pids[np++] = pid;
    }
    for (int i = 0; i < n_writers; i++) {
        pid_t pid = fork();
        if (pid < 0) {
            perror("fork writer");
            continue;
        }
        if (pid == 0) run_writer(shm, ops, fair, backend, n_turn, n_rw, work_ms);
        pids[np++] = pid;
    }
    for (int i = 0; i < np; i++) {
        if (pids[i] > 0) waitpid(pids[i], NULL, 0);
    }

    long tr = atomic_load(&shm->total_reads);
    long tw = atomic_load(&shm->total_writes);
    out->policy        = fair ? "Fair Turnstile (3 semaphores)" : "Reader-Preference (2 semaphores)";
    out->reads         = tr;
    out->writes        = tw;
    out->peak_readers  = atomic_load(&shm->peak_readers);
    out->torn_reads    = atomic_load(&shm->torn_reads);
    out->overlaps      = atomic_load(&shm->overlap_violations);
    out->avg_reader_ms = tr > 0 ? (double)atomic_load(&shm->reader_wait_us) / (double)tr / 1000.0 : 0.0;
    out->avg_writer_ms = tw > 0 ? (double)atomic_load(&shm->writer_wait_us) / (double)tw / 1000.0 : 0.0;
    out->max_writer_ms = (double)atomic_load(&shm->writer_wait_max_us) / 1000.0;

    if (turn) ipc_sem_destroy(turn);
    ipc_sem_destroy(mutex);
    ipc_sem_destroy(rw);
    ipc_shm_destroy(&shm_obj);
    return 0;
}

int main(int argc, char **argv) {
    int n_readers = 5, n_writers = 2, ops = 8, work_ms = 25;
    bool run_both = true, fair_only = true;
    ipc_backend_t backend = IPC_BACKEND_POSIX_NAMED;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--readers") == 0 && i + 1 < argc) n_readers = atoi(argv[++i]);
        else if (strcmp(argv[i], "--writers") == 0 && i + 1 < argc) n_writers = atoi(argv[++i]);
        else if (strcmp(argv[i], "--ops") == 0 && i + 1 < argc) ops = atoi(argv[++i]);
        else if (strcmp(argv[i], "--fast") == 0) work_ms = 4;
        else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
            const char *m = argv[++i];
            if (strcmp(m, "fair") == 0) { run_both = false; fair_only = true; }
            else if (strcmp(m, "reader-pref") == 0) { run_both = false; fair_only = false; }
            else { run_both = true; }
        } else if (strcmp(argv[i], "--backend") == 0 && i + 1 < argc) {
            if (ipc_backend_parse(argv[++i], &backend) != 0) {
                fprintf(stderr, "Invalid backend (use sysv|posix-named|posix-unnamed)\n");
                return 1;
            }
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: %s [--readers R] [--writers W] [--ops N] [--mode both|fair|reader-pref]\n"
                   "          [--backend sysv|posix-named|posix-unnamed] [--fast]\n", argv[0]);
            return 0;
        }
    }

    if (n_readers < 1) n_readers = 1;
    if (n_readers > 10) n_readers = 10;
    if (n_writers < 1) n_writers = 1;
    if (n_writers > 6) n_writers = 6;
    if (ops < 1) ops = 1;

    printf("=====================================================================================\n");
    printf(" DEMO 3: READERS-WRITERS — READER-PREFERENCE vs. FAIR TURNSTILE (%s)\n", IPC_OS_NAME);
    printf(" Backend: %s | Readers: %d | Writers: %d | Ops/proc: %d\n",
           ipc_backend_name(backend), n_readers, n_writers, ops);
    printf("=====================================================================================\n\n");

    rw_summary_t rows[2];
    int count = 0;

    if (run_both) {
        printf(">>> Running Reader-Preference (2 semaphores: mutex + rw_lock)...\n");
        if (run_policy(false, backend, n_readers, n_writers, ops, work_ms, &rows[count++]) != 0) return 1;
        printf(">>> Running Fair Turnstile    (3 semaphores: turnstile + mutex + rw_lock)...\n");
        if (run_policy(true, backend, n_readers, n_writers, ops, work_ms, &rows[count++]) != 0) return 1;
    } else {
        if (run_policy(fair_only, backend, n_readers, n_writers, ops, work_ms, &rows[count++]) != 0) return 1;
    }

    printf("\n%-34s | %5s | %6s | %5s | %4s | %10s | %10s\n",
           "Policy", "Reads", "Writes", "PeakR", "Torn", "Writer Avg", "Writer Max");
    printf("-----------------------------------+-------+--------+-------+------+------------+-----------\n");

    bool ok = true;
    for (int i = 0; i < count; i++) {
        rw_summary_t *r = &rows[i];
        if (r->torn_reads != 0 || r->overlaps != 0) ok = false;
        printf("%-34s | %5ld | %6ld | %5d | %4ld | %7.1f ms | %7.1f ms\n",
               r->policy, r->reads, r->writes, r->peak_readers,
               r->torn_reads, r->avg_writer_ms, r->max_writer_ms);
    }

    printf("\nVerification: %s (0 Torn Reads & 0 Reader-Writer Overlap Violations)\n\n",
           ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
