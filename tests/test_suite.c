/*
 * Comprehensive 20-Test Automated Verification, Stress, Self-Healing & Leak Suite (v3.0)
 *
 * Tests all 4 semaphore backends, all 3 reusable primitives (Barrier, RWLock, RingBuf),
 * lock-free nanosecond Event Tracer, all classic demos, the self-healing sem_jobd cluster,
 * the pure-C HTTP Web Visualizer (sem_webd), and zero Linux IPC resource leaks!
 */

#include "common.h"
#include "futex_sem.h"
#include "ipc_sem.h"
#include "ipc_trace.h"
#include "job_cluster.h"
#include "posix_sem.h"
#include "sem_deadlock.h"
#include "sem_primitives.h"
#include "sysv_sem.h"
#include "tui.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_passed = 0;
static int g_failed = 0;

#define TEST_ASSERT(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, ANSI_BRED "    [FAIL] %s (line %d)\n" ANSI_RESET, (msg), __LINE__); \
        return -1; \
    } \
} while (0)

static void run_test(const char *name, int (*fn)(void)) {
    uint64_t t0 = ipc_now_ms();
    int rc = fn();
    uint64_t dt = ipc_now_ms() - t0;
    if (rc == 0) {
        g_passed++;
        printf(ANSI_BGREEN "  [PASS]" ANSI_RESET " %-64s (%4llu ms)\n", name, (unsigned long long)dt);
    } else {
        g_failed++;
        printf(ANSI_BRED   "  [FAIL]" ANSI_RESET " %-64s (%4llu ms)\n", name, (unsigned long long)dt);
    }
}

/* Test 1: Basic wait, post, trywait, getvalue across all 4 backends */
static int test_basic_ops_all_backends(void) {
    for (int b = 0; b < IPC_BACKEND_COUNT; b++) {
        ipc_backend_t bk = (ipc_backend_t)b;
        char name[64];
        snprintf(name, sizeof(name), "t_basic_%d_%d", (int)getpid(), b);

        ipc_sem_t *s = ipc_sem_create(bk, name, 2);
        TEST_ASSERT(s != NULL, "create semaphore with init=2");

        int val = -1;
        TEST_ASSERT(ipc_sem_getvalue(s, &val) == 0 && val == 2, "initial value == 2");
        TEST_ASSERT(ipc_sem_wait(s) == 0, "first wait succeeds");
        TEST_ASSERT(ipc_sem_getvalue(s, &val) == 0 && val == 1, "value == 1");
        TEST_ASSERT(ipc_sem_trywait(s) == 0, "trywait succeeds");
        TEST_ASSERT(ipc_sem_getvalue(s, &val) == 0 && val == 0, "value == 0");

        errno = 0;
        TEST_ASSERT(ipc_sem_trywait(s) == -1 && errno == EAGAIN, "trywait EAGAIN when 0");
        TEST_ASSERT(ipc_sem_post(s) == 0, "post succeeds");
        TEST_ASSERT(ipc_sem_wait(s) == 0, "wait after post succeeds");
        ipc_sem_destroy(s);
    }
    return 0;
}

/* Test 2: Timed wait ETIMEDOUT & cross-process wakeup */
static int test_timedwait_and_wakeup_all_backends(void) {
    for (int b = 0; b < IPC_BACKEND_COUNT; b++) {
        ipc_backend_t bk = (ipc_backend_t)b;
        char name[64];
        snprintf(name, sizeof(name), "t_tmo_%d_%d", (int)getpid(), b);

        ipc_sem_t *s = ipc_sem_create(bk, name, 0);
        TEST_ASSERT(s != NULL, "create init=0");

        uint64_t t0 = ipc_now_ms();
        errno = 0;
        int rc = ipc_sem_timedwait_ms(s, 60);
        uint64_t dt = ipc_now_ms() - t0;
        TEST_ASSERT(rc == -1 && errno == ETIMEDOUT, "timedwait returns ETIMEDOUT");
        TEST_ASSERT(dt >= 45 && dt < 600, "timeout duration reasonable");

        pid_t pid = fork();
        TEST_ASSERT(pid >= 0, "fork");
        if (pid == 0) {
            ipc_sem_t *cs = ipc_sem_open_existing(bk, name);
            if (!cs) _exit(2);
            ipc_sleep_ms(45);
            ipc_sem_post(cs);
            ipc_sem_close(cs);
            _exit(0);
        }

        rc = ipc_sem_timedwait_ms(s, 800);
        int st = 0;
        waitpid(pid, &st, 0);
        TEST_ASSERT(WIFEXITED(st) && WEXITSTATUS(st) == 0, "child exited 0");
        TEST_ASSERT(rc == 0, "woken before timeout");
        ipc_sem_destroy(s);
    }
    return 0;
}

