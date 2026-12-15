/*
 * Demo 5: Multi-Process Sleeping Barber Problem
 *
 * Classic 3-Semaphore IPC Protocol:
 *   - customers (counting, init = 0): wakes sleeping barber when a customer sits
 *   - barbers   (counting, init = 0): signals waiting customer that chair is ready
 *   - mutex     (binary,   init = 1): guards shared waiting-room chairs & counters
 */

#include "common.h"
#include "ipc_sem.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_CHAIRS 12

typedef struct {
    int num_chairs;
    int waiting;
    int head;
    int tail;
    int chairs[MAX_CHAIRS];
    int shop_closing;
    int served_count;
    int balked_count;
    int invariant_violations;
} barber_shm_t;

static void run_barber(barber_shm_t *shm, ipc_backend_t backend,
                       const char *n_cust, const char *n_barb, const char *n_mtx,
                       int cut_ms, bool verbose) {
    ipc_sem_t *sem_cust = ipc_sem_open_existing(backend, n_cust);
    ipc_sem_t *sem_barb = ipc_sem_open_existing(backend, n_barb);
    ipc_sem_t *sem_mtx  = ipc_sem_open_existing(backend, n_mtx);
    if (!sem_cust || !sem_barb || !sem_mtx) _exit(2);

    for (;;) {
        /* Sleep until a customer arrives or shop closes */
        while (ipc_sem_wait(sem_cust) == -1 && errno == EINTR) {}

        while (ipc_sem_wait(sem_mtx) == -1 && errno == EINTR) {}
        if (shm->shop_closing && shm->waiting == 0) {
            ipc_sem_post(sem_mtx);
            break;
        }
        if (shm->waiting <= 0) {
            shm->invariant_violations++;
            ipc_sem_post(sem_mtx);
            continue;
        }

        int cid = shm->chairs[shm->head];
        shm->chairs[shm->head] = 0;
        shm->head = (shm->head + 1) % shm->num_chairs;
        shm->waiting--;

        if (verbose) {
            printf("  [Barber PID %d] Serving Customer #%02d (waiting=%d/%d)\n",
                   (int)getpid(), cid, shm->waiting, shm->num_chairs);
            fflush(stdout);
        }

        ipc_sem_post(sem_barb);
        ipc_sem_post(sem_mtx);

        if (cut_ms > 0) ipc_sleep_ms((uint64_t)cut_ms);

        while (ipc_sem_wait(sem_mtx) == -1 && errno == EINTR) {}
        shm->served_count++;
        ipc_sem_post(sem_mtx);
    }

    ipc_sem_close(sem_cust);
    ipc_sem_close(sem_barb);
    ipc_sem_close(sem_mtx);
    _exit(0);
}

static void run_customer(barber_shm_t *shm, int cid, ipc_backend_t backend,
                         const char *n_cust, const char *n_barb, const char *n_mtx,
                         bool verbose) {
    ipc_sem_t *sem_cust = ipc_sem_open_existing(backend, n_cust);
    ipc_sem_t *sem_barb = ipc_sem_open_existing(backend, n_barb);
    ipc_sem_t *sem_mtx  = ipc_sem_open_existing(backend, n_mtx);
    if (!sem_cust || !sem_barb || !sem_mtx) _exit(2);

    while (ipc_sem_wait(sem_mtx) == -1 && errno == EINTR) {}
    if (shm->waiting < shm->num_chairs) {
        shm->chairs[shm->tail] = cid;
        shm->tail = (shm->tail + 1) % shm->num_chairs;
        shm->waiting++;
        if (shm->waiting > shm->num_chairs) shm->invariant_violations++;

        if (verbose) {
            printf("  [Cust #%02d PID %d] Took waiting chair (%d/%d occupied)\n",
                   cid, (int)getpid(), shm->waiting, shm->num_chairs);
            fflush(stdout);
        }

        ipc_sem_post(sem_cust);
        ipc_sem_post(sem_mtx);

        /* Wait until barber signals chair is ready */
        while (ipc_sem_wait(sem_barb) == -1 && errno == EINTR) {}
    } else {
        shm->balked_count++;
        if (verbose) {
            printf("  [Cust #%02d PID %d] Waiting room FULL (%d/%d) -> left shop\n",
                   cid, (int)getpid(), shm->waiting, shm->num_chairs);
            fflush(stdout);
        }
        ipc_sem_post(sem_mtx);
    }

    ipc_sem_close(sem_cust);
    ipc_sem_close(sem_barb);
    ipc_sem_close(sem_mtx);
    _exit(0);
}

