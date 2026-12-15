/*
 * sem_jobd — Multi-Process IPC Job Queue Cluster Daemon
 *
 * Flagship real-world Systems Programming application built on libsemipc:
 *   - Shared-memory bounded job queue (ipc_ringbuf_t: 3 semaphores)
 *   - Fair Readers-Writers telemetry store (ipc_rwlock_t: 3 semaphores)
 *   - System V SEM_UNDO kernel-supervised worker slot leases (auto-recovers
 *     immediately if any worker is SIGKILL'd!)
 *   - Supervisor loop detects crashed workers via waitpid(WNOHANG), verifies
 *     SEM_UNDO kernel restoration, automatically requeues the interrupted job,
 *     and respawns a fresh worker process!
 *   - Lock-free nanosecond IPC Event Tracer exported to Chrome/Perfetto JSON.
 */

#include "common.h"
#include "ipc_sem.h"
#include "ipc_trace.h"
#include "job_cluster.h"
#include "sem_primitives.h"
#include "sysv_sem.h"
#include "tui.h"

#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;

static uint64_t execute_job(const job_req_t *job) {
    switch (job->type) {
        case JOB_TYPE_HASH: {
            uint64_t rounds = job->param > 0 ? job->param : 200000U;
            uint64_t h = 0xCBF29CE484222325ULL ^ job->job_id;
            for (uint64_t i = 0; i < rounds; i++) {
                h ^= (i + 0x9E3779B97F4A7C15ULL);
                h *= 0x100000001B3ULL;
                h ^= (h >> 33);
            }
            return h;
        }
        case JOB_TYPE_PRIME: {
            uint32_t limit = job->param > 10 ? job->param : 25000U;
            if (limit > 500000U) limit = 500000U;
            uint64_t primes = 0;
            for (uint32_t n = 2; n <= limit; n++) {
                bool is_p = true;
                for (uint32_t d = 2; d * d <= n; d++) {
                    if (n % d == 0) { is_p = false; break; }
                }
                if (is_p) primes++;
            }
            return primes;
        }
        case JOB_TYPE_SLEEP: {
            uint64_t ms = job->param > 0 ? job->param : 300U;
            if (ms > 10000U) ms = 10000U;
            ipc_sleep_ms(ms);
            return ms;
        }
        case JOB_TYPE_CRASH_ONCE: {
            if (job->attempt <= 1) {
                ipc_sleep_ms(60);
                /* Simulate catastrophic uncatchable crash while holding SEM_UNDO lease! */
                raise(SIGKILL);
            }
            /* On retry (attempt >= 2), compute cleanly to prove end-to-end recovery */
            ipc_sleep_ms(40);
            return 0xC001CAFEULL + job->job_id;
        }
        default:
            return 0;
    }
}

