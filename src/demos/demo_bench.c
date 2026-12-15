/*
 * Demo 7: 3-Backend IPC Semaphore Benchmark (System V vs. POSIX Named vs. POSIX Unnamed)
 *
 * Measures all 3 standard IPC semaphore implementations using CLOCK_MONOTONIC
 * and getrusage(RUSAGE_SELF):
 *   A. Uncontended Fast-Path   (ns/op, M ops/s, User vs. Kernel CPU ms)
 *   B. Cross-Process Ping-Pong (us/RT wakeup latency, voluntary context switches)
 *   C. Contended Multi-Proc    (2, 4, 8, 12 concurrent processes -> scaling CSV)
 *   D. 2P/2C SHM Ring Buffer   (K msg/s bounded queue throughput)
 */

#include "common.h"
#include "ipc_sem.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#define NUM_SCALE_POINTS 4
static const int SCALE_PROCS[NUM_SCALE_POINTS] = { 2, 4, 8, 12 };

#define RB_CAP 32

typedef struct {
    ipc_backend_t backend;
    double        uncontended_ns_per_op;
    double        uncontended_mops;
    double        user_ms;
    double        sys_ms;
    double        pingpong_us_per_rt;
    long          pingpong_vcsw;
    double        contended_kops; /* 4 processes */
    double        contended_ms;
    double        scale_kops[NUM_SCALE_POINTS];
    double        ringbuf_kmsg;
} bench_row_t;

typedef struct {
    atomic_int    ready;
    atomic_int    go;
    volatile long counter;
} cont_shm_t;

typedef struct {
    int      head;
    int      tail;
    uint64_t buf[RB_CAP];
} ring_shm_t;

static double tv_to_ms(struct timeval tv) {
    return (double)tv.tv_sec * 1000.0 + (double)tv.tv_usec / 1000.0;
}

static double bench_uncontended(ipc_backend_t backend, long ops,
                                double *out_user_ms, double *out_sys_ms) {
    char name[64];
    snprintf(name, sizeof(name), "bench_u_%d_%d", (int)getpid(), (int)backend);
    ipc_sem_t *sem = ipc_sem_create(backend, name, 1);
    if (!sem) return -1.0;

    for (int i = 0; i < 1000; i++) {
        ipc_sem_wait(sem);
        ipc_sem_post(sem);
    }

    struct rusage ru0, ru1;
    getrusage(RUSAGE_SELF, &ru0);
    uint64_t t0 = ipc_now_ns();
    for (long i = 0; i < ops; i++) {
        ipc_sem_wait(sem);
        ipc_sem_post(sem);
    }
    uint64_t t1 = ipc_now_ns();
    getrusage(RUSAGE_SELF, &ru1);

    *out_user_ms = tv_to_ms(ru1.ru_utime) - tv_to_ms(ru0.ru_utime);
    *out_sys_ms  = tv_to_ms(ru1.ru_stime) - tv_to_ms(ru0.ru_stime);

    ipc_sem_destroy(sem);
    return (double)(t1 - t0) / (double)ops;
}

static double bench_pingpong(ipc_backend_t backend, long round_trips, long *out_vcsw) {
    char name_a[64], name_b[64];
    snprintf(name_a, sizeof(name_a), "bench_ppa_%d_%d", (int)getpid(), (int)backend);
    snprintf(name_b, sizeof(name_b), "bench_ppb_%d_%d", (int)getpid(), (int)backend);

    ipc_sem_t *sem_a = ipc_sem_create(backend, name_a, 0);
    ipc_sem_t *sem_b = ipc_sem_create(backend, name_b, 0);
    if (!sem_a || !sem_b) {
        ipc_sem_destroy(sem_a);
        ipc_sem_destroy(sem_b);
        return -1.0;
    }

    pid_t pid = fork();
    if (pid < 0) {
        perror("fork pingpong");
        ipc_sem_destroy(sem_a);
        ipc_sem_destroy(sem_b);
        return -1.0;
    }
    if (pid == 0) {
        ipc_sem_t *ca = ipc_sem_open_existing(backend, name_a);
        ipc_sem_t *cb = ipc_sem_open_existing(backend, name_b);
        if (!ca || !cb) _exit(2);
        for (long i = 0; i < round_trips; i++) {
            while (ipc_sem_wait(ca) == -1 && errno == EINTR) {}
            ipc_sem_post(cb);
        }
        ipc_sem_close(ca);
        ipc_sem_close(cb);
        _exit(0);
    }

    struct rusage ru0, ru1;
    getrusage(RUSAGE_SELF, &ru0);
    uint64_t t0 = ipc_now_ns();
    for (long i = 0; i < round_trips; i++) {
        ipc_sem_post(sem_a);
        while (ipc_sem_wait(sem_b) == -1 && errno == EINTR) {}
    }
    uint64_t t1 = ipc_now_ns();
    getrusage(RUSAGE_SELF, &ru1);

    *out_vcsw = ru1.ru_nvcsw - ru0.ru_nvcsw;

    waitpid(pid, NULL, 0);
    ipc_sem_destroy(sem_a);
    ipc_sem_destroy(sem_b);
    return (double)(t1 - t0) / (double)round_trips / 1000.0;
}