/* Test 3: Counting semaphore concurrency cap K=3 */
static int test_counting_sem_bound(void) {
    typedef struct {
        atomic_int active;
        atomic_int max_active;
        atomic_int completed;
    } cshm_t;

    const int K = 3, PROCS = 8;
    for (int b = 0; b < IPC_BACKEND_COUNT; b++) {
        ipc_backend_t bk = (ipc_backend_t)b;
        char shm_n[64], sem_n[64];
        snprintf(shm_n, sizeof(shm_n), "t_cntshm_%d_%d", (int)getpid(), b);
        snprintf(sem_n, sizeof(sem_n), "t_cntsem_%d_%d", (int)getpid(), b);

        ipc_shm_t shm_obj;
        TEST_ASSERT(ipc_shm_create(&shm_obj, shm_n, sizeof(cshm_t)) == 0, "create shm");
        cshm_t *shm = (cshm_t *)shm_obj.addr;
        ipc_sem_t *s = ipc_sem_create(bk, sem_n, (unsigned int)K);
        TEST_ASSERT(s != NULL, "create counting sem");

        pid_t pids[8];
        for (int p = 0; p < PROCS; p++) {
            pids[p] = fork();
            if (pids[p] == 0) {
                ipc_sem_t *cs = ipc_sem_open_existing(bk, sem_n);
                if (!cs) _exit(2);
                for (int r = 0; r < 4; r++) {
                    while (ipc_sem_wait(cs) == -1 && errno == EINTR) {}
                    int cur = atomic_fetch_add(&shm->active, 1) + 1;
                    int m = atomic_load(&shm->max_active);
                    while (cur > m && !atomic_compare_exchange_weak(&shm->max_active, &m, cur)) {}
                    ipc_sleep_ms(5);
                    atomic_fetch_sub(&shm->active, 1);
                    atomic_fetch_add(&shm->completed, 1);
                    ipc_sem_post(cs);
                }
                ipc_sem_close(cs);
                ipc_shm_close(&shm_obj);
                _exit(0);
            }
        }
        for (int p = 0; p < PROCS; p++) waitpid(pids[p], NULL, 0);
        int max_a = atomic_load(&shm->max_active);
        int comp = atomic_load(&shm->completed);
        ipc_sem_destroy(s);
        ipc_shm_destroy(&shm_obj);

        TEST_ASSERT(comp == PROCS * 4, "all ops completed");
        TEST_ASSERT(max_a <= K && max_a >= 2, "peak concurrency bounded by K");
    }
    return 0;
}

/* Test 4: High-Contention Stress Test on Custom Futex (400,000 ops) */
static int test_custom_futex_stress(void) {
    typedef struct {
        futex_sem_t sem;
        volatile long counter;
        atomic_int ready;
        atomic_int go;
    } fstress_t;

    const int PROCS = 8;
    const long ITERS = 50000;
    char shm_n[64];
    snprintf(shm_n, sizeof(shm_n), "t_fstress_%d", (int)getpid());

    ipc_shm_t shm_obj;
    TEST_ASSERT(ipc_shm_create(&shm_obj, shm_n, sizeof(fstress_t)) == 0, "create shm");
    fstress_t *shm = (fstress_t *)shm_obj.addr;
    TEST_ASSERT(futex_sem_init(&shm->sem, 1) == 0, "init futex_sem");

    pid_t pids[8];
    for (int p = 0; p < PROCS; p++) {
        pids[p] = fork();
        if (pids[p] == 0) {
            atomic_fetch_add(&shm->ready, 1);
            while (atomic_load_explicit(&shm->go, memory_order_acquire) == 0) {}
            for (long i = 0; i < ITERS; i++) {
                while (futex_sem_wait(&shm->sem) == -1 && errno == EINTR) {}
                shm->counter++;
                futex_sem_post(&shm->sem);
            }
            ipc_shm_close(&shm_obj);
            _exit(0);
        }
    }
    while (atomic_load(&shm->ready) < PROCS) ipc_sleep_us(200);
    atomic_store_explicit(&shm->go, 1, memory_order_release);
    for (int p = 0; p < PROCS; p++) waitpid(pids[p], NULL, 0);

    long actual = shm->counter;
    futex_sem_stats_t st;
    futex_sem_get_stats(&shm->sem, &st);
    ipc_shm_destroy(&shm_obj);

    TEST_ASSERT(actual == (long)PROCS * ITERS, "exact 400,000 updates");
    TEST_ASSERT(st.current_value == 1 && st.current_waiters == 0, "clean final state");
    TEST_ASSERT(st.fast_acquires + st.spin_acquires + st.slow_acquires == (uint64_t)PROCS * (uint64_t)ITERS,
                "fast + spin + slow stats match");
    return 0;
}

/* Test 5: System V Atomic Multi-Semaphore Batch */
static int test_sysv_atomic_batch(void) {
    unsigned short init_vals[2] = { 1, 0 };
    sysv_sem_t s;
    TEST_ASSERT(sysv_sem_create_private(&s, 2, init_vals, 0) == 0, "create set");

    struct sembuf ops[2] = {
        { .sem_num = 0, .sem_op = -1, .sem_flg = IPC_NOWAIT },
        { .sem_num = 1, .sem_op = -1, .sem_flg = IPC_NOWAIT }
    };
    errno = 0;
    TEST_ASSERT(sysv_sem_op_batch(s.semid, ops, 2) == -1 && errno == EAGAIN, "fails atomically");
    TEST_ASSERT(sysv_sem_getval(s.semid, 0) == 1, "sem0 unchanged");
    TEST_ASSERT(sysv_sem_post(s.semid, 1, false) == 0, "post sem1");
    TEST_ASSERT(sysv_sem_op_batch(s.semid, ops, 2) == 0, "acquires both atomically");
    TEST_ASSERT(sysv_sem_getval(s.semid, 0) == 0 && sysv_sem_getval(s.semid, 1) == 0, "both == 0");
    sysv_sem_destroy(&s);
    return 0;
}