static void run_worker_process(const char *cluster_name, int slot_idx,
                               ipc_backend_t backend, int lease_semid) {
    char n_shm[96], n_rb[96], n_rw[96], n_tr[96];
    snprintf(n_shm, sizeof(n_shm), "jobc_shm_%s", cluster_name);
    snprintf(n_rb,  sizeof(n_rb),  "jobc_rb_%s",  cluster_name);
    snprintf(n_rw,  sizeof(n_rw),  "jobc_rw_%s",  cluster_name);
    snprintf(n_tr,  sizeof(n_tr),  "jobc_tr_%s",  cluster_name);

    ipc_shm_t shm_obj;
    ipc_ringbuf_t rb;
    ipc_rwlock_t rwl;
    ipc_trace_t tr;

    if (ipc_shm_open(&shm_obj, n_shm, sizeof(job_cluster_shm_t)) != 0) _exit(2);
    if (ipc_ringbuf_open(&rb, backend, n_rb) != 0) _exit(3);
    if (ipc_rwlock_open(&rwl, backend, n_rw) != 0) _exit(4);
    bool has_tr = (ipc_trace_open(&tr, n_tr) == 0);

    job_cluster_shm_t *shm = (job_cluster_shm_t *)shm_obj.addr;
    job_worker_slot_t *me = &shm->workers[slot_idx];

    char role[16];
    snprintf(role, sizeof(role), "Worker-%d", slot_idx);

    while (!atomic_load(&shm->shutdown_requested)) {
        atomic_store(&me->state, WORKER_IDLE);
        if (has_tr) ipc_trace_record(&tr, TRACE_WAIT_ENTER, (uint16_t)slot_idx, role, "job_queue", 0);

        job_req_t job;
        int rc = ipc_ringbuf_timed_pop_ms(&rb, &job, 250);
        if (rc != 0) {
            if (errno == ETIMEDOUT || errno == EINTR) continue;
            break;
        }
        if (job.type == JOB_TYPE_SHUTDOWN) {
            break;
        }

        if (has_tr) ipc_trace_record(&tr, TRACE_WAIT_ACQUIRED, (uint16_t)slot_idx, role, "job_queue", (int)job.job_id);

        /* Acquire System V SEM_UNDO lease for this worker slot!
         * If we get SIGKILL'd mid-job, the Linux kernel auto-restores lease_sem[slot_idx] = 1. */
        while (sysv_sem_wait(lease_semid, (unsigned short)slot_idx, true) == -1 && errno == EINTR) {}

        me->active_job = job;
        me->has_active_job = 1;
        atomic_store(&me->state, WORKER_BUSY);

        if (has_tr) ipc_trace_record(&tr, TRACE_CS_ENTER, (uint16_t)slot_idx, role, "exec_job", (int)job.job_id);
        uint64_t t0 = ipc_now_ns();
        uint64_t result = execute_job(&job);
        uint64_t dur_us = (ipc_now_ns() - t0) / 1000ULL;
        if (has_tr) ipc_trace_record(&tr, TRACE_CS_EXIT, (uint16_t)slot_idx, role, "exec_job", (int)job.job_id);

        /* Record completed job under Fair Readers-Writers Lock */
        ipc_rwlock_wrlock(&rwl);
        uint64_t hidx = shm->history_seq % JOB_HISTORY_CAP;
        shm->history[hidx].job_id = job.job_id;
        shm->history[hidx].type = job.type;
        shm->history[hidx].attempt = job.attempt;
        shm->history[hidx].worker_pid = getpid();
        shm->history[hidx].worker_slot = slot_idx;
        shm->history[hidx].success = 1;
        shm->history[hidx].result_val = result;
        shm->history[hidx].duration_us = dur_us;
        snprintf(shm->history[hidx].label, sizeof(shm->history[hidx].label), "%s", job.label);
        shm->history_seq++;
        ipc_rwlock_wrunlock(&rwl);

        me->has_active_job = 0;
        me->jobs_done++;
        atomic_fetch_add(&shm->total_completed, 1);

        /* Release SEM_UNDO worker slot lease */
        sysv_sem_post(lease_semid, (unsigned short)slot_idx, true);
    }

    atomic_store(&me->state, WORKER_OFFLINE);
    if (has_tr) ipc_trace_close(&tr);
    ipc_rwlock_close(&rwl);
    ipc_ringbuf_close(&rb);
    ipc_shm_close(&shm_obj);
    _exit(0);
}

