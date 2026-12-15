/*
 * sem_jobctl — Independent Client CLI for sem_jobd IPC Job Cluster
 *
 * Commands:
 *   sem_jobctl submit      --type hash|prime|sleep|crash [--param N] [--name default]
 *   sem_jobctl burst       --count N [--type mixed|hash|prime|sleep] [--name default]
 *   sem_jobctl status      [--json] [--name default]
 *   sem_jobctl kill-worker --slot I [--name default]
 *   sem_jobctl shutdown    [--name default]
 */

#include "common.h"
#include "ipc_sem.h"
#include "job_cluster.h"
#include "sem_primitives.h"
#include "sysv_sem.h"
#include "tui.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint32_t parse_job_type(const char *s) {
    if (strcmp(s, "hash") == 0)  return JOB_TYPE_HASH;
    if (strcmp(s, "prime") == 0) return JOB_TYPE_PRIME;
    if (strcmp(s, "sleep") == 0) return JOB_TYPE_SLEEP;
    if (strcmp(s, "crash") == 0 || strcmp(s, "crash-test") == 0) return JOB_TYPE_CRASH_ONCE;
    return JOB_TYPE_HASH;
}

static int open_cluster(const char *name, ipc_shm_t *shm_obj, job_cluster_shm_t **shm_out) {
    char n_shm[96];
    snprintf(n_shm, sizeof(n_shm), "jobc_shm_%s", name);
    if (ipc_shm_open(shm_obj, n_shm, sizeof(job_cluster_shm_t)) != 0) {
        return -1;
    }
    job_cluster_shm_t *shm = (job_cluster_shm_t *)shm_obj->addr;
    if (shm->magic != JOB_CLUSTER_MAGIC) {
        ipc_shm_close(shm_obj);
        return -1;
    }
    *shm_out = shm;
    return 0;
}

static int cmd_submit_one(const char *name, uint32_t type, uint32_t param, const char *label) {
    ipc_shm_t shm_obj;
    job_cluster_shm_t *shm = NULL;
    if (open_cluster(name, &shm_obj, &shm) != 0) {
        fprintf(stderr, "Cluster '%s' is not running. Start it with: ./bin/sem_jobd --name %s\n", name, name);
        return 1;
    }

    char n_rb[96];
    snprintf(n_rb, sizeof(n_rb), "jobc_rb_%s", name);
    ipc_ringbuf_t rb;
    if (ipc_ringbuf_open(&rb, shm->backend, n_rb) != 0) {
        perror("ipc_ringbuf_open");
        ipc_shm_close(&shm_obj);
        return 1;
    }

    job_req_t req;
    memset(&req, 0, sizeof(req));
    req.job_id = atomic_fetch_add(&shm->next_job_id, 1);
    req.type = type;
    req.param = param;
    req.attempt = 1;
    req.submitter_pid = getpid();
    req.submitted_ms = ipc_now_ms();
    snprintf(req.label, sizeof(req.label), "%s#%llu",
             label ? label : job_type_name(type), (unsigned long long)req.job_id);

    if (ipc_ringbuf_timed_push_ms(&rb, &req, 3000) != 0) {
        perror("submit push failed");
        ipc_ringbuf_close(&rb);
        ipc_shm_close(&shm_obj);
        return 1;
    }
    atomic_fetch_add(&shm->total_submitted, 1);
    printf("[sem_jobctl] Submitted Job #%llu (type=%s, param=%u) to cluster '%s'\n",
           (unsigned long long)req.job_id, job_type_name(type), param, name);

    ipc_ringbuf_close(&rb);
    ipc_shm_close(&shm_obj);
    return 0;
}