/* Test 6: System V Wait-For-Zero Barrier */
static int test_sysv_wait_zero(void) {
    sysv_sem_t s;
    TEST_ASSERT(sysv_sem_create_private(&s, 1, NULL, 3) == 0, "create sem=3");
    for (int i = 0; i < 3; i++) {
        if (fork() == 0) {
            ipc_sleep_ms((uint64_t)(20 * (i + 1)));
            sysv_sem_wait(s.semid, 0, false);
            _exit(0);
        }
    }
    int rc = sysv_sem_timedwait_zero_ms(s.semid, 0, 1500);
    for (int i = 0; i < 3; i++) wait(NULL);
    TEST_ASSERT(rc == 0 && sysv_sem_getval(s.semid, 0) == 0, "unblocked at zero");
    sysv_sem_destroy(&s);
    return 0;
}

/* Test 7: System V SEM_UNDO Auto-Recovery on SIGKILL */
static int test_sysv_sem_undo_sigkill(void) {
    sysv_sem_t s;
    TEST_ASSERT(sysv_sem_create_private(&s, 1, NULL, 1) == 0, "create sem=1");
    int pfd[2];
    TEST_ASSERT(pipe(pfd) == 0, "pipe");
    pid_t victim = fork();
    if (victim == 0) {
        close(pfd[0]);
        sysv_sem_wait(s.semid, 0, true);
        char c = '1';
        ssize_t u = write(pfd[1], &c, 1); (void)u;
        close(pfd[1]);
        for (;;) pause();
    }
    close(pfd[1]);
    char c = 0;
    ssize_t u = read(pfd[0], &c, 1); (void)u;
    close(pfd[0]);

    TEST_ASSERT(sysv_sem_getval(s.semid, 0) == 0, "locked by victim");
    kill(victim, SIGKILL);
    waitpid(victim, NULL, 0);
    TEST_ASSERT(sysv_sem_getval(s.semid, 0) == 1, "SEM_UNDO restored val=1");
    sysv_sem_destroy(&s);
    return 0;
}

/* Test 8: Reusable Two-Phase IPC Barrier (All 4 Backends x 6 Procs x 25 Phases) */
static int test_reusable_ipc_barrier(void) {
    typedef struct {
        atomic_int phase_seen[6];
        atomic_int skew_errors;
    } bar_check_t;

    const int PROCS = 6, PHASES = 25;
    for (int b = 0; b < IPC_BACKEND_COUNT; b++) {
        ipc_backend_t bk = (ipc_backend_t)b;
        char bname[64], sname[64];
        snprintf(bname, sizeof(bname), "t_bar_%d_%d", (int)getpid(), b);
        snprintf(sname, sizeof(sname), "t_bars_%d_%d", (int)getpid(), b);

        ipc_shm_t shm_obj;
        TEST_ASSERT(ipc_shm_create(&shm_obj, sname, sizeof(bar_check_t)) == 0, "create bar shm");
        bar_check_t *chk = (bar_check_t *)shm_obj.addr;

        ipc_barrier_t bar;
        TEST_ASSERT(ipc_barrier_create(&bar, bk, bname, PROCS) == 0, "create barrier");

        pid_t pids[6];
        for (int p = 0; p < PROCS; p++) {
            pids[p] = fork();
            if (pids[p] == 0) {
                ipc_barrier_t cbar;
                if (ipc_barrier_open(&cbar, bk, bname) != 0) _exit(2);
                for (int ph = 1; ph <= PHASES; ph++) {
                    atomic_store(&chk->phase_seen[p], ph);
                    ipc_barrier_wait(&cbar);
                    /* Every peer MUST have completed phase `ph` before anyone passes! */
                    for (int q = 0; q < PROCS; q++) {
                        if (atomic_load(&chk->phase_seen[q]) < ph) {
                            atomic_fetch_add(&chk->skew_errors, 1);
                        }
                    }
                    ipc_barrier_wait(&cbar);
                }
                ipc_barrier_close(&cbar);
                ipc_shm_close(&shm_obj);
                _exit(0);
            }
        }
        for (int p = 0; p < PROCS; p++) waitpid(pids[p], NULL, 0);

        uint64_t gen = ipc_barrier_generation(&bar);
        int skew = atomic_load(&chk->skew_errors);
        ipc_barrier_destroy(&bar);
        ipc_shm_destroy(&shm_obj);

        TEST_ASSERT(gen == (uint64_t)(PHASES * 2), "exact barrier generations");
        TEST_ASSERT(skew == 0, "zero phase skew errors");
    }
    return 0;
}

