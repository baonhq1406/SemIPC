#ifndef SEM_IPC_TRACE_H
#define SEM_IPC_TRACE_H

#include "ipc_sem.h"

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define IPC_TRACE_CAP   2048U
#define IPC_TRACE_MAGIC 0x54524345U

typedef enum {
    TRACE_WAIT_ENTER = 0,
    TRACE_WAIT_ACQUIRED,
    TRACE_WAIT_TIMEOUT,
    TRACE_POST,
    TRACE_CS_ENTER,
    TRACE_CS_EXIT,
    TRACE_CRASH_KILL,
    TRACE_UNDO_RECOVER
} ipc_trace_kind_t;

typedef struct {
    uint64_t ts_ns;      /* Monotonic ns offset from trace session start */
    pid_t pid;
    int32_t sem_val;
    uint16_t worker_idx;
    uint8_t kind;
    uint8_t _pad;
    char role[16];
    char sem_name[24];
} ipc_trace_event_t;

typedef struct {
    uint32_t magic;
    uint64_t start_ns;
    char session_name[64];
    atomic_uint_fast64_t seq;
    ipc_trace_event_t events[IPC_TRACE_CAP];
} ipc_trace_shm_t;

typedef struct {
    ipc_shm_t shm;
    ipc_trace_shm_t *buf;
    bool owner;
} ipc_trace_t;

int ipc_trace_create(ipc_trace_t *tr, const char *logical_name, const char *session_label);
int ipc_trace_open(ipc_trace_t *tr, const char *logical_name);
void ipc_trace_record(ipc_trace_t *tr, ipc_trace_kind_t kind, uint16_t worker_idx,
                      const char *role, const char *sem_name, int32_t sem_val);
void ipc_trace_close(ipc_trace_t *tr);
void ipc_trace_destroy(ipc_trace_t *tr);

const char *ipc_trace_kind_str(ipc_trace_kind_t kind);

/* Export Chrome Trace Event Format JSON (viewable in chrome://tracing & ui.perfetto.dev) */
int ipc_trace_export_chrome_json(const ipc_trace_t *tr, const char *filepath);

/* Serialize latest events into compact JSON for Web Dashboard live Gantt timeline */
int ipc_trace_format_web_json(const ipc_trace_t *tr, char *out, size_t out_cap, size_t max_events);

#endif /* SEM_IPC_TRACE_H */
