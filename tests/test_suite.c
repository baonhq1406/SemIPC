/*
 * SemIPC Automated Verification Suite (10 Focused Core Tests)
 *
 * Verifies all 3 standard IPC semaphore backends (System V, POSIX Named,
 * POSIX Unnamed), System V exclusive semantics (Atomic Multi-Op, Wait-For-Zero,
 * SEM_UNDO SIGKILL recovery), and all classic synchronization demos.
 */

#include "common.h"
#include "ipc_sem.h"
#include "sysv_sem.h"

#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_passed = 0;
static int g_failed = 0;

static void run_test(const char *name, int (*fn)(void)) {
    uint64_t t0 = ipc_now_ms();
    int rc = fn();
    uint64_t dt = ipc_now_ms() - t0;
    if (rc == 0) {
        g_passed++;
        printf("  [PASS] %-64s (%4llu ms)\n", name, (unsigned long long)dt);
    } else {
        g_failed++;
        printf("  [FAIL] %-64s (%4llu ms)\n", name, (unsigned long long)dt);
    }
    fflush(stdout);
}

/* Test 1: Basic wait / post / trywait / getvalue on all 3 backends */
static int test_01_basic_ops(void) {
    for (int b = 0; b < IPC_BACKEND_COUNT; b++) {
        char name[64];
        snprintf(name, sizeof(name), "t01_%d_%d", (int)getpid(), b);
        ipc_sem_t *s = ipc_sem_create((ipc_backend_t)b, name, 2);
        if (!s) return -1;

        int val = -1;
        if (ipc_sem_getvalue(s, &val) != 0 || val != 2) { ipc_sem_destroy(s); return -1; }
        if (ipc_sem_wait(s) != 0)                       { ipc_sem_destroy(s); return -1; }
        if (ipc_sem_trywait(s) != 0)                    { ipc_sem_destroy(s); return -1; }
        if (ipc_sem_trywait(s) == 0 || errno != EAGAIN) { ipc_sem_destroy(s); return -1; }
        if (ipc_sem_post(s) != 0)                       { ipc_sem_destroy(s); return -1; }
        if (ipc_sem_getvalue(s, &val) != 0 || val != 1) { ipc_sem_destroy(s); return -1; }

        ipc_sem_destroy(s);
    }
    return 0;
}

/* Test 2: Timed wait ETIMEDOUT & cross-process wakeup on all 3 backends */
static int test_02_timedwait_wakeup(void) {
    for (int b = 0; b < IPC_BACKEND_COUNT; b++) {
        char name[64];
        snprintf(name, sizeof(name), "t02_%d_%d", (int)getpid(), b);
        ipc_sem_t *s = ipc_sem_create((ipc_backend_t)b, name, 0);
        if (!s) return -1;

        /* Must timeout when semaphore value is 0 */
        if (ipc_sem_timedwait_ms(s, 60) == 0 || errno != ETIMEDOUT) {
            ipc_sem_destroy(s);
            return -1;
        }

        /* Child wakes parent after 50 ms */
        pid_t pid = fork();
        if (pid < 0) { ipc_sem_destroy(s); return -1; }
        if (pid == 0) {
            ipc_sem_t *cs = ipc_sem_open_existing((ipc_backend_t)b, name);
            if (!cs) _exit(2);
            ipc_sleep_ms(50);
            ipc_sem_post(cs);
            ipc_sem_close(cs);
            _exit(0);
        }

        int rc = ipc_sem_timedwait_ms(s, 1500);
        waitpid(pid, NULL, 0);
        ipc_sem_destroy(s);
        if (rc != 0) return -1;
    }
    return 0;
}

/* Test 3: Counting semaphore concurrency limit K = 3 on all 3 backends */
typedef struct {
    atomic_int active;
    atomic_int peak;
} count_shm_t;

static int test_03_counting_limit(void) {
    for (int b = 0; b < IPC_BACKEND_COUNT; b++) {
        char n_shm[64], n_sem[64];
        snprintf(n_shm, sizeof(n_shm), "t03_shm_%d_%d", (int)getpid(), b);
        snprintf(n_sem, sizeof(n_sem), "t03_sem_%d_%d", (int)getpid(), b);

        ipc_shm_t shm_obj;
        if (ipc_shm_create(&shm_obj, n_shm, sizeof(count_shm_t)) != 0) return -1;
        count_shm_t *shm = (count_shm_t *)shm_obj.addr;

        ipc_sem_t *sem = ipc_sem_create((ipc_backend_t)b, n_sem, 3);
        if (!sem) { ipc_shm_destroy(&shm_obj); return -1; }

        pid_t pids[6];
        for (int i = 0; i < 6; i++) {
            pids[i] = fork();
            if (pids[i] < 0) {
                for (int k = 0; k < i; k++) waitpid(pids[k], NULL, 0);
                ipc_sem_destroy(sem);
                ipc_shm_destroy(&shm_obj);
                return -1;
            }
            if (pids[i] == 0) {
                ipc_sem_t *cs = ipc_sem_open_existing((ipc_backend_t)b, n_sem);
                if (!cs) _exit(2);
                while (ipc_sem_wait(cs) == -1 && errno == EINTR) {}
                int cur = atomic_fetch_add(&shm->active, 1) + 1;
                int prev = atomic_load(&shm->peak);
                while (cur > prev && !atomic_compare_exchange_weak(&shm->peak, &prev, cur)) {}
                ipc_sleep_ms(40);
                atomic_fetch_sub(&shm->active, 1);
                ipc_sem_post(cs);
                ipc_sem_close(cs);
                ipc_shm_close(&shm_obj);
                _exit(0);
            }
        }
        for (int i = 0; i < 6; i++) waitpid(pids[i], NULL, 0);

        int peak = atomic_load(&shm->peak);
        ipc_sem_destroy(sem);
        ipc_shm_destroy(&shm_obj);
        if (peak < 1 || peak > 3) return -1;
    }
    return 0;
}