static int bench_contended(ipc_backend_t backend, int nprocs, long iters_per_proc,
                           double *out_kops, double *out_ms) {
    char shm_n[64], sem_n[64];
    snprintf(shm_n, sizeof(shm_n), "bench_cshm_%d_%d_%d", (int)getpid(), (int)backend, nprocs);
    snprintf(sem_n, sizeof(sem_n), "bench_csem_%d_%d_%d", (int)getpid(), (int)backend, nprocs);

    ipc_shm_t shm_obj;
    if (ipc_shm_create(&shm_obj, shm_n, sizeof(cont_shm_t)) != 0) return -1;
    cont_shm_t *shm = (cont_shm_t *)shm_obj.addr;
    atomic_init(&shm->ready, 0);
    atomic_init(&shm->go, 0);
    shm->counter = 0;

    ipc_sem_t *sem = ipc_sem_create(backend, sem_n, 1);
    if (!sem) {
        ipc_shm_destroy(&shm_obj);
        return -1;
    }

    pid_t pids[16] = {0};
    int spawned = 0;
    for (int p = 0; p < nprocs; p++) {
        pid_t pid = fork();
        if (pid < 0) {
            perror("fork contended");
            break;
        }
        if (pid == 0) {
            ipc_sem_t *csem = ipc_sem_open_existing(backend, sem_n);
            if (!csem) _exit(2);
            atomic_fetch_add(&shm->ready, 1);
            while (atomic_load(&shm->go) == 0) {}

            for (long i = 0; i < iters_per_proc; i++) {
                while (ipc_sem_wait(csem) == -1 && errno == EINTR) {}
                shm->counter++;
                ipc_sem_post(csem);
            }
            ipc_sem_close(csem);
            ipc_shm_close(&shm_obj);
            _exit(0);
        }
        pids[spawned++] = pid;
    }

    if (spawned < nprocs) {
        atomic_store(&shm->go, 1);
        for (int p = 0; p < spawned; p++) waitpid(pids[p], NULL, 0);
        ipc_sem_destroy(sem);
        ipc_shm_destroy(&shm_obj);
        return -1;
    }

    while (atomic_load(&shm->ready) < spawned) ipc_sleep_us(200);
    uint64_t t0 = ipc_now_ns();
    atomic_store(&shm->go, 1);

    for (int p = 0; p < spawned; p++) {
        waitpid(pids[p], NULL, 0);
    }
    uint64_t t1 = ipc_now_ns();

    long expected = (long)nprocs * iters_per_proc;
    bool exact = (shm->counter == expected);
    double elapsed_s = (double)(t1 - t0) / 1e9;
    *out_ms   = elapsed_s * 1000.0;
    *out_kops = ((double)expected / elapsed_s) / 1000.0;

    ipc_sem_destroy(sem);
    ipc_shm_destroy(&shm_obj);
    return exact ? 0 : -1;
}