static void render_cluster_tui(tui_frame_t *f, job_cluster_shm_t *shm, ipc_ringbuf_t *rb,
                               ipc_rwlock_t *rwl, int lease_semid, const char *cluster_name) {
    ipc_ringbuf_stats_t rbs = {0};
    ipc_ringbuf_stats(rb, &rbs);

    tui_frame_reset(f);
    char sub[128];
    snprintf(sub, sizeof(sub), "Cluster: '%s' | Backend: %s | Workers: %d | Uptime: %.1fs",
             cluster_name, ipc_backend_short_name(shm->backend), shm->num_workers,
             (double)(ipc_now_ms() - shm->started_ms) / 1000.0);
    tui_append_banner(f, "SEM_JOBD — MULTI-PROCESS IPC JOB CLUSTER (SELF-HEALING SEM_UNDO)", sub, 88);

    tui_frame_printf(f, "\n" ANSI_BWHITE " [1] Shared-Memory Job Queue & Telemetry" ANSI_RESET "\n");
    tui_frame_printf(f, "   Queue Depth : %2u / %-2u ", rbs.count, rbs.capacity);
    tui_append_bar(f, (int)rbs.count, (int)rbs.capacity, 24, ANSI_CYAN);
    tui_frame_printf(f, "   Submitted: %llu | Completed: %llu\n",
                     (unsigned long long)atomic_load(&shm->total_submitted),
                     (unsigned long long)atomic_load(&shm->total_completed));
    tui_frame_printf(f, "   Self-Healing: Crashes=%s%llu" ANSI_RESET " | Respawned=%s%llu" ANSI_RESET
                     " | Recovered Jobs=%s%llu" ANSI_RESET "\n",
                     ANSI_BYELLOW, (unsigned long long)atomic_load(&shm->total_worker_crashes),
                     ANSI_BGREEN,  (unsigned long long)atomic_load(&shm->total_worker_respawns),
                     ANSI_BCYAN,   (unsigned long long)atomic_load(&shm->total_recovered_jobs));

    tui_append_rule(f, 88);
    tui_frame_printf(f, ANSI_BWHITE " [2] Worker Processes (with Kernel SysV SEM_UNDO Lease)" ANSI_RESET "\n");
    for (int i = 0; i < shm->num_workers; i++) {
        int st = atomic_load(&shm->workers[i].state);
        int lease_val = sysv_sem_getval(lease_semid, (unsigned short)i);
        const char *sc = (st == WORKER_BUSY) ? ANSI_BGREEN
                       : (st == WORKER_IDLE) ? ANSI_CYAN : ANSI_BRED;
        tui_frame_printf(f, "   Slot #%d (PID %-6d) | State: %s%-10s" ANSI_RESET
                         " | LeaseSem=%d | Done=%-4llu | Crashes=%-2llu | Job: %s\n",
                         i, (int)shm->workers[i].pid, sc, worker_slot_state_name(st),
                         lease_val,
                         (unsigned long long)shm->workers[i].jobs_done,
                         (unsigned long long)shm->workers[i].crash_count,
                         shm->workers[i].has_active_job ? shm->workers[i].active_job.label : "-");
    }

    tui_append_rule(f, 88);
    tui_frame_printf(f, ANSI_BWHITE " [3] Recent Completed Jobs (Read via Fair IPC RWLock)" ANSI_RESET "\n");
    ipc_rwlock_rdlock(rwl);
    uint64_t total = shm->history_seq;
    uint64_t start = total > 6 ? total - 6 : 0;
    for (uint64_t k = start; k < total; k++) {
        job_record_t *r = &shm->history[k % JOB_HISTORY_CAP];
        tui_frame_printf(f, "   Job #%-4llu [%-10s] att=%u | Worker-%d (PID %d) | %6llu us | res=0x%llx\n",
                         (unsigned long long)r->job_id, job_type_name(r->type), r->attempt,
                         r->worker_slot, (int)r->worker_pid,
                         (unsigned long long)r->duration_us,
                         (unsigned long long)r->result_val);
    }
    ipc_rwlock_rdunlock(rwl);

    tui_frame_printf(f, ANSI_DIM "\n   Submit jobs from another terminal: ./bin/sem_jobctl burst --count 10\n" ANSI_RESET);
    tui_frame_flush(f, true);
}

static pid_t spawn_worker(const char *cluster_name, int slot_idx,
                          ipc_backend_t backend, int lease_semid) {
    pid_t pid = fork();
    if (pid == 0) {
        run_worker_process(cluster_name, slot_idx, backend, lease_semid);
    }
    return pid;
}