/* Test 9: Reusable Fair IPC RWLock Library Primitive */
static int test_reusable_ipc_rwlock(void) {
    typedef struct {
        uint64_t ver;
        uint64_t check;
        atomic_int active_r;
        atomic_int peak_r;
        atomic_int active_w;
        atomic_int violations;
    } rwt_t;

    char lname[64], sname[64];
    snprintf(lname, sizeof(lname), "t_rwl_%d", (int)getpid());
    snprintf(sname, sizeof(sname), "t_rwls_%d", (int)getpid());

    ipc_shm_t shm_obj;
    TEST_ASSERT(ipc_shm_create(&shm_obj, sname, sizeof(rwt_t)) == 0, "create rwl shm");
    rwt_t *st = (rwt_t *)shm_obj.addr;
    st->ver = 1; st->check = 101;

    ipc_rwlock_t rwl;
    TEST_ASSERT(ipc_rwlock_create(&rwl, IPC_BACKEND_CUSTOM_FUTEX, lname) == 0, "create rwlock");

    pid_t pids[6];
    for (int i = 0; i < 6; i++) {
        pids[i] = fork();
        if (pids[i] == 0) {
            ipc_rwlock_t crw;
            if (ipc_rwlock_open(&crw, IPC_BACKEND_CUSTOM_FUTEX, lname) != 0) _exit(2);
            if (i < 4) {
                for (int k = 0; k < 25; k++) {
                    ipc_rwlock_rdlock(&crw);
                    int r = atomic_fetch_add(&st->active_r, 1) + 1;
                    int m = atomic_load(&st->peak_r);
                    while (r > m && !atomic_compare_exchange_weak(&st->peak_r, &m, r)) {}
                    if (atomic_load(&st->active_w) > 0 || st->check != st->ver + 100) {
                        atomic_fetch_add(&st->violations, 1);
                    }
                    ipc_sleep_us(500);
                    atomic_fetch_sub(&st->active_r, 1);
                    ipc_rwlock_rdunlock(&crw);
                }
            } else {
                for (int k = 0; k < 15; k++) {
                    ipc_rwlock_wrlock(&crw);
                    int w = atomic_fetch_add(&st->active_w, 1) + 1;
                    if (w > 1 || atomic_load(&st->active_r) > 0) {
                        atomic_fetch_add(&st->violations, 1);
                    }
                    st->ver++;
                    ipc_sleep_us(400);
                    st->check = st->ver + 100;
                    atomic_fetch_sub(&st->active_w, 1);
                    ipc_rwlock_wrunlock(&crw);
                }
            }
            ipc_rwlock_close(&crw);
            ipc_shm_close(&shm_obj);
            _exit(0);
        }
    }
    for (int i = 0; i < 6; i++) waitpid(pids[i], NULL, 0);

    int viol = atomic_load(&st->violations);
    int peak = atomic_load(&st->peak_r);
    uint64_t final_ver = st->ver;
    ipc_rwlock_destroy(&rwl);
    ipc_shm_destroy(&shm_obj);

    TEST_ASSERT(viol == 0, "zero RW overlaps or torn reads");
    TEST_ASSERT(peak >= 2, "readers executed concurrently");
    TEST_ASSERT(final_ver == 31, "all 30 writes applied");
    return 0;
}

/* Test 10: Reusable IPC Bounded Ring-Buffer Channel */
static int test_reusable_ipc_ringbuf(void) {
    typedef struct { uint64_t id; uint64_t val; } pkt_t;

    char name[64];
    snprintf(name, sizeof(name), "t_rb_%d", (int)getpid());
    ipc_ringbuf_t rb;
    TEST_ASSERT(ipc_ringbuf_create(&rb, IPC_BACKEND_POSIX_NAMED, name, 4, sizeof(pkt_t)) == 0, "create ringbuf");

    /* Fill capacity=4 -> 5th try_push must return EAGAIN */
    for (uint64_t i = 1; i <= 4; i++) {
        pkt_t p = { i, i * 100 };
        TEST_ASSERT(ipc_ringbuf_try_push(&rb, &p) == 0, "try_push succeeds");
    }
    pkt_t extra = { 99, 99 };
    errno = 0;
    TEST_ASSERT(ipc_ringbuf_try_push(&rb, &extra) == -1 && errno == EAGAIN, "try_push full -> EAGAIN");

    /* Drain 4 and check FIFO order */
    for (uint64_t i = 1; i <= 4; i++) {
        pkt_t out = {0};
        TEST_ASSERT(ipc_ringbuf_try_pop(&rb, &out) == 0 && out.id == i && out.val == i * 100, "FIFO pop match");
    }
    errno = 0;
    TEST_ASSERT(ipc_ringbuf_timed_pop_ms(&rb, &extra, 40) == -1 && errno == ETIMEDOUT, "timed_pop empty -> ETIMEDOUT");

    /* Multi-process push/pop integrity (2P + 2C x 500 msgs = 1000) */
    pid_t pids[4];
    for (int p = 0; p < 2; p++) {
        pids[p] = fork();
        if (pids[p] == 0) {
            ipc_ringbuf_t crb;
            if (ipc_ringbuf_open(&crb, IPC_BACKEND_POSIX_NAMED, name) != 0) _exit(2);
            for (uint64_t k = 1; k <= 500; k++) {
                pkt_t m = { k + (uint64_t)p * 1000, k * 7 };
                ipc_ringbuf_push(&crb, &m);
            }
            ipc_ringbuf_close(&crb);
            _exit(0);
        }
    }
    for (int c = 0; c < 2; c++) {
        pids[2 + c] = fork();
        if (pids[2 + c] == 0) {
            ipc_ringbuf_t crb;
            if (ipc_ringbuf_open(&crb, IPC_BACKEND_POSIX_NAMED, name) != 0) _exit(2);
            for (int k = 0; k < 500; k++) {
                pkt_t m;
                if (ipc_ringbuf_pop(&crb, &m) != 0) _exit(3);
            }
            ipc_ringbuf_close(&crb);
            _exit(0);
        }
    }
    for (int i = 0; i < 4; i++) waitpid(pids[i], NULL, 0);

    ipc_ringbuf_stats_t st;
    TEST_ASSERT(ipc_ringbuf_stats(&rb, &st) == 0, "stats");
    ipc_ringbuf_destroy(&rb);
    TEST_ASSERT(st.count == 0 && st.total_pushed == 1004 && st.total_popped == 1004, "100% pushed/popped balance");
    return 0;
}

