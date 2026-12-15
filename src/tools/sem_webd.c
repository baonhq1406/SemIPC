/*
 * sem_webd — Pure-C Embedded HTTP/1.1 Server & Live IPC Telemetry Dashboard
 *
 * Zero external runtime dependencies (pure C11 + POSIX sockets + libsemipc).
 * Serves web/index.html and exposes live kernel & cluster JSON APIs:
 *   GET  /                       -> Interactive Web Dashboard (100% offline-capable)
 *   GET  /logo.svg               -> Minimalist Semaphore Signal Gate SVG logo
 *   GET  /api/inspect            -> Live Linux kernel SysV SEM_INFO/SEM_STAT + /dev/shm
 *   GET  /api/benchmarks         -> Benchmark summary + 2/4/8/12 proc scaling JSON
 *   GET  /api/cluster            -> Live sem_jobd shared-memory telemetry + SEM_UNDO leases
 *   GET  /api/trace              -> Live nanosecond ipc_trace events for Gantt Timeline
 *   GET  /api/trace/download     -> Download Chrome / Perfetto JSON trace file
 *   POST /api/cluster/start      -> Launch managed sem_jobd cluster (--name web)
 *   POST /api/cluster/stop       -> Gracefully stop managed sem_jobd cluster
 *   POST /api/cluster/submit     -> Submit job or burst to managed cluster
 *   POST /api/cluster/kill       -> Send SIGKILL (-9) to a worker slot (tests SEM_UNDO!)
 *   POST /api/demo/run           -> Run any demo/test/bench asynchronously
 *   GET  /api/demo/status        -> Poll live streaming output of running demo
 */

#include "common.h"
#include "futex_sem.h"
#include "ipc_sem.h"
#include "ipc_trace.h"
#include "job_cluster.h"
#include "sem_primitives.h"
#include "sysv_sem.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define DEMO_OUT_CAP   (64 * 1024)
#define HTTP_RESP_CAP  (192 * 1024)
#define CLUSTER_NAME   "web"
#define DEFAULT_PORT   8787

static volatile sig_atomic_t g_stop = 0;

/* Managed Demo Runner State */
static pthread_mutex_t g_demo_mtx = PTHREAD_MUTEX_INITIALIZER;
static bool g_demo_running = false;
static int g_demo_exit_code = 0;
static char g_demo_name[64] = "";
static char g_demo_cmd[256] = "";
static char g_demo_output[DEMO_OUT_CAP];
static size_t g_demo_out_len = 0;

/* Managed sem_jobd child PID */
static pthread_mutex_t g_cluster_mtx = PTHREAD_MUTEX_INITIALIZER;
static pid_t g_jobd_pid = 0;

/* Preserve SGR ANSI color escapes so browser renders rich colored terminal output */
static void append_raw_output(const char *src, size_t n) {
    pthread_mutex_lock(&g_demo_mtx);
    for (size_t i = 0; i < n && g_demo_out_len + 1 < DEMO_OUT_CAP; i++) {
        char c = src[i];
        if (c == '\r') continue;
        g_demo_output[g_demo_out_len++] = c;
    }
    g_demo_output[g_demo_out_len] = '\0';
    pthread_mutex_unlock(&g_demo_mtx);
}

static void *demo_runner_thread(void *arg) {
    char *cmd = (char *)arg;
    FILE *fp = popen(cmd, "r");
    int code = -1;
    if (fp) {
        char buf[1024];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) {
            append_raw_output(buf, n);
        }
        int status = pclose(fp);
        code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    } else {
        append_raw_output("Failed to launch command.\n", 26);
    }

    pthread_mutex_lock(&g_demo_mtx);
    g_demo_exit_code = code;
    g_demo_running = false;
    pthread_mutex_unlock(&g_demo_mtx);
    free(cmd);
    return NULL;
}

static size_t json_escape_append(char *dst, size_t cap, size_t pos, const char *src) {
    if (!src) return pos;
    for (const unsigned char *p = (const unsigned char *)src; *p && pos + 8 < cap; p++) {
        switch (*p) {
            case '"':  dst[pos++] = '\\'; dst[pos++] = '"';  break;
            case '\\': dst[pos++] = '\\'; dst[pos++] = '\\'; break;
            case '\n': dst[pos++] = '\\'; dst[pos++] = 'n';  break;
            case '\r': dst[pos++] = '\\'; dst[pos++] = 'r';  break;
            case '\t': dst[pos++] = '\\'; dst[pos++] = 't';  break;
            default:
                if (*p < 0x20) {
                    pos += (size_t)snprintf(dst + pos, cap - pos, "\\u%04x", (unsigned int)*p);
                } else {
                    dst[pos++] = (char)*p;
                }
                break;
        }
    }
    dst[pos] = '\0';
    return pos;
}