static int cmd_burst(const char *name, int count, const char *type_str) {
    ipc_shm_t shm_obj;
    job_cluster_shm_t *shm = NULL;
    if (open_cluster(name, &shm_obj, &shm) != 0) {
        fprintf(stderr, "Cluster '%s' is not running.\n", name);
        return 1;
    }
    char n_rb[96];
    snprintf(n_rb, sizeof(n_rb), "jobc_rb_%s", name);
    ipc_ringbuf_t rb;
    if (ipc_ringbuf_open(&rb, shm->backend, n_rb) != 0) {
        ipc_shm_close(&shm_obj);
        return 1;
    }

    bool mixed = (strcmp(type_str, "mixed") == 0);
    int submitted = 0;
    for (int i = 0; i < count; i++) {
        job_req_t req;
        memset(&req, 0, sizeof(req));
        req.job_id = atomic_fetch_add(&shm->next_job_id, 1);
        if (mixed) {
            int m = i % 3;
            if (m == 0)      { req.type = JOB_TYPE_HASH;  req.param = 180000; }
            else if (m == 1) { req.type = JOB_TYPE_PRIME; req.param = 20000; }
            else             { req.type = JOB_TYPE_SLEEP; req.param = 120; }
        } else {
            req.type = parse_job_type(type_str);
            req.param = (req.type == JOB_TYPE_SLEEP) ? 150 : 120000;
        }
        req.attempt = 1;
        req.submitter_pid = getpid();
        req.submitted_ms = ipc_now_ms();
        snprintf(req.label, sizeof(req.label), "%s#%llu",
                 job_type_name(req.type), (unsigned long long)req.job_id);
        if (ipc_ringbuf_timed_push_ms(&rb, &req, 4000) == 0) {
            atomic_fetch_add(&shm->total_submitted, 1);
            submitted++;
        }
    }
    printf("[sem_jobctl] Burst submitted %d/%d jobs to cluster '%s'\n", submitted, count, name);

    ipc_ringbuf_close(&rb);
    ipc_shm_close(&shm_obj);
    return submitted == count ? 0 : 1;
}

static int cmd_status(const char *name, bool as_json) {
    ipc_shm_t shm_obj;
    job_cluster_shm_t *shm = NULL;
    if (open_cluster(name, &shm_obj, &shm) != 0) {
        if (as_json) {
            printf("{\"running\":false,\"cluster\":\"%s\"}\n", name);
            return 0;
        }
        fprintf(stderr, "Cluster '%s' is not running.\n", name);
        return 1;
    }

    char n_rb[96], n_rw[96];
    snprintf(n_rb, sizeof(n_rb), "jobc_rb_%s", name);
    snprintf(n_rw, sizeof(n_rw), "jobc_rw_%s", name);

    ipc_ringbuf_t rb;
    ipc_rwlock_t rwl;
    ipc_ringbuf_stats_t rbs = {0};
    if (ipc_ringbuf_open(&rb, shm->backend, n_rb) == 0) {
        ipc_ringbuf_stats(&rb, &rbs);
        ipc_ringbuf_close(&rb);
    }
    bool has_rw = (ipc_rwlock_open(&rwl, shm->backend, n_rw) == 0);

    if (as_json) {
        printf("{\"running\":true,\"cluster\":\"%s\",\"master_pid\":%d,\"backend\":\"%s\","
               "\"num_workers\":%d,\"queue_depth\":%u,\"queue_cap\":%u,"
               "\"submitted\":%llu,\"completed\":%llu,\"crashes\":%llu,"
               "\"respawns\":%llu,\"recovered\":%llu,\"workers\":[",
               name, (int)shm->master_pid, ipc_backend_short_name(shm->backend),
               shm->num_workers, rbs.count, rbs.capacity,
               (unsigned long long)atomic_load(&shm->total_submitted),
               (unsigned long long)atomic_load(&shm->total_completed),
               (unsigned long long)atomic_load(&shm->total_worker_crashes),
               (unsigned long long)atomic_load(&shm->total_worker_respawns),
               (unsigned long long)atomic_load(&shm->total_recovered_jobs));
        for (int i = 0; i < shm->num_workers; i++) {
            printf("%s{\"slot\":%d,\"pid\":%d,\"state\":\"%s\",\"done\":%llu,\"crashes\":%llu,\"job\":\"%s\"}",
                   (i > 0) ? "," : "", i, (int)shm->workers[i].pid,
                   worker_slot_state_name(atomic_load(&shm->workers[i].state)),
                   (unsigned long long)shm->workers[i].jobs_done,
                   (unsigned long long)shm->workers[i].crash_count,
                   shm->workers[i].has_active_job ? shm->workers[i].active_job.label : "");
        }
        printf("],\"recent\":[");
        if (has_rw) {
            ipc_rwlock_rdlock(&rwl);
            uint64_t total = shm->history_seq;
            uint64_t start = total > 8 ? total - 8 : 0;
            for (uint64_t k = start; k < total; k++) {
                job_record_t *r = &shm->history[k % JOB_HISTORY_CAP];
                printf("%s{\"id\":%llu,\"type\":\"%s\",\"attempt\":%u,\"slot\":%d,\"pid\":%d,\"us\":%llu,\"label\":\"%s\"}",
                       (k > start) ? "," : "",
                       (unsigned long long)r->job_id, job_type_name(r->type), r->attempt,
                       r->worker_slot, (int)r->worker_pid,
                       (unsigned long long)r->duration_us, r->label);
            }
            ipc_rwlock_rdunlock(&rwl);
        }
        printf("]}\n");
    } else {
        printf(ANSI_BCYAN "=== IPC Job Cluster '%s' Status ===" ANSI_RESET "\n", name);
        printf("  Master PID : %d | Backend: %s | Queue: %u/%u\n",
               (int)shm->master_pid, ipc_backend_name(shm->backend), rbs.count, rbs.capacity);
        printf("  Jobs       : Submitted=%llu | Completed=%llu | Recovered=%llu | Crashes=%llu | Respawns=%llu\n",
               (unsigned long long)atomic_load(&shm->total_submitted),
               (unsigned long long)atomic_load(&shm->total_completed),
               (unsigned long long)atomic_load(&shm->total_recovered_jobs),
               (unsigned long long)atomic_load(&shm->total_worker_crashes),
               (unsigned long long)atomic_load(&shm->total_worker_respawns));
        for (int i = 0; i < shm->num_workers; i++) {
            printf("  Worker-%d   : PID %-6d | %-10s | Done=%-4llu | Crashes=%llu\n",
                   i, (int)shm->workers[i].pid,
                   worker_slot_state_name(atomic_load(&shm->workers[i].state)),
                   (unsigned long long)shm->workers[i].jobs_done,
                   (unsigned long long)shm->workers[i].crash_count);
        }
    }

    if (has_rw) ipc_rwlock_close(&rwl);
    ipc_shm_close(&shm_obj);
    return 0;
}

