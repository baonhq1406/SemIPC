/*
 * Demo 7 (v2.0): Comprehensive 4-Backend IPC Semaphore Benchmark & Kernel Profiler
 *
 * Benchmarks all 4 IPC Semaphore implementations using clock_gettime(CLOCK_MONOTONIC)
 * and Linux getrusage(RUSAGE_SELF) (User vs. Kernel CPU time & context switches):
 *   1. System V Semaphore          (semop: always traps into kernel)
 *   2. POSIX Named Semaphore       (sem_open: /dev/shm futex-backed)
 *   3. POSIX Unnamed Shared        (sem_init pshared=1 in mmap)
 *   4. Custom Futex Semaphore      (C11 64-bit atomic + SYS_futex)
 *
 * Four Workloads:
 *   A. Uncontended Fast-Path       (ns/op, M ops/s, User vs Kernel CPU time)
 *   B. Cross-Process Ping-Pong     (us/RT wakeup latency, voluntary ctx switches)
 *   C. Contended Multi-Proc Scale  (2, 4, 8, 12 concurrent processes -> scaling CSV)
 *   D. Ring-Buffer IPC Throughput  (2P/2C structured message passing via ipc_ringbuf_t)
 */

#include "common.h"
#include "ipc_sem.h"
#include "sem_primitives.h"
#include "tui.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#define NUM_SCALE_POINTS 4
static const int SCALE_PROCS[NUM_SCALE_POINTS] = { 2, 4, 8, 12 };

typedef struct {
    ipc_backend_t backend;
    double uncontended_ns_per_op;
    double uncontended_mops;
    double uncontended_user_ms;
    double uncontended_sys_ms;
    double pingpong_us_per_rt;
    long pingpong_vcsw;
    double contended_kops;       /* At 4 processes */
    double contended_ms;
    double scale_kops[NUM_SCALE_POINTS];
    double ringbuf_kmsg;
    double futex_fast_pct;
} bench_row_t;

typedef struct {
    atomic_int ready;
    atomic_int go;
    volatile long counter;
} bench_shm_t;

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
                           double *out_kops, double *out_ms, double *out_fast_pct) {
    char shm_n[64], sem_n[64];
    snprintf(shm_n, sizeof(shm_n), "bench_cshm_%d_%d_%d", (int)getpid(), (int)backend, nprocs);
    snprintf(sem_n, sizeof(sem_n), "bench_csem_%d_%d_%d", (int)getpid(), (int)backend, nprocs);

    ipc_shm_t shm_obj;
    if (ipc_shm_create(&shm_obj, shm_n, sizeof(bench_shm_t)) != 0) return -1;
    bench_shm_t *shm = (bench_shm_t *)shm_obj.addr;
    atomic_init(&shm->ready, 0);
    atomic_init(&shm->go, 0);
    shm->counter = 0;

    ipc_sem_t *sem = ipc_sem_create(backend, sem_n, 1);
    if (!sem) {
        ipc_shm_destroy(&shm_obj);
        return -1;
    }

    pid_t pids[16] = {0};
    for (int p = 0; p < nprocs; p++) {
        pid_t pid = fork();
        if (pid == 0) {
            ipc_sem_t *csem = ipc_sem_open_existing(backend, sem_n);
            if (!csem) _exit(2);
            atomic_fetch_add(&shm->ready, 1);
            while (atomic_load_explicit(&shm->go, memory_order_acquire) == 0) {}

            for (long i = 0; i < iters_per_proc; i++) {
                while (ipc_sem_wait(csem) == -1 && errno == EINTR) {}
                shm->counter++;
                ipc_sem_post(csem);
            }
            ipc_sem_close(csem);
            ipc_shm_close(&shm_obj);
            _exit(0);
        }
        pids[p] = pid;
    }

    while (atomic_load(&shm->ready) < nprocs) ipc_sleep_us(200);
    uint64_t t0 = ipc_now_ns();
    atomic_store_explicit(&shm->go, 1, memory_order_release);

    for (int p = 0; p < nprocs; p++) {
        if (pids[p] > 0) waitpid(pids[p], NULL, 0);
    }
    uint64_t t1 = ipc_now_ns();

    long expected = (long)nprocs * iters_per_proc;
    bool exact = (shm->counter == expected);
    double elapsed_s = (double)(t1 - t0) / 1e9;
    *out_ms = elapsed_s * 1000.0;
    *out_kops = ((double)expected / elapsed_s) / 1000.0;
    if (out_fast_pct) {
        *out_fast_pct = -1.0;
        if (backend == IPC_BACKEND_CUSTOM_FUTEX) {
            futex_sem_stats_t fs;
            if (ipc_sem_get_futex_stats(sem, &fs) == 0) {
                uint64_t us_acq = fs.fast_acquires + fs.spin_acquires;
                uint64_t tot = us_acq + fs.slow_acquires;
                *out_fast_pct = tot > 0 ? (100.0 * (double)us_acq / (double)tot) : 0.0;
            }
        }
    }

    ipc_sem_destroy(sem);
    ipc_shm_destroy(&shm_obj);
    return exact ? 0 : -1;
}