static void send_all(int fd, const char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (n <= 0) break;
        sent += (size_t)n;
    }
}

static void send_http(int fd, int status, const char *status_text,
                      const char *content_type, const char *body, size_t body_len) {
    char hdr[512];
    int hlen = snprintf(hdr, sizeof(hdr),
                        "HTTP/1.1 %d %s\r\n"
                        "Content-Type: %s\r\n"
                        "Content-Length: %zu\r\n"
                        "Cache-Control: no-store\r\n"
                        "Access-Control-Allow-Origin: *\r\n"
                        "Connection: close\r\n\r\n",
                        status, status_text, content_type, body_len);
    send_all(fd, hdr, (size_t)hlen);
    if (body && body_len > 0) {
        send_all(fd, body, body_len);
    }
}

static const char *http_status_text(int status) {
    switch (status) {
        case 200: return "OK";
        case 400: return "Bad Request";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 409: return "Conflict";
        case 500: return "Internal Server Error";
        default:  return "Error";
    }
}

static void send_json(int fd, int status, const char *json) {
    send_http(fd, status, http_status_text(status),
              "application/json; charset=utf-8", json, strlen(json));
}

static bool get_query_param(const char *query, const char *key, char *out, size_t out_cap) {
    if (!query || !key || !out || out_cap == 0) return false;
    size_t klen = strlen(key);
    const char *p = query;
    while (*p) {
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            p += klen + 1;
            size_t j = 0;
            while (*p && *p != '&' && j + 1 < out_cap) {
                char c = *p++;
                if (isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.') {
                    out[j++] = c;
                }
            }
            out[j] = '\0';
            return true;
        }
        p = strchr(p, '&');
        if (!p) break;
        p++;
    }
    return false;
}

static void handle_api_inspect(int fd) {
    char *buf = malloc(HTTP_RESP_CAP);
    if (!buf) { send_json(fd, 500, "{\"error\":\"oom\"}"); return; }
    size_t pos = 0;

    struct seminfo info;
    memset(&info, 0, sizeof(info));
    union sysv_semun arg;
    arg.__buf = &info;
    int maxid = semctl(0, 0, SEM_INFO, arg);

    pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos,
                            "{\"sysv_limits\":{\"semmni\":%d,\"semmns\":%d,\"semmsl\":%d,\"active_sets\":%d,\"active_sems\":%d},\"sysv\":[",
                            info.semmni, info.semmns, info.semmsl, info.semusz, info.semaem);

    int scount = 0;
    if (maxid >= 0) {
        for (int id = 0; id <= maxid && pos + 512 < HTTP_RESP_CAP; id++) {
            struct semid_ds ds;
            arg.buf = &ds;
            int semid = semctl(id, 0, SEM_STAT, arg);
            if (semid < 0) continue;

            pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos,
                                    "%s{\"semid\":%d,\"key\":\"0x%08x\",\"uid\":%u,\"perms\":\"%04o\",\"nsems\":%lu,\"sems\":[",
                                    (scount++ > 0) ? "," : "",
                                    semid, (unsigned int)ds.sem_perm.__key,
                                    (unsigned int)ds.sem_perm.uid,
                                    (unsigned int)(ds.sem_perm.mode & 0777),
                                    (unsigned long)ds.sem_nsems);

            unsigned long show = ds.sem_nsems > 8 ? 8 : ds.sem_nsems;
            for (unsigned long i = 0; i < show; i++) {
                int v = semctl(semid, (int)i, GETVAL);
                int nc = semctl(semid, (int)i, GETNCNT);
                int zc = semctl(semid, (int)i, GETZCNT);
                int pid = semctl(semid, (int)i, GETPID);
                pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos,
                                        "%s{\"idx\":%lu,\"val\":%d,\"ncnt\":%d,\"zcnt\":%d,\"pid\":%d}",
                                        (i > 0) ? "," : "", i, v, nc, zc, pid);
            }
            pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos, "]}");
        }
    }

    pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos, "],\"posix\":[");
    DIR *dir = opendir("/dev/shm");
    int pcount = 0;
    if (dir) {
        struct dirent *de;
        while ((de = readdir(dir)) != NULL && pos + 320 < HTTP_RESP_CAP) {
            if (de->d_name[0] == '.') continue;
            char full[512];
            snprintf(full, sizeof(full), "/dev/shm/%s", de->d_name);
            struct stat st;
            if (stat(full, &st) != 0) continue;

            if (strncmp(de->d_name, "sem.", 4) == 0) {
                char pname[264];
                snprintf(pname, sizeof(pname), "/%s", de->d_name + 4);
                sem_t *s = sem_open(pname, 0);
                int val = -1;
                if (s != SEM_FAILED) {
                    sem_getvalue(s, &val);
                    sem_close(s);
                }
                pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos,
                                        "%s{\"kind\":\"POSIX_NAMED\",\"name\":\"%s\",\"size\":%lld,\"perms\":\"%04o\",\"val\":%d}",
                                        (pcount++ > 0) ? "," : "", pname, (long long)st.st_size,
                                        (unsigned int)(st.st_mode & 0777), val);
            } else if (strncmp(de->d_name, "ltht_fsem_", 10) == 0) {
                char sname[264];
                snprintf(sname, sizeof(sname), "/%s", de->d_name);
                futex_sem_stats_t fs;
                memset(&fs, 0, sizeof(fs));
                int sfd = shm_open(sname, O_RDONLY, 0);
                if (sfd >= 0) {
                    void *ptr = mmap(NULL, sizeof(futex_sem_t), PROT_READ, MAP_SHARED, sfd, 0);
                    if (ptr != MAP_FAILED) {
                        futex_sem_get_stats((const futex_sem_t *)ptr, &fs);
                        munmap(ptr, sizeof(futex_sem_t));
                    }
                    close(sfd);
                }
                pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos,
                                        "%s{\"kind\":\"CUSTOM_FUTEX\",\"name\":\"%s\",\"size\":%lld,\"perms\":\"%04o\","
                                        "\"val\":%u,\"waiters\":%u,\"fast\":%llu,\"spin\":%llu,\"slow\":%llu}",
                                        (pcount++ > 0) ? "," : "", sname, (long long)st.st_size,
                                        (unsigned int)(st.st_mode & 0777),
                                        fs.current_value, fs.current_waiters,
                                        (unsigned long long)fs.fast_acquires,
                                        (unsigned long long)fs.spin_acquires,
                                        (unsigned long long)fs.slow_acquires);
            } else if (strncmp(de->d_name, "ltht_", 5) == 0) {
                pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos,
                                        "%s{\"kind\":\"PROJECT_SHM\",\"name\":\"/%s\",\"size\":%lld,\"perms\":\"%04o\",\"val\":-1}",
                                        (pcount++ > 0) ? "," : "", de->d_name, (long long)st.st_size,
                                        (unsigned int)(st.st_mode & 0777));
            }
        }
        closedir(dir);
    }

    pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos, "]}");
    send_json(fd, 200, buf);
    free(buf);
}