/* Test 11: Lock-Free IPC Event Tracer & Chrome/Perfetto JSON Export */
static int test_ipc_event_tracer(void) {
    char tname[64];
    snprintf(tname, sizeof(tname), "t_tr_%d", (int)getpid());
    ipc_trace_t tr;
    TEST_ASSERT(ipc_trace_create(&tr, tname, "Unit Test Trace") == 0, "create trace");

    pid_t p = fork();
    if (p == 0) {
        ipc_trace_t ctr;
        if (ipc_trace_open(&ctr, tname) != 0) _exit(2);
        for (int i = 0; i < 20; i++) {
            ipc_trace_record(&ctr, TRACE_WAIT_ENTER, 1, "Child", "mtx", 0);
            ipc_trace_record(&ctr, TRACE_WAIT_ACQUIRED, 1, "Child", "mtx", 1);
        }
        ipc_trace_close(&ctr);
        _exit(0);
    }
    for (int i = 0; i < 20; i++) {
        ipc_trace_record(&tr, TRACE_CS_ENTER, 0, "Parent", "mtx", 0);
        ipc_trace_record(&tr, TRACE_CS_EXIT, 0, "Parent", "mtx", 1);
    }
    waitpid(p, NULL, 0);

    const char *out_path = "/tmp/ltht_test_trace.json";
    TEST_ASSERT(ipc_trace_export_chrome_json(&tr, out_path) == 0, "export chrome json");
    char web_buf[8192];
    TEST_ASSERT(ipc_trace_format_web_json(&tr, web_buf, sizeof(web_buf), 50) > 50, "format web json");
    TEST_ASSERT(strstr(web_buf, "\"total\":80") != NULL, "recorded all 80 cross-process events");

    unlink(out_path);
    ipc_trace_destroy(&tr);
    return 0;
}

/* Test 12: Sleeping Barber End-to-End */
static int test_demo_barber_e2e(void) {
    TEST_ASSERT(system("./bin/demo_barber --chairs 3 --customers 12 --backend futex --speed fast --plain >/dev/null") == 0,
                "demo_barber futex PASS");
    TEST_ASSERT(system("./bin/demo_barber --chairs 2 --customers 10 --backend sysv --speed fast --plain >/dev/null") == 0,
                "demo_barber sysv PASS");
    return 0;
}

/* Test 13: Self-Healing IPC Job Cluster (sem_jobd + sem_jobctl + SIGKILL recovery!) */
static int test_job_cluster_self_healing(void) {
    char cname[48];
    snprintf(cname, sizeof(cname), "tclu%d", (int)getpid() % 10000);

    pid_t dpid = fork();
    TEST_ASSERT(dpid >= 0, "fork sem_jobd");
    if (dpid == 0) {
        execl("./bin/sem_jobd", "sem_jobd", "--name", cname,
              "--workers", "3", "--queue", "16", "--backend", "futex",
              "--quiet", "--trace-out", "", (char *)NULL);
        _exit(127);
    }

    ipc_sleep_ms(180);

    char cmd[256];
    snprintf(cmd, sizeof(cmd), "./bin/sem_jobctl burst --name %s --count 6 --type hash >/dev/null", cname);
    TEST_ASSERT(system(cmd) == 0, "submit burst of 6 jobs");

    snprintf(cmd, sizeof(cmd), "./bin/sem_jobctl submit --name %s --type crash >/dev/null", cname);
    TEST_ASSERT(system(cmd) == 0, "submit crash-test job (triggers SIGKILL + SEM_UNDO)");

    /* Wait up to 3 seconds for all 7 jobs (including recovered retry!) to complete */
    char shm_n[96];
    snprintf(shm_n, sizeof(shm_n), "jobc_shm_%s", cname);
    ipc_shm_t shm_obj;
    TEST_ASSERT(ipc_shm_open(&shm_obj, shm_n, sizeof(job_cluster_shm_t)) == 0, "open cluster shm");
    job_cluster_shm_t *shm = (job_cluster_shm_t *)shm_obj.addr;

    for (int i = 0; i < 60; i++) {
        if (atomic_load(&shm->total_completed) >= 7 &&
            atomic_load(&shm->total_worker_respawns) >= 1) {
            break;
        }
        ipc_sleep_ms(50);
    }

    uint64_t comp = atomic_load(&shm->total_completed);
    uint64_t crashes = atomic_load(&shm->total_worker_crashes);
    uint64_t respawns = atomic_load(&shm->total_worker_respawns);
    uint64_t recovered = atomic_load(&shm->total_recovered_jobs);
    ipc_shm_close(&shm_obj);

    snprintf(cmd, sizeof(cmd), "./bin/sem_jobctl shutdown --name %s >/dev/null", cname);
    int u = system(cmd); (void)u;
    waitpid(dpid, NULL, 0);

    TEST_ASSERT(comp == 7, "all 7 jobs (6 burst + 1 recovered crash job) completed");
    TEST_ASSERT(crashes >= 1 && respawns >= 1 && recovered >= 1,
                "SEM_UNDO + supervisor detected crash, recovered job, and respawned worker");
    return 0;
}