static double bench_ringbuf_ipc(ipc_backend_t backend, long msgs_per_prod) {
    typedef struct {
        uint64_t seq;
        uint64_t payload;
        uint64_t tag;
    } msg_t;

    char name[64];
    snprintf(name, sizeof(name), "bench_rb_%d_%d", (int)getpid(), (int)backend);
    ipc_ringbuf_t rb;
    if (ipc_ringbuf_create(&rb, backend, name, 32, sizeof(msg_t)) != 0) return -1.0;

    uint64_t t0 = ipc_now_ns();
    pid_t pids[4];
    for (int p = 0; p < 2; p++) {
        pids[p] = fork();
        if (pids[p] == 0) {
            ipc_ringbuf_t crb;
            if (ipc_ringbuf_open(&crb, backend, name) != 0) _exit(2);
            for (long i = 0; i < msgs_per_prod; i++) {
                msg_t m = { (uint64_t)i, (uint64_t)(i * 31 + p), 1 };
                while (ipc_ringbuf_push(&crb, &m) == -1 && errno == EINTR) {}
            }
            ipc_ringbuf_close(&crb);
            _exit(0);
        }
    }
    for (int c = 0; c < 2; c++) {
        pids[2 + c] = fork();
        if (pids[2 + c] == 0) {
            ipc_ringbuf_t crb;
            if (ipc_ringbuf_open(&crb, backend, name) != 0) _exit(2);
            for (long i = 0; i < msgs_per_prod; i++) {
                msg_t m;
                while (ipc_ringbuf_pop(&crb, &m) == -1 && errno == EINTR) {}
            }
            ipc_ringbuf_close(&crb);
            _exit(0);
        }
    }
    for (int i = 0; i < 4; i++) waitpid(pids[i], NULL, 0);
    uint64_t t1 = ipc_now_ns();

    ipc_ringbuf_destroy(&rb);
    double elapsed_s = (double)(t1 - t0) / 1e9;
    return ((double)(2 * msgs_per_prod) / elapsed_s) / 1000.0; /* K msg/sec */
}