static void handle_api_benchmarks(int fd) {
    char *buf = malloc(HTTP_RESP_CAP);
    if (!buf) { send_json(fd, 500, "{\"error\":\"oom\"}"); return; }
    size_t pos = 0;

    pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos, "{\"summary\":[");
    FILE *fp = fopen("benchmarks/results.csv", "r");
    if (fp) {
        char line[512];
        int row = 0;
        if (fgets(line, sizeof(line), fp)) { /* skip header */ }
        while (fgets(line, sizeof(line), fp)) {
            char bk[32] = {0}, label[96] = {0};
            double ns = 0, mops = 0, ums = 0, sms = 0, pp = 0, ckops = 0, cms = 0, rb = 0;
            long vcsw = 0;
            int n = sscanf(line, "%31[^,],\"%95[^\"]\",%lf,%lf,%lf,%lf,%lf,%ld,%lf,%lf,%lf",
                           bk, label, &ns, &mops, &ums, &sms, &pp, &vcsw, &ckops, &cms, &rb);
            if (n >= 7) {
                pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos,
                                        "%s{\"backend\":\"%s\",\"label\":\"%s\",\"ns_op\":%.2f,\"mops\":%.2f,"
                                        "\"user_ms\":%.2f,\"sys_ms\":%.2f,\"pingpong_us\":%.2f,\"vcsw\":%ld,"
                                        "\"contended_kops\":%.1f,\"ringbuf_kmsg\":%.1f}",
                                        (row++ > 0) ? "," : "", bk, label, ns, mops, ums, sms, pp, vcsw, ckops, rb);
            }
        }
        fclose(fp);
    }

    pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos, "],\"scaling\":[");
    FILE *sfp = fopen("benchmarks/scaling.csv", "r");
    if (sfp) {
        char line[256];
        int row = 0;
        if (fgets(line, sizeof(line), sfp)) { /* skip header */ }
        while (fgets(line, sizeof(line), sfp)) {
            char bk[32] = {0};
            double p2 = 0, p4 = 0, p8 = 0, p12 = 0;
            if (sscanf(line, "%31[^,],%lf,%lf,%lf,%lf", bk, &p2, &p4, &p8, &p12) == 5) {
                pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos,
                                        "%s{\"backend\":\"%s\",\"p2\":%.1f,\"p4\":%.1f,\"p8\":%.1f,\"p12\":%.1f}",
                                        (row++ > 0) ? "," : "", bk, p2, p4, p8, p12);
            }
        }
        fclose(sfp);
    }

    pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos, "]}");
    send_json(fd, 200, buf);
    free(buf);
}