/* Test 14: Pure-C HTTP Web Server (sem_webd) Live Endpoints */
static int http_get_check(int port, const char *path, const char *expect_substr) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    char req[256];
    snprintf(req, sizeof(req), "GET %s HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n", path);
    ssize_t u = send(fd, req, strlen(req), 0); (void)u;

    char resp[8192];
    size_t total = 0;
    ssize_t n;
    while (total + 1 < sizeof(resp) && (n = recv(fd, resp + total, sizeof(resp) - 1 - total, 0)) > 0) {
        total += (size_t)n;
    }
    resp[total] = '\0';
    close(fd);

    if (strstr(resp, "200 OK") == NULL) return -1;
    if (expect_substr && strstr(resp, expect_substr) == NULL) return -1;
    return 0;
}

static int test_web_server_api(void) {
    const int PORT = 18089;
    pid_t wpid = fork();
    TEST_ASSERT(wpid >= 0, "fork sem_webd");
    if (wpid == 0) {
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) { dup2(devnull, STDOUT_FILENO); dup2(devnull, STDERR_FILENO); close(devnull); }
        execl("./bin/sem_webd", "sem_webd", "--port", "18089", (char *)NULL);
        _exit(127);
    }

    int ok_root = -1, ok_logo = -1, ok_insp = -1, ok_cl = -1, ok_b = -1;
    for (int i = 0; i < 20; i++) {
        ipc_sleep_ms(40);
        if (http_get_check(PORT, "/", "Semaphores in IPC") == 0) {
            ok_root = 0;
            break;
        }
    }
    if (ok_root == 0) {
        ok_logo = http_get_check(PORT, "/logo.svg", "<svg");
        ok_insp = http_get_check(PORT, "/api/inspect", "\"sysv_limits\"");
        ok_cl   = http_get_check(PORT, "/api/cluster", "\"running\"");
        ok_b    = http_get_check(PORT, "/api/benchmarks", "\"summary\"");
    }

    kill(wpid, SIGTERM);
    waitpid(wpid, NULL, 0);

    TEST_ASSERT(ok_root == 0, "GET / returns 200 HTML dashboard");
    TEST_ASSERT(ok_logo == 0, "GET /logo.svg returns minimalist SVG logo");
    TEST_ASSERT(ok_insp == 0, "GET /api/inspect returns live kernel JSON");
    TEST_ASSERT(ok_cl == 0,   "GET /api/cluster returns cluster JSON");
    TEST_ASSERT(ok_b == 0,    "GET /api/benchmarks returns benchmark JSON");
    return 0;
}

/* Test 15: End-to-End Verification of All Demo Binaries */
static int test_demos_end_to_end(void) {
    TEST_ASSERT(system("./bin/demo_race --procs 4 --iters 4000 >/dev/null") == 0, "demo_race");
    TEST_ASSERT(system("./bin/demo_prodcons --producers 2 --consumers 2 --items 12 --backend sysv --speed fast --plain >/dev/null") == 0, "prodcons sysv");
    TEST_ASSERT(system("./bin/demo_prodcons --producers 2 --consumers 2 --items 12 --backend posix-named --speed fast --plain >/dev/null") == 0, "prodcons posix-named");
    TEST_ASSERT(system("./bin/demo_prodcons --producers 2 --consumers 2 --items 12 --backend posix-unnamed --speed fast --plain >/dev/null") == 0, "prodcons posix-unnamed");
    TEST_ASSERT(system("./bin/demo_prodcons --producers 2 --consumers 2 --items 12 --backend futex --speed fast --plain >/dev/null") == 0, "prodcons futex");
    TEST_ASSERT(system("./bin/demo_rw --readers 4 --writers 2 --ops 6 --mode fair --backend futex --speed fast --plain >/dev/null") == 0, "rw fair");
    TEST_ASSERT(system("./bin/demo_rw --readers 4 --writers 2 --ops 6 --mode reader-pref --backend sysv --speed fast --plain >/dev/null") == 0, "rw reader-pref");
    TEST_ASSERT(system("./bin/demo_sysv_atomic --mode all --meals 3 --speed fast --plain >/dev/null") == 0, "sysv_atomic");
    TEST_ASSERT(system("./bin/demo_crash_undo --fast >/dev/null") == 0, "crash_undo");
    TEST_ASSERT(system("./bin/demo_bench --fast >/dev/null") == 0, "bench fast");
    return 0;
}

