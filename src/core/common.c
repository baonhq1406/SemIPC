#include "common.h"

#include <fcntl.h>
#include <sys/ipc.h>
#include <sys/stat.h>

static volatile sig_atomic_t *g_stop_flag = NULL;

static void stop_signal_handler(int sig) {
    (void)sig;
    if (g_stop_flag) {
        *g_stop_flag = 1;
    }
}

void ipc_install_stop_handler(volatile sig_atomic_t *flag_ptr) {
    g_stop_flag = flag_ptr;
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = stop_signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* Deliberately NO SA_RESTART so blocking IPC waits interrupt cleanly */
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
}

uint64_t ipc_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

uint64_t ipc_now_ms(void) {
    return ipc_now_ns() / 1000000ULL;
}

void ipc_sleep_ms(uint64_t ms) {
    struct timespec req, rem;
    req.tv_sec = (time_t)(ms / 1000ULL);
    req.tv_nsec = (long)((ms % 1000ULL) * 1000000ULL);
    while (nanosleep(&req, &rem) == -1 && errno == EINTR) {
        if (g_stop_flag && *g_stop_flag) {
            break;
        }
        req = rem;
    }
}

void ipc_sleep_us(uint64_t us) {
    struct timespec req, rem;
    req.tv_sec = (time_t)(us / 1000000ULL);
    req.tv_nsec = (long)((us % 1000000ULL) * 1000ULL);
    while (nanosleep(&req, &rem) == -1 && errno == EINTR) {
        if (g_stop_flag && *g_stop_flag) {
            break;
        }
        req = rem;
    }
}

void ipc_abs_realtime_after_ms(uint64_t timeout_ms, struct timespec *out) {
    clock_gettime(CLOCK_REALTIME, out);
    uint64_t ns = (uint64_t)out->tv_nsec + (timeout_ms % 1000ULL) * 1000000ULL;
    out->tv_sec += (time_t)(timeout_ms / 1000ULL + ns / 1000000000ULL);
    out->tv_nsec = (long)(ns % 1000000000ULL);
}

void ipc_rel_timespec_from_ms(uint64_t timeout_ms, struct timespec *out) {
    out->tv_sec = (time_t)(timeout_ms / 1000ULL);
    out->tv_nsec = (long)((timeout_ms % 1000ULL) * 1000000ULL);
}

uint32_t ipc_hash_str(const char *s) {
    uint32_t h = 2166136261U;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= (uint32_t)(*p);
        h *= 16777619U;
    }
    return h;
}

static void build_ftok_path(const char *logical_name, char *buf, size_t cap) {
    char safe[96];
    size_t j = 0;
    for (size_t i = 0; logical_name[i] != '\0' && j + 1 < sizeof(safe); i++) {
        char c = logical_name[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-') {
            safe[j++] = c;
        } else {
            safe[j++] = '_';
        }
    }
    safe[j] = '\0';
    snprintf(buf, cap, "%s/ltht_sem_ipc_%s.ftok", LTHT_FTOK_DIR, safe);
}

key_t ipc_make_ftok_key(const char *logical_name, char *path_out, size_t path_cap) {
    char path[256];
    build_ftok_path(logical_name, path, sizeof(path));

    int fd = open(path, O_CREAT | O_RDWR, 0666);
    if (fd == -1) {
        return (key_t)-1;
    }
    close(fd);

    if (path_out && path_cap > 0) {
        snprintf(path_out, path_cap, "%s", path);
    }

    int proj_id = (int)((ipc_hash_str(logical_name) % 250U) + 1U);
    return ftok(path, proj_id);
}

void ipc_remove_ftok_file(const char *logical_name) {
    char path[256];
    build_ftok_path(logical_name, path, sizeof(path));
    unlink(path);
}

uint32_t ipc_rand_next(uint32_t *state) {
    uint32_t x = *state;
    if (x == 0) x = 2463534242U;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}