static void handle_api_cluster(int fd) {
    /* Reap exited jobd if any */
    pthread_mutex_lock(&g_cluster_mtx);
    if (g_jobd_pid > 0 && waitpid(g_jobd_pid, NULL, WNOHANG) > 0) {
        g_jobd_pid = 0;
    }
    pthread_mutex_unlock(&g_cluster_mtx);

    char n_shm[96], n_rb[96], n_rw[96], n_lease[96];
    snprintf(n_shm,   sizeof(n_shm),   "jobc_shm_%s",   CLUSTER_NAME);
    snprintf(n_rb,    sizeof(n_rb),    "jobc_rb_%s",    CLUSTER_NAME);
    snprintf(n_rw,    sizeof(n_rw),    "jobc_rw_%s",    CLUSTER_NAME);
    snprintf(n_lease, sizeof(n_lease), "jobc_lease_%s", CLUSTER_NAME);

    ipc_shm_t shm_obj;
    if (ipc_shm_open(&shm_obj, n_shm, sizeof(job_cluster_shm_t)) != 0) {
        send_json(fd, 200, "{\"running\":false,\"cluster\":\"web\"}");
        return;
    }
    job_cluster_shm_t *shm = (job_cluster_shm_t *)shm_obj.addr;
    if (shm->magic != JOB_CLUSTER_MAGIC) {
        ipc_shm_close(&shm_obj);
        send_json(fd, 200, "{\"running\":false,\"cluster\":\"web\"}");
        return;
    }

    ipc_ringbuf_t rb;
    ipc_ringbuf_stats_t rbs = {0};
    if (ipc_ringbuf_open(&rb, shm->backend, n_rb) == 0) {
        ipc_ringbuf_stats(&rb, &rbs);
        ipc_ringbuf_close(&rb);
    }

    sysv_sem_t lease;
    bool has_lease = (sysv_sem_open(&lease, n_lease, shm->num_workers) == 0);

    ipc_rwlock_t rwl;
    bool has_rw = (ipc_rwlock_open(&rwl, shm->backend, n_rw) == 0);

    char *buf = malloc(HTTP_RESP_CAP);
    if (!buf) {
        if (has_rw) ipc_rwlock_close(&rwl);
        ipc_shm_close(&shm_obj);
        send_json(fd, 500, "{\"error\":\"oom\"}");
        return;
    }

    size_t pos = 0;
    pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos,
                            "{\"running\":true,\"cluster\":\"%s\",\"master_pid\":%d,\"backend\":\"%s\","
                            "\"uptime_s\":%.1f,\"num_workers\":%d,\"queue_depth\":%u,\"queue_cap\":%u,"
                            "\"queue_head\":%u,\"queue_tail\":%u,\"total_pushed\":%llu,\"total_popped\":%llu,"
                            "\"submitted\":%llu,\"completed\":%llu,\"crashes\":%llu,"
                            "\"respawns\":%llu,\"recovered\":%llu,\"workers\":[",
                            CLUSTER_NAME, (int)shm->master_pid, ipc_backend_short_name(shm->backend),
                            (double)(ipc_now_ms() - shm->started_ms) / 1000.0,
                            shm->num_workers, rbs.count, rbs.capacity,
                            rbs.head, rbs.tail,
                            (unsigned long long)rbs.total_pushed,
                            (unsigned long long)rbs.total_popped,
                            (unsigned long long)atomic_load(&shm->total_submitted),
                            (unsigned long long)atomic_load(&shm->total_completed),
                            (unsigned long long)atomic_load(&shm->total_worker_crashes),
                            (unsigned long long)atomic_load(&shm->total_worker_respawns),
                            (unsigned long long)atomic_load(&shm->total_recovered_jobs));

    for (int i = 0; i < shm->num_workers; i++) {
        int lv = has_lease ? sysv_sem_getval(lease.semid, (unsigned short)i) : -1;
        pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos,
                                "%s{\"slot\":%d,\"pid\":%d,\"state\":\"%s\",\"lease\":%d,"
                                "\"done\":%llu,\"crashes\":%llu,\"job\":\"%s\"}",
                                (i > 0) ? "," : "", i, (int)shm->workers[i].pid,
                                worker_slot_state_name(atomic_load(&shm->workers[i].state)), lv,
                                (unsigned long long)shm->workers[i].jobs_done,
                                (unsigned long long)shm->workers[i].crash_count,
                                shm->workers[i].has_active_job ? shm->workers[i].active_job.label : "");
    }

    pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos, "],\"recent\":[");
    if (has_rw) {
        ipc_rwlock_rdlock(&rwl);
        uint64_t total = shm->history_seq;
        uint64_t start = total > 12 ? total - 12 : 0;
        for (uint64_t k = start; k < total; k++) {
            job_record_t *r = &shm->history[k % JOB_HISTORY_CAP];
            pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos,
                                    "%s{\"id\":%llu,\"type\":\"%s\",\"attempt\":%u,\"slot\":%d,"
                                    "\"pid\":%d,\"us\":%llu,\"label\":\"%s\",\"res\":\"0x%llx\"}",
                                    (k > start) ? "," : "",
                                    (unsigned long long)r->job_id, job_type_name(r->type),
                                    r->attempt, r->worker_slot, (int)r->worker_pid,
                                    (unsigned long long)r->duration_us, r->label,
                                    (unsigned long long)r->result_val);
        }
        ipc_rwlock_rdunlock(&rwl);
        ipc_rwlock_close(&rwl);
    }

    pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos, "]}");
    send_json(fd, 200, buf);
    free(buf);
    ipc_shm_close(&shm_obj);
}