/* Test 16: Zero Leaked IPC Objects (/dev/shm + SysV Kernel SEM_INFO) */
static int test_zero_ipc_leaks(void) {
    DIR *d = opendir("/dev/shm");
    TEST_ASSERT(d != NULL, "open /dev/shm");
    int shm_leaks = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "ltht_", 5) == 0 || strncmp(de->d_name, "sem.ltht_", 9) == 0) {
            fprintf(stderr, "    LEAKED /dev/shm/%s\n", de->d_name);
            shm_leaks++;
        }
    }
    closedir(d);

    struct seminfo info;
    union sysv_semun arg;
    arg.__buf = &info;
    int maxid = semctl(0, 0, SEM_INFO, arg);
    int my_sysv = 0;
    uid_t my_uid = getuid();
    if (maxid >= 0) {
        for (int id = 0; id <= maxid; id++) {
            struct semid_ds ds;
            arg.buf = &ds;
            int semid = semctl(id, 0, SEM_STAT, arg);
            if (semid >= 0 && ds.sem_perm.uid == my_uid) {
                fprintf(stderr, "    LEAKED SysV semid=%d\n", semid);
                my_sysv++;
            }
        }
    }
    TEST_ASSERT(shm_leaks == 0, "zero leaked /dev/shm ltht_* objects");
    TEST_ASSERT(my_sysv == 0, "zero leaked user-owned System V semaphore arrays");
    return 0;
}

/* Test 17: Custom Futex Batch Wakeup (futex_sem_post_n) */
static int test_futex_post_n_batch_wakeup(void) {
    typedef struct {
        futex_sem_t sem;
        atomic_int woken;
    } batch_shm_t;

    char shm_n[64];
    snprintf(shm_n, sizeof(shm_n), "t_fbatch_%d", (int)getpid());
    ipc_shm_t shm_obj;
    TEST_ASSERT(ipc_shm_create(&shm_obj, shm_n, sizeof(batch_shm_t)) == 0, "create shm");
    batch_shm_t *shm = (batch_shm_t *)shm_obj.addr;
    TEST_ASSERT(futex_sem_init(&shm->sem, 0) == 0, "init 0");

    pid_t pids[4];
    for (int i = 0; i < 4; i++) {
        pids[i] = fork();
        if (pids[i] == 0) {
            if (futex_sem_timedwait_ms(&shm->sem, 1500) == 0) {
                atomic_fetch_add(&shm->woken, 1);
            }
            ipc_shm_close(&shm_obj);
            _exit(0);
        }
    }
    /* Wait until all 4 are parked in kernel FUTEX_WAIT */
    for (int i = 0; i < 40 && futex_sem_getwaiters(&shm->sem) < 4; i++) ipc_sleep_ms(10);
    TEST_ASSERT(futex_sem_getwaiters(&shm->sem) == 4, "all 4 processes sleeping in kernel");

    /* Wake ALL 4 in ONE futex_sem_post_n(4) call! */
    TEST_ASSERT(futex_sem_post_n(&shm->sem, 4) == 0, "batch post_n(4)");
    for (int i = 0; i < 4; i++) waitpid(pids[i], NULL, 0);

    int woken = atomic_load(&shm->woken);
    futex_sem_stats_t st;
    futex_sem_get_stats(&shm->sem, &st);
    ipc_shm_destroy(&shm_obj);

    TEST_ASSERT(woken == 4 && st.wakeups == 1 && st.current_waiters == 0,
                "all 4 woken in exactly 1 FUTEX_WAKE syscall");
    return 0;
}

/* Test 18: TLPI Ch 47.7 Safe Race-Free SysV Open-or-Create (sem_otime != 0) */
static int test_tlpi_sysv_safe_init(void) {
    typedef struct {
        atomic_int ready;
        atomic_int go;
        atomic_int creators;
        atomic_int ok_reads;
    } tlpi_shm_t;

    char kname[64], sname[64];
    snprintf(kname, sizeof(kname), "t_tlpi_%d", (int)getpid());
    snprintf(sname, sizeof(sname), "t_tlpis_%d", (int)getpid());
    ipc_remove_ftok_file(kname);

    ipc_shm_t shm_obj;
    TEST_ASSERT(ipc_shm_create(&shm_obj, sname, sizeof(tlpi_shm_t)) == 0, "create shm");
    tlpi_shm_t *st = (tlpi_shm_t *)shm_obj.addr;

    pid_t pids[6];
    for (int i = 0; i < 6; i++) {
        pids[i] = fork();
        if (pids[i] == 0) {
            atomic_fetch_add(&st->ready, 1);
            while (atomic_load_explicit(&st->go, memory_order_acquire) == 0) {}
            sysv_sem_t s;
            bool created = false;
            if (sysv_sem_open_or_create_safe(&s, kname, 7, 2000, &created) == 0) {
                if (created) atomic_fetch_add(&st->creators, 1);
                if (sysv_sem_getval(s.semid, 0) == 7) atomic_fetch_add(&st->ok_reads, 1);
            }
            ipc_shm_close(&shm_obj);
            _exit(0);
        }
    }
    while (atomic_load(&st->ready) < 6) ipc_sleep_us(200);
    atomic_store_explicit(&st->go, 1, memory_order_release);
    for (int i = 0; i < 6; i++) waitpid(pids[i], NULL, 0);

    int creators = atomic_load(&st->creators);
    int ok_reads = atomic_load(&st->ok_reads);
    sysv_sem_t clean;
    if (sysv_sem_open(&clean, kname, 2) == 0) sysv_sem_destroy(&clean);
    ipc_shm_destroy(&shm_obj);

    TEST_ASSERT(creators == 1 && ok_reads == 6, "exactly 1 creator & all 6 saw init_val=7");
    return 0;
}