int main(int argc, char **argv) {
    long uncontended_ops = 150000;
    long pingpong_rts = 10000;
    long scale_iters = 12000;
    long ringbuf_msgs = 10000;
    const char *csv_path = NULL;
    const char *scaling_csv_path = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--fast") == 0) {
            uncontended_ops = 30000;
            pingpong_rts = 2500;
            scale_iters = 4000;
            ringbuf_msgs = 3000;
        } else if (strcmp(argv[i], "--csv") == 0 && i + 1 < argc) {
            csv_path = argv[++i];
        } else if (strcmp(argv[i], "--scaling-csv") == 0 && i + 1 < argc) {
            scaling_csv_path = argv[++i];
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: %s [--fast] [--csv results.csv] [--scaling-csv scaling.csv]\n", argv[0]);
            return 0;
        }
    }

    tui_frame_t f;
    tui_frame_init(&f, 4096);
    char sub[128];
    snprintf(sub, sizeof(sub),
             "Uncont(%ld) | PingPong(%ld) | Scale(2,4,8,12 procs) | RingBuf(2P/2C %ld msgs)",
             uncontended_ops, pingpong_rts, 2 * ringbuf_msgs);
    tui_append_banner(&f, "DEMO 7: IPC SEMAPHORE BENCHMARK & KERNEL RUSAGE PROFILER (4 BACKENDS)", sub, 90);
    tui_frame_flush(&f, false);
    tui_frame_free(&f);

    bench_row_t rows[IPC_BACKEND_COUNT];
    printf("\n");
    for (int b = 0; b < IPC_BACKEND_COUNT; b++) {
        ipc_backend_t bk = (ipc_backend_t)b;
        printf(ANSI_BCYAN ">>> Profiling [%d/4] %s..." ANSI_RESET "\n", b + 1, ipc_backend_name(bk));
        fflush(stdout);

        memset(&rows[b], 0, sizeof(rows[b]));
        rows[b].backend = bk;
        rows[b].uncontended_ns_per_op = bench_uncontended(
            bk, uncontended_ops, &rows[b].uncontended_user_ms, &rows[b].uncontended_sys_ms);
        rows[b].uncontended_mops = rows[b].uncontended_ns_per_op > 0.0
                                       ? (1000.0 / rows[b].uncontended_ns_per_op)
                                       : 0.0;
        rows[b].pingpong_us_per_rt = bench_pingpong(bk, pingpong_rts, &rows[b].pingpong_vcsw);

        for (int s = 0; s < NUM_SCALE_POINTS; s++) {
            double kops = 0.0, ms = 0.0, fpct = -1.0;
            if (bench_contended(bk, SCALE_PROCS[s], scale_iters, &kops, &ms,
                                SCALE_PROCS[s] == 4 ? &fpct : NULL) != 0) {
                fprintf(stderr, "ERROR: Contended verification failed (%s, %d procs)!\n",
                        ipc_backend_short_name(bk), SCALE_PROCS[s]);
                return 1;
            }
            rows[b].scale_kops[s] = kops;
            if (SCALE_PROCS[s] == 4) {
                rows[b].contended_kops = kops;
                rows[b].contended_ms = ms;
                rows[b].futex_fast_pct = fpct;
            }
        }

        rows[b].ringbuf_kmsg = bench_ringbuf_ipc(bk, ringbuf_msgs);
    }

    printf("\n" ANSI_BOLD "%-15s | %9s | %9s | %10s | %11s | %11s | %11s\n" ANSI_RESET,
           "Backend", "ns/op", "M ops/s", "User/Sys ms", "PingPong us", "4P-Cont K/s", "RingBuf K/s");
    printf("────────────────┼───────────┼───────────┼────────────┼─────────────┼─────────────┼────────────\n");
    for (int b = 0; b < IPC_BACKEND_COUNT; b++) {
        printf("%-15s | %9.1f | %9.2f | %4.1f / %-4.1f | %11.2f | %11.1f | %11.1f\n",
               ipc_backend_short_name(rows[b].backend),
               rows[b].uncontended_ns_per_op,
               rows[b].uncontended_mops,
               rows[b].uncontended_user_ms,
               rows[b].uncontended_sys_ms,
               rows[b].pingpong_us_per_rt,
               rows[b].contended_kops,
               rows[b].ringbuf_kmsg);
    }

    printf("\n" ANSI_BOLD "Multi-Process Contention Scaling (Throughput in K ops/sec):" ANSI_RESET "\n");
    printf("  %-15s | %10s | %10s | %10s | %10s\n", "Backend", "2 Procs", "4 Procs", "8 Procs", "12 Procs");
    printf("  ────────────────┼────────────┼────────────┼────────────┼────────────\n");
    for (int b = 0; b < IPC_BACKEND_COUNT; b++) {
        printf("  %-15s | %10.1f | %10.1f | %10.1f | %10.1f\n",
               ipc_backend_short_name(rows[b].backend),
               rows[b].scale_kops[0], rows[b].scale_kops[1],
               rows[b].scale_kops[2], rows[b].scale_kops[3]);
    }

    double sysv_ns = rows[IPC_BACKEND_SYSV].uncontended_ns_per_op;
    double max_mops = 0.0;
    for (int b = 0; b < IPC_BACKEND_COUNT; b++) {
        if (rows[b].uncontended_mops > max_mops) max_mops = rows[b].uncontended_mops;
    }

    printf("\n" ANSI_BWHITE "Visual Speedup (Uncontended Fast-Path vs. System V):" ANSI_RESET "\n");
    tui_frame_init(&f, 4096);
    for (int b = 0; b < IPC_BACKEND_COUNT; b++) {
        double speedup = rows[b].uncontended_ns_per_op > 0.0 ? sysv_ns / rows[b].uncontended_ns_per_op : 1.0;
        int scaled = (int)((rows[b].uncontended_mops / max_mops) * 100.0);
        tui_frame_printf(&f, "  %-15s ", ipc_backend_short_name(rows[b].backend));
        tui_append_bar(&f, scaled, 100, 36, (b == 0) ? ANSI_YELLOW : ANSI_BGREEN);
        tui_frame_printf(&f, "  %6.2f M ops/s  (%.1fx vs SysV)\n", rows[b].uncontended_mops, speedup);
    }
    tui_frame_flush(&f, false);
    tui_frame_free(&f);

    if (csv_path) {
        FILE *fp = fopen(csv_path, "w");
        if (fp) {
            fprintf(fp, "backend,backend_label,uncontended_ns_per_op,uncontended_mops,user_ms,sys_ms,"
                        "pingpong_us_per_rt,pingpong_vcsw,contended_kops,contended_ms,ringbuf_kmsg\n");
            for (int b = 0; b < IPC_BACKEND_COUNT; b++) {
                fprintf(fp, "%s,\"%s\",%.2f,%.4f,%.3f,%.3f,%.3f,%ld,%.2f,%.2f,%.2f\n",
                        ipc_backend_short_name(rows[b].backend),
                        ipc_backend_name(rows[b].backend),
                        rows[b].uncontended_ns_per_op,
                        rows[b].uncontended_mops,
                        rows[b].uncontended_user_ms,
                        rows[b].uncontended_sys_ms,
                        rows[b].pingpong_us_per_rt,
                        rows[b].pingpong_vcsw,
                        rows[b].contended_kops,
                        rows[b].contended_ms,
                        rows[b].ringbuf_kmsg);
            }
            fclose(fp);
            printf("\n" ANSI_GREEN "Exported summary CSV to: %s\n" ANSI_RESET, csv_path);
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
            printf(ANSI_GREEN "Exported scaling CSV to: %s\n" ANSI_RESET, scaling_csv_path);
        }
    }
    printf("\n");
    return 0;
}
