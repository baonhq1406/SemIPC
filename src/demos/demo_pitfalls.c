/*
 * Demo 10: Real-World Production IPC Semaphore Pitfalls & Industrial Mitigations
 *
 * Distills three famous production lessons from Michael Kerrisk's TLPI (Ch. 47)
 * and PostgreSQL (src/backend/port/sysv_sema.c & posix_sema.c):
 *   Pitfall 1 (TLPI Ch. 47.7):   System V Initialization Race (semget/semctl split)
 *                                -> Solved by sem_otime != 0 handshake protocol
 *   Pitfall 2 (PostgreSQL):      CPU Cache-Line False Sharing (32B sem_t packed vs
 *                                64B cache-line-aligned SemTPadded)
 *   Pitfall 3 (TLPI Ch. 47.9):   Signal EINTR interruption mid-sem_wait + Binary
 *                                Semaphore Over-Post mutual-exclusion violation
 */

#include "common.h"
#include "ipc_sem.h"
#include "sysv_sem.h"
#include "tui.h"

#include <semaphore.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

/* ===================== Pitfall 1: TLPI sem_otime Init Handshake ===================== */
static int run_pitfall_sysv_init_race(void) {
    printf("\n" ANSI_BCYAN " [Pitfall 1 — TLPI Ch. 47.7] System V Initialization Race vs. sem_otime Handshake" ANSI_RESET "\n");
    printf("   Problem: semget(IPC_CREAT) and semctl(SETVAL) are 2 separate syscalls; racing\n"
           "            processes can observe an uninitialized semaphore (val=0) in between.\n");
    printf("   Fix:     sysv_sem_open_or_create_safe() stamps kernel sem_otime != 0 AFTER SETALL;\n"
           "            racing peers poll IPC_STAT until sem_otime != 0.\n\n");

    typedef struct {
        atomic_int ready;
        atomic_int go;
        atomic_int creators;
        atomic_int valid_reads;
        atomic_int bad_reads;
    } init_shm_t;

    const int NPROCS = 6;
    const unsigned short EXPECT_VAL = 5;
    char key_name[64], shm_name[64];
    snprintf(key_name, sizeof(key_name), "pitfall_tlpi_%d", (int)getpid());
    snprintf(shm_name, sizeof(shm_name), "pitfall_tlpi_shm_%d", (int)getpid());

    /* Pre-clean any stale key */
    ipc_remove_ftok_file(key_name);
    ipc_shm_t shm_obj;
    if (ipc_shm_create(&shm_obj, shm_name, sizeof(init_shm_t)) != 0) return -1;
    init_shm_t *st = (init_shm_t *)shm_obj.addr;

    pid_t pids[6];
    for (int i = 0; i < NPROCS; i++) {
        pids[i] = fork();
        if (pids[i] == 0) {
            atomic_fetch_add(&st->ready, 1);
            while (atomic_load_explicit(&st->go, memory_order_acquire) == 0) {}

            sysv_sem_t s;
            bool created = false;
            if (sysv_sem_open_or_create_safe(&s, key_name, EXPECT_VAL, 2000, &created) == 0) {
                if (created) atomic_fetch_add(&st->creators, 1);
                int v = sysv_sem_getval(s.semid, 0);
                if (v == (int)EXPECT_VAL) atomic_fetch_add(&st->valid_reads, 1);
                else atomic_fetch_add(&st->bad_reads, 1);
            } else {
                atomic_fetch_add(&st->bad_reads, 1);
            }
            ipc_shm_close(&shm_obj);
            _exit(0);
        }
    }

    while (atomic_load(&st->ready) < NPROCS) ipc_sleep_us(200);
    atomic_store_explicit(&st->go, 1, memory_order_release);
    for (int i = 0; i < NPROCS; i++) waitpid(pids[i], NULL, 0);

    int creators = atomic_load(&st->creators);
    int valid = atomic_load(&st->valid_reads);
    int bad = atomic_load(&st->bad_reads);

    /* Clean up created SysV semaphore */
    sysv_sem_t cleanup;
    if (sysv_sem_open(&cleanup, key_name, 2) == 0) {
        sysv_sem_destroy(&cleanup);
    }
    ipc_shm_destroy(&shm_obj);

    bool ok = (creators == 1 && valid == NPROCS && bad == 0);
    printf("   Result: %d/%d racing processes raced simultaneously -> Creators=%d (must be 1) | "
           "Observed exact init_val=%d: %d/%d -> %s\n",
           NPROCS, NPROCS, creators, (int)EXPECT_VAL, valid, NPROCS,
           ok ? ANSI_BGREEN "PASS" ANSI_RESET : ANSI_BRED "FAIL" ANSI_RESET);
    return ok ? 0 : -1;
}

