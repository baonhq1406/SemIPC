#ifndef SEM_IPC_COMMON_H
#define SEM_IPC_COMMON_H

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define LTHT_PREFIX   "ltht_sem_"
#define LTHT_FTOK_DIR "/tmp"

#if defined(__NetBSD__)
#define IPC_OS_NAME "NetBSD"
#define IPC_SHM_DIR "/var/shm"
#elif defined(__linux__)
#define IPC_OS_NAME "Linux"
#define IPC_SHM_DIR "/dev/shm"
#else
#define IPC_OS_NAME "UNIX"
#define IPC_SHM_DIR "/tmp"
#endif

/* High-resolution monotonic timestamps */
uint64_t ipc_now_ns(void);
uint64_t ipc_now_ms(void);

/* EINTR-safe sleep helpers */
void ipc_sleep_ms(uint64_t ms);
void ipc_sleep_us(uint64_t us);

/* Timespec builders for sem_timedwait (CLOCK_REALTIME) & semtimedop (relative) */
void ipc_abs_realtime_after_ms(uint64_t timeout_ms, struct timespec *out);
void ipc_rel_timespec_from_ms(uint64_t timeout_ms, struct timespec *out);

/* Deterministic ftok(3) key creation and cleanup for System V IPC */
key_t ipc_make_ftok_key(const char *logical_name);
void  ipc_remove_ftok_file(const char *logical_name);

/* Format a sanitized POSIX IPC object name ("/<prefix><name>") */
void ipc_format_posix_name(const char *prefix, const char *logical_name,
                           char *out, size_t cap);

/* Simple per-process xorshift32 PRNG */
uint32_t ipc_rand_next(uint32_t *state);

#endif /* SEM_IPC_COMMON_H */