static void handle_api_trace(int fd) {
    char n_tr[96];
    snprintf(n_tr, sizeof(n_tr), "jobc_tr_%s", CLUSTER_NAME);
    ipc_trace_t tr;
    if (ipc_trace_open(&tr, n_tr) != 0) {
        send_json(fd, 200, "{\"session\":\"inactive\",\"total\":0,\"events\":[]}");
        return;
    }
    char *buf = malloc(HTTP_RESP_CAP);
    if (!buf) { ipc_trace_close(&tr); send_json(fd, 500, "{\"error\":\"oom\"}"); return; }
    ipc_trace_format_web_json(&tr, buf, HTTP_RESP_CAP, 240);
    ipc_trace_close(&tr);
    send_json(fd, 200, buf);
    free(buf);
}

static void handle_api_trace_download(int fd) {
    char n_tr[96];
    snprintf(n_tr, sizeof(n_tr), "jobc_tr_%s", CLUSTER_NAME);
    ipc_trace_t tr;
    if (ipc_trace_open(&tr, n_tr) != 0) {
        send_json(fd, 404, "{\"error\":\"no active trace session\"}");
        return;
    }
    const char *tmp = "/tmp/ltht_web_perfetto_trace.json";
    if (ipc_trace_export_chrome_json(&tr, tmp) != 0) {
        ipc_trace_close(&tr);
        send_json(fd, 500, "{\"error\":\"export failed\"}");
        return;
    }
    ipc_trace_close(&tr);
    FILE *fp = fopen(tmp, "rb");
    if (!fp) {
        send_json(fd, 500, "{\"error\":\"read failed\"}");
        return;
    }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    char *data = (sz > 0) ? malloc((size_t)sz + 1) : NULL;
    if (data) {
        size_t nr = fread(data, 1, (size_t)sz, fp);
        char hdr[512];
        int hlen = snprintf(hdr, sizeof(hdr),
                            "HTTP/1.1 200 OK\r\n"
                            "Content-Type: application/json\r\n"
                            "Content-Disposition: attachment; filename=\"ipc_semaphore_perfetto_trace.json\"\r\n"
                            "Content-Length: %zu\r\n"
                            "Connection: close\r\n\r\n", nr);
        send_all(fd, hdr, (size_t)hlen);
        send_all(fd, data, nr);
        free(data);
    } else {
        send_json(fd, 500, "{\"error\":\"empty trace\"}");
    }
    fclose(fp);
    unlink(tmp);
}

static const char *parse_safe_backend(const char *query) {
    char raw[32] = "futex";
    get_query_param(query, "backend", raw, sizeof(raw));
    ipc_backend_t parsed;
    if (ipc_backend_parse(raw, &parsed) != 0) {
        return "posix-named";
    }
    return ipc_backend_short_name(parsed);
}

static void stop_managed_cluster(void) {
    int unused = system("./bin/sem_jobctl shutdown --name " CLUSTER_NAME " >/dev/null 2>&1");
    (void)unused;

    pthread_mutex_lock(&g_cluster_mtx);
    if (g_jobd_pid > 0) {
        for (int i = 0; i < 30; i++) {
            if (waitpid(g_jobd_pid, NULL, WNOHANG) > 0) {
                g_jobd_pid = 0;
                break;
            }
            ipc_sleep_ms(40);
        }
        if (g_jobd_pid > 0) {
            kill(g_jobd_pid, SIGTERM);
            waitpid(g_jobd_pid, NULL, 0);
            g_jobd_pid = 0;
        }
    }
    pthread_mutex_unlock(&g_cluster_mtx);
}

