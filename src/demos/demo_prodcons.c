/*
 * Demo 2: Multi-Process Producer-Consumer Bounded Circular Buffer
 *
 * Classic 3-Semaphore IPC Pattern:
 *   - empty (counting, init = CAP): blocks producers when buffer is full
 *   - full  (counting, init = 0):   blocks consumers when buffer is empty
 *   - mutex (binary,   init = 1):   protects circular buffer indices & slots
 *
 * Uses Poison Pill (item_id = -1) for graceful consumer shutdown and verifies
 * 100% end-to-end data integrity via Sum, XOR, and per-item checksum.
 */

#include "common.h"
#include "ipc_sem.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_BUF_CAP 32

typedef struct {
    int      item_id;   /* -1 = poison pill */
    int      prod_idx;
    uint32_t payload;
    uint32_t checksum;
} slot_t;

typedef struct {
    int      capacity;
    int      head;
    int      tail;
    int      count;
    slot_t   slots[MAX_BUF_CAP];

    uint64_t produced_total;
    uint64_t consumed_total;
    uint64_t sum_produced;
    uint64_t sum_consumed;
    uint64_t xor_produced;
    uint64_t xor_consumed;
    uint64_t checksum_errors;
    uint64_t overflow_errors;
    uint64_t underflow_errors;
} pc_shm_t;

static uint32_t item_checksum(int item_id, int prod_idx, uint32_t payload) {
    uint32_t h = 0x9E3779B9U;
    h ^= (uint32_t)item_id * 2654435761U;
    h ^= (uint32_t)(prod_idx + 1) * 2246822519U;
    h ^= payload * 3266489917U;
    return h ^ (h >> 16);
}

static void run_producer(pc_shm_t *shm, int prod_idx, int items, ipc_backend_t backend,
                         const char *n_empty, const char *n_full, const char *n_mutex,
                         int delay_ms, bool verbose) {
    ipc_sem_t *empty = ipc_sem_open_existing(backend, n_empty);
    ipc_sem_t *full  = ipc_sem_open_existing(backend, n_full);
    ipc_sem_t *mutex = ipc_sem_open_existing(backend, n_mutex);
    if (!empty || !full || !mutex) _exit(2);

    uint32_t rng = (uint32_t)getpid() * 7919U + (uint32_t)prod_idx * 101U;

    for (int k = 1; k <= items; k++) {
        if (delay_ms > 0) ipc_sleep_ms((uint64_t)(ipc_rand_next(&rng) % (uint32_t)delay_ms));

        int item_id      = prod_idx * 10000 + k;
        uint32_t payload = ipc_rand_next(&rng);
        uint32_t csum    = item_checksum(item_id, prod_idx, payload);

        /* Strict lock order: wait(empty) BEFORE wait(mutex) to prevent deadlock */
        while (ipc_sem_wait(empty) == -1 && errno == EINTR) {}
        while (ipc_sem_wait(mutex) == -1 && errno == EINTR) {}

        if (shm->count >= shm->capacity) {
            shm->overflow_errors++;
        } else {
            int pos = shm->tail;
            shm->slots[pos].item_id  = item_id;
            shm->slots[pos].prod_idx = prod_idx;
            shm->slots[pos].payload  = payload;
            shm->slots[pos].checksum = csum;
            shm->tail = (shm->tail + 1) % shm->capacity;
            shm->count++;

            shm->produced_total++;
            shm->sum_produced += payload;
            shm->xor_produced ^= ((uint64_t)item_id << 32) | payload;

            if (verbose) {
                printf("  [Producer-%d | PID %d] PUT item #%d -> slot[%d] (buf=%d/%d)\n",
                       prod_idx + 1, (int)getpid(), item_id, pos, shm->count, shm->capacity);
                fflush(stdout);
            }
        }

        ipc_sem_post(mutex);
        ipc_sem_post(full);
    }

    ipc_sem_close(empty);
    ipc_sem_close(full);
    ipc_sem_close(mutex);
    _exit(0);
}