static double bench_ringbuf(ipc_backend_t backend, long msgs_per_prod) {
    pid_t me = getpid();
    char n_shm[64], n_e[64], n_f[64], n_m[64];
    snprintf(n_shm, sizeof(n_shm), "bench_rbshm_%d_%d", (int)me, (int)backend);
    snprintf(n_e,   sizeof(n_e),   "bench_rbe_%d_%d",   (int)me, (int)backend);
    snprintf(n_f,   sizeof(n_f),   "bench_rbf_%d_%d",   (int)me, (int)backend);
    snprintf(n_m,   sizeof(n_m),   "bench_rbm_%d_%d",   (int)me, (int)backend);

    ipc_shm_t shm_obj;
    if (ipc_shm_create(&shm_obj, n_shm, sizeof(ring_shm_t)) != 0) return -1.0;
    ring_shm_t *rb = (ring_shm_t *)shm_obj.addr;

    ipc_sem_t *se = ipc_sem_create(backend, n_e, RB_CAP);
    ipc_sem_t *sf = ipc_sem_create(backend, n_f, 0);
    ipc_sem_t *sm = ipc_sem_create(backend, n_m, 1);
    if (!se || !sf || !sm) {
        ipc_sem_destroy(se);
        ipc_sem_destroy(sf);
        ipc_sem_destroy(sm);
        ipc_shm_destroy(&shm_obj);
        return -1.0;
    }

    uint64_t t0 = ipc_now_ns();
    pid_t pids[4] = {0};
    for (int p = 0; p < 2; p++) {
        pids[p] = fork();
        if (pids[p] < 0) {
            perror("fork rb producer");
        } else if (pids[p] == 0) {
            ipc_sem_t *ce = ipc_sem_open_existing(backend, n_e);
            ipc_sem_t *cf = ipc_sem_open_existing(backend, n_f);
            ipc_sem_t *cm = ipc_sem_open_existing(backend, n_m);
            if (!ce || !cf || !cm) _exit(2);
            for (long i = 0; i < msgs_per_prod; i++) {
                while (ipc_sem_wait(ce) == -1 && errno == EINTR) {}
                while (ipc_sem_wait(cm) == -1 && errno == EINTR) {}
                rb->buf[rb->tail] = (uint64_t)(i + 1);
                rb->tail = (rb->tail + 1) % RB_CAP;
                ipc_sem_post(cm);
                ipc_sem_post(cf);
            }
            ipc_sem_close(ce); ipc_sem_close(cf); ipc_sem_close(cm);
            ipc_shm_close(&shm_obj);
            _exit(0);
        }
    }
    for (int c = 0; c < 2; c++) {
        pids[2 + c] = fork();
        if (pids[2 + c] < 0) {
            perror("fork rb consumer");
        } else if (pids[2 + c] == 0) {
            ipc_sem_t *ce = ipc_sem_open_existing(backend, n_e);
            ipc_sem_t *cf = ipc_sem_open_existing(backend, n_f);
            ipc_sem_t *cm = ipc_sem_open_existing(backend, n_m);
            if (!ce || !cf || !cm) _exit(2);
            volatile uint64_t sink = 0;
            for (long i = 0; i < msgs_per_prod; i++) {
                while (ipc_sem_wait(cf) == -1 && errno == EINTR) {}
                while (ipc_sem_wait(cm) == -1 && errno == EINTR) {}
                sink += rb->buf[rb->head];
                rb->head = (rb->head + 1) % RB_CAP;
                ipc_sem_post(cm);
                ipc_sem_post(ce);
            }
            (void)sink;
            ipc_sem_close(ce); ipc_sem_close(cf); ipc_sem_close(cm);
            ipc_shm_close(&shm_obj);
            _exit(0);
        }
    }
    for (int i = 0; i < 4; i++) {
        if (pids[i] > 0) waitpid(pids[i], NULL, 0);
    }
    uint64_t t1 = ipc_now_ns();

    ipc_sem_destroy(se);
    ipc_sem_destroy(sf);
    ipc_sem_destroy(sm);
    ipc_shm_destroy(&shm_obj);

    double elapsed_s = (double)(t1 - t0) / 1e9;
    return ((double)(2 * msgs_per_prod) / elapsed_s) / 1000.0;
}