/* Test 4: Multi-process mutual exclusion stress (4 procs x 5,000 iters = 20,000) */
static int test_04_mutex_stress(void) {
    for (int b = 0; b < IPC_BACKEND_COUNT; b++) {
        char n_shm[64], n_sem[64];
        snprintf(n_shm, sizeof(n_shm), "t04_shm_%d_%d", (int)getpid(), b);
        snprintf(n_sem, sizeof(n_sem), "t04_sem_%d_%d", (int)getpid(), b);

        ipc_shm_t shm_obj;
        if (ipc_shm_create(&shm_obj, n_shm, sizeof(long)) != 0) return -1;
        volatile long *counter = (volatile long *)shm_obj.addr;
        *counter = 0;

        ipc_sem_t *sem = ipc_sem_create((ipc_backend_t)b, n_sem, 1);
        if (!sem) { ipc_shm_destroy(&shm_obj); return -1; }

        pid_t pids[4];
        for (int p = 0; p < 4; p++) {
            pids[p] = fork();
            if (pids[p] < 0) {
                for (int k = 0; k < p; k++) waitpid(pids[k], NULL, 0);
                ipc_sem_destroy(sem);
                ipc_shm_destroy(&shm_obj);
                return -1;
            }
            if (pids[p] == 0) {
                ipc_sem_t *cs = ipc_sem_open_existing((ipc_backend_t)b, n_sem);
                if (!cs) _exit(2);
                for (int i = 0; i < 5000; i++) {
                    while (ipc_sem_wait(cs) == -1 && errno == EINTR) {}
                    (*counter)++;
                    ipc_sem_post(cs);
                }
                ipc_sem_close(cs);
                ipc_shm_close(&shm_obj);
                _exit(0);
            }
        }
        for (int p = 0; p < 4; p++) waitpid(pids[p], NULL, 0);

        long final_val = *counter;
        ipc_sem_destroy(sem);
        ipc_shm_destroy(&shm_obj);
        if (final_val != 20000L) return -1;
    }
    return 0;
}

/* Test 5: System V Atomic Multi-Semaphore Batch (All-or-Nothing) */
static int test_05_sysv_atomic_batch(void) {
    unsigned short init[2] = { 1, 0 };
    sysv_sem_t s;
    if (sysv_sem_create_private(&s, 2, init, 0) != 0) return -1;

    /* Try to decrement BOTH sem[0] and sem[1] atomically with IPC_NOWAIT:
     * Since sem[1]==0, the ENTIRE batch must fail and sem[0] MUST remain 1! */
    struct sembuf ops[2] = {
        { .sem_num = 0, .sem_op = -1, .sem_flg = IPC_NOWAIT },
        { .sem_num = 1, .sem_op = -1, .sem_flg = IPC_NOWAIT }
    };
    int rc = sysv_sem_op_batch(s.semid, ops, 2);
    int v0 = sysv_sem_getval(s.semid, 0);
    if (rc == 0 || errno != EAGAIN || v0 != 1) {
        sysv_sem_destroy(&s);
        return -1;
    }

    /* Now set sem[1]=1 and retry: both must decrement to 0 together */
    sysv_sem_setval(s.semid, 1, 1);
    rc = sysv_sem_op_batch(s.semid, ops, 2);
    v0 = sysv_sem_getval(s.semid, 0);
    int v1 = sysv_sem_getval(s.semid, 1);
    sysv_sem_destroy(&s);
    return (rc == 0 && v0 == 0 && v1 == 0) ? 0 : -1;
}

/* Test 6: System V Wait-For-Zero (sem_op == 0) */
static int test_06_sysv_wait_zero(void) {
    sysv_sem_t s;
    if (sysv_sem_create_private(&s, 1, NULL, 2) != 0) return -1;

    pid_t pid = fork();
    if (pid < 0) { sysv_sem_destroy(&s); return -1; }
    if (pid == 0) {
        ipc_sleep_ms(40);
        sysv_sem_wait(s.semid, 0, false);
        ipc_sleep_ms(40);
        sysv_sem_wait(s.semid, 0, false);
        _exit(0);
    }

    int rc = sysv_sem_timedwait_zero_ms(s.semid, 0, 2000);
    waitpid(pid, NULL, 0);
    int v = sysv_sem_getval(s.semid, 0);
    sysv_sem_destroy(&s);
    return (rc == 0 && v == 0) ? 0 : -1;
}