/* Test 19: Multi-Process Wait-For-Graph Deadlock Detector (Demo 9 E2E) */
static int test_wfg_deadlock_detector(void) {
    TEST_ASSERT(system("./bin/demo_deadlock_detect --backend futex >/dev/null") == 0,
                "demo_deadlock_detect futex PASS");
    TEST_ASSERT(system("./bin/demo_deadlock_detect --backend sysv >/dev/null") == 0,
                "demo_deadlock_detect sysv PASS");
    return 0;
}

/* Test 20: Real-World Production Pitfalls (TLPI + PostgreSQL False Sharing + EINTR) */
static int test_production_pitfalls(void) {
    TEST_ASSERT(system("./bin/demo_pitfalls --fast >/dev/null") == 0,
                "demo_pitfalls PASS");
    return 0;
}

int main(void) {
    tui_frame_t f;
    tui_frame_init(&f, 4096);
    tui_append_banner(&f, "SEMAPHORES IN IPC v3.0 — 20-TEST VERIFICATION & STRESS SUITE",
                      "4 Backends, 4 Primitives, WFG Deadlock Detector, Pitfalls, Cluster, Web & Leaks", 90);
    tui_frame_flush(&f, false);
    tui_frame_free(&f);

    printf("\n");
    run_test("01. Basic wait/post/trywait/getvalue (All 4 Backends)", test_basic_ops_all_backends);
    run_test("02. Timed wait ETIMEDOUT & cross-process wakeup (All 4 Backends)", test_timedwait_and_wakeup_all_backends);
    run_test("03. Counting semaphore concurrency bound K=3 (All 4 Backends)", test_counting_sem_bound);
    run_test("04. Custom Futex 8-proc x 50k stress test (400,000 ops)", test_custom_futex_stress);
    run_test("05. System V atomic multi-semaphore batch (All-or-Nothing)", test_sysv_atomic_batch);
    run_test("06. System V Wait-For-Zero (sem_op == 0) barrier", test_sysv_wait_zero);
    run_test("07. System V SEM_UNDO auto-recovery on SIGKILL (-9)", test_sysv_sem_undo_sigkill);
    run_test("08. Reusable Two-Phase IPC Barrier (All 4 Backends x 6P x 25)", test_reusable_ipc_barrier);
    run_test("09. Reusable Fair IPC RWLock (Concurrency + 0 Torn Reads)", test_reusable_ipc_rwlock);
    run_test("10. Reusable IPC RingBuffer (EAGAIN/ETIMEDOUT + 1000-msg IPC)", test_reusable_ipc_ringbuf);
    run_test("11. Lock-Free IPC Event Tracer & Chrome/Perfetto JSON Export", test_ipc_event_tracer);
    run_test("12. Demo 8: Sleeping Barber Multi-Process End-to-End", test_demo_barber_e2e);
    run_test("13. Flagship App: sem_jobd + sem_jobctl SIGKILL Self-Healing", test_job_cluster_self_healing);
    run_test("14. Pure-C Web Server (sem_webd) Live HTTP/JSON API Endpoints", test_web_server_api);
    run_test("15. End-to-End Verification of All Classic & Benchmark Demos", test_demos_end_to_end);
    run_test("16. Custom Futex Batch Wakeup (futex_sem_post_n -> 1 syscall)", test_futex_post_n_batch_wakeup);
    run_test("17. TLPI Ch 47.7 Safe SysV Init Handshake (sem_otime != 0)", test_tlpi_sysv_safe_init);
    run_test("18. Demo 9: Wait-For-Graph IPC Deadlock Detector & Recovery", test_wfg_deadlock_detector);
    run_test("19. Demo 10: TLPI & PostgreSQL Pitfalls (False Sharing + EINTR)", test_production_pitfalls);
    run_test("20. Zero Leaked IPC Objects (/dev/shm + Kernel SysV SEM_INFO)", test_zero_ipc_leaks);

    printf("\n" ANSI_BOLD "Test Summary: " ANSI_RESET);
    if (g_failed == 0) {
        printf(ANSI_BGREEN "%d / %d PASSED (100%%)\n\n" ANSI_RESET, g_passed, g_passed + g_failed);
        return 0;
    }
    printf(ANSI_BRED "%d PASSED, %d FAILED\n\n" ANSI_RESET, g_passed, g_failed);
    return 1;
}