int main(int argc, char **argv) {
    int num_chairs = 3, total_customers = 12;
    int cut_ms = 80, arrival_ms = 35;
    bool verbose = true;
    ipc_backend_t backend = IPC_BACKEND_POSIX_NAMED;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--chairs") == 0 && i + 1 < argc) num_chairs = atoi(argv[++i]);
        else if (strcmp(argv[i], "--customers") == 0 && i + 1 < argc) total_customers = atoi(argv[++i]);
        else if (strcmp(argv[i], "--fast") == 0) { cut_ms = 10; arrival_ms = 4; verbose = false; }
        else if (strcmp(argv[i], "--quiet") == 0) verbose = false;
        else if (strcmp(argv[i], "--backend") == 0 && i + 1 < argc) {
            if (ipc_backend_parse(argv[++i], &backend) != 0) {
                fprintf(stderr, "Invalid backend (use sysv|posix-named|posix-unnamed)\n");
                return 1;
            }
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: %s [--chairs K] [--customers N]\n"
                   "          [--backend sysv|posix-named|posix-unnamed] [--fast]\n",
                   argv[0]);
            return 0;
        }
    }

    if (num_chairs < 1) num_chairs = 1;
    if (num_chairs > MAX_CHAIRS) num_chairs = MAX_CHAIRS;
    if (total_customers < 1) total_customers = 1;
    if (total_customers > 40) total_customers = 40;

    printf("=====================================================================================\n");
    printf(" DEMO 5: MULTI-PROCESS SLEEPING BARBER (%s)\n", IPC_OS_NAME);
    printf(" Backend: %s | Waiting Chairs: %d | Customers: %d\n",
           ipc_backend_name(backend), num_chairs, total_customers);
    printf("=====================================================================================\n\n");

    pid_t me = getpid();
    char n_shm[64], n_cust[64], n_barb[64], n_mtx[64];
    snprintf(n_shm,  sizeof(n_shm),  "barb_shm_%d",  (int)me);
    snprintf(n_cust, sizeof(n_cust), "barb_cust_%d", (int)me);
    snprintf(n_barb, sizeof(n_barb), "barb_barb_%d", (int)me);
    snprintf(n_mtx,  sizeof(n_mtx),  "barb_mtx_%d",  (int)me);

    ipc_shm_t shm_obj;
    if (ipc_shm_create(&shm_obj, n_shm, sizeof(barber_shm_t)) != 0) return 1;
    barber_shm_t *shm = (barber_shm_t *)shm_obj.addr;
    shm->num_chairs = num_chairs;

    ipc_sem_t *sem_cust = ipc_sem_create(backend, n_cust, 0);
    ipc_sem_t *sem_barb = ipc_sem_create(backend, n_barb, 0);
    ipc_sem_t *sem_mtx  = ipc_sem_create(backend, n_mtx,  1);
    if (!sem_cust || !sem_barb || !sem_mtx) {
        ipc_sem_destroy(sem_cust);
        ipc_sem_destroy(sem_barb);
        ipc_sem_destroy(sem_mtx);
        ipc_shm_destroy(&shm_obj);
        return 1;
    }

    pid_t barber_pid = fork();
    if (barber_pid < 0) {
        perror("fork barber");
        ipc_sem_destroy(sem_cust);
        ipc_sem_destroy(sem_barb);
        ipc_sem_destroy(sem_mtx);
        ipc_shm_destroy(&shm_obj);
        return 1;
    }
    if (barber_pid == 0) {
        run_barber(shm, backend, n_cust, n_barb, n_mtx, cut_ms, verbose);
    }

    pid_t cust_pids[40] = {0};
    for (int c = 1; c <= total_customers; c++) {
        cust_pids[c - 1] = fork();
        if (cust_pids[c - 1] < 0) {
            perror("fork customer");
        } else if (cust_pids[c - 1] == 0) {
            run_customer(shm, c, backend, n_cust, n_barb, n_mtx, verbose);
        }
        if (arrival_ms > 0) ipc_sleep_ms((uint64_t)arrival_ms);
    }

    for (int i = 0; i < total_customers; i++) {
        if (cust_pids[i] > 0) waitpid(cust_pids[i], NULL, 0);
    }

    /* Signal barber to close the shop once all waiting customers finish */
    while (ipc_sem_wait(sem_mtx) == -1 && errno == EINTR) {}
    shm->shop_closing = 1;
    ipc_sem_post(sem_mtx);
    ipc_sem_post(sem_cust);
    waitpid(barber_pid, NULL, 0);

    bool ok = (shm->served_count + shm->balked_count == total_customers) &&
              (shm->waiting == 0) &&
              (shm->invariant_violations == 0);

    printf("\nSummary:\n");
    printf("  Served: %d | Balked (Room Full): %d | Total: %d / %d | Violations: %d\n",
           shm->served_count, shm->balked_count,
           shm->served_count + shm->balked_count, total_customers,
           shm->invariant_violations);
    printf("  Verification: %s\n\n", ok ? "PASS" : "FAIL");

    ipc_sem_destroy(sem_cust);
    ipc_sem_destroy(sem_barb);
    ipc_sem_destroy(sem_mtx);
    ipc_shm_destroy(&shm_obj);
    return ok ? 0 : 1;
}