static void run_consumer(pc_shm_t *shm, int cons_idx, ipc_backend_t backend,
                         const char *n_empty, const char *n_full, const char *n_mutex,
                         int delay_ms, bool verbose) {
    ipc_sem_t *empty = ipc_sem_open_existing(backend, n_empty);
    ipc_sem_t *full  = ipc_sem_open_existing(backend, n_full);
    ipc_sem_t *mutex = ipc_sem_open_existing(backend, n_mutex);
    if (!empty || !full || !mutex) _exit(2);

    uint32_t rng = (uint32_t)getpid() * 65537U + (uint32_t)cons_idx * 37U;

    for (;;) {
        /* Strict lock order: wait(full) BEFORE wait(mutex) */
        while (ipc_sem_wait(full) == -1 && errno == EINTR) {}
        while (ipc_sem_wait(mutex) == -1 && errno == EINTR) {}

        slot_t taken = {0};
        if (shm->count <= 0) {
            shm->underflow_errors++;
        } else {
            int pos = shm->head;
            taken = shm->slots[pos];
            shm->head = (shm->head + 1) % shm->capacity;
            shm->count--;

            if (taken.item_id >= 0) {
                if (item_checksum(taken.item_id, taken.prod_idx, taken.payload) != taken.checksum) {
                    shm->checksum_errors++;
                }
                shm->consumed_total++;
                shm->sum_consumed += taken.payload;
                shm->xor_consumed ^= ((uint64_t)taken.item_id << 32) | taken.payload;

                if (verbose) {
                    printf("  [Consumer-%d | PID %d] GET item #%d <- slot[%d] (buf=%d/%d)\n",
                           cons_idx + 1, (int)getpid(), taken.item_id, pos, shm->count, shm->capacity);
                    fflush(stdout);
                }
            }
        }

        ipc_sem_post(mutex);
        ipc_sem_post(empty);

        if (taken.item_id < 0) {
            if (verbose) {
                printf("  [Consumer-%d | PID %d] Received Poison Pill (-1) -> exiting cleanly\n",
                       cons_idx + 1, (int)getpid());
                fflush(stdout);
            }
            break;
        }
        if (delay_ms > 0) ipc_sleep_ms((uint64_t)(ipc_rand_next(&rng) % (uint32_t)delay_ms));
    }

    ipc_sem_close(empty);
    ipc_sem_close(full);
    ipc_sem_close(mutex);
    _exit(0);
}