static void handle_api_cluster_start(int fd, const char *query) {
    const char *bk = parse_safe_backend(query);

    pthread_mutex_lock(&g_cluster_mtx);
    if (g_jobd_pid > 0 && waitpid(g_jobd_pid, NULL, WNOHANG) == 0) {
        pthread_mutex_unlock(&g_cluster_mtx);
        send_json(fd, 200, "{\"ok\":true,\"status\":\"already_running\"}");
        return;
    }
    pid_t pid = fork();
    if (pid < 0) {
        pthread_mutex_unlock(&g_cluster_mtx);
        send_json(fd, 500, "{\"ok\":false,\"error\":\"fork failed\"}");
        return;
    }
    if (pid == 0) {
        execl("./bin/sem_jobd", "sem_jobd", "--name", CLUSTER_NAME,
              "--workers", "4", "--queue", "32", "--backend", bk, "--quiet", (char *)NULL);
        _exit(127);
    }
    g_jobd_pid = pid;
    pthread_mutex_unlock(&g_cluster_mtx);

    /* Brief wait for shared memory initialization */
    ipc_sleep_ms(140);
    send_json(fd, 200, "{\"ok\":true,\"status\":\"started\"}");
}

static void handle_api_cluster_stop(int fd) {
    stop_managed_cluster();
    send_json(fd, 200, "{\"ok\":true,\"status\":\"stopped\"}");
}

static void handle_api_cluster_submit(int fd, const char *query) {
    char type[32] = "hash";
    get_query_param(query, "type", type, sizeof(type));

    char cmd[256];
    if (strcmp(type, "burst") == 0) {
        snprintf(cmd, sizeof(cmd), "./bin/sem_jobctl burst --name %s --count 12 --type mixed >/dev/null 2>&1",
                 CLUSTER_NAME);
    } else if (strcmp(type, "prime") == 0) {
        snprintf(cmd, sizeof(cmd), "./bin/sem_jobctl submit --name %s --type prime --param 35000 >/dev/null 2>&1",
                 CLUSTER_NAME);
    } else if (strcmp(type, "sleep") == 0) {
        snprintf(cmd, sizeof(cmd), "./bin/sem_jobctl submit --name %s --type sleep --param 1200 >/dev/null 2>&1",
                 CLUSTER_NAME);
    } else if (strcmp(type, "crash") == 0) {
        snprintf(cmd, sizeof(cmd), "./bin/sem_jobctl submit --name %s --type crash >/dev/null 2>&1",
                 CLUSTER_NAME);
    } else {
        snprintf(cmd, sizeof(cmd), "./bin/sem_jobctl submit --name %s --type hash --param 250000 >/dev/null 2>&1",
                 CLUSTER_NAME);
    }
    int rc = system(cmd);
    send_json(fd, rc == 0 ? 200 : 400, rc == 0 ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"cluster not running\"}");
}

static void handle_api_cluster_kill(int fd, const char *query) {
    char slot_s[16] = "0";
    get_query_param(query, "slot", slot_s, sizeof(slot_s));
    int slot = atoi(slot_s);
    if (slot < 0 || slot >= JOB_MAX_WORKERS) slot = 0;
    char cmd[128];
    snprintf(cmd, sizeof(cmd), "./bin/sem_jobctl kill-worker --name %s --slot %d >/dev/null 2>&1",
             CLUSTER_NAME, slot);
    int rc = system(cmd);
    send_json(fd, rc == 0 ? 200 : 400, rc == 0 ? "{\"ok\":true}" : "{\"ok\":false}");
}

typedef struct {
    const char *name;
    const char *prefix;
    const char *suffix;
    bool takes_backend;
} demo_spec_t;