/* Test 7: System V SEM_UNDO auto-recovery on SIGKILL (-9) */
static int test_07_sysv_sem_undo(void) {
    sysv_sem_t s;
    if (sysv_sem_create_private(&s, 1, NULL, 1) != 0) return -1;

    int pfd[2];
    if (pipe(pfd) != 0) { sysv_sem_destroy(&s); return -1; }

    pid_t victim = fork();
    if (victim < 0) {
        close(pfd[0]);
        close(pfd[1]);
        sysv_sem_destroy(&s);
        return -1;
    }
    if (victim == 0) {
        close(pfd[0]);
        if (sysv_sem_wait(s.semid, 0, true) != 0) _exit(2);
        char c = '1';
        ssize_t n = write(pfd[1], &c, 1);
        (void)n;
        close(pfd[1]);
        for (;;) pause();
    }
    close(pfd[1]);
    char c = 0;
    ssize_t n = read(pfd[0], &c, 1);
    (void)n;
    close(pfd[0]);

    kill(victim, SIGKILL);
    waitpid(victim, NULL, 0);

    int after = sysv_sem_getval(s.semid, 0);
    int rc = sysv_sem_trywait(s.semid, 0, true);
    sysv_sem_destroy(&s);
    return (after == 1 && rc == 0) ? 0 : -1;
}

static int run_cmd_ok(const char *cmd) {
    int st = system(cmd);
    return (st != -1 && WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
}

/* Test 8: Demo 1 & Demo 2 (Race Condition + Producer-Consumer) */
static int test_08_demo_race_and_prodcons(void) {
    if (run_cmd_ok("./bin/demo_race --procs 4 --iters 3000 --backend all >/dev/null") != 0) return -1;
    if (run_cmd_ok("./bin/demo_prodcons --fast --backend sysv >/dev/null") != 0) return -1;
    if (run_cmd_ok("./bin/demo_prodcons --fast --backend posix-named >/dev/null") != 0) return -1;
    if (run_cmd_ok("./bin/demo_prodcons --fast --backend posix-unnamed >/dev/null") != 0) return -1;
    return 0;
}

/* Test 9: Demo 3 (Readers-Writers: Reader-Pref & Fair Turnstile) */
static int test_09_demo_rw(void) {
    return run_cmd_ok("./bin/demo_rw --fast --mode both --backend posix-named >/dev/null");
}

/* Test 10: Demo 4, 5 & 6 (Dining Philosophers, Wait-For-Zero, Barber, SIGKILL SEM_UNDO) */
static int test_10_classic_sysv_and_barber(void) {
    if (run_cmd_ok("./bin/demo_sysv_atomic --fast --mode all >/dev/null") != 0) return -1;
    if (run_cmd_ok("./bin/demo_barber --fast --backend posix-unnamed >/dev/null") != 0) return -1;
    if (run_cmd_ok("./bin/demo_crash_undo --fast >/dev/null") != 0) return -1;
    return 0;
}

int main(void) {
    printf("=====================================================================================\n");
    printf(" SEMIPC AUTOMATED TEST SUITE (%s) — 10 CORE TESTS\n", IPC_OS_NAME);
    printf("=====================================================================================\n\n");

    run_test("01. Basic wait/post/trywait/getvalue (3 Backends)",        test_01_basic_ops);
    run_test("02. Timed wait ETIMEDOUT & wakeup (3 Backends)",          test_02_timedwait_wakeup);
    run_test("03. Counting semaphore limit K=3 (3 Backends)",           test_03_counting_limit);
    run_test("04. Multi-process mutex stress 4P x 5k (3 Backends)",     test_04_mutex_stress);
    run_test("05. System V atomic multi-semaphore batch (nsops=2)",     test_05_sysv_atomic_batch);
    run_test("06. System V Wait-For-Zero (sem_op == 0) barrier",        test_06_sysv_wait_zero);
    run_test("07. System V SEM_UNDO auto-recovery on SIGKILL (-9)",     test_07_sysv_sem_undo);
    run_test("08. End-to-End Demo 1 (Race) & Demo 2 (Prod-Cons)",       test_08_demo_race_and_prodcons);
    run_test("09. End-to-End Demo 3 (Readers-Writers Fair vs Pref)",    test_09_demo_rw);
    run_test("10. End-to-End Demo 4, 5 & 6 (Dining, Barber, SEM_UNDO)", test_10_classic_sysv_and_barber);

    printf("\nSummary: %d / %d PASSED\n\n", g_passed, g_passed + g_failed);
    return (g_failed == 0) ? 0 : 1;
}