static int cmd_kill_worker(const char *name, int slot) {
    ipc_shm_t shm_obj;
    job_cluster_shm_t *shm = NULL;
    if (open_cluster(name, &shm_obj, &shm) != 0) {
        fprintf(stderr, "Cluster '%s' is not running.\n", name);
        return 1;
    }
    if (slot < 0 || slot >= shm->num_workers || shm->workers[slot].pid <= 0) {
        fprintf(stderr, "Invalid worker slot %d\n", slot);
        ipc_shm_close(&shm_obj);
        return 1;
    }
    pid_t target = shm->workers[slot].pid;
    printf("[sem_jobctl] Sending SIGKILL (-9) to Worker-%d (PID %d) to test SEM_UNDO self-healing!\n",
           slot, (int)target);
    kill(target, SIGKILL);
    ipc_shm_close(&shm_obj);
    return 0;
}

static int cmd_shutdown(const char *name) {
    ipc_shm_t shm_obj;
    job_cluster_shm_t *shm = NULL;
    if (open_cluster(name, &shm_obj, &shm) != 0) {
        fprintf(stderr, "Cluster '%s' is not running.\n", name);
        return 1;
    }
    atomic_store(&shm->shutdown_requested, 1);
    printf("[sem_jobctl] Shutdown signal sent to cluster '%s' (Master PID %d).\n",
           name, (int)shm->master_pid);
    ipc_shm_close(&shm_obj);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        printf("Usage:\n"
               "  %s submit      --type hash|prime|sleep|crash [--param N] [--name default]\n"
               "  %s burst       --count N [--type mixed|hash|prime|sleep] [--name default]\n"
               "  %s status      [--json] [--name default]\n"
               "  %s kill-worker --slot I [--name default]\n"
               "  %s shutdown    [--name default]\n",
               argv[0], argv[0], argv[0], argv[0], argv[0]);
        return 1;
    }

    const char *cmd = argv[1];
    const char *name = "default";
    const char *type_str = "mixed";
    uint32_t param = 0;
    int count = 8;
    int slot = 0;
    bool as_json = false;

    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--name") == 0 && i + 1 < argc) name = argv[++i];
        else if (strcmp(argv[i], "--type") == 0 && i + 1 < argc) type_str = argv[++i];
        else if (strcmp(argv[i], "--param") == 0 && i + 1 < argc) param = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--count") == 0 && i + 1 < argc) count = atoi(argv[++i]);
        else if (strcmp(argv[i], "--slot") == 0 && i + 1 < argc) slot = atoi(argv[++i]);
        else if (strcmp(argv[i], "--json") == 0) as_json = true;
    }

    if (strcmp(cmd, "submit") == 0)      return cmd_submit_one(name, parse_job_type(type_str), param, NULL);
    if (strcmp(cmd, "burst") == 0)       return cmd_burst(name, count, type_str);
    if (strcmp(cmd, "status") == 0)      return cmd_status(name, as_json);
    if (strcmp(cmd, "kill-worker") == 0) return cmd_kill_worker(name, slot);
    if (strcmp(cmd, "shutdown") == 0)    return cmd_shutdown(name);

    fprintf(stderr, "Unknown command: %s\n", cmd);
    return 1;
}