/* ===================== Pitfall 2: PostgreSQL False Sharing ===================== */
typedef struct {
    sem_t sems[4]; /* Packed: sizeof(sem_t)=32B -> sems[0]&[1] share ONE 64B cache line! */
    atomic_int ready;
    atomic_int go;
} packed_sems_shm_t;

typedef struct __attribute__((aligned(64))) {
    sem_t sem;
    unsigned char pad[64 - sizeof(sem_t) % 64];
} pg_sem_padded_t;

typedef struct {
    pg_sem_padded_t sems[4]; /* PostgreSQL SemTPadded: each sem isolated on its own 64B line */
    atomic_int ready;
    atomic_int go;
} padded_sems_shm_t;

static double bench_false_sharing_layout(bool padded, long iters) {
    char shm_n[64];
    snprintf(shm_n, sizeof(shm_n), "pitfall_fs_%d_%d", (int)getpid(), padded ? 1 : 0);

    ipc_shm_t shm_obj;
    size_t sz = padded ? sizeof(padded_sems_shm_t) : sizeof(packed_sems_shm_t);
    if (ipc_shm_create(&shm_obj, shm_n, sz) != 0) return -1.0;

    if (padded) {
        padded_sems_shm_t *p = (padded_sems_shm_t *)shm_obj.addr;
        for (int i = 0; i < 4; i++) sem_init(&p->sems[i].sem, 1, 1);
    } else {
        packed_sems_shm_t *p = (packed_sems_shm_t *)shm_obj.addr;
        for (int i = 0; i < 4; i++) sem_init(&p->sems[i], 1, 1);
    }

    pid_t pids[4];
    for (int i = 0; i < 4; i++) {
        pids[i] = fork();
        if (pids[i] == 0) {
            sem_t *my_sem = padded
                                ? &((padded_sems_shm_t *)shm_obj.addr)->sems[i].sem
                                : &((packed_sems_shm_t *)shm_obj.addr)->sems[i];
            atomic_int *rdy = padded ? &((padded_sems_shm_t *)shm_obj.addr)->ready
                                     : &((packed_sems_shm_t *)shm_obj.addr)->ready;
            atomic_int *go  = padded ? &((padded_sems_shm_t *)shm_obj.addr)->go
                                     : &((packed_sems_shm_t *)shm_obj.addr)->go;

            atomic_fetch_add(rdy, 1);
            while (atomic_load_explicit(go, memory_order_acquire) == 0) {}

            for (long k = 0; k < iters; k++) {
                sem_wait(my_sem);
                sem_post(my_sem);
            }
            ipc_shm_close(&shm_obj);
            _exit(0);
        }
    }

    atomic_int *rdy = padded ? &((padded_sems_shm_t *)shm_obj.addr)->ready
                             : &((packed_sems_shm_t *)shm_obj.addr)->ready;
    atomic_int *go  = padded ? &((padded_sems_shm_t *)shm_obj.addr)->go
                             : &((packed_sems_shm_t *)shm_obj.addr)->go;

    while (atomic_load(rdy) < 4) ipc_sleep_us(200);
    uint64_t t0 = ipc_now_ns();
    atomic_store_explicit(go, 1, memory_order_release);
    for (int i = 0; i < 4; i++) waitpid(pids[i], NULL, 0);
    uint64_t t1 = ipc_now_ns();

    if (padded) {
        padded_sems_shm_t *p = (padded_sems_shm_t *)shm_obj.addr;
        for (int i = 0; i < 4; i++) sem_destroy(&p->sems[i].sem);
    } else {
        packed_sems_shm_t *p = (packed_sems_shm_t *)shm_obj.addr;
        for (int i = 0; i < 4; i++) sem_destroy(&p->sems[i]);
    }
    ipc_shm_destroy(&shm_obj);
    return (double)(t1 - t0) / 1e6;
}

static int run_pitfall_false_sharing(long iters) {
    printf("\n" ANSI_BCYAN " [Pitfall 2 — PostgreSQL posix_sema.c] CPU Cache-Line False Sharing (SemTPadded)" ANSI_RESET "\n");
    printf("   Problem: sizeof(sem_t) = %zu bytes -> 2 independent semaphores share one 64B CPU\n"
           "            cache line, causing hardware MESI cache-line bouncing across cores.\n", sizeof(sem_t));
    printf("   Fix:     Align each shared-memory semaphore to 64 bytes (PostgreSQL SemTPadded).\n\n");

    double packed_ms = bench_false_sharing_layout(false, iters);
    double padded_ms = bench_false_sharing_layout(true, iters);
    double speedup = (padded_ms > 0.0) ? (packed_ms / padded_ms) : 1.0;

    printf("   4 Independent Processes x %ld ops each (ZERO logical contention!):\n", iters);
    printf("     • Packed sem_t[4] (32B stride, False Sharing)     : %7.2f ms\n", packed_ms);
    printf("     • Padded SemTPadded[4] (64B aligned, Isolated)    : %7.2f ms  (%s%.2fx faster!%s)\n",
           padded_ms, speedup >= 1.15 ? ANSI_BGREEN : ANSI_CYAN, speedup, ANSI_RESET);
    return (packed_ms > 0.0 && padded_ms > 0.0) ? 0 : -1;
}

