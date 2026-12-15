#include "sem_deadlock.h"
#include "common.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint32_t magic;
    int num_sems;
    int num_procs;
    char sem_names[WFG_MAX_SEMS][24];
    int sem_owner[WFG_MAX_SEMS];       /* proc_idx holding sem, or -1 */
    pid_t proc_pids[WFG_MAX_PROCS];
    char proc_labels[WFG_MAX_PROCS][24];
    int proc_waiting[WFG_MAX_PROCS];   /* sem_idx proc is waiting on, or -1 */
} wfg_shm_t;

int ipc_wfg_create(ipc_wfg_t *wfg, ipc_backend_t backend, const char *name,
                   int num_sems, const char **sem_names) {
    if (!wfg || !name || num_sems < 1 || num_sems > WFG_MAX_SEMS) {
        errno = EINVAL;
        return -1;
    }
    memset(wfg, 0, sizeof(*wfg));
    wfg->backend = backend;
    wfg->owner = true;

    char n_shm[128], n_lock[128];
    snprintf(n_shm,  sizeof(n_shm),  "wfg_shm_%s", name);
    snprintf(n_lock, sizeof(n_lock), "wfg_lck_%s", name);

    if (ipc_shm_create(&wfg->shm, n_shm, sizeof(wfg_shm_t)) != 0) return -1;
    wfg->graph_lock = ipc_sem_create(backend, n_lock, 1);
    if (!wfg->graph_lock) {
        ipc_shm_destroy(&wfg->shm);
        return -1;
    }

    wfg_shm_t *g = (wfg_shm_t *)wfg->shm.addr;
    g->magic = WFG_MAGIC;
    g->num_sems = num_sems;
    g->num_procs = 0;
    for (int i = 0; i < WFG_MAX_SEMS; i++) {
        g->sem_owner[i] = -1;
        if (i < num_sems && sem_names && sem_names[i]) {
            snprintf(g->sem_names[i], sizeof(g->sem_names[i]), "%s", sem_names[i]);
        } else {
            snprintf(g->sem_names[i], sizeof(g->sem_names[i]), "Sem_%d", i);
        }
    }
    for (int i = 0; i < WFG_MAX_PROCS; i++) {
        g->proc_waiting[i] = -1;
    }
    return 0;
}

int ipc_wfg_open(ipc_wfg_t *wfg, ipc_backend_t backend, const char *name) {
    if (!wfg || !name) { errno = EINVAL; return -1; }
    memset(wfg, 0, sizeof(*wfg));
    wfg->backend = backend;
    wfg->owner = false;

    char n_shm[128], n_lock[128];
    snprintf(n_shm,  sizeof(n_shm),  "wfg_shm_%s", name);
    snprintf(n_lock, sizeof(n_lock), "wfg_lck_%s", name);

    if (ipc_shm_open(&wfg->shm, n_shm, sizeof(wfg_shm_t)) != 0) return -1;
    wfg_shm_t *g = (wfg_shm_t *)wfg->shm.addr;
    if (g->magic != WFG_MAGIC) {
        ipc_shm_close(&wfg->shm);
        errno = EINVAL;
        return -1;
    }
    wfg->graph_lock = ipc_sem_open_existing(backend, n_lock);
    if (!wfg->graph_lock) {
        ipc_shm_close(&wfg->shm);
        return -1;
    }
    return 0;
}

void ipc_wfg_close(ipc_wfg_t *wfg) {
    if (!wfg) return;
    ipc_sem_close(wfg->graph_lock);
    wfg->graph_lock = NULL;
    ipc_shm_close(&wfg->shm);
}

void ipc_wfg_destroy(ipc_wfg_t *wfg) {
    if (!wfg) return;
    ipc_sem_destroy(wfg->graph_lock);
    wfg->graph_lock = NULL;
    ipc_shm_destroy(&wfg->shm);
}

static void wfg_lock(ipc_wfg_t *wfg) {
    while (ipc_sem_wait(wfg->graph_lock) == -1 && errno == EINTR) {}
}

static void wfg_unlock(ipc_wfg_t *wfg) {
    ipc_sem_post(wfg->graph_lock);
}

int ipc_wfg_register_proc(ipc_wfg_t *wfg, pid_t pid, const char *label) {
    if (!wfg || !wfg->shm.addr) return -1;
    wfg_shm_t *g = (wfg_shm_t *)wfg->shm.addr;
    wfg_lock(wfg);
    int idx = -1;
    if (g->num_procs < WFG_MAX_PROCS) {
        idx = g->num_procs++;
        g->proc_pids[idx] = pid;
        g->proc_waiting[idx] = -1;
        snprintf(g->proc_labels[idx], sizeof(g->proc_labels[idx]), "%s",
                 label ? label : "Proc");
    }
    wfg_unlock(wfg);
    return idx;
}

void ipc_wfg_on_wait_start(ipc_wfg_t *wfg, int proc_idx, int sem_idx) {
    if (!wfg || proc_idx < 0 || proc_idx >= WFG_MAX_PROCS) return;
    wfg_shm_t *g = (wfg_shm_t *)wfg->shm.addr;
    wfg_lock(wfg);
    g->proc_waiting[proc_idx] = sem_idx;
    wfg_unlock(wfg);
}