int main(int argc, char **argv) {
    const char *cluster_name = "default";
    int num_workers = 4;
    uint32_t queue_cap = 32;
    ipc_backend_t backend = IPC_BACKEND_POSIX_NAMED;
    bool quiet = false;
    const char *trace_out = "traces/job_cluster_trace.json";

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--name") == 0 && i + 1 < argc) cluster_name = argv[++i];
        else if (strcmp(argv[i], "--workers") == 0 && i + 1 < argc) num_workers = atoi(argv[++i]);
        else if (strcmp(argv[i], "--queue") == 0 && i + 1 < argc) queue_cap = (uint32_t)atoi(argv[++i]);
        else if (strcmp(argv[i], "--backend") == 0 && i + 1 < argc) {
            if (ipc_backend_parse(argv[++i], &backend) != 0) return 1;
        } else if (strcmp(argv[i], "--quiet") == 0) quiet = true;
        else if (strcmp(argv[i], "--trace-out") == 0 && i + 1 < argc) trace_out = argv[++i];
        else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: %s [--name NAME] [--workers W] [--queue Q] [--backend ...] [--quiet] [--trace-out FILE]\n",
                   argv[0]);
            return 0;
        }
    }

    if (num_workers < 1) num_workers = 1;
    if (num_workers > JOB_MAX_WORKERS) num_workers = JOB_MAX_WORKERS;
    if (queue_cap < 4) queue_cap = 4;
    if (queue_cap > IPC_RINGBUF_MAX_SLOTS) queue_cap = IPC_RINGBUF_MAX_SLOTS;

    ipc_install_stop_handler(&g_stop);

    char n_shm[96], n_rb[96], n_rw[96], n_tr[96], n_lease[96];
    snprintf(n_shm,   sizeof(n_shm),   "jobc_shm_%s",   cluster_name);
    snprintf(n_rb,    sizeof(n_rb),    "jobc_rb_%s",    cluster_name);
    snprintf(n_rw,    sizeof(n_rw),    "jobc_rw_%s",    cluster_name);
    snprintf(n_tr,    sizeof(n_tr),    "jobc_tr_%s",    cluster_name);
    snprintf(n_lease, sizeof(n_lease), "jobc_lease_%s", cluster_name);

    ipc_shm_t shm_obj;
    if (ipc_shm_create(&shm_obj, n_shm, sizeof(job_cluster_shm_t)) != 0) {
        perror("ipc_shm_create");
        return 1;
    }
    job_cluster_shm_t *shm = (job_cluster_shm_t *)shm_obj.addr;
    shm->magic = JOB_CLUSTER_MAGIC;
    shm->master_pid = getpid();
    shm->backend = backend;
    shm->num_workers = num_workers;
    shm->queue_capacity = (int)queue_cap;
    shm->started_ms = ipc_now_ms();
    atomic_init(&shm->shutdown_requested, 0);
    atomic_init(&shm->next_job_id, 1);

    ipc_ringbuf_t rb;
    ipc_rwlock_t rwl;
    ipc_trace_t tr;
    sysv_sem_t lease_sem;

    if (ipc_ringbuf_create(&rb, backend, n_rb, queue_cap, sizeof(job_req_t)) != 0 ||
        ipc_rwlock_create(&rwl, backend, n_rw) != 0 ||
        sysv_sem_create(&lease_sem, n_lease, num_workers, NULL, 1) != 0 ||
        ipc_trace_create(&tr, n_tr, "sem_jobd IPC Cluster") != 0) {
        perror("cluster init failed");
        ipc_ringbuf_destroy(&rb);
        ipc_rwlock_destroy(&rwl);
        sysv_sem_destroy(&lease_sem);
        ipc_trace_destroy(&tr);
        ipc_shm_destroy(&shm_obj);
        return 1;
    }

    for (int i = 0; i < num_workers; i++) {
        shm->workers[i].pid = spawn_worker(cluster_name, i, backend, lease_sem.semid);
    }

    bool live = !quiet && tui_is_tty();
    tui_frame_t frame;
    tui_frame_init(&frame, 16384);
    if (live) {
        tui_enter_live();
    } else if (!quiet) {
        printf("[sem_jobd] Cluster '%s' READY (PID=%d, workers=%d, queue=%u, backend=%s, lease_semid=%d)\n",
               cluster_name, (int)getpid(), num_workers, queue_cap,
               ipc_backend_short_name(backend), lease_sem.semid);
        fflush(stdout);
    }

    /* Master Supervisor Loop: monitors crashed workers, verifies SEM_UNDO recovery, respawns */
    while (!g_stop && !atomic_load(&shm->shutdown_requested)) {
        for (int i = 0; i < num_workers; i++) {
            pid_t wp = shm->workers[i].pid;
            if (wp <= 0) continue;
            int st = 0;
            pid_t ret = waitpid(wp, &st, WNOHANG);
            if (ret == wp) {
                if (atomic_load(&shm->shutdown_requested) || g_stop) {
                    shm->workers[i].pid = 0;
                    continue;
                }
                /* Unexpected worker death (e.g., SIGKILL)! */
                atomic_store(&shm->workers[i].state, WORKER_CRASHED);
                shm->workers[i].crash_count++;
                atomic_fetch_add(&shm->total_worker_crashes, 1);

                /* Verify Linux kernel SEM_UNDO automatically restored lease_sem[i] to 1! */
                int restored_val = sysv_sem_getval(lease_sem.semid, (unsigned short)i);
                char wrole[16];
                snprintf(wrole, sizeof(wrole), "Worker-%d", i);
                ipc_trace_record(&tr, TRACE_CRASH_KILL, (uint16_t)i, wrole, "SIGKILL", restored_val);
                ipc_trace_record(&tr, TRACE_UNDO_RECOVER, (uint16_t)i, "Master", "SEM_UNDO_lease", restored_val);

                if (shm->workers[i].has_active_job) {
                    job_req_t retry_job = shm->workers[i].active_job;
                    shm->workers[i].has_active_job = 0;
                    retry_job.attempt++;
                    if (retry_job.attempt <= 3) {
                        ipc_ringbuf_try_push(&rb, &retry_job);
                        atomic_fetch_add(&shm->total_recovered_jobs, 1);
                    }
                }

                /* Respawn replacement worker */
                atomic_store(&shm->workers[i].state, WORKER_RESPAWNING);
                shm->workers[i].pid = spawn_worker(cluster_name, i, backend, lease_sem.semid);
                atomic_fetch_add(&shm->total_worker_respawns, 1);
            }
        }

        if (live) {
            render_cluster_tui(&frame, shm, &rb, &rwl, lease_sem.semid, cluster_name);
            ipc_sleep_ms(80);
        } else {
            ipc_sleep_ms(20);
        }
    }

    /* Graceful shutdown: notify workers and reap */
    atomic_store(&shm->shutdown_requested, 1);
    for (int i = 0; i < num_workers; i++) {
        job_req_t pill = { .type = JOB_TYPE_SHUTDOWN };
        ipc_ringbuf_try_push(&rb, &pill);
    }
    for (int i = 0; i < num_workers; i++) {
        if (shm->workers[i].pid > 0) {
            waitpid(shm->workers[i].pid, NULL, 0);
        }
    }

    if (live) tui_exit_live();
    tui_frame_free(&frame);

    if (trace_out && trace_out[0] != '\0') {
        ipc_trace_export_chrome_json(&tr, trace_out);
    }

    if (!quiet) {
        printf("[sem_jobd] Cluster '%s' stopped cleanly (submitted=%llu, completed=%llu, crashes=%llu, recovered=%llu).\n",
               cluster_name,
               (unsigned long long)atomic_load(&shm->total_submitted),
               (unsigned long long)atomic_load(&shm->total_completed),
               (unsigned long long)atomic_load(&shm->total_worker_crashes),
               (unsigned long long)atomic_load(&shm->total_recovered_jobs));
    }

    ipc_trace_destroy(&tr);
    sysv_sem_destroy(&lease_sem);
    ipc_rwlock_destroy(&rwl);
    ipc_ringbuf_destroy(&rb);
    ipc_shm_destroy(&shm_obj);
    return 0;
}