/* ===================== Pitfall 3: Signal EINTR & Binary Over-Post ===================== */
static volatile sig_atomic_t g_alrm_hits = 0;
static void alrm_handler(int sig) {
    (void)sig;
    g_alrm_hits++;
}

static int run_pitfall_eintr_and_overpost(void) {
    printf("\n" ANSI_BCYAN " [Pitfall 3 — TLPI Ch. 47.9] Signal EINTR Interruption & Binary Over-Post Bug" ANSI_RESET "\n");

    /* Part 3A: EINTR during blocked sem_wait */
    char n_sem[64];
    snprintf(n_sem, sizeof(n_sem), "pitfall_eintr_%d", (int)getpid());
    ipc_sem_t *sem = ipc_sem_create(IPC_BACKEND_POSIX_NAMED, n_sem, 0);
    if (!sem) return -1;

    struct sigaction sa, old_sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = alrm_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* Deliberately NO SA_RESTART so SIGALRM interrupts sem_wait with EINTR */
    sigaction(SIGALRM, &sa, &old_sa);
    g_alrm_hits = 0;

    pid_t poster = fork();
    if (poster == 0) {
        ipc_sem_t *csem = ipc_sem_open_existing(IPC_BACKEND_POSIX_NAMED, n_sem);
        ipc_sleep_ms(120);
        ipc_sem_post(csem);
        ipc_sem_close(csem);
        _exit(0);
    }

    /* Schedule SIGALRM in 40ms (BEFORE poster posts at 120ms!) */
    struct itimerval it = { {0, 0}, {0, 40000} };
    setitimer(ITIMER_REAL, &it, NULL);

    int eintr_count = 0;
    while (ipc_sem_wait(sem) == -1) {
        if (errno == EINTR) {
            eintr_count++;
            continue; /* Correct mitigation: retry wait on EINTR! */
        }
        break;
    }
    waitpid(poster, NULL, 0);
    sigaction(SIGALRM, &old_sa, NULL);
    ipc_sem_destroy(sem);

    /* Part 3B: Binary Semaphore Over-Post demonstration */
    char n_bin[64];
    snprintf(n_bin, sizeof(n_bin), "pitfall_overpost_%d", (int)getpid());
    ipc_sem_t *bsem = ipc_sem_create(IPC_BACKEND_CUSTOM_FUTEX, n_bin, 1);
    /* Buggy code mistakenly calls post() twice without matching wait() */
    ipc_sem_post(bsem);
    int corrupted_val = 0;
    ipc_sem_getvalue(bsem, &corrupted_val);
    /* Now TWO consecutive waits succeed without blocking -> Mutual Exclusion BROKEN! */
    bool two_in_cs = (ipc_sem_trywait(bsem) == 0 && ipc_sem_trywait(bsem) == 0);
    ipc_sem_destroy(bsem);

    bool ok = (eintr_count >= 1 && g_alrm_hits >= 1 && corrupted_val == 2 && two_in_cs);
    printf("   • Signal EINTR Check   : SIGALRM interrupted sem_wait (%d EINTR caught & retried cleanly)\n", eintr_count);
    printf("   • Binary Over-Post Bug : Calling post() on unlocked binary sem raised val 1 -> %d;\n"
           "                            2 concurrent trywait() calls BOTH entered CS simultaneously!\n", corrupted_val);
    printf("   • Lesson               : Always loop on errno==EINTR, and never post() a binary semaphore\n"
           "                            unless you hold it (semaphores have no kernel owner check).\n");
    printf("   • Verification         : %s\n\n", ok ? ANSI_BGREEN "PASS" ANSI_RESET : ANSI_BRED "FAIL" ANSI_RESET);
    return ok ? 0 : -1;
}

int main(int argc, char **argv) {
    long fs_iters = 250000;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--fast") == 0) fs_iters = 60000;
        else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: %s [--fast]\n", argv[0]);
            return 0;
        }
    }

    tui_frame_t f;
    tui_frame_init(&f, 4096);
    tui_append_banner(&f, "DEMO 10: PRODUCTION IPC SEMAPHORE PITFALLS (TLPI & POSTGRESQL LESSONS)",
                      "SysV sem_otime Init Race | CPU Cache-Line False Sharing | Signal EINTR & Over-Post", 88);
    tui_frame_flush(&f, false);
    tui_frame_free(&f);

    int rc = 0;
    rc |= run_pitfall_sysv_init_race();
    rc |= run_pitfall_false_sharing(fs_iters);
    rc |= run_pitfall_eintr_and_overpost();
    return rc == 0 ? 0 : 1;
}
