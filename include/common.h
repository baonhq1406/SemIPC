#ifndef SEM_IPC_COMMON_H
#define SEM_IPC_COMMON_H

#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define LTHT_PREFIX "ltht_sem_"
#define LTHT_FTOK_DIR "/tmp"

/* Monotonic high-resolution timestamp in nanoseconds */
uint64_t ipc_now_ns(void);

/* Monotonic timestamp in milliseconds */
uint64_t ipc_now_ms(void);

/* Sleep for milliseconds, automatically resuming on EINTR unless interrupted flag set */
void ipc_sleep_ms(uint64_t ms);

/* Sleep for microseconds */
void ipc_sleep_us(uint64_t us);

/* Compute absolute CLOCK_REALTIME timespec for sem_timedwait */
void ipc_abs_realtime_after_ms(uint64_t timeout_ms, struct timespec *out);

/* Compute relative timespec for semtimedop / futex */
void ipc_rel_timespec_from_ms(uint64_t timeout_ms, struct timespec *out);

/* Deterministic FNV-1a 32-bit hash for deriving unique ftok proj_id / paths */
uint32_t ipc_hash_str(const char *s);

/* Ensure an ftok backing file exists for a logical name and return its key_t */
key_t ipc_make_ftok_key(const char *logical_name, char *path_out, size_t path_cap);

/* Remove ftok backing file if created */
void ipc_remove_ftok_file(const char *logical_name);

/* Simple deterministic per-process xorshift32 PRNG */
uint32_t ipc_rand_next(uint32_t *state);

/* Install graceful SIGINT/SIGTERM handler setting a volatile flag */
void ipc_install_stop_handler(volatile sig_atomic_t *flag_ptr);

#endif /* SEM_IPC_COMMON_H */