int main(int argc, char **argv) {
    int n_prod = 2, n_cons = 2, buf_cap = 6, items_per_prod = 25;
    int delay_ms = 20;
    bool verbose = false;
    ipc_backend_t backend = IPC_BACKEND_POSIX_NAMED;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--producers") == 0 && i + 1 < argc) n_prod = atoi(argv[++i]);
        else if (strcmp(argv[i], "--consumers") == 0 && i + 1 < argc) n_cons = atoi(argv[++i]);
        else if (strcmp(argv[i], "--bufsize") == 0 && i + 1 < argc) buf_cap = atoi(argv[++i]);
        else if (strcmp(argv[i], "--items") == 0 && i + 1 < argc) items_per_prod = atoi(argv[++i]);
        else if (strcmp(argv[i], "--fast") == 0) delay_ms = 0;
        else if (strcmp(argv[i], "--verbose") == 0) verbose = true;
        else if (strcmp(argv[i], "--backend") == 0 && i + 1 < argc) {
            if (ipc_backend_parse(argv[++i], &backend) != 0) {
                fprintf(stderr, "Invalid backend (use sysv|posix-named|posix-unnamed)\n");
                return 1;
            }
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: %s [--producers P] [--consumers C] [--bufsize B] [--items N]\n"
                   "          [--backend sysv|posix-named|posix-unnamed] [--fast] [--verbose]\n", argv[0]);
            return 0;
        }
    }

    if (n_prod < 1) n_prod = 1;
    if (n_prod > 8) n_prod = 8;
    if (n_cons < 1) n_cons = 1;
    if (n_cons > 8) n_cons = 8;
    if (buf_cap < 2) buf_cap = 2;
    if (buf_cap > MAX_BUF_CAP) buf_cap = MAX_BUF_CAP;
    if (items_per_prod < 1) items_per_prod = 1;

    printf("=====================================================================================\n");
    printf(" DEMO 2: PRODUCER-CONSUMER BOUNDED RING BUFFER (%s)\n", IPC_OS_NAME);
    printf(" Backend: %s | %dP/%dC | Buffer: %d slots | Total items: %d\n",
           ipc_backend_name(backend), n_prod, n_cons, buf_cap, n_prod * items_per_prod);
    printf("=====================================================================================\n\n");

    pid_t me = getpid();
    char n_shm[64], n_empty[64], n_full[64], n_mutex[64];
    snprintf(n_shm,   sizeof(n_shm),   "pc_shm_%d",   (int)me);
    snprintf(n_empty, sizeof(n_empty), "pc_empty_%d", (int)me);
    snprintf(n_full,  sizeof(n_full),  "pc_full_%d",  (int)me);
    snprintf(n_mutex, sizeof(n_mutex), "pc_mutex_%d", (int)me);

    ipc_shm_t shm_obj;
    if (ipc_shm_create(&shm_obj, n_shm, sizeof(pc_shm_t)) != 0) { perror("ipc_shm_create"); return 1; }
    pc_shm_t *shm = (pc_shm_t *)shm_obj.addr;
    shm->capacity = buf_cap;

    ipc_sem_t *sem_empty = ipc_sem_create(backend, n_empty, (unsigned int)buf_cap);
    ipc_sem_t *sem_full  = ipc_sem_create(backend, n_full,  0);
    ipc_sem_t *sem_mutex = ipc_sem_create(backend, n_mutex, 1);
    if (!sem_empty || !sem_full || !sem_mutex) {
        perror("ipc_sem_create");
        ipc_sem_destroy(sem_empty);
        ipc_sem_destroy(sem_full);
        ipc_sem_destroy(sem_mutex);
        ipc_shm_destroy(&shm_obj);
        return 1;
    }

    uint64_t t0 = ipc_now_ns();
    pid_t prod_pids[8] = {0}, cons_pids[8] = {0};

    for (int i = 0; i < n_prod; i++) {
        prod_pids[i] = fork();
        if (prod_pids[i] < 0) {
            perror("fork producer");
        } else if (prod_pids[i] == 0) {
            run_producer(shm, i, items_per_prod, backend, n_empty, n_full, n_mutex, delay_ms, verbose);
        }
    }
    for (int i = 0; i < n_cons; i++) {
        cons_pids[i] = fork();
        if (cons_pids[i] < 0) {
            perror("fork consumer");
        } else if (cons_pids[i] == 0) {
            run_consumer(shm, i, backend, n_empty, n_full, n_mutex, delay_ms, verbose);
        }
    }

    /* Wait for all producers, then inject 1 Poison Pill per consumer */
    for (int i = 0; i < n_prod; i++) {
        if (prod_pids[i] > 0) waitpid(prod_pids[i], NULL, 0);
    }
    for (int i = 0; i < n_cons; i++) {
        while (ipc_sem_wait(sem_empty) == -1 && errno == EINTR) {}
        while (ipc_sem_wait(sem_mutex) == -1 && errno == EINTR) {}
        shm->slots[shm->tail].item_id = -1;
        shm->tail = (shm->tail + 1) % shm->capacity;
        shm->count++;
        ipc_sem_post(sem_mutex);
        ipc_sem_post(sem_full);
    }
    for (int i = 0; i < n_cons; i++) {
        if (cons_pids[i] > 0) waitpid(cons_pids[i], NULL, 0);
    }

    double elapsed_ms = (double)(ipc_now_ns() - t0) / 1e6;
    uint64_t target = (uint64_t)n_prod * (uint64_t)items_per_prod;
    bool ok = (shm->produced_total == target) &&
              (shm->consumed_total == target) &&
              (shm->sum_produced == shm->sum_consumed) &&
              (shm->xor_produced == shm->xor_consumed) &&
              (shm->checksum_errors == 0) &&
              (shm->overflow_errors == 0) &&
              (shm->underflow_errors == 0);

    printf("Results (%.2f ms):\n", elapsed_ms);
    printf("  Produced / Consumed : %llu / %llu (target %llu)\n",
           (unsigned long long)shm->produced_total,
           (unsigned long long)shm->consumed_total,
           (unsigned long long)target);
    printf("  Payload Sum Match   : %s (0x%llx == 0x%llx)\n",
           shm->sum_produced == shm->sum_consumed ? "YES" : "NO",
           (unsigned long long)shm->sum_produced,
           (unsigned long long)shm->sum_consumed);
    printf("  Item XOR Match      : %s (0x%llx == 0x%llx)\n",
           shm->xor_produced == shm->xor_consumed ? "YES" : "NO",
           (unsigned long long)shm->xor_produced,
           (unsigned long long)shm->xor_consumed);
    printf("  Errors (CS/Ov/Un)   : %llu / %llu / %llu\n",
           (unsigned long long)shm->checksum_errors,
           (unsigned long long)shm->overflow_errors,
           (unsigned long long)shm->underflow_errors);
    printf("  Verification        : %s\n\n", ok ? "PASS" : "FAIL");

    ipc_sem_destroy(sem_empty);
    ipc_sem_destroy(sem_full);
    ipc_sem_destroy(sem_mutex);
    ipc_shm_destroy(&shm_obj);
    return ok ? 0 : 1;
}