int main(int argc, char **argv) {
    long uncontended_ops = 100000;
    long pingpong_rts    = 5000;
    long scale_iters     = 8000;
    long ringbuf_msgs    = 5000;
    const char *csv_path         = NULL;
    const char *scaling_csv_path = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--fast") == 0) {
            uncontended_ops = 30000;
            pingpong_rts    = 2500;
            scale_iters     = 4000;
            ringbuf_msgs    = 3000;
        } else if (strcmp(argv[i], "--csv") == 0 && i + 1 < argc) {
            csv_path = argv[++i];
        } else if (strcmp(argv[i], "--scaling-csv") == 0 && i + 1 < argc) {
            scaling_csv_path = argv[++i];
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: %s [--fast] [--csv results.csv] [--scaling-csv scaling.csv]\n", argv[0]);
            return 0;
        }
    }

    printf("=====================================================================================\n");
    printf(" DEMO 7: 3-BACKEND IPC SEMAPHORE BENCHMARK (%s)\n", IPC_OS_NAME);
    printf(" Uncont(%ld) | PingPong(%ld) | Scale(2,4,8,12 procs) | RingBuf(2P/2C %ld msgs)\n",
           uncontended_ops, pingpong_rts, 2 * ringbuf_msgs);
    printf("=====================================================================================\n\n");

    bench_row_t rows[IPC_BACKEND_COUNT];
    for (int b = 0; b < IPC_BACKEND_COUNT; b++) {
        ipc_backend_t bk = (ipc_backend_t)b;
        printf(">>> Profiling [%d/%d] %s...\n", b + 1, IPC_BACKEND_COUNT, ipc_backend_name(bk));
        fflush(stdout);

        memset(&rows[b], 0, sizeof(rows[b]));
        rows[b].backend = bk;
        rows[b].uncontended_ns_per_op = bench_uncontended(bk, uncontended_ops,
                                                          &rows[b].user_ms, &rows[b].sys_ms);
        rows[b].uncontended_mops = rows[b].uncontended_ns_per_op > 0.0
                                       ? (1000.0 / rows[b].uncontended_ns_per_op)
                                       : 0.0;
        rows[b].pingpong_us_per_rt = bench_pingpong(bk, pingpong_rts, &rows[b].pingpong_vcsw);

        for (int s = 0; s < NUM_SCALE_POINTS; s++) {
            double kops = 0.0, ms = 0.0;
            if (bench_contended(bk, SCALE_PROCS[s], scale_iters, &kops, &ms) != 0) {
                fprintf(stderr, "ERROR: Contended check failed (%s, %d procs)\n",
                        ipc_backend_short_name(bk), SCALE_PROCS[s]);
                return 1;
            }
            rows[b].scale_kops[s] = kops;
            if (SCALE_PROCS[s] == 4) {
                rows[b].contended_kops = kops;
                rows[b].contended_ms   = ms;
            }
        }
        rows[b].ringbuf_kmsg = bench_ringbuf(bk, ringbuf_msgs);
    }

    printf("\n%-15s | %8s | %8s | %11s | %11s | %11s | %11s\n",
           "Backend", "ns/op", "M ops/s", "User/Sys ms", "PingPong us", "4P-Cont K/s", "RingBuf K/s");
    printf("----------------+----------+----------+-------------+-------------+-------------+------------\n");
    for (int b = 0; b < IPC_BACKEND_COUNT; b++) {
        printf("%-15s | %8.1f | %8.2f | %4.1f / %-4.1f | %11.2f | %11.1f | %11.1f\n",
               ipc_backend_short_name(rows[b].backend),
               rows[b].uncontended_ns_per_op, rows[b].uncontended_mops,
               rows[b].user_ms, rows[b].sys_ms,
               rows[b].pingpong_us_per_rt,
               rows[b].contended_kops, rows[b].ringbuf_kmsg);
    }

    printf("\nMulti-Process Contention Scaling (K ops/sec):\n");
    printf("  %-15s | %10s | %10s | %10s | %10s\n", "Backend", "2 Procs", "4 Procs", "8 Procs", "12 Procs");
    printf("  ----------------+------------+------------+------------+------------\n");
    for (int b = 0; b < IPC_BACKEND_COUNT; b++) {
        printf("  %-15s | %10.1f | %10.1f | %10.1f | %10.1f\n",
               ipc_backend_short_name(rows[b].backend),
               rows[b].scale_kops[0], rows[b].scale_kops[1],
               rows[b].scale_kops[2], rows[b].scale_kops[3]);
    }

    if (csv_path) {
        FILE *fp = fopen(csv_path, "w");
        if (fp) {
            fprintf(fp, "backend,backend_label,uncontended_ns_per_op,uncontended_mops,user_ms,sys_ms,"
                        "pingpong_us_per_rt,pingpong_vcsw,contended_kops,contended_ms,ringbuf_kmsg\n");
            for (int b = 0; b < IPC_BACKEND_COUNT; b++) {
                fprintf(fp, "%s,\"%s\",%.2f,%.4f,%.3f,%.3f,%.3f,%ld,%.2f,%.2f,%.2f\n",
                        ipc_backend_short_name(rows[b].backend),
                        ipc_backend_name(rows[b].backend),
                        rows[b].uncontended_ns_per_op, rows[b].uncontended_mops,
                        rows[b].user_ms, rows[b].sys_ms,
                        rows[b].pingpong_us_per_rt, rows[b].pingpong_vcsw,
                        rows[b].contended_kops, rows[b].contended_ms,
                        rows[b].ringbuf_kmsg);
            }
            fclose(fp);
            printf("\nExported CSV: %s\n", csv_path);
        }
    }

    if (scaling_csv_path) {
        FILE *fp = fopen(scaling_csv_path, "w");
        if (fp) {
            fprintf(fp, "backend,p2_kops,p4_kops,p8_kops,p12_kops\n");
            for (int b = 0; b < IPC_BACKEND_COUNT; b++) {
                fprintf(fp, "%s,%.2f,%.2f,%.2f,%.2f\n",
                        ipc_backend_short_name(rows[b].backend),
                        rows[b].scale_kops[0], rows[b].scale_kops[1],
                        rows[b].scale_kops[2], rows[b].scale_kops[3]);
            }
            fclose(fp);
            printf("Exported Scaling CSV: %s\n", scaling_csv_path);
        }
    }

    printf("\n");
    return 0;
}