static const demo_spec_t DEMO_SPECS[] = {
    { "race",            "./bin/demo_race --procs 8 --iters 20000",                                        "",                    false },
    { "prodcons",        "./bin/demo_prodcons --producers 2 --consumers 2 --bufsize 8 --items 20 --backend ", " --speed fast --plain", true  },
    { "rw",              "./bin/demo_rw --readers 5 --writers 2 --ops 8 --mode fair --backend ",           " --speed fast --plain", true  },
    { "atomic",          "./bin/demo_sysv_atomic --mode atomic --meals 5 --speed fast --plain",            "",                    false },
    { "deadlock",        "./bin/demo_sysv_atomic --mode deadlock --plain",                                 "",                    false },
    { "barrier",         "./bin/demo_sysv_atomic --mode barrier --speed fast",                             "",                    false },
    { "crash_undo",      "./bin/demo_crash_undo --fast",                                                   "",                    false },
    { "barber",          "./bin/demo_barber --chairs 3 --customers 12 --backend ",                         " --speed fast --plain", true  },
    { "deadlock_detect", "./bin/demo_deadlock_detect --backend ",                                          "",                    true  },
    { "pitfalls",        "./bin/demo_pitfalls",                                                            "",                    false },
    { "bench",           "./bin/demo_bench --fast --csv benchmarks/results.csv --scaling-csv benchmarks/scaling.csv", "",         false },
    { "test",            "./bin/test_suite",                                                               "",                    false },
};

static const demo_spec_t *find_demo_spec(const char *name) {
    size_t count = sizeof(DEMO_SPECS) / sizeof(DEMO_SPECS[0]);
    for (size_t i = 0; i < count; i++) {
        if (strcmp(DEMO_SPECS[i].name, name) == 0) {
            return &DEMO_SPECS[i];
        }
    }
    return NULL;
}

static void handle_api_demo_run(int fd, const char *query) {
    char name[32] = "race";
    get_query_param(query, "name", name, sizeof(name));
    const char *bk = parse_safe_backend(query);

    const demo_spec_t *spec = find_demo_spec(name);
    if (!spec) {
        send_json(fd, 400, "{\"ok\":false,\"error\":\"unknown demo\"}");
        return;
    }

    char cmd[256];
    snprintf(cmd, sizeof(cmd), "%s%s%s 2>&1",
             spec->prefix, spec->takes_backend ? bk : "", spec->suffix);

    pthread_mutex_lock(&g_demo_mtx);
    if (g_demo_running) {
        pthread_mutex_unlock(&g_demo_mtx);
        send_json(fd, 409, "{\"ok\":false,\"error\":\"another demo is currently running\"}");
        return;
    }
    g_demo_running = true;
    g_demo_exit_code = 0;
    snprintf(g_demo_name, sizeof(g_demo_name), "%s", name);
    snprintf(g_demo_cmd, sizeof(g_demo_cmd), "%s", cmd);
    g_demo_out_len = 0;
    g_demo_output[0] = '\0';
    pthread_mutex_unlock(&g_demo_mtx);

    pthread_t th;
    char *heap_cmd = strdup(cmd);
    if (!heap_cmd || pthread_create(&th, NULL, demo_runner_thread, heap_cmd) != 0) {
        free(heap_cmd);
        pthread_mutex_lock(&g_demo_mtx);
        g_demo_running = false;
        pthread_mutex_unlock(&g_demo_mtx);
        send_json(fd, 500, "{\"ok\":false}");
        return;
    }
    pthread_detach(th);
    send_json(fd, 200, "{\"ok\":true,\"status\":\"started\"}");
}

static void handle_api_demo_status(int fd) {
    char *buf = malloc(HTTP_RESP_CAP);
    if (!buf) { send_json(fd, 500, "{\"error\":\"oom\"}"); return; }

    pthread_mutex_lock(&g_demo_mtx);
    size_t pos = (size_t)snprintf(buf, HTTP_RESP_CAP, "{\"running\":%s,\"demo\":\"",
                                  g_demo_running ? "true" : "false");
    pos = json_escape_append(buf, HTTP_RESP_CAP - 128, pos, g_demo_name);
    pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos, "\",\"cmd\":\"");
    pos = json_escape_append(buf, HTTP_RESP_CAP - 64, pos, g_demo_cmd);
    pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos, "\",\"exit_code\":%d,\"output\":\"",
                            g_demo_exit_code);
    pos = json_escape_append(buf, HTTP_RESP_CAP - 8, pos, g_demo_output);
    pthread_mutex_unlock(&g_demo_mtx);

    pos += (size_t)snprintf(buf + pos, HTTP_RESP_CAP - pos, "\"}");
    send_json(fd, 200, buf);
    free(buf);
}

static void serve_file(int fd, const char *path, const char *mime) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        send_http(fd, 404, "Not Found", "text/plain", "File not found\n", 15);
        return;
    }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz < 0 || sz > 2 * 1024 * 1024) {
        fclose(fp);
        send_http(fd, 500, "Error", "text/plain", "File too large\n", 15);
        return;
    }
    char *data = malloc((size_t)sz + 1);
    if (!data) {
        fclose(fp);
        send_http(fd, 500, "Error", "text/plain", "OOM\n", 4);
        return;
    }
    size_t nr = fread(data, 1, (size_t)sz, fp);
    fclose(fp);
    send_http(fd, 200, "OK", mime, data, nr);
    free(data);
}

