#ifndef SEM_IPC_DEADLOCK_H
#define SEM_IPC_DEADLOCK_H

#include "ipc_sem.h"

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#define WFG_MAX_PROCS 16
#define WFG_MAX_SEMS  16
#define WFG_MAGIC     0x57464744U /* "WFGD" */

typedef struct {
    bool found;
    int len; /* Number of processes in the detected cycle */
    int proc_idx[WFG_MAX_PROCS];
    int sem_idx[WFG_MAX_PROCS]; /* sem_idx[i] is the semaphore proc_idx[i] waits on */
    pid_t pids[WFG_MAX_PROCS];
    int victim_proc_idx;
    pid_t victim_pid;
} wfg_cycle_t;

typedef struct {
    ipc_shm_t shm;
    ipc_sem_t *graph_lock;
    ipc_backend_t backend;
    bool owner;
} ipc_wfg_t;

int ipc_wfg_create(ipc_wfg_t *wfg, ipc_backend_t backend, const char *name,
                   int num_sems, const char **sem_names);
int ipc_wfg_open(ipc_wfg_t *wfg, ipc_backend_t backend, const char *name);
void ipc_wfg_close(ipc_wfg_t *wfg);
void ipc_wfg_destroy(ipc_wfg_t *wfg);

int ipc_wfg_register_proc(ipc_wfg_t *wfg, pid_t pid, const char *label);
void ipc_wfg_on_wait_start(ipc_wfg_t *wfg, int proc_idx, int sem_idx);
void ipc_wfg_on_acquired(ipc_wfg_t *wfg, int proc_idx, int sem_idx);
void ipc_wfg_on_wait_abort(ipc_wfg_t *wfg, int proc_idx);
void ipc_wfg_on_released(ipc_wfg_t *wfg, int proc_idx, int sem_idx);

/* Run DFS Cycle Detection across multi-process semaphore wait-for graph */
int ipc_wfg_detect_cycle(ipc_wfg_t *wfg, wfg_cycle_t *out);

/* Format human-readable cycle chain into out buffer */
void ipc_wfg_format_cycle(ipc_wfg_t *wfg, const wfg_cycle_t *cyc, char *out, size_t cap);

#endif /* SEM_IPC_DEADLOCK_H */
