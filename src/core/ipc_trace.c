#include "ipc_trace.h"
#include "common.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

const char *ipc_trace_kind_str(ipc_trace_kind_t kind) {
    switch (kind) {
        case TRACE_WAIT_ENTER:    return "WAIT_ENTER";
        case TRACE_WAIT_ACQUIRED: return "WAIT_ACQUIRED";
        case TRACE_WAIT_TIMEOUT:  return "WAIT_TIMEOUT";
        case TRACE_POST:          return "POST";
        case TRACE_CS_ENTER:      return "CS_ENTER";
        case TRACE_CS_EXIT:       return "CS_EXIT";
        case TRACE_CRASH_KILL:    return "CRASH_KILL";
        case TRACE_UNDO_RECOVER:  return "UNDO_RECOVER";
        default:                  return "UNKNOWN";
    }
}

int ipc_trace_create(ipc_trace_t *tr, const char *logical_name, const char *session_label) {
    if (!tr || !logical_name) { errno = EINVAL; return -1; }
    memset(tr, 0, sizeof(*tr));
    char shm_n[128];
    snprintf(shm_n, sizeof(shm_n), "trace_%s", logical_name);
    if (ipc_shm_create(&tr->shm, shm_n, sizeof(ipc_trace_shm_t)) != 0) return -1;

    tr->buf = (ipc_trace_shm_t *)tr->shm.addr;
    tr->buf->magic = IPC_TRACE_MAGIC;
    tr->buf->start_ns = ipc_now_ns();
    snprintf(tr->buf->session_name, sizeof(tr->buf->session_name), "%s",
             session_label ? session_label : logical_name);
    atomic_init(&tr->buf->seq, 0);
    tr->owner = true;
    return 0;
}

int ipc_trace_open(ipc_trace_t *tr, const char *logical_name) {
    if (!tr || !logical_name) { errno = EINVAL; return -1; }
    memset(tr, 0, sizeof(*tr));
    char shm_n[128];
    snprintf(shm_n, sizeof(shm_n), "trace_%s", logical_name);
    if (ipc_shm_open(&tr->shm, shm_n, sizeof(ipc_trace_shm_t)) != 0) return -1;

    tr->buf = (ipc_trace_shm_t *)tr->shm.addr;
    if (tr->buf->magic != IPC_TRACE_MAGIC) {
        ipc_shm_close(&tr->shm);
        tr->buf = NULL;
        errno = EINVAL;
        return -1;
    }
    tr->owner = false;
    return 0;
}

void ipc_trace_record(ipc_trace_t *tr, ipc_trace_kind_t kind, uint16_t worker_idx,
                      const char *role, const char *sem_name, int32_t sem_val) {
    if (!tr || !tr->buf) return;
    uint64_t idx = atomic_fetch_add_explicit(&tr->buf->seq, 1, memory_order_relaxed);
    ipc_trace_event_t *ev = &tr->buf->events[idx % IPC_TRACE_CAP];
    uint64_t now = ipc_now_ns();
    ev->ts_ns = (now >= tr->buf->start_ns) ? (now - tr->buf->start_ns) : 0;
    ev->pid = getpid();
    ev->sem_val = sem_val;
    ev->worker_idx = worker_idx;
    ev->kind = (uint8_t)kind;
    snprintf(ev->role, sizeof(ev->role), "%s", role ? role : "proc");
    snprintf(ev->sem_name, sizeof(ev->sem_name), "%s", sem_name ? sem_name : "sem");
}

void ipc_trace_close(ipc_trace_t *tr) {
    if (!tr) return;
    ipc_shm_close(&tr->shm);
    tr->buf = NULL;
}

void ipc_trace_destroy(ipc_trace_t *tr) {
    if (!tr) return;
    ipc_shm_destroy(&tr->shm);
    tr->buf = NULL;
}

static char chrome_phase_for_kind(ipc_trace_kind_t k) {
    switch (k) {
        case TRACE_WAIT_ENTER:    return 'B'; /* Begin waiting */
        case TRACE_WAIT_ACQUIRED: return 'E'; /* End waiting */
        case TRACE_CS_ENTER:      return 'B';
        case TRACE_CS_EXIT:       return 'E';
        default:                  return 'i'; /* Instant event */
    }
}