static void handle_client(int cfd) {
    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    char req[4096];
    ssize_t n = recv(cfd, req, sizeof(req) - 1, 0);
    if (n <= 0) return;
    req[n] = '\0';

    char method[16] = {0}, target[512] = {0};
    if (sscanf(req, "%15s %511s", method, target) != 2) {
        send_json(cfd, 400, "{\"error\":\"bad request\"}");
        return;
    }

    char *q = strchr(target, '?');
    const char *query = "";
    if (q) {
        *q = '\0';
        query = q + 1;
    }

    bool is_get = (strcmp(method, "GET") == 0);
    bool is_post = (strcmp(method, "POST") == 0);

    if (is_get && (strcmp(target, "/") == 0 || strcmp(target, "/index.html") == 0)) {
        serve_file(cfd, "web/index.html", "text/html; charset=utf-8");
    } else if (is_get && strcmp(target, "/logo.svg") == 0) {
        serve_file(cfd, "web/logo.svg", "image/svg+xml");
    } else if (is_get && strcmp(target, "/api/inspect") == 0) {
        handle_api_inspect(cfd);
    } else if (is_get && strcmp(target, "/api/benchmarks") == 0) {
        handle_api_benchmarks(cfd);
    } else if (is_get && strcmp(target, "/api/cluster") == 0) {
        handle_api_cluster(cfd);
    } else if (is_get && strcmp(target, "/api/trace") == 0) {
        handle_api_trace(cfd);
    } else if (is_get && strcmp(target, "/api/trace/download") == 0) {
        handle_api_trace_download(cfd);
    } else if (is_get && strcmp(target, "/api/demo/status") == 0) {
        handle_api_demo_status(cfd);
    } else if (strcmp(target, "/api/cluster/start") == 0) {
        if (!is_post) { send_json(cfd, 405, "{\"error\":\"POST required\"}"); return; }
        handle_api_cluster_start(cfd, query);
    } else if (strcmp(target, "/api/cluster/stop") == 0) {
        if (!is_post) { send_json(cfd, 405, "{\"error\":\"POST required\"}"); return; }
        handle_api_cluster_stop(cfd);
    } else if (strcmp(target, "/api/cluster/submit") == 0) {
        if (!is_post) { send_json(cfd, 405, "{\"error\":\"POST required\"}"); return; }
        handle_api_cluster_submit(cfd, query);
    } else if (strcmp(target, "/api/cluster/kill") == 0) {
        if (!is_post) { send_json(cfd, 405, "{\"error\":\"POST required\"}"); return; }
        handle_api_cluster_kill(cfd, query);
    } else if (strcmp(target, "/api/demo/run") == 0) {
        if (!is_post) { send_json(cfd, 405, "{\"error\":\"POST required\"}"); return; }
        handle_api_demo_run(cfd, query);
    } else {
        send_http(cfd, 404, "Not Found", "application/json", "{\"error\":\"not found\"}", 21);
    }
}

int main(int argc, char **argv) {
    int port = DEFAULT_PORT;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: %s [--port %d]\n", argv[0], DEFAULT_PORT);
            return 0;
        }
    }
    if (port <= 0 || port > 65535) {
        fprintf(stderr, "Invalid port: %d (must be 1..65535)\n", port);
        return 1;
    }

    signal(SIGPIPE, SIG_IGN);
    ipc_install_stop_handler(&g_stop);

    int sfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sfd < 0) { perror("socket"); return 1; }
    int opt = 1;
    setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((uint16_t)port);

    if (bind(sfd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("bind");
        close(sfd);
        return 1;
    }
    if (listen(sfd, 32) != 0) {
        perror("listen");
        close(sfd);
        return 1;
    }

    printf("╔══════════════════════════════════════════════════════════════════════════════╗\n");
    printf("║ SEMAPHORES IN IPC — PURE-C WEB VISUALIZER SERVER (sem_webd)                 ║\n");
    printf("║ Open in browser: http://127.0.0.1:%-5d  | Press Ctrl+C to stop cleanly      ║\n", port);
    printf("╚══════════════════════════════════════════════════════════════════════════════╝\n");
    fflush(stdout);

    while (!g_stop) {
        int cfd = accept(sfd, NULL, NULL);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        handle_client(cfd);
        close(cfd);
    }

    printf("\n[sem_webd] Shutting down cleanly...\n");
    close(sfd);

    /* Ensure managed sem_jobd cluster is stopped cleanly without leaking IPC */
    if (g_jobd_pid > 0) {
        stop_managed_cluster();
    }
    return 0;
}