void ipc_wfg_on_acquired(ipc_wfg_t *wfg, int proc_idx, int sem_idx) {
    if (!wfg || proc_idx < 0 || sem_idx < 0 || sem_idx >= WFG_MAX_SEMS) return;
    wfg_shm_t *g = (wfg_shm_t *)wfg->shm.addr;
    wfg_lock(wfg);
    if (g->proc_waiting[proc_idx] == sem_idx) {
        g->proc_waiting[proc_idx] = -1;
    }
    g->sem_owner[sem_idx] = proc_idx;
    wfg_unlock(wfg);
}

void ipc_wfg_on_wait_abort(ipc_wfg_t *wfg, int proc_idx) {
    if (!wfg || proc_idx < 0 || proc_idx >= WFG_MAX_PROCS) return;
    wfg_shm_t *g = (wfg_shm_t *)wfg->shm.addr;
    wfg_lock(wfg);
    g->proc_waiting[proc_idx] = -1;
    wfg_unlock(wfg);
}

void ipc_wfg_on_released(ipc_wfg_t *wfg, int proc_idx, int sem_idx) {
    if (!wfg || sem_idx < 0 || sem_idx >= WFG_MAX_SEMS) return;
    wfg_shm_t *g = (wfg_shm_t *)wfg->shm.addr;
    wfg_lock(wfg);
    if (g->sem_owner[sem_idx] == proc_idx) {
        g->sem_owner[sem_idx] = -1;
    }
    wfg_unlock(wfg);
}

int ipc_wfg_detect_cycle(ipc_wfg_t *wfg, wfg_cycle_t *out) {
    if (!wfg || !wfg->shm.addr || !out) { errno = EINVAL; return -1; }
    memset(out, 0, sizeof(*out));
    out->victim_proc_idx = -1;

    wfg_shm_t snap;
    wfg_lock(wfg);
    snap = *(wfg_shm_t *)wfg->shm.addr;
    wfg_unlock(wfg);

    /*
     * Since each blocked process waits on at most 1 semaphore and each binary
     * semaphore has at most 1 owner, out-degree <= 1: walk chains from each
     * unvisited process to detect any cycle in O(V) time!
     */
    int state[WFG_MAX_PROCS] = {0}; /* 0=unvisited, 1=visiting, 2=done */
    int path[WFG_MAX_PROCS];

    for (int start = 0; start < snap.num_procs; start++) {
        if (state[start] != 0) continue;

        int cur = start;
        int depth = 0;
        while (cur >= 0 && cur < snap.num_procs && state[cur] == 0) {
            state[cur] = 1;
            path[depth++] = cur;
            int wsem = snap.proc_waiting[cur];
            if (wsem < 0 || wsem >= snap.num_sems) {
                cur = -1;
                break;
            }
            cur = snap.sem_owner[wsem];
        }

        if (cur >= 0 && cur < snap.num_procs && state[cur] == 1) {
            /* Found a Wait-For cycle starting at `cur`! */
            int cstart = 0;
            while (cstart < depth && path[cstart] != cur) cstart++;

            out->found = true;
            out->len = depth - cstart;
            pid_t max_pid = -1;
            for (int k = 0; k < out->len; k++) {
                int p = path[cstart + k];
                out->proc_idx[k] = p;
                out->sem_idx[k] = snap.proc_waiting[p];
                out->pids[k] = snap.proc_pids[p];
                /* Select youngest (highest-PID) process as deadlock victim (PostgreSQL policy) */
                if (snap.proc_pids[p] > max_pid) {
                    max_pid = snap.proc_pids[p];
                    out->victim_proc_idx = p;
                    out->victim_pid = snap.proc_pids[p];
                }
            }
            return 1;
        }

        for (int k = 0; k < depth; k++) {
            state[path[k]] = 2;
        }
    }
    return 0;
}

void ipc_wfg_format_cycle(ipc_wfg_t *wfg, const wfg_cycle_t *cyc, char *out, size_t cap) {
    if (!wfg || !cyc || !cyc->found || !out || cap == 0) return;
    wfg_shm_t snap;
    wfg_lock(wfg);
    snap = *(wfg_shm_t *)wfg->shm.addr;
    wfg_unlock(wfg);

    size_t pos = 0;
    for (int i = 0; i < cyc->len && pos + 64 < cap; i++) {
        int p = cyc->proc_idx[i];
        int s = cyc->sem_idx[i];
        pos += (size_t)snprintf(out + pos, cap - pos, "%s(PID %d) --waits--> [%s] --held-by--> ",
                                snap.proc_labels[p], (int)snap.proc_pids[p], snap.sem_names[s]);
    }
    if (cyc->len > 0 && pos + 40 < cap) {
        int p0 = cyc->proc_idx[0];
        snprintf(out + pos, cap - pos, "%s(PID %d)", snap.proc_labels[p0], (int)snap.proc_pids[p0]);
    }
}