int ipc_trace_export_chrome_json(const ipc_trace_t *tr, const char *filepath) {
    if (!tr || !tr->buf || !filepath) { errno = EINVAL; return -1; }
    FILE *fp = fopen(filepath, "w");
    if (!fp) return -1;

    uint64_t total = atomic_load_explicit(&tr->buf->seq, memory_order_acquire);
    uint64_t count = total < IPC_TRACE_CAP ? total : IPC_TRACE_CAP;
    uint64_t start = total > IPC_TRACE_CAP ? (total - IPC_TRACE_CAP) : 0;

    fprintf(fp, "{\n  \"displayTimeUnit\": \"ms\",\n  \"metadata\": {\"session\": \"%s\"},\n  \"traceEvents\": [\n",
            tr->buf->session_name);

    for (uint64_t i = 0; i < count; i++) {
        const ipc_trace_event_t *ev = &tr->buf->events[(start + i) % IPC_TRACE_CAP];
        ipc_trace_kind_t k = (ipc_trace_kind_t)ev->kind;
        char ph = chrome_phase_for_kind(k);
        double ts_us = (double)ev->ts_ns / 1000.0;
        const char *cat = (k == TRACE_CS_ENTER || k == TRACE_CS_EXIT) ? "critical_section" : "semaphore";
        const char *ev_name = (k == TRACE_WAIT_ENTER || k == TRACE_WAIT_ACQUIRED) ? "sem_wait"
                            : (k == TRACE_CS_ENTER || k == TRACE_CS_EXIT) ? "critical_section"
                            : ipc_trace_kind_str(k);

        fprintf(fp,
                "    {\"name\":\"%s:%s\",\"cat\":\"%s\",\"ph\":\"%c\",\"ts\":%.3f,"
                "\"pid\":%d,\"tid\":%u,\"args\":{\"role\":\"%s\",\"sem\":\"%s\",\"val\":%d}}%s\n",
                ev_name, ev->sem_name, cat, ph, ts_us,
                (int)ev->pid, (unsigned int)ev->worker_idx,
                ev->role, ev->sem_name, (int)ev->sem_val,
                (i + 1 < count) ? "," : "");
    }
    fprintf(fp, "  ]\n}\n");
    fclose(fp);
    return 0;
}

int ipc_trace_format_web_json(const ipc_trace_t *tr, char *out, size_t out_cap, size_t max_events) {
    if (!tr || !tr->buf || !out || out_cap < 64) { errno = EINVAL; return -1; }

    uint64_t total = atomic_load_explicit(&tr->buf->seq, memory_order_acquire);
    uint64_t avail = total < IPC_TRACE_CAP ? total : IPC_TRACE_CAP;
    if (max_events > 0 && avail > max_events) avail = max_events;
    uint64_t start = total - avail;

    size_t pos = 0;
    pos += (size_t)snprintf(out + pos, out_cap - pos,
                            "{\"session\":\"%s\",\"total\":%llu,\"events\":[",
                            tr->buf->session_name, (unsigned long long)total);

    for (uint64_t i = 0; i < avail; i++) {
        if (pos + 160 >= out_cap) break;
        const ipc_trace_event_t *ev = &tr->buf->events[(start + i) % IPC_TRACE_CAP];
        pos += (size_t)snprintf(out + pos, out_cap - pos,
                                "%s{\"ts_us\":%.1f,\"pid\":%d,\"wid\":%u,\"kind\":\"%s\","
                                "\"role\":\"%s\",\"sem\":\"%s\",\"val\":%d}",
                                (i > 0) ? "," : "",
                                (double)ev->ts_ns / 1000.0,
                                (int)ev->pid, (unsigned int)ev->worker_idx,
                                ipc_trace_kind_str((ipc_trace_kind_t)ev->kind),
                                ev->role, ev->sem_name, (int)ev->sem_val);
    }

    if (pos + 3 < out_cap) {
        pos += (size_t)snprintf(out + pos, out_cap - pos, "]}");
    }
    return (int)pos;
}
