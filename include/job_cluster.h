#ifndef SEM_IPC_JOB_CLUSTER_H
#define SEM_IPC_JOB_CLUSTER_H

#include "ipc_sem.h"
#include "sem_primitives.h"

#include <stdatomic.h>
#include <stdint.h>
#include <sys/types.h>

#define JOB_CLUSTER_MAGIC   0x4A4F4243U /* "JOBC" */
#define JOB_MAX_WORKERS     8
#define JOB_HISTORY_CAP     24

typedef enum {
    JOB_TYPE_SHUTDOWN = 0,
    JOB_TYPE_HASH,      /* Proof-of-work FNV/Avalanche hashing rounds */
    JOB_TYPE_PRIME,     /* Count prime numbers up to param            */
    JOB_TYPE_SLEEP,     /* Simulated I/O latency (param ms)           */
    JOB_TYPE_CRASH_ONCE /* Deliberately triggers SIGKILL on attempt 1 -> tests SEM_UNDO recovery! */
} job_type_t;

typedef enum {
    WORKER_OFFLINE = 0,
    WORKER_IDLE,
    WORKER_BUSY,
    WORKER_CRASHED,
    WORKER_RESPAWNING
} worker_slot_state_t;

typedef struct {
    uint64_t job_id;
    uint32_t type;
    uint32_t param;
    uint32_t attempt;
    pid_t submitter_pid;
    uint64_t submitted_ms;
    char label[32];
} job_req_t;

typedef struct {
    uint64_t job_id;
    uint32_t type;
    uint32_t attempt;
    pid_t worker_pid;
    int worker_slot;
    int success;
    uint64_t result_val;
    uint64_t duration_us;
    char label[32];
} job_record_t;

typedef struct {
    pid_t pid;
    atomic_int state;
    uint64_t jobs_done;
    uint64_t crash_count;
    job_req_t active_job; /* Persisted so Master can requeue if worker is SIGKILL'd! */
    int has_active_job;
} job_worker_slot_t;

typedef struct {
    uint32_t magic;
    pid_t master_pid;
    ipc_backend_t backend;
    int num_workers;
    int queue_capacity;
    uint64_t started_ms;
    atomic_int shutdown_requested;

    atomic_uint_fast64_t next_job_id;
    atomic_uint_fast64_t total_submitted;
    atomic_uint_fast64_t total_completed;
    atomic_uint_fast64_t total_recovered_jobs;
    atomic_uint_fast64_t total_worker_crashes;
    atomic_uint_fast64_t total_worker_respawns;

    job_worker_slot_t workers[JOB_MAX_WORKERS];

    /* Protected by Cluster RWLock (ipc_rwlock_t) */
    uint64_t history_seq;
    job_record_t history[JOB_HISTORY_CAP];
} job_cluster_shm_t;

static inline const char *job_type_name(uint32_t t) {
    switch (t) {
        case JOB_TYPE_HASH:       return "hash";
        case JOB_TYPE_PRIME:      return "prime";
        case JOB_TYPE_SLEEP:      return "sleep";
        case JOB_TYPE_CRASH_ONCE: return "crash-test";
        case JOB_TYPE_SHUTDOWN:   return "shutdown";
        default:                  return "unknown";
    }
}

static inline const char *worker_slot_state_name(int s) {
    switch (s) {
        case WORKER_IDLE:       return "IDLE";
        case WORKER_BUSY:       return "BUSY";
        case WORKER_CRASHED:    return "CRASHED";
        case WORKER_RESPAWNING: return "RESPAWNING";
        default:                return "OFFLINE";
    }
}

#endif /* SEM_IPC_JOB_CLUSTER_H */
