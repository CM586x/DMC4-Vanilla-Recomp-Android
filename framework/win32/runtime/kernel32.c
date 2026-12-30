#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "com32.h"
// kernel32 for 32-bit guests: handles, synchronization, threads, files (with overlapped and ReadFileEx/APC I/O),
// memory, time, INI files.
#include "rt32.h"
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <dirent.h>
#include <fnmatch.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/resource.h>
#ifdef __linux__
#include <sched.h>
#include <sys/syscall.h>
#endif
#ifdef __APPLE__
#include <sys/mount.h>
#else
#include <sys/vfs.h>
#endif
#ifdef __APPLE__
#include <mach/mach_time.h>
#else
#include <time.h>
#endif

#define ERROR_FILE_NOT_FOUND 2
#define ERROR_PATH_NOT_FOUND 3
#define ERROR_ACCESS_DENIED 5
#define ERROR_INVALID_HANDLE 6
#define ERROR_NO_MORE_FILES 18
#define ERROR_HANDLE_EOF 38
#define ERROR_ALREADY_EXISTS 183
#define ERROR_IO_PENDING 997
#define WAIT_TIMEOUT 0x102
#define WAIT_FAILED 0xFFFFFFFFu
#define INVALID_HANDLE 0xFFFFFFFFu

// ---------------- handles ----------------
enum { H_FREE, H_FILE, H_EVENT, H_SEM, H_MUTEX, H_THREAD, H_FIND };
typedef struct {
    int type;
    int fd;
    int manual, signaled;              // event
    int count, max;                    // semaphore
    uint32_t owner, recursion;         // mutex (owner tid)
    RtThread *thread; int done; uint32_t exit_code;
    DIR *dir; char pattern[256], dirpath[1024];
    int overlapped;
    char name[128];
    pthread_cond_t cv; int cv_init, waiters;   // single-object waiters sleep here
} Handle;
#define NHANDLES 8192
static Handle handles[NHANDLES];
static pthread_mutex_t h_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t h_cv = PTHREAD_COND_INITIALIZER;
static int multi_waiters;   // threads in WaitForMultipleObjects (they sleep on h_cv)   // broadcast whenever any waitable object changes
#define HVAL(i) (0x100u + 4u * (uint32_t)(i))
static Handle *hget(uint32_t h) {
    if (h < 0x100 || (h & 3)) return NULL;
    uint32_t i = (h - 0x100) / 4;
    return i < NHANDLES && handles[i].type != H_FREE ? &handles[i] : NULL;
}
static uint32_t hnew(int type) {
    pthread_mutex_lock(&h_mu);
    for (int i = 1; i < NHANDLES; i++) if (handles[i].type == H_FREE) {
        memset(&handles[i], 0, sizeof handles[i]);
        handles[i].type = type; handles[i].fd = -1;
        pthread_mutex_unlock(&h_mu);
        return HVAL(i);
    }
    pthread_mutex_unlock(&h_mu);
    rt_fatal("out of handles");
}
static Handle *hnamed(int type, const char *name) {
    if (!name || !*name) return NULL;
    for (int i = 1; i < NHANDLES; i++) if (handles[i].type == type && !strcmp(handles[i].name, name)) return &handles[i];
    return NULL;
}

// ---------------- waiting ----------------
static int signaled(Handle *o, uint32_t tid) {
    switch (o->type) {
    case H_EVENT: return o->signaled;
    case H_SEM: return o->count > 0;
    case H_MUTEX: return !o->owner || o->owner == tid;
    case H_THREAD: return o->done;
    default: return 1;
    }
}
static void acquire(Handle *o, uint32_t tid) {
    if (o->type == H_EVENT && !o->manual) o->signaled = 0;
    else if (o->type == H_SEM) o->count--;
    else if (o->type == H_MUTEX) { o->owner = tid; o->recursion++; }
}
static void deadline(struct timespec *ts, uint32_t ms) {
    clock_gettime(CLOCK_REALTIME, ts);
    ts->tv_sec += ms / 1000; ts->tv_nsec += (long)(ms % 1000) * 1000000;
    if (ts->tv_nsec >= 1000000000) { ts->tv_sec++; ts->tv_nsec -= 1000000000; }
}
void rt_run_apcs(void);
static int apc_pending(void);
static uint32_t wait_many(int n, const uint32_t *hs, int all, uint32_t ms, int alertable) {
    uint32_t tid = rt_thread() ? rt_thread()->tid : 0;
    struct timespec ts; if (ms != 0xFFFFFFFFu) deadline(&ts, ms);
    pthread_mutex_lock(&h_mu);
    for (;;) {
        Handle *o[64];
        for (int i = 0; i < n; i++) { o[i] = hget(hs[i]); if (!o[i]) { pthread_mutex_unlock(&h_mu); LAST_ERROR = ERROR_INVALID_HANDLE; return WAIT_FAILED; } }
        if (all) {
            int ok = 1; for (int i = 0; i < n; i++) ok &= signaled(o[i], tid);
            if (ok) { for (int i = 0; i < n; i++) acquire(o[i], tid); pthread_mutex_unlock(&h_mu); return 0; }
        } else {
            for (int i = 0; i < n; i++) if (signaled(o[i], tid)) { acquire(o[i], tid); pthread_mutex_unlock(&h_mu); return (uint32_t)i; }
        }
        if (alertable && apc_pending()) { pthread_mutex_unlock(&h_mu); rt_run_apcs(); return 0xC0; }   // WAIT_IO_COMPLETION
        if (ms == 0) { pthread_mutex_unlock(&h_mu); return WAIT_TIMEOUT; }
        pthread_cond_t *cv = &h_cv;
        if (n == 1) { if (!o[0]->cv_init) { pthread_cond_init(&o[0]->cv, NULL); o[0]->cv_init = 1; } cv = &o[0]->cv; o[0]->waiters++; }
        else multi_waiters++;
        int r = ms == 0xFFFFFFFFu ? pthread_cond_wait(cv, &h_mu) : pthread_cond_timedwait(cv, &h_mu, &ts);
        if (n == 1) o[0]->waiters--; else multi_waiters--;
        if (r == ETIMEDOUT) { pthread_mutex_unlock(&h_mu); return WAIT_TIMEOUT; }
    }
}
// an object changed state: wake its own waiters, and the multi-object waiters if there are any (h_mu held)
static void kick_obj(Handle *o) {
    if (o && o->cv_init && o->waiters) pthread_cond_broadcast(&o->cv);
    if (multi_waiters || !o) pthread_cond_broadcast(&h_cv);
}
static void kick(void) { kick_obj(NULL); }

SHIM(kernel32_WaitForSingleObject, 2) { uint32_t h = ARG(0); return wait_many(1, &h, 0, ARG(1), 0); }
SHIM(kernel32_WaitForMultipleObjects, 4) {
    uint32_t n = ARG(0), hs[64];
    if (n > 64) n = 64;
    for (uint32_t i = 0; i < n; i++) hs[i] = rd32(ARG(1) + 4 * i);
    return wait_many((int)n, hs, ARG(2) != 0, ARG(3), 0);
}
SHIM(kernel32_CreateEventA, 4) {
    const char *name = STR(3);
    pthread_mutex_lock(&h_mu); Handle *ex = hnamed(H_EVENT, name); pthread_mutex_unlock(&h_mu);
    if (ex) { LAST_ERROR = ERROR_ALREADY_EXISTS; return HVAL(ex - handles); }
    uint32_t h = hnew(H_EVENT); Handle *o = hget(h);
    o->manual = ARG(1) != 0; o->signaled = ARG(2) != 0;
    if (name) snprintf(o->name, sizeof o->name, "%s", name);
    LAST_ERROR = 0;
    return h;
}
SHIM(kernel32_SetEvent, 1) { pthread_mutex_lock(&h_mu); Handle *o = hget(ARG(0)); if (o) { o->signaled = 1; kick_obj(o); } pthread_mutex_unlock(&h_mu); return o != NULL; }
SHIM(kernel32_ResetEvent, 1) { pthread_mutex_lock(&h_mu); Handle *o = hget(ARG(0)); if (o) o->signaled = 0; pthread_mutex_unlock(&h_mu); return o != NULL; }
SHIM(kernel32_CreateSemaphoreA, 4) {
    uint32_t h = hnew(H_SEM); Handle *o = hget(h);
    o->count = (int)ARG(1); o->max = (int)ARG(2);
    return h;
}
SHIM(kernel32_ReleaseSemaphore, 3) {
    pthread_mutex_lock(&h_mu);
    Handle *o = hget(ARG(0)); int ok = 0;
    if (o && o->type == H_SEM) {
        if (ARG(2)) wr32(ARG(2), (uint32_t)o->count);
        if (o->count + (int)ARG(1) <= o->max) { o->count += (int)ARG(1); ok = 1; kick_obj(o); }
    }
    pthread_mutex_unlock(&h_mu);
    return ok;
}
SHIM(kernel32_CreateMutexA, 3) {
    const char *name = STR(2);
    pthread_mutex_lock(&h_mu); Handle *ex = hnamed(H_MUTEX, name); pthread_mutex_unlock(&h_mu);
    if (ex) { LAST_ERROR = ERROR_ALREADY_EXISTS; return HVAL(ex - handles); }
    uint32_t h = hnew(H_MUTEX); Handle *o = hget(h);
    if (ARG(1)) { o->owner = rt_thread()->tid; o->recursion = 1; }
    if (name) snprintf(o->name, sizeof o->name, "%s", name);
    LAST_ERROR = 0;
    return h;
}
SHIM(kernel32_ReleaseMutex, 1) {
    pthread_mutex_lock(&h_mu);
    Handle *o = hget(ARG(0)); int ok = 0;
    if (o && o->type == H_MUTEX && o->owner == rt_thread()->tid) { if (!--o->recursion) o->owner = 0; ok = 1; kick_obj(o); }
    pthread_mutex_unlock(&h_mu);
    return ok;
}
SHIM(kernel32_CloseHandle, 1) {
    pthread_mutex_lock(&h_mu);
    Handle *o = hget(ARG(0));
    if (o) {
        if (o->fd >= 0) close(o->fd);
        if (o->dir) closedir(o->dir);
        if (o->type != H_THREAD || o->done) o->type = H_FREE;   // a running thread keeps its slot until it exits
    }
    pthread_mutex_unlock(&h_mu);
    return o != NULL;
}

// ---------------- critical sections ----------------
// The guest CRITICAL_SECTION (24 bytes) holds only what Windows keeps there -- DebugInfo, LockCount, RecursionCount,
// OwningThread, LockSemaphore (0), SpinCount -- because games read or overlap those fields (RE HD's objects embed one
// whose LockSemaphore overlaps a list link that must stay 0). The host mutex is found in a table keyed by the
// guest address: lock-free lookups, inserts under a lock, entries never removed (a re-initialized section at the
// same address reuses its mutex).
#define CSN (1u << 17)
static struct { uint32_t key; pthread_mutex_t *m; } cs_tab[CSN];
static pthread_mutex_t cs_mu = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local uint32_t tl_cs_key[4];
static _Thread_local pthread_mutex_t *tl_cs_m[4];
static _Thread_local uint32_t tl_tid_cache;
static inline uint32_t fast_tid(void) {
    uint32_t t = tl_tid_cache;
    if (__builtin_expect(!t, 0)) { t = rt_thread()->tid; tl_tid_cache = t; }
    return t;
}
static pthread_mutex_t *cs_get(uint32_t cs) {
    uint32_t s = (cs >> 4) & 3u;
    if (__builtin_expect(tl_cs_key[s] == cs && tl_cs_m[s] != NULL, 1))
        return tl_cs_m[s];
    uint32_t i = ((cs >> 2) * 2654435761u) & (CSN - 1);
    for (;;) {
        uint32_t k = __atomic_load_n(&cs_tab[i].key, __ATOMIC_ACQUIRE);
        if (k == cs) {
            tl_cs_key[s] = cs; tl_cs_m[s] = cs_tab[i].m;
            return cs_tab[i].m;
        }
        if (k == 0) {
            pthread_mutex_lock(&cs_mu);
            if (__atomic_load_n(&cs_tab[i].key, __ATOMIC_ACQUIRE) == 0) {
                pthread_mutex_t *m = malloc(sizeof *m);
                pthread_mutexattr_t a; pthread_mutexattr_init(&a); pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
                pthread_mutex_init(m, &a);
                cs_tab[i].m = m;
                __atomic_store_n(&cs_tab[i].key, cs, __ATOMIC_RELEASE);
                pthread_mutex_unlock(&cs_mu);
                tl_cs_key[s] = cs; tl_cs_m[s] = m;
                return m;
            }
            pthread_mutex_unlock(&cs_mu);
            continue;   // someone filled this slot: look at it again
        }
        i = (i + 1) & (CSN - 1);
    }
}
static void cs_init_fields(uint32_t cs) {
    wr32(cs + 0x00, 0xFFFFFFFFu);   // DebugInfo: -1, "no debug info" (Windows 8+)
    wr32(cs + 0x04, 0xFFFFFFFFu);   // LockCount
    wr32(cs + 0x08, 0); wr32(cs + 0x0C, 0); wr32(cs + 0x10, 0); wr32(cs + 0x14, 0);
}
SHIM(kernel32_InitializeCriticalSection, 1) { cs_init_fields(ARG(0)); cs_get(ARG(0)); return 0; }
SHIM(kernel32_DeleteCriticalSection, 1) { return 0; }
SHIM(kernel32_EnterCriticalSection, 1) {
    uint32_t cs = ARG(0); pthread_mutex_lock(cs_get(cs));
    wr32(cs + 0x0C, fast_tid()); wr32(cs + 0x08, rd32(cs + 0x08) + 1);
    return 0;
}
SHIM(kernel32_TryEnterCriticalSection, 1) {
    uint32_t cs = ARG(0);
    if (pthread_mutex_trylock(cs_get(cs))) return 0;
    wr32(cs + 0x0C, fast_tid()); wr32(cs + 0x08, rd32(cs + 0x08) + 1);
    return 1;
}
SHIM(kernel32_LeaveCriticalSection, 1) {
    uint32_t cs = ARG(0);
    uint32_t r = rd32(cs + 0x08) - 1; wr32(cs + 0x08, r);
    if (!r) wr32(cs + 0x0C, 0);
    pthread_mutex_unlock(cs_get(cs));
    return 0;
}
SHIM(kernel32_InitializeSListHead, 1) { wr64(ARG(0), 0); return 0; }

// ---------------- thermal & CPU topology tuning ----------------
// 0 = Cool (lowest heat, 2 worker cores, deeper idle backoff)
// 1 = Balanced (default: 4 worker cores, smart idle backoff — matches Dimensity 8350 4xA715 & SD big cores)
// 2 = Performance (6 worker cores, minimal idle backoff)
static volatile int g_rt_thermal_mode = 1;
void rt_set_thermal_mode(int mode) {
    if (mode < 0) mode = 0;
    if (mode > 2) mode = 2;
    __atomic_store_n(&g_rt_thermal_mode, mode, __ATOMIC_RELEASE);
}
uint32_t rt_reported_cpus(void) {
    int m = __atomic_load_n(&g_rt_thermal_mode, __ATOMIC_ACQUIRE);
    if (m == 0) return 2u;
    if (m == 2) return 6u;
    return 4u;
}

static pthread_once_t g_cpu_topo_once = PTHREAD_ONCE_INIT;
static uint64_t g_cpu_big_mask = 0;
static uint64_t g_cpu_little_mask = 0;
static int g_cpu_is_hybrid = 0;
static int32_t g_job_worker_tids[16];
static volatile int g_job_worker_tid_count = 0;

#ifdef __ANDROID__
static int is_arm_little_part(unsigned part) {
    switch (part) {
    case 0xd01: // Cortex-A32
    case 0xd02: // Cortex-A34
    case 0xd03: // Cortex-A53
    case 0xd04: // Cortex-A35
    case 0xd05: // Cortex-A55
    case 0xd46: // Cortex-A510 (Dimensity 8350 / 8200 / 9000 / SD 8 Gen 2)
    case 0xd80: // Cortex-A520 (SD 8s Gen 3 / 8 Gen 3)
    case 0x801: // Kryo Silver
    case 0x803: // Kryo 385 Silver
    case 0x805: // Kryo 485/585 Silver
        return 1;
    default:
        return 0;
    }
}

static long read_sysfs_long(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    long v = -1;
    if (fscanf(f, "%ld", &v) != 1) v = -1;
    fclose(f);
    return v;
}

static void cpu_topo_init_impl(void) {
    unsigned parts[64];
    int seen[64];
    memset(parts, 0, sizeof parts);
    memset(seen, 0, sizeof seen);
    int ncpus = 0;

    FILE *f = fopen("/proc/cpuinfo", "r");
    if (f) {
        char line[256];
        int cur = -1;
        while (fgets(line, sizeof line, f)) {
            int idx = -1;
            unsigned p = 0;
            if (sscanf(line, "processor : %d", &idx) == 1 || sscanf(line, "processor\t: %d", &idx) == 1) {
                cur = (idx >= 0 && idx < 64) ? idx : -1;
                if (cur >= 0) {
                    seen[cur] = 1;
                    if (cur + 1 > ncpus) ncpus = cur + 1;
                }
            } else if (cur >= 0 && (sscanf(line, "CPU part : %x", &p) == 1 || sscanf(line, "CPU part\t: %x", &p) == 1)) {
                parts[cur] = p;
            }
        }
        fclose(f);
    }
    if (ncpus <= 0) {
        long sc = sysconf(_SC_NPROCESSORS_CONF);
        if (sc > 0 && sc <= 64) {
            ncpus = (int)sc;
            for (int i = 0; i < ncpus; i++) seen[i] = 1;
        }
    }

    uint64_t big_m = 0, lit_m = 0;
    int big_c = 0, lit_c = 0;
    unsigned first_part = 0;
    int distinct_parts = 0, known_parts = 0;

    for (int i = 0; i < ncpus; i++) {
        if (!seen[i]) continue;
        if (parts[i]) {
            known_parts++;
            if (!first_part) first_part = parts[i];
            else if (parts[i] != first_part) distinct_parts = 1;
        }
        if (parts[i] && is_arm_little_part(parts[i])) {
            lit_m |= (1ull << i);
            lit_c++;
        } else {
            big_m |= (1ull << i);
            big_c++;
        }
    }

    // Fallback ONLY when /proc/cpuinfo didn't report distinct known ARM CPU parts
    // (preserves all-big-core SoCs like Snapdragon 8s Gen 4: 1xX4 + 7xA720 -> hybrid=0!)
    if (lit_c == 0 && (!known_parts || !distinct_parts) && ncpus >= 4) {
        long caps[64], max_cap = 0, min_cap = 0;
        int got_caps = 0;
        for (int i = 0; i < ncpus; i++) {
            char path[128];
            snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpu_capacity", i);
            caps[i] = read_sysfs_long(path);
            if (caps[i] > 0) {
                got_caps++;
                if (caps[i] > max_cap) max_cap = caps[i];
                if (!min_cap || caps[i] < min_cap) min_cap = caps[i];
            }
        }
        if (got_caps == ncpus && max_cap > 0 && min_cap * 100 < max_cap * 60) {
            big_m = lit_m = 0; big_c = lit_c = 0;
            for (int i = 0; i < ncpus; i++) {
                if (caps[i] * 100 < max_cap * 60) { lit_m |= (1ull << i); lit_c++; }
                else { big_m |= (1ull << i); big_c++; }
            }
        } else {
            long freqs[64], max_f = 0, min_f = 0;
            int got_f = 0;
            for (int i = 0; i < ncpus; i++) {
                char path[128];
                snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", i);
                freqs[i] = read_sysfs_long(path);
                if (freqs[i] > 0) {
                    got_f++;
                    if (freqs[i] > max_f) max_f = freqs[i];
                    if (!min_f || freqs[i] < min_f) min_f = freqs[i];
                }
            }
            if (got_f == ncpus && max_f > 0 && min_f * 100 < max_f * 70) {
                big_m = lit_m = 0; big_c = lit_c = 0;
                for (int i = 0; i < ncpus; i++) {
                    if (freqs[i] * 100 < max_f * 70) { lit_m |= (1ull << i); lit_c++; }
                    else { big_m |= (1ull << i); big_c++; }
                }
            }
        }
    }

    g_cpu_big_mask = big_m;
    g_cpu_little_mask = lit_m;
    g_cpu_is_hybrid = (big_c >= 2 && lit_c >= 2) ? 1 : 0;
    fprintf(stderr, "[cpu] ncpus=%d big=0x%llx(%d) little=0x%llx(%d) hybrid=%d\n",
            ncpus, (unsigned long long)big_m, big_c, (unsigned long long)lit_m, lit_c, g_cpu_is_hybrid);
}

static void apply_cpu_mask(uint64_t mask) {
    if (!mask) return;
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int i = 0; i < 64; i++) {
        if (mask & (1ull << i)) CPU_SET(i, &set);
    }
    sched_setaffinity(0, sizeof set, &set);
}
#endif

void rt_cpu_init_topology(void) {
#ifdef __ANDROID__
    pthread_once(&g_cpu_topo_once, cpu_topo_init_impl);
#endif
}

int rt_cpu_is_hybrid(void) {
    rt_cpu_init_topology();
    return g_cpu_is_hybrid;
}

void rt_cpu_pin_big(void) {
#ifdef __ANDROID__
    rt_cpu_init_topology();
    if (g_cpu_is_hybrid) apply_cpu_mask(g_cpu_big_mask);
#endif
}

void rt_cpu_pin_little(void) {
#ifdef __ANDROID__
    rt_cpu_init_topology();
    if (g_cpu_is_hybrid) apply_cpu_mask(g_cpu_little_mask);
#endif
}

int rt_get_job_worker_tids(int32_t *out, int max_out) {
    if (!out || max_out <= 0) return 0;
    int n = __atomic_load_n(&g_job_worker_tid_count, __ATOMIC_ACQUIRE);
    if (n > 16) n = 16;
    if (n > max_out) n = max_out;
    for (int i = 0; i < n; i++)
        out[i] = __atomic_load_n(&g_job_worker_tids[i], __ATOMIC_ACQUIRE);
    return n;
}

// ---------------- threads ----------------
RtThread *rt_thread_new(uint32_t stack_size);
void rt_thread_attach(RtThread *t);
typedef struct { RtThread *t; uint32_t start, param, h; int suspended; pthread_mutex_t mu; pthread_cond_t cv; } ThreadStart;
static void *thread_main(void *p) {
    ThreadStart *s = p;
    rt_thread_attach(s->t);
#ifdef __ANDROID__
    rt_cpu_init_topology();
    int m = __atomic_load_n(&g_rt_thermal_mode, __ATOMIC_ACQUIRE);
    if (s->start == 0xac69d0u) {
        // Per-frame MT Framework job workers (skinning/animation/culling/physics).
        // Record kernel TID for Android ADPF PerformanceHintSession.
        int32_t ktid = (int32_t)syscall(SYS_gettid);
        int idx = __atomic_fetch_add(&g_job_worker_tid_count, 1, __ATOMIC_ACQ_REL);
        if (idx >= 0 && idx < 16)
            __atomic_store_n(&g_job_worker_tids[idx], ktid, __ATOMIC_RELEASE);
        if (g_cpu_is_hybrid) {
            // Hybrid big.LITTLE SoC (e.g. Dimensity 8350 4xA715 + 4xA510, SD 8s Gen 3):
            // NEVER let nice(+4) push per-frame job workers onto tiny A510/A520 cores!
            apply_cpu_mask(g_cpu_big_mask);
            setpriority(PRIO_PROCESS, 0, m == 2 ? -1 : 0);
        } else {
            // All-big-core SoC (e.g. Snapdragon 8s Gen 4 1xX4 + 7xA720): keep cool mid-core preference
            setpriority(PRIO_PROCESS, 0, m == 0 ? 6 : (m == 1 ? 4 : 2));
        }
    } else if (s->start == 0xa9df00u || s->start == 0xa9d160u) {
        // Background asset streaming / file I/O workers: offload to efficiency cores on hybrid SoCs
        if (g_cpu_is_hybrid) {
            apply_cpu_mask(g_cpu_little_mask);
            setpriority(PRIO_PROCESS, 0, 6);
        } else {
            setpriority(PRIO_PROCESS, 0, m == 0 ? 6 : (m == 1 ? 4 : 2));
        }
    }
#endif
    pthread_mutex_lock(&s->mu);
    while (s->suspended) pthread_cond_wait(&s->cv, &s->mu);
    pthread_mutex_unlock(&s->mu);
    uint32_t r = guest_call(s->t->cpu, s->start, 1, &s->param);
    pthread_mutex_lock(&h_mu);
    Handle *o = hget(s->h);
    if (o) { o->done = 1; o->exit_code = r; }
    kick_obj(o);
    pthread_mutex_unlock(&h_mu);
    return NULL;
}
static ThreadStart *thread_starts[NHANDLES];
SHIM(kernel32_CreateThread, 6) {
    uint32_t stack = ARG(1), start = ARG(2), param = ARG(3), flags = ARG(4), tidp = ARG(5);
    RtThread *t = rt_thread_new(stack ? stack : 0x100000);
    uint32_t h = hnew(H_THREAD);
    Handle *o = hget(h); o->thread = t; t->handle = h;
    ThreadStart *s = calloc(1, sizeof *s);
    s->t = t; s->start = start; s->param = param; s->h = h; s->suspended = (flags & 4) != 0;
    pthread_mutex_init(&s->mu, NULL); pthread_cond_init(&s->cv, NULL);
    thread_starts[(h - 0x100) / 4] = s;
    if (tidp) wr32(tidp, t->tid);
    pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstacksize(&a, 64u << 20);   // host stack: translated frames are big
    pthread_create(&t->pt, &a, thread_main, s);
    if (rt_verbose) rt_log("[k32] CreateThread start=0x%x param=0x%x tid=%u%s", start, param, t->tid, s->suspended ? " (suspended)" : "");
    return h;
}
SHIM(kernel32_ResumeThread, 1) {
    uint32_t h = ARG(0);
    Handle *o = hget(h);
    if (!o || o->type != H_THREAD) return 0xFFFFFFFFu;
    ThreadStart *s = thread_starts[(h - 0x100) / 4];
    uint32_t prev = 0;
    if (s) { pthread_mutex_lock(&s->mu); prev = s->suspended; s->suspended = 0; pthread_cond_signal(&s->cv); pthread_mutex_unlock(&s->mu); }
    return prev;
}
SHIM(kernel32_GetExitCodeThread, 2) {
    Handle *o = hget(ARG(0));
    if (!o || o->type != H_THREAD) return 0;
    wr32(ARG(1), o->done ? o->exit_code : 259);   // STILL_ACTIVE
    return 1;
}
SHIM(kernel32_SetThreadPriority, 2) { return 1; }
SHIM(kernel32_SetThreadIdealProcessor, 2) { return 0; }
SHIM(kernel32_GetCurrentThreadId, 0) { return fast_tid(); }
SHIM(kernel32_GetCurrentProcessId, 0) { return 0x10; }
SHIM(kernel32_GetCurrentProcess, 0) { return 0xFFFFFFFFu; }
static _Thread_local uint64_t tl_worker_sleep_end_ns;
static _Thread_local uint32_t tl_worker_idle_streak;

SHIM(kernel32_Sleep, 1) {
    uint32_t ms = ARG(0);
    if (!ms) { sched_yield(); return 0; }
    // DMC4's background job/streaming workers (F_ac69e0, F_a9df00, F_a9d5c0) poll empty queues
    // with tight Sleep(1) loops (= 1,000 timer interrupts + mutex locks/sec per worker!).
    // Smoothly back off consecutive idle Sleep(1) calls while waking instantly whenever work arrives.
    if (ms == 1u && c->fn == 0xac69e0u) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
        if (tl_worker_sleep_end_ns && now >= tl_worker_sleep_end_ns && (now - tl_worker_sleep_end_ns) < 5000000ull) {
            if (tl_worker_idle_streak < 16u) tl_worker_idle_streak++;
        } else {
            tl_worker_idle_streak = 0u;
        }
        int mode = __atomic_load_n(&g_rt_thermal_mode, __ATOMIC_RELAXED);
        uint32_t max_ms = (mode == 0) ? 10u : (mode == 1 ? 6u : 2u);
        uint32_t eff_ms = 1u + (tl_worker_idle_streak >> 1);
        if (eff_ms > max_ms) eff_ms = max_ms;
        usleep(eff_ms * 1000u);
        tl_worker_sleep_end_ns = now + (uint64_t)eff_ms * 1000000ull;
        return 0;
    }
    usleep(ms * 1000u);
    return 0;
}

// APCs (ReadFileEx completion routines): run on the issuing thread when it waits alertably
typedef struct Apc { struct Apc *next; uint32_t fn, a0, a1, a2; } Apc;
static _Thread_local Apc *apc_head, *apc_tail;
static int apc_pending(void) { return apc_head != NULL; }
static void apc_queue(uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2) {
    Apc *p = malloc(sizeof *p); *p = (Apc){NULL, fn, a0, a1, a2};
    if (apc_tail) apc_tail->next = p; else apc_head = p;
    apc_tail = p;
}
void rt_run_apcs(void) {
    while (apc_head) {
        Apc *p = apc_head; apc_head = p->next; if (!apc_head) apc_tail = NULL;
        uint32_t args[3] = {p->a0, p->a1, p->a2};
        guest_call(rt_cpu(), p->fn, 3, args);
        free(p);
    }
}
SHIM(kernel32_SleepEx, 2) {
    uint32_t ms = ARG(0);
    if (ARG(1) && apc_pending()) { rt_run_apcs(); return 0xC0; }
    if (!ms) sched_yield(); else usleep(ms * 1000u);
    if (ARG(1) && apc_pending()) { rt_run_apcs(); return 0xC0; }
    return 0;
}

// ---------------- files ----------------
static uint32_t file_error(void) {
    switch (errno) {
    case ENOENT: return ERROR_FILE_NOT_FOUND;
    case ENOTDIR: return ERROR_PATH_NOT_FOUND;
    case EACCES: case EPERM: return ERROR_ACCESS_DENIED;
    case EEXIST: return 80;   // ERROR_FILE_EXISTS
    default: return 31;       // ERROR_GEN_FAILURE
    }
}
static int trace_files = -1;
static void mkdir_p_parent(const char *path) {
    char t[1024];
    snprintf(t, sizeof t, "%s", path);
    char *last = strrchr(t, '/');
    if (!last || last == t) return;
    *last = 0;
    for (char *q = t + 1; *q; q++) {
        if (*q == '/') { *q = 0; mkdir(t, 0755); *q = '/'; }
    }
    mkdir(t, 0755);
}
SHIM(kernel32_CreateFileA, 7) {
    if (trace_files < 0) trace_files = getenv("RT_TRACE_FILES") != NULL;
    char p[1024]; rt_host_path(STR(0), p, sizeof p);
    uint32_t access = ARG(1), disp = ARG(4), flags = ARG(5);
    int o = (access & 0x40000000u) ? ((access & 0x80000000u) ? O_RDWR : O_WRONLY) : O_RDONLY;
    switch (disp) {
    case 1: o |= O_CREAT | O_EXCL; break;    // CREATE_NEW
    case 2: o |= O_CREAT | O_TRUNC; break;   // CREATE_ALWAYS
    case 4: o |= O_CREAT; break;             // OPEN_ALWAYS
    case 5: o |= O_TRUNC; break;             // TRUNCATE_EXISTING
    default: break;                          // OPEN_EXISTING
    }
    if (o & O_CREAT) mkdir_p_parent(p);
    int fd = open(p, o, 0644);
    if (fd < 0) { if (trace_files) rt_log("[file] CreateFileA %s -> %s", p, strerror(errno)); LAST_ERROR = file_error(); return INVALID_HANDLE; }
    uint32_t h = hnew(H_FILE); Handle *hd = hget(h);
    hd->fd = fd; hd->overlapped = (flags & 0x40000000u) != 0;
    if (trace_files) rt_log("[file] CreateFileA %s -> 0x%x%s", p, h, hd->overlapped ? " (overlapped)" : "");
    LAST_ERROR = (disp == 2 || disp == 4) ? 0 : 0;
    return h;
}
// OVERLAPPED (20 bytes): Internal(status), InternalHigh(bytes), Offset, OffsetHigh, hEvent
static int64_t ov_offset(uint32_t ov) { return (int64_t)(((uint64_t)rd32(ov + 12) << 32) | rd32(ov + 8)); }
static void ov_done(uint32_t ov, uint32_t status, uint32_t bytes) {
    wr32(ov + 0, status); wr32(ov + 4, bytes);
    uint32_t ev = rd32(ov + 16);
    if (ev) { pthread_mutex_lock(&h_mu); Handle *e = hget(ev); if (e) { e->signaled = 1; kick_obj(e); } pthread_mutex_unlock(&h_mu); }
}
SHIM(kernel32_ReadFile, 5) {
    Handle *f = hget(ARG(0));
    uint32_t buf = ARG(1), n = ARG(2), outp = ARG(3), ov = ARG(4);
    if (!f || f->type != H_FILE) { LAST_ERROR = ERROR_INVALID_HANDLE; return 0; }
    WATCH_BULK(buf, n, "ReadFile");
    if (trace_files > 0) rt_log("[file] ReadFile h=0x%x n=%u ov=%s off=%lld event=0x%x (from 0x%x)", ARG(0), n, ov ? "yes" : "no",
                                ov ? (long long)ov_offset(ov) : -1ll, ov ? rd32(ov + 16) : 0, rd32(c->esp));
    ssize_t r = ov ? pread(f->fd, G2H(buf), n, ov_offset(ov)) : read(f->fd, G2H(buf), n);
    if (r < 0) { LAST_ERROR = file_error(); return 0; }
    if (outp) wr32(outp, (uint32_t)r);
    if (ov) {
        ov_done(ov, r == 0 && n ? 0xC0000011u : 0, (uint32_t)r);   // STATUS_END_OF_FILE
        if (r == 0 && n) { LAST_ERROR = ERROR_HANDLE_EOF; return 0; }
    }
    return 1;
}
SHIM(kernel32_ReadFileEx, 5) {
    Handle *f = hget(ARG(0));
    uint32_t buf = ARG(1), n = ARG(2), ov = ARG(3), done = ARG(4);
    if (!f || f->type != H_FILE) { LAST_ERROR = ERROR_INVALID_HANDLE; return 0; }
    WATCH_BULK(buf, n, "ReadFileEx");
    if (trace_files > 0) rt_log("[file] ReadFileEx h=0x%x n=%u off=%lld (from 0x%x)", ARG(0), n, (long long)ov_offset(ov), rd32(c->esp));
    ssize_t r = pread(f->fd, G2H(buf), n, ov_offset(ov));
    uint32_t err = r < 0 ? file_error() : (r == 0 && n ? ERROR_HANDLE_EOF : 0);
    wr32(ov + 0, err ? 0xC0000011u : 0); wr32(ov + 4, r > 0 ? (uint32_t)r : 0);
    apc_queue(done, err, r > 0 ? (uint32_t)r : 0, ov);
    LAST_ERROR = 0;
    return 1;
}
SHIM(kernel32_GetOverlappedResult, 4) {
    if (trace_files > 0) rt_log("[file] GetOverlappedResult h=0x%x wait=%u -> %u bytes", ARG(0), ARG(3), rd32(ARG(1) + 4));
    uint32_t ov = ARG(1);
    if (ARG(2)) wr32(ARG(2), rd32(ov + 4));
    if (rd32(ov) == 0xC0000011u) { LAST_ERROR = ERROR_HANDLE_EOF; return 0; }
    return 1;
}
SHIM(kernel32_WriteFile, 5) {
    Handle *f = hget(ARG(0));
    uint32_t buf = ARG(1), n = ARG(2), outp = ARG(3), ov = ARG(4);
    if (!f && (ARG(0) == 0xFFFFFFF5u || ARG(0) == 0xFFFFFFF4u)) {
        // Silence noisy guest stdout/stderr debug resource dumps (7,700+ FUSE writes/session!)
        // just like Windows GUI apps with no console attached, unless RT_VERBOSE=1.
        if (!rt_verbose) {
            if (outp) wr32(outp, n);
            if (ov) ov_done(ov, 0, n);
            return 1;
        }
    }
    int fd = f && f->type == H_FILE ? f->fd : (ARG(0) == 0xFFFFFFF5u || ARG(0) == 0xFFFFFFF4u ? 2 : -1);
    if (fd < 0) { LAST_ERROR = ERROR_INVALID_HANDLE; return 0; }
    ssize_t r = ov ? pwrite(fd, G2H(buf), n, ov_offset(ov)) : write(fd, G2H(buf), n);
    if (r < 0) { LAST_ERROR = file_error(); return 0; }
    if (outp) wr32(outp, (uint32_t)r);
    if (ov) ov_done(ov, 0, (uint32_t)r);
    return 1;
}
SHIM(kernel32_SetFilePointer, 4) {
    Handle *f = hget(ARG(0));
    if (!f || f->type != H_FILE) { LAST_ERROR = ERROR_INVALID_HANDLE; return 0xFFFFFFFFu; }
    int64_t off = (int32_t)ARG(1);
    if (ARG(2)) off = (int64_t)(((uint64_t)rd32(ARG(2)) << 32) | ARG(1));
    off_t r = lseek(f->fd, off, ARG(3) == 0 ? SEEK_SET : ARG(3) == 1 ? SEEK_CUR : SEEK_END);
    if (r < 0) { LAST_ERROR = 131; return 0xFFFFFFFFu; }
    if (ARG(2)) wr32(ARG(2), (uint32_t)((uint64_t)r >> 32));
    LAST_ERROR = 0;
    return (uint32_t)r;
}
SHIM(kernel32_SetEndOfFile, 1) {
    Handle *f = hget(ARG(0));
    if (!f || f->type != H_FILE) return 0;
    return ftruncate(f->fd, lseek(f->fd, 0, SEEK_CUR)) == 0;
}
SHIM(kernel32_GetFileSize, 2) {
    Handle *f = hget(ARG(0)); struct stat st;
    if (!f || f->type != H_FILE || fstat(f->fd, &st)) { LAST_ERROR = ERROR_INVALID_HANDLE; return 0xFFFFFFFFu; }
    if (ARG(1)) wr32(ARG(1), (uint32_t)((uint64_t)st.st_size >> 32));
    return (uint32_t)st.st_size;
}
static uint32_t attrs_of(struct stat *st) { return S_ISDIR(st->st_mode) ? 0x10 : 0x80; }   // DIRECTORY / NORMAL
SHIM(kernel32_GetFileAttributesA, 1) {
    char p[1024]; struct stat st;
    if (stat(rt_host_path(STR(0), p, sizeof p), &st)) { LAST_ERROR = file_error(); return 0xFFFFFFFFu; }
    return attrs_of(&st);
}
SHIM(kernel32_DeleteFileA, 1) { char p[1024]; if (unlink(rt_host_path(STR(0), p, sizeof p))) { LAST_ERROR = file_error(); return 0; } return 1; }
SHIM(kernel32_CreateDirectoryA, 2) {
    char p[1024];
    rt_host_path(STR(0), p, sizeof p);
    mkdir_p_parent(p);
    if (mkdir(p, 0755)) { LAST_ERROR = errno == EEXIST ? ERROR_ALREADY_EXISTS : file_error(); return 0; }
    return 1;
}
SHIM(kernel32_RemoveDirectoryA, 1) { char p[1024]; if (rmdir(rt_host_path(STR(0), p, sizeof p))) { LAST_ERROR = file_error(); return 0; } return 1; }
SHIM(kernel32_MoveFileA, 2) {
    char a[1024], b[1024];
    if (rename(rt_host_path(STR(0), a, sizeof a), rt_host_path(STR(1), b, sizeof b))) { LAST_ERROR = file_error(); return 0; }
    return 1;
}
SHIM(kernel32_CopyFileA, 3) {
    char a[1024], b[1024];
    rt_host_path(STR(0), a, sizeof a); rt_host_path(STR(1), b, sizeof b);
    if (ARG(2) && access(b, F_OK) == 0) { LAST_ERROR = 80; return 0; }
    int in = open(a, O_RDONLY); if (in < 0) { LAST_ERROR = file_error(); return 0; }
    int out = open(b, O_WRONLY | O_CREAT | O_TRUNC, 0644); if (out < 0) { close(in); LAST_ERROR = file_error(); return 0; }
    char buf[65536]; ssize_t r;
    while ((r = read(in, buf, sizeof buf)) > 0) write(out, buf, (size_t)r);
    close(in); close(out);
    return 1;
}
SHIM(kernel32_GetDiskFreeSpaceA, 5) {
    struct statfs s; if (statfs(rt_data_dir[0] ? rt_data_dir : ".", &s)) return 0;
    uint64_t freeb = (uint64_t)s.f_bavail * s.f_bsize, tot = (uint64_t)s.f_blocks * s.f_bsize;
    uint32_t spc = 8, bps = 512, cl = spc * bps;
    if (ARG(1)) wr32(ARG(1), spc);
    if (ARG(2)) wr32(ARG(2), bps);
    if (ARG(3)) wr32(ARG(3), (uint32_t)(freeb / cl > 0xFFFFFFFFull ? 0xFFFFFFFFu : freeb / cl));
    if (ARG(4)) wr32(ARG(4), (uint32_t)(tot / cl > 0xFFFFFFFFull ? 0xFFFFFFFFu : tot / cl));
    return 1;
}
// WIN32_FIND_DATAA: attrs, 3 FILETIMEs, sizeHigh, sizeLow, 2 reserved, cFileName[260], cAlternateFileName[14]
static void unix_to_filetime(time_t t, uint32_t ft) { uint64_t v = ((uint64_t)t + 11644473600ull) * 10000000ull; wr32(ft, (uint32_t)v); wr32(ft + 4, (uint32_t)(v >> 32)); }
static int find_next(Handle *f, uint32_t fd) {
    struct dirent *e;
    while ((e = readdir(f->dir))) {
        if (fnmatch(f->pattern, e->d_name, FNM_CASEFOLD)) continue;
        char full[1400]; struct stat st;
        snprintf(full, sizeof full, "%s/%s", f->dirpath, e->d_name);
        if (stat(full, &st)) continue;
        memset(G2H(fd), 0, 320);
        wr32(fd, attrs_of(&st));
        #ifdef __APPLE__
        unix_to_filetime(st.st_birthtime, fd + 4);
#else
        unix_to_filetime(st.st_ctime, fd + 4);
#endif
        unix_to_filetime(st.st_atime, fd + 12); unix_to_filetime(st.st_mtime, fd + 20);
        wr32(fd + 28, (uint32_t)((uint64_t)st.st_size >> 32)); wr32(fd + 32, (uint32_t)st.st_size);
        snprintf((char *)G2H(fd + 44), 260, "%s", e->d_name);
        return 1;
    }
    return 0;
}
SHIM(kernel32_FindFirstFileA, 2) {
    char p[1024]; rt_host_path(STR(0), p, sizeof p);
    char *slash = strrchr(p, '/');
    uint32_t h = hnew(H_FIND); Handle *f = hget(h);
    if (slash) { *slash = 0; snprintf(f->dirpath, sizeof f->dirpath, "%s", *p ? p : "/"); snprintf(f->pattern, sizeof f->pattern, "%s", slash + 1); }
    else { snprintf(f->dirpath, sizeof f->dirpath, "."); snprintf(f->pattern, sizeof f->pattern, "%s", p); }
    if (!strcmp(f->pattern, "*.*")) strcpy(f->pattern, "*");
    f->dir = opendir(f->dirpath);
    if (!f->dir || !find_next(f, ARG(1))) { f->type = H_FREE; if (f->dir) closedir(f->dir); f->dir = NULL; LAST_ERROR = ERROR_FILE_NOT_FOUND; return INVALID_HANDLE; }
    return h;
}
SHIM(kernel32_FindNextFileA, 2) {
    Handle *f = hget(ARG(0));
    if (!f || f->type != H_FIND) return 0;
    if (!find_next(f, ARG(1))) { LAST_ERROR = ERROR_NO_MORE_FILES; return 0; }
    return 1;
}
SHIM(kernel32_FindClose, 1) {
    Handle *f = hget(ARG(0));
    if (!f || f->type != H_FIND) return 0;
    if (f->dir) closedir(f->dir);
    f->dir = NULL; f->type = H_FREE;
    return 1;
}
static char cwd_win[260];
SHIM(kernel32_GetCurrentDirectoryA, 2) {
    if (!cwd_win[0]) snprintf(cwd_win, sizeof cwd_win, "%s", rt_game.win_dir);
    uint32_t n = (uint32_t)strlen(cwd_win);
    if (ARG(0) <= n) return n + 1;
    memcpy(G2H(ARG(1)), cwd_win, n + 1);
    return n;
}
SHIM(kernel32_SetCurrentDirectoryA, 1) { snprintf(cwd_win, sizeof cwd_win, "%s", STR(0)); return 1; }

// ---------------- INI files ----------------
static int ini_find(FILE *f, const char *sec, const char *key, char *out, size_t n) {
    char line[1024]; int in = 0;
    while (fgets(line, sizeof line, f)) {
        char *s = line; while (*s == ' ' || *s == '\t') s++;
        s[strcspn(s, "\r\n")] = 0;
        if (*s == '[') { char *e = strchr(s, ']'); if (e) *e = 0; in = !strcasecmp(s + 1, sec); continue; }
        if (!in) continue;
        char *eq = strchr(s, '='); if (!eq) continue;
        *eq = 0; char *k = s; char *ke = eq; while (ke > k && (ke[-1] == ' ' || ke[-1] == '\t')) *--ke = 0;
        if (!strcasecmp(k, key)) { char *v = eq + 1; while (*v == ' ') v++; snprintf(out, n, "%s", v); return 1; }
    }
    return 0;
}
SHIM(kernel32_GetPrivateProfileStringA, 6) {
    const char *sec = STR(0), *key = STR(1), *def = STR(2);
    uint32_t out = ARG(3), n = ARG(4);
    char p[1024], v[1024] = "";
    rt_host_path(STR(5), p, sizeof p);
    FILE *f = fopen(p, "r");
    if (trace_files < 0) trace_files = getenv("RT_TRACE_FILES") != NULL;
    if (trace_files) rt_log("[file] GetPrivateProfileString [%s] %s in %s (%s)", sec ? sec : "", key ? key : "", STR(5), f ? "found file" : strerror(errno));
    int found = f && sec && key && ini_find(f, sec, key, v, sizeof v);
    if (f) fclose(f);
    if (!found) snprintf(v, sizeof v, "%s", def ? def : "");
    if (!n) return 0;
    size_t len = strlen(v); if (len > n - 1) len = n - 1;
    memcpy(G2H(out), v, len); wr8(out + (uint32_t)len, 0);
    return (uint32_t)len;
}
SHIM(kernel32_WritePrivateProfileStringA, 4) {
    const char *sec = STR(0), *key = STR(1), *val = STR(2);
    char p[1024]; rt_host_path(STR(3), p, sizeof p);
    if (trace_files < 0) trace_files = getenv("RT_TRACE_FILES") != NULL;
    if (trace_files) rt_log("[file] WritePrivateProfileString [%s] %s=%s in %s -> %s", sec ? sec : "", key ? key : "", val ? val : "", STR(3), p);
    mkdir_p_parent(p);
    FILE *f = fopen(p, "r");
    char *buf = NULL; size_t len = 0;
    if (f) { fseek(f, 0, SEEK_END); len = (size_t)ftell(f); fseek(f, 0, SEEK_SET); buf = malloc(len + 1); len = fread(buf, 1, len, f); buf[len] = 0; fclose(f); }
    FILE *o = fopen(p, "w");
    if (!o) {
        rt_log("[file] WritePrivateProfileString FAILED (%s): %s", strerror(errno), p);
        free(buf);
        return 0;
    }
    int in = 0, done = 0, seen_sec = 0;
    char *save = NULL;
    for (char *line = buf ? strtok_r(buf, "\n", &save) : NULL; line; line = strtok_r(NULL, "\n", &save)) {
        char *s = line; s[strcspn(s, "\r")] = 0;
        char *st = s; while (*st == ' ' || *st == '\t') st++;
        if (*st == '[') {
            if (in && !done && key && val) { fprintf(o, "%s=%s\r\n", key, val); done = 1; }
            char name[256]; snprintf(name, sizeof name, "%s", st + 1); char *e = strchr(name, ']'); if (e) *e = 0;
            in = !strcasecmp(name, sec); if (in) seen_sec = 1;
            if (in && !key) continue;
        } else if (in && key) {
            char *eq = strchr(st, '=');
            if (eq) {
                char *ke = eq; while (ke > st && (ke[-1] == ' ' || ke[-1] == '\t')) ke--;
                char k[256]; snprintf(k, sizeof k, "%.*s", (int)(ke - st), st);
                if (!strcasecmp(k, key)) { if (val && !done) fprintf(o, "%s=%s\r\n", key, val); done = 1; continue; }
            }
        } else if (in && !key) continue;
        fprintf(o, "%s\r\n", s);
    }
    if (!done && key && val) { if (!seen_sec || !in) fprintf(o, "[%s]\r\n", sec); fprintf(o, "%s=%s\r\n", key, val); }
    fclose(o); free(buf);
    return 1;
}

// ---------------- memory ----------------
SHIM(kernel32_VirtualAlloc, 4) {
    uint32_t a = gvm_alloc(ARG(0), ARG(1), (ARG(2) & 0x1000) != 0, ARG(3));
    if (!a) LAST_ERROR = 8;   // ERROR_NOT_ENOUGH_MEMORY
    return a;
}
SHIM(kernel32_VirtualFree, 3) {
    if (ARG(2) & 0x8000) return gvm_free(ARG(0));   // MEM_RELEASE
    return 1;                                      // MEM_DECOMMIT: keep the pages
}
SHIM(kernel32_HeapAlloc, 3) {
    uint32_t p = (ARG(1) & 8) ? gcalloc(1, ARG(2)) : gmalloc(ARG(2));   // HEAP_ZERO_MEMORY
    return p;
}
SHIM(kernel32_HeapFree, 3) { gfree(ARG(2)); return 1; }
SHIM(kernel32_GetProcessHeap, 0) { return rt_process_heap; }
SHIM(kernel32_GlobalAlloc, 2) { return (ARG(0) & 0x40) ? gcalloc(1, ARG(1)) : gmalloc(ARG(1)); }
SHIM(kernel32_GlobalFree, 1) { gfree(ARG(0)); return 0; }
SHIM(kernel32_GlobalLock, 1) { return ARG(0); }
SHIM(kernel32_GlobalUnlock, 1) { return 1; }

// ---------------- time ----------------
SHIM(kernel32_QueryPerformanceFrequency, 1) { wr64(ARG(0), 10000000ull); return 1; }
SHIM(kernel32_QueryPerformanceCounter, 1) {
#ifdef __APPLE__
    static mach_timebase_info_data_t tb; if (!tb.denom) mach_timebase_info(&tb);
    uint64_t ns = mach_absolute_time() * tb.numer / tb.denom;
#else
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t ns = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
    wr64(ARG(0), ns / 100);
    return 1;
}
SHIM(kernel32_GetSystemTimeAsFileTime, 1) {
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t v = ((uint64_t)ts.tv_sec + 11644473600ull) * 10000000ull + (uint64_t)ts.tv_nsec / 100;
    wr64(ARG(0), v);
    return 0;
}
SHIM(kernel32_FileTimeToLocalFileTime, 2) {
    uint64_t v = rd64(ARG(0)); time_t t = (time_t)(v / 10000000ull - 11644473600ull);
    struct tm lt; localtime_r(&t, &lt);
    wr64(ARG(1), v + (uint64_t)((int64_t)lt.tm_gmtoff * 10000000ll));
    return 1;
}
SHIM(kernel32_FileTimeToSystemTime, 2) {
    uint64_t v = rd64(ARG(0)); time_t t = (time_t)(v / 10000000ull - 11644473600ull);
    struct tm g; gmtime_r(&t, &g);
    uint32_t st = ARG(1);
    wr16(st, (uint16_t)(g.tm_year + 1900)); wr16(st + 2, (uint16_t)(g.tm_mon + 1)); wr16(st + 4, (uint16_t)g.tm_wday);
    wr16(st + 6, (uint16_t)g.tm_mday); wr16(st + 8, (uint16_t)g.tm_hour); wr16(st + 10, (uint16_t)g.tm_min);
    wr16(st + 12, (uint16_t)g.tm_sec); wr16(st + 14, (uint16_t)((v / 10000) % 1000));
    return 1;
}

// ---------------- process / system ----------------
static uint32_t cmdline_a;
extern char rt_cmdline[1024];
SHIM(kernel32_GetCommandLineA, 0) { if (!cmdline_a) cmdline_a = gstrdup(rt_cmdline); return cmdline_a; }
static uint32_t mod_handle_for(const char *name);
static int is_loaded_sys_dll(const char *n) {
    if (!n || !*n) return 0;
    const char *b = strrchr(n, '\\'); if (!b) b = strrchr(n, '/');
    b = b ? b + 1 : n;
    char tmp[64]; size_t len = strlen(b);
    if (len >= sizeof tmp) return 0;
    memcpy(tmp, b, len + 1);
    if (len > 4 && !strcasecmp(tmp + len - 4, ".dll")) tmp[len - 4] = 0;
    static const char *const dlls[] = {
        "kernel32", "user32", "gdi32", "advapi32", "shell32", "ole32", "oleaut32",
        "winmm", "d3d9", "dsound", "dinput8", "xinput1_3", "xinput1_4", "wmvcore",
        "avifil32", "msvfw32", "ntdll", NULL
    };
    for (int i = 0; dlls[i]; i++) if (!strcasecmp(tmp, dlls[i])) return 1;
    return 0;
}
SHIM(kernel32_GetModuleHandleA, 1) {
    const char *n = STR(0);
    if (!n || !strcasecmp(n, rt_game.exe)) return gimage_base;
    if (is_loaded_sys_dll(n)) return mod_handle_for(n);
    LAST_ERROR = 126; return 0;
}
SHIM(kernel32_GetModuleHandleW, 1) {
    char n[260]; if (!ARG(0)) return gimage_base;
    w_to_utf8(WSTR(0), n, sizeof n);
    if (!strcasecmp(n, rt_game.exe)) return gimage_base;
    if (is_loaded_sys_dll(n)) return mod_handle_for(n);
    LAST_ERROR = 126; return 0;
}
SHIM(kernel32_K32GetModuleFileNameExA, 4) {
    char p[512]; snprintf(p, sizeof p, "%s\\%s", rt_game.win_dir, rt_game.exe);
    uint32_t n = ARG(3); size_t len = strlen(p); if (len >= n) len = n - 1;
    memcpy(G2H(ARG(2)), p, len); wr8(ARG(2) + (uint32_t)len, 0);
    return (uint32_t)len;
}
SHIM(kernel32_GetStartupInfoW, 1) { memset(G2H(ARG(0)), 0, 68); wr32(ARG(0), 68); return 0; }
SHIM(kernel32_GetSystemInfo, 1) {
    uint32_t s = ARG(0); memset(G2H(s), 0, 36);
    uint32_t ncpu = rt_reported_cpus();
    wr16(s, 0);                // PROCESSOR_ARCHITECTURE_INTEL
    wr32(s + 4, 0x1000);       // page size
    wr32(s + 8, 0x10000); wr32(s + 12, 0x7FFEFFFF);
    wr32(s + 16, (1u << ncpu) - 1u);   // active processor mask
    wr32(s + 20, ncpu);        // logical processors
    wr32(s + 24, 586);
    wr32(s + 28, 0x10000);     // allocation granularity
    wr16(s + 32, 6); wr16(s + 34, 0x2A07);
    return 0;
}
SHIM(kernel32_IsProcessorFeaturePresent, 1) {
    switch (ARG(0)) {
    case 1: case 2: case 3: case 6: case 7: case 8: case 10: case 13: case 23: return 1;   // FP, MMX, XMMI, XMMI64, SSE3, fastfail...
    default: return 0;
    }
}
SHIM(kernel32_SetUnhandledExceptionFilter, 1) { return 0; }
SHIM(kernel32_DebugBreak, 0) { rt_log("[k32] DebugBreak from guest"); return 0; }
SHIM(kernel32_GetLastError, 0) { return LAST_ERROR; }
SHIM(kernel32_GetUserDefaultLangID, 0) { return 0x0409; }
// (OSVERSIONINFOEXA *, DWORD typeMask, DWORDLONG conditionMask): the 64-bit mask takes two stack slots
SHIM(kernel32_VerifyVersionInfoA, 4) { return 1; }   // "at least" checks: we are a modern Windows
RAWSHIM(kernel32_VerSetConditionMask) {   // (ULONGLONG mask, DWORD type, BYTE cond) -> ULONGLONG, stdcall 16 bytes
    uint64_t m = ARG64(0); uint32_t type = ARG(2); uint8_t cond = (uint8_t)ARG(3);
    for (int k = 0; k < 8; k++) if (type & (1u << k)) m |= (uint64_t)(cond & 7) << (3 * k);
    c->eax = (uint32_t)m; c->edx = (uint32_t)(m >> 32); c->esp += 16;
}
SHIM(kernel32_ExitProcess, 1) { rt_log("[k32] ExitProcess(%u)", ARG(0)); com_callsites_dump(); fflush(NULL); _exit((int)ARG(0)); }
SHIM(kernel32_CreateProcessA, 10) { LAST_ERROR = 2; return 0; }
SHIM(kernel32_MultiByteToWideChar, 6) {
    uint32_t src = ARG(2), dst = ARG(4); int32_t sl = (int32_t)ARG(3), dl = (int32_t)ARG(5);
    const char *s = gp(src); if (!s) return 0;
    size_t n = sl < 0 ? strlen(s) + 1 : (size_t)sl;
    uint16_t *tmp = malloc((n + 1) * 2 + 8);
    // CP_ACP/1252 and UTF-8: decode UTF-8 when it's valid, else Latin-1
    char *z = malloc(n + 1); memcpy(z, s, n); z[n] = 0;
    size_t k = 0;
    if (ARG(0) == 65001) { utf8_to_w(z, tmp, n + 2); k = w_len(tmp); if (sl < 0 || (n && !s[n - 1])) k++; }
    else { for (size_t i = 0; i < n; i++) tmp[k++] = (uint8_t)s[i]; }
    free(z);
    if (!dl) { free(tmp); return (uint32_t)k; }
    if ((size_t)dl < k) { free(tmp); LAST_ERROR = 122; return 0; }
    memcpy(G2H(dst), tmp, k * 2);
    free(tmp);
    return (uint32_t)k;
}

// ---------------- Additional Win32 APIs used by statically-linked MSVC CRT (GOG 2018 build) ----------------
SHIM(kernel32_SetLastError, 1) { LAST_ERROR = ARG(0); return 0; }
SHIM(kernel32_EncodePointer, 1) { return ARG(0); }
SHIM(kernel32_DecodePointer, 1) { return ARG(0); }
SHIM(kernel32_IsDebuggerPresent, 0) { return 0; }
SHIM(kernel32_AreFileApisANSI, 0) { return 1; }
SHIM(kernel32_GetACP, 0) { return 1252; }
SHIM(kernel32_GetOEMCP, 0) { return 437; }
SHIM(kernel32_IsValidCodePage, 1) { return 1; }
SHIM(kernel32_GetCPInfo, 2) {
    uint32_t p = ARG(1);
    if (!p) return 0;
    memset(G2H(p), 0, 20);
    wr32(p + 0, 1);         // MaxCharSize
    wr8(p + 4, '?');        // DefaultChar
    return 1;
}
SHIM(kernel32_GetConsoleCP, 0) { return 65001; }
SHIM(kernel32_GetConsoleMode, 2) { return 0; }
SHIM(kernel32_GetStdHandle, 1) { return ARG(0); }
SHIM(kernel32_SetStdHandle, 2) { return 1; }
SHIM(kernel32_GetFileType, 1) {
    uint32_t h = ARG(0);
    if (h == 0xFFFFFFF6u || h == 0xFFFFFFF5u || h == 0xFFFFFFF4u) return 2;   // FILE_TYPE_CHAR
    Handle *f = hget(h);
    return (f && f->type == H_FILE) ? 1 : 0;   // FILE_TYPE_DISK
}
SHIM(kernel32_ReadConsoleW, 5) { return 0; }
SHIM(kernel32_WriteConsoleW, 5) {
    uint32_t n = ARG(2), outp = ARG(3);
    if (outp) wr32(outp, n);
    return 1;
}
SHIM(kernel32_OutputDebugStringW, 1) {
    if (rt_verbose && ARG(0)) { char b[512]; w_to_utf8(WSTR(0), b, sizeof b); rt_log("[dbg] %s", b); }
    return 0;
}
SHIM(kernel32_SetEnvironmentVariableA, 2) { return 1; }
SHIM(kernel32_GetEnvironmentStringsW, 0) { return gcalloc(4, 2); }
SHIM(kernel32_FreeEnvironmentStringsW, 1) { gfree(ARG(0)); return 1; }
SHIM(kernel32_TerminateProcess, 2) { rt_log("[k32] TerminateProcess(%u)", ARG(1)); fflush(NULL); _exit((int)ARG(1)); }
SHIM(kernel32_UnhandledExceptionFilter, 1) { return 1; }
SHIM(kernel32_RaiseException, 4) { rt_log("[k32] RaiseException(code=0x%x flags=0x%x)", ARG(0), ARG(1)); return 0; }
SHIM(kernel32_RtlUnwind, 4) { return 0; }

// TLS (128 slots per thread)
#define RT_TLS_MAX 128
static uint32_t rt_tls_bitmap[RT_TLS_MAX / 32];
static pthread_mutex_t rt_tls_mu = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local uint32_t rt_tls_vals[RT_TLS_MAX];
SHIM(kernel32_TlsAlloc, 0) {
    pthread_mutex_lock(&rt_tls_mu);
    for (uint32_t i = 0; i < RT_TLS_MAX; i++) {
        if (!(rt_tls_bitmap[i >> 5] & (1u << (i & 31)))) {
            rt_tls_bitmap[i >> 5] |= (1u << (i & 31));
            rt_tls_vals[i] = 0;
            pthread_mutex_unlock(&rt_tls_mu);
            return i;
        }
    }
    pthread_mutex_unlock(&rt_tls_mu);
    LAST_ERROR = 8;
    return 0xFFFFFFFFu;
}
SHIM(kernel32_TlsFree, 1) {
    uint32_t i = ARG(0);
    if (i >= RT_TLS_MAX) return 0;
    pthread_mutex_lock(&rt_tls_mu);
    rt_tls_bitmap[i >> 5] &= ~(1u << (i & 31));
    pthread_mutex_unlock(&rt_tls_mu);
    return 1;
}
SHIM(kernel32_TlsGetValue, 1) {
    uint32_t i = ARG(0);
    LAST_ERROR = 0;
    return i < RT_TLS_MAX ? rt_tls_vals[i] : 0;
}
SHIM(kernel32_TlsSetValue, 2) {
    uint32_t i = ARG(0);
    if (i >= RT_TLS_MAX) { LAST_ERROR = 87; return 0; }
    rt_tls_vals[i] = ARG(1);
    return 1;
}

// Interlocked / CriticalSection
SHIM(kernel32_InitializeCriticalSectionAndSpinCount, 2) { cs_init_fields(ARG(0)); cs_get(ARG(0)); return 1; }
SHIM(kernel32_InterlockedIncrement, 1) { return (uint32_t)__atomic_add_fetch((int32_t *)G2H(ARG(0)), 1, __ATOMIC_SEQ_CST); }
SHIM(kernel32_InterlockedDecrement, 1) { return (uint32_t)__atomic_sub_fetch((int32_t *)G2H(ARG(0)), 1, __ATOMIC_SEQ_CST); }
SHIM(kernel32_InterlockedExchange, 2) { return (uint32_t)__atomic_exchange_n((int32_t *)G2H(ARG(0)), (int32_t)ARG(1), __ATOMIC_SEQ_CST); }
SHIM(kernel32_InterlockedExchangeAdd, 2) { return (uint32_t)__atomic_fetch_add((int32_t *)G2H(ARG(0)), (int32_t)ARG(1), __ATOMIC_SEQ_CST); }
SHIM(kernel32_InterlockedCompareExchange, 3) {
    int32_t expected = (int32_t)ARG(2);
    __atomic_compare_exchange_n((int32_t *)G2H(ARG(0)), &expected, (int32_t)ARG(1), 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return (uint32_t)expected;
}

// Heap & VirtualQuery
SHIM(kernel32_HeapReAlloc, 4) {
    uint32_t flags = ARG(1), p = ARG(2), n = ARG(3);
    uint32_t old = gmsize(p);
    uint32_t q = grealloc(p, n);
    if (q && (flags & 8) && n > old) memset(G2H(q + old), 0, n - old);
    return q;
}
SHIM(kernel32_HeapSize, 3) { return gmsize(ARG(2)); }
SHIM(kernel32_VirtualQuery, 3) {
    uint32_t addr = ARG(0), out = ARG(1), sz = ARG(2);
    if (!out || sz < 28) return 0;
    uint32_t base = 0, rsz = 0, state = 0, prot = 0;
    gvm_query(addr, &base, &rsz, &state, &prot);
    memset(G2H(out), 0, 28);
    wr32(out + 0, base); wr32(out + 4, base); wr32(out + 8, prot);
    wr32(out + 12, rsz); wr32(out + 16, state); wr32(out + 20, prot); wr32(out + 24, 0x20000);
    return 28;
}

// Wide file operations & FlushFileBuffers / SetFilePointerEx
SHIM(kernel32_CreateFileW, 7) {
    char wname[1024], p[1024];
    w_to_utf8(WSTR(0), wname, sizeof wname);
    rt_host_path(wname, p, sizeof p);
    uint32_t access = ARG(1), disp = ARG(4), flags = ARG(5);
    int o = (access & 0x40000000u) ? ((access & 0x80000000u) ? O_RDWR : O_WRONLY) : O_RDONLY;
    switch (disp) {
    case 1: o |= O_CREAT | O_EXCL; break;
    case 2: o |= O_CREAT | O_TRUNC; break;
    case 4: o |= O_CREAT; break;
    case 5: o |= O_TRUNC; break;
    default: break;
    }
    if (o & O_CREAT) mkdir_p_parent(p);
    int fd = open(p, o, 0644);
    if (fd < 0) { LAST_ERROR = file_error(); return INVALID_HANDLE; }
    uint32_t h = hnew(H_FILE); Handle *hd = hget(h);
    hd->fd = fd; hd->overlapped = (flags & 0x40000000u) != 0;
    LAST_ERROR = 0;
    return h;
}
SHIM(kernel32_DeleteFileW, 1) {
    char wname[1024], p[1024];
    w_to_utf8(WSTR(0), wname, sizeof wname);
    if (unlink(rt_host_path(wname, p, sizeof p))) { LAST_ERROR = file_error(); return 0; }
    return 1;
}
SHIM(kernel32_MoveFileExW, 3) {
    char wa[1024], wb[1024], a[1024], b[1024];
    w_to_utf8(WSTR(0), wa, sizeof wa); w_to_utf8(WSTR(1), wb, sizeof wb);
    if (rename(rt_host_path(wa, a, sizeof a), rt_host_path(wb, b, sizeof b))) { LAST_ERROR = file_error(); return 0; }
    return 1;
}
SHIM(kernel32_FlushFileBuffers, 1) {
    Handle *f = hget(ARG(0));
    if (!f || f->type != H_FILE) return 1;
    fsync(f->fd);
    return 1;
}
SHIM(kernel32_SetFilePointerEx, 5) {   // (hFile, LARGE_INTEGER dist[2 slots], PLARGE_INTEGER newPos, DWORD method)
    Handle *f = hget(ARG(0));
    if (!f || f->type != H_FILE) { LAST_ERROR = ERROR_INVALID_HANDLE; return 0; }
    int64_t dist = (int64_t)(((uint64_t)ARG(2) << 32) | ARG(1));
    uint32_t outp = ARG(3), meth = ARG(4);
    off_t r = lseek(f->fd, dist, meth == 0 ? SEEK_SET : meth == 1 ? SEEK_CUR : SEEK_END);
    if (r < 0) { LAST_ERROR = 131; return 0; }
    if (outp) wr64(outp, (uint64_t)r);
    LAST_ERROR = 0;
    return 1;
}

// Modules & GetProcAddress
#define RT_MOD_BASE 0x70000000u
static char rt_mods[64][128];
static int rt_nmods;
static uint32_t mod_handle_for(const char *name) {
    if (!name || !*name) return gimage_base;
    const char *base = strrchr(name, '\\');
    if (!base) base = strrchr(name, '/');
    base = base ? base + 1 : name;
    if (!strcasecmp(base, rt_game.exe)) return gimage_base;
    for (int i = 0; i < rt_nmods; i++) if (!strcasecmp(rt_mods[i], base)) return RT_MOD_BASE + (uint32_t)(i + 1) * 0x10000u;
    if (rt_nmods < 64) {
        snprintf(rt_mods[rt_nmods], sizeof rt_mods[0], "%s", base);
        rt_nmods++;
        return RT_MOD_BASE + (uint32_t)rt_nmods * 0x10000u;
    }
    return RT_MOD_BASE;
}
SHIM(kernel32_LoadLibraryW, 1) {
    char n[260]; w_to_utf8(WSTR(0), n, sizeof n);
    return mod_handle_for(n);
}
SHIM(kernel32_LoadLibraryExW, 3) {
    char n[260]; w_to_utf8(WSTR(0), n, sizeof n);
    return mod_handle_for(n);
}
SHIM(kernel32_FreeLibrary, 1) { return 1; }
SHIM(kernel32_GetModuleHandleExW, 3) {
    uint32_t flags = ARG(0), name = ARG(1), outp = ARG(2);
    uint32_t h = gimage_base;
    if (!(flags & 4) && name) {   // !GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
        char n[260]; w_to_utf8(WSTR(1), n, sizeof n);
        h = mod_handle_for(n);
    }
    if (outp) wr32(outp, h);
    return h != 0;
}
SHIM(kernel32_GetProcAddress, 2) {
    uint32_t mod = ARG(0), nm = ARG(1);
    if (!nm || nm < 0x10000u) return 0;   // ordinal lookup not used by CRT
    const char *name = (const char *)gp(nm);
    const char *dll = NULL;
    if (mod > RT_MOD_BASE) {
        uint32_t idx = (mod - RT_MOD_BASE) / 0x10000u;
        if (idx >= 1 && idx <= (uint32_t)rt_nmods) dll = rt_mods[idx - 1];
    }
    gfn f = rt_import_by_name(dll, name);
    if (!f) f = rt_import_by_name(NULL, name);
    if (!f && name) {
        if (!strcmp(name, "EncodePointer")) f = I_kernel32_EncodePointer;
        else if (!strcmp(name, "DecodePointer")) f = I_kernel32_DecodePointer;
        else if (!strcmp(name, "IsProcessorFeaturePresent")) f = I_kernel32_IsProcessorFeaturePresent;
        else if (!strcmp(name, "InitializeCriticalSectionAndSpinCount")) f = I_kernel32_InitializeCriticalSectionAndSpinCount;
    }
    return f ? rt_host_fn(f, name) : 0;
}
SHIM(kernel32_GetModuleFileNameA, 3) {
    char p[512]; snprintf(p, sizeof p, "%s\\%s", rt_game.win_dir, rt_game.exe);
    uint32_t out = ARG(1), n = ARG(2);
    if (!out || !n) return 0;
    size_t len = strlen(p); if (len >= n) len = n - 1;
    memcpy(G2H(out), p, len); wr8(out + (uint32_t)len, 0);
    return (uint32_t)len;
}
SHIM(kernel32_GetModuleFileNameW, 3) {
    char p[512]; snprintf(p, sizeof p, "%s\\%s", rt_game.win_dir, rt_game.exe);
    uint32_t out = ARG(1), n = ARG(2);
    if (!out || !n) return 0;
    utf8_to_w(p, (uint16_t *)G2H(out), n);
    return (uint32_t)w_len((const uint16_t *)G2H(out));
}
void I_psapi_GetModuleFileNameExA(CPU *c) { I_kernel32_K32GetModuleFileNameExA(c); }

// TimeZone & String/Locale helpers for MSVC CRT
SHIM(kernel32_GetTimeZoneInformation, 1) {
    uint32_t p = ARG(0);
    if (!p) return 0xFFFFFFFFu;
    memset(G2H(p), 0, 172);
    time_t now = time(NULL); struct tm lt; localtime_r(&now, &lt);
    wr32(p + 0, (uint32_t)(int32_t)(-lt.tm_gmtoff / 60));
    return 0;   // TIME_ZONE_ID_UNKNOWN
}
SHIM(kernel32_WideCharToMultiByte, 8) {
    uint32_t cp = ARG(0), src = ARG(2), dst = ARG(4), defused = ARG(7);
    int32_t sl = (int32_t)ARG(3), dl = (int32_t)ARG(5);
    if (defused) wr32(defused, 0);
    const uint16_t *w = gp(src);
    if (!w) return 0;
    size_t wn = sl < 0 ? w_len(w) + 1 : (size_t)sl;
    size_t cap = wn * 4 + 4;
    char *tmp = malloc(cap);
    size_t k = 0;
    if (cp == 65001) {
        uint16_t *z = malloc((wn + 1) * 2);
        memcpy(z, w, wn * 2); z[wn] = 0;
        w_to_utf8(z, tmp, cap);
        k = strlen(tmp);
        if (sl < 0 || (wn && w[wn - 1] == 0)) k++;
        free(z);
    } else {
        for (size_t i = 0; i < wn; i++) tmp[k++] = w[i] < 0x100 ? (char)w[i] : '?';
    }
    if (!dl) { free(tmp); return (uint32_t)k; }
    if ((size_t)dl < k) { free(tmp); LAST_ERROR = 122; return 0; }
    memcpy(G2H(dst), tmp, k);
    free(tmp);
    return (uint32_t)k;
}
SHIM(kernel32_GetStringTypeW, 4) {
    uint32_t info = ARG(0), src = ARG(1), out = ARG(3);
    int32_t sl = (int32_t)ARG(2);
    const uint16_t *w = gp(src);
    if (!w || !out) return 0;
    size_t n = sl < 0 ? w_len(w) + 1 : (size_t)sl;
    for (size_t i = 0; i < n; i++) {
        uint16_t ch = w[i], fl = 0;
        if (info == 1) {   // CT_CTYPE1
            if (ch >= 'A' && ch <= 'Z') fl |= 0x0001 | 0x0100;
            else if (ch >= 'a' && ch <= 'z') fl |= 0x0002 | 0x0100;
            else if (ch >= '0' && ch <= '9') fl |= 0x0004 | 0x0080;
            if ((ch >= 'A' && ch <= 'F') || (ch >= 'a' && ch <= 'f')) fl |= 0x0080;
            if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v' || ch == '\f') fl |= 0x0008;
            if (ch == ' ' || ch == '\t') fl |= 0x0040;
            if (ch < 0x20 || ch == 0x7F) fl |= 0x0020;
            if (ch >= 0x21 && ch <= 0x7E && !(fl & (0x0001 | 0x0002 | 0x0004))) fl |= 0x0010;
        }
        wr16(out + (uint32_t)(i * 2), fl);
    }
    return 1;
}
SHIM(kernel32_LCMapStringW, 6) {
    uint32_t flags = ARG(1), src = ARG(2), dst = ARG(4);
    int32_t sl = (int32_t)ARG(3), dl = (int32_t)ARG(5);
    const uint16_t *w = gp(src);
    if (!w) return 0;
    size_t n = sl < 0 ? w_len(w) + 1 : (size_t)sl;
    if (!dl) return (uint32_t)n;
    if ((size_t)dl < n) { LAST_ERROR = 122; return 0; }
    for (size_t i = 0; i < n; i++) {
        uint16_t ch = w[i];
        if ((flags & 0x0100) && ch >= 'A' && ch <= 'Z') ch = (uint16_t)(ch + 32);
        else if ((flags & 0x0200) && ch >= 'a' && ch <= 'z') ch = (uint16_t)(ch - 32);
        wr16(dst + (uint32_t)(i * 2), ch);
    }
    return (uint32_t)n;
}
SHIM(kernel32_CompareStringW, 6) {
    uint32_t flags = ARG(1), s1p = ARG(2), s2p = ARG(4);
    int32_t n1 = (int32_t)ARG(3), n2 = (int32_t)ARG(5);
    const uint16_t *a = gp(s1p), *b = gp(s2p);
    if (!a || !b) return 0;
    size_t l1 = n1 < 0 ? w_len(a) : (size_t)n1, l2 = n2 < 0 ? w_len(b) : (size_t)n2;
    size_t m = l1 < l2 ? l1 : l2;
    for (size_t i = 0; i < m; i++) {
        uint16_t c1 = a[i], c2 = b[i];
        if (flags & 1) {
            if (c1 >= 'A' && c1 <= 'Z') c1 += 32;
            if (c2 >= 'A' && c2 <= 'Z') c2 += 32;
        }
        if (c1 != c2) return c1 < c2 ? 1 : 3;
    }
    return l1 == l2 ? 2 : (l1 < l2 ? 1 : 3);
}

// ---- Additional Win32 helpers (DMC4 SE) ----
SHIM(kernel32_LoadLibraryA, 1) {
    const char *n = STR(0);
    return mod_handle_for(n ? n : "");
}
SHIM(kernel32_lstrlenA, 1) {
    const char *s = STR(0);
    return s ? (uint32_t)strlen(s) : 0;
}
SHIM(kernel32_lstrcpyA, 2) {
    uint32_t dst = ARG(0);
    const char *src = STR(1);
    if (!dst || !src) return 0;
    strcpy((char *)G2H(dst), src);
    return dst;
}
SHIM(kernel32_SetThreadExecutionState, 1) {
    uint32_t f = ARG(0);
    return f ? f : 0x80000000u;
}
SHIM(kernel32_ExpandEnvironmentStringsA, 3) {
    const char *src = STR(0);
    uint32_t dst = ARG(1), sz = ARG(2);
    if (!src) return 0;
    size_t n = strlen(src) + 1;
    if (dst && sz >= n) memcpy(G2H(dst), src, n);
    else if (dst && sz > 0) { memcpy(G2H(dst), src, sz - 1); wr8(dst + sz - 1, 0); }
    return (uint32_t)n;
}
SHIM(kernel32_GetDiskFreeSpaceExA, 4) {
    struct statfs s;
    if (statfs(rt_data_dir[0] ? rt_data_dir : ".", &s)) return 0;
    uint64_t avail = (uint64_t)s.f_bavail * (uint64_t)s.f_bsize;
    uint64_t total = (uint64_t)s.f_blocks * (uint64_t)s.f_bsize;
    uint64_t freeb = (uint64_t)s.f_bfree  * (uint64_t)s.f_bsize;
    if (ARG(1)) wr64(ARG(1), avail);
    if (ARG(2)) wr64(ARG(2), total);
    if (ARG(3)) wr64(ARG(3), freeb);
    return 1;
}
SHIM(kernel32_GetLocalTime, 1) {
    uint32_t st = ARG(0);
    if (!st) return 0;
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    struct tm lt; localtime_r(&ts.tv_sec, &lt);
    wr16(st + 0,  (uint16_t)(lt.tm_year + 1900));
    wr16(st + 2,  (uint16_t)(lt.tm_mon + 1));
    wr16(st + 4,  (uint16_t)lt.tm_wday);
    wr16(st + 6,  (uint16_t)lt.tm_mday);
    wr16(st + 8,  (uint16_t)lt.tm_hour);
    wr16(st + 10, (uint16_t)lt.tm_min);
    wr16(st + 12, (uint16_t)lt.tm_sec);
    wr16(st + 14, (uint16_t)(ts.tv_nsec / 1000000));
    return 0;
}
SHIM(kernel32_SystemTimeToFileTime, 2) {
    uint32_t st = ARG(0), ft = ARG(1);
    if (!st || !ft) return 0;
    struct tm g; memset(&g, 0, sizeof g);
    g.tm_year = (int)rd16(st + 0) - 1900;
    g.tm_mon  = (int)rd16(st + 2) - 1;
    g.tm_mday = (int)rd16(st + 6);
    g.tm_hour = (int)rd16(st + 8);
    g.tm_min  = (int)rd16(st + 10);
    g.tm_sec  = (int)rd16(st + 12);
    uint64_t ms = rd16(st + 14);
    time_t t = timegm(&g);
    uint64_t v = ((uint64_t)t + 11644473600ull) * 10000000ull + ms * 10000ull;
    wr64(ft, v);
    return 1;
}
SHIM(kernel32_CompareFileTime, 2) {
    uint64_t a = rd64(ARG(0)), b = rd64(ARG(1));
    return a < b ? 0xFFFFFFFFu : (a > b ? 1u : 0u);
}
SHIM(kernel32_GetDateFormatA, 6) {
    uint32_t st = ARG(2), dst = ARG(4), cch = ARG(5);
    int y, m, d;
    if (st) {
        y = rd16(st + 0); m = rd16(st + 2); d = rd16(st + 6);
    } else {
        time_t now = time(NULL); struct tm lt; localtime_r(&now, &lt);
        y = lt.tm_year + 1900; m = lt.tm_mon + 1; d = lt.tm_mday;
    }
    char buf[32];
    int n = snprintf(buf, sizeof buf, "%04d/%02d/%02d", y, m, d) + 1;
    if (cch == 0) return (uint32_t)n;
    if (!dst || cch < (uint32_t)n) { LAST_ERROR = 122; return 0; }
    memcpy(G2H(dst), buf, (size_t)n);
    return (uint32_t)n;
}

// ---- Additional Win32 helpers (DMC4 Vanilla / MSVC 2005-2008 CRT) ----
void rt_signal_event(uint32_t h) {
    pthread_mutex_lock(&h_mu);
    Handle *o = hget(h);
    if (o && o->type == H_EVENT) { o->signaled = 1; kick_obj(o); }
    pthread_mutex_unlock(&h_mu);
}
SHIM(kernel32_GetStartupInfoA, 1) {
    uint32_t p = ARG(0);
    if (p) { memset(G2H(p), 0, 68); wr32(p, 68); }
    return 0;
}
SHIM(kernel32_GetTickCount, 0) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull);
}
SHIM(kernel32_GetVersionExA, 1) {
    uint32_t p = ARG(0);
    if (!p) return 0;
    uint32_t sz = rd32(p);
    if (sz < 148) return 0;
    memset(G2H(p + 4), 0, sz - 4);
    wr32(p + 4, 6);        // dwMajorVersion (Windows 7)
    wr32(p + 8, 1);        // dwMinorVersion
    wr32(p + 12, 7601);    // dwBuildNumber
    wr32(p + 16, 2);       // VER_PLATFORM_WIN32_NT
    if (sz >= 156) { wr16(p + 148, 1); wr8(p + 154, 1); } // SP1, VER_NT_WORKSTATION
    return 1;
}
SHIM(kernel32_HeapCreate, 3) { return 0x00400001u; }
SHIM(kernel32_HeapDestroy, 1) { return 1; }
SHIM(kernel32_SetHandleCount, 1) { return ARG(0); }
SHIM(kernel32_GetEnvironmentStrings, 0) { return gcalloc(4, 1); }
SHIM(kernel32_FreeEnvironmentStringsA, 1) { if (ARG(0)) gfree(ARG(0)); return 1; }
SHIM(kernel32_GetConsoleOutputCP, 0) { return 1252; }
SHIM(kernel32_WriteConsoleA, 5) {
    uint32_t n = ARG(2), outp = ARG(3);
    if (outp) wr32(outp, n);
    return 1;
}
SHIM(kernel32_OutputDebugStringA, 1) {
    if (rt_verbose && ARG(0)) rt_log("[dbg] %s", STR(0));
    return 0;
}
SHIM(kernel32_LocalFileTimeToFileTime, 2) {
    uint64_t v = rd64(ARG(0));
    time_t t = (time_t)(v / 10000000ull - 11644473600ull);
    struct tm lt; localtime_r(&t, &lt);
    wr64(ARG(1), v - (uint64_t)((int64_t)lt.tm_gmtoff * 10000000ll));
    return 1;
}
SHIM(kernel32_SetFileTime, 4) { return 1; }
SHIM(kernel32_GetLocaleInfoA, 4) {
    uint32_t lctype = ARG(1) & 0xFFFFu, dst = ARG(2), cch = ARG(3);
    const char *val = "1252";
    switch (lctype) {
    case 0x000Eu: val = "."; break;       // LOCALE_SDECIMAL
    case 0x000Fu: val = ","; break;       // LOCALE_STHOUSAND
    case 0x0012u: val = "1"; break;       // LOCALE_ILZERO
    case 0x1004u: val = "1252"; break;    // LOCALE_IDEFAULTANSICODEPAGE
    case 0x000Bu: val = "437"; break;     // LOCALE_IDEFAULTCODEPAGE
    case 0x0001u: val = "ENU"; break;     // LOCALE_SABBREVLANGNAME
    case 0x0007u: val = "USA"; break;     // LOCALE_SABBREVCTRYNAME
    default:      val = ""; break;
    }
    uint32_t n = (uint32_t)strlen(val) + 1;
    if (cch == 0) return n;
    if (!dst || cch < n) { LAST_ERROR = 122; return 0; }
    memcpy(G2H(dst), val, n);
    return n;
}
SHIM(kernel32_GetStringTypeA, 5) {
    uint32_t info = ARG(1), src = ARG(2), out = ARG(4);
    int32_t sl = (int32_t)ARG(3);
    const uint8_t *s = gp(src);
    if (!s || !out) return 0;
    size_t n = sl < 0 ? strlen((const char *)s) + 1 : (size_t)sl;
    for (size_t i = 0; i < n; i++) {
        uint8_t ch = s[i]; uint16_t fl = 0;
        if (info == 1) { // CT_CTYPE1
            if (ch >= 'A' && ch <= 'Z') fl |= 0x0001 | 0x0100;
            else if (ch >= 'a' && ch <= 'z') fl |= 0x0002 | 0x0100;
            else if (ch >= '0' && ch <= '9') fl |= 0x0004 | 0x0080;
            if ((ch >= 'A' && ch <= 'F') || (ch >= 'a' && ch <= 'f')) fl |= 0x0080;
            if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v' || ch == '\f') fl |= 0x0008;
            if (ch == ' ' || ch == '\t') fl |= 0x0040;
            if (ch < 0x20 || ch == 0x7F) fl |= 0x0020;
            if (ch >= 0x21 && ch <= 0x7E && !(fl & (0x0001 | 0x0002 | 0x0004))) fl |= 0x0010;
        }
        wr16(out + (uint32_t)(i * 2), fl);
    }
    return 1;
}
SHIM(kernel32_LCMapStringA, 6) {
    uint32_t flags = ARG(1), src = ARG(2), dst = ARG(4);
    int32_t sl = (int32_t)ARG(3), dl = (int32_t)ARG(5);
    const uint8_t *s = gp(src);
    if (!s) return 0;
    size_t n = sl < 0 ? strlen((const char *)s) + 1 : (size_t)sl;
    if (!dl) return (uint32_t)n;
    if ((size_t)dl < n) { LAST_ERROR = 122; return 0; }
    for (size_t i = 0; i < n; i++) {
        uint8_t ch = s[i];
        if ((flags & 0x0100) && ch >= 'A' && ch <= 'Z') ch = (uint8_t)(ch + 32);
        else if ((flags & 0x0200) && ch >= 'a' && ch <= 'z') ch = (uint8_t)(ch - 32);
        wr8(dst + (uint32_t)i, ch);
    }
    return (uint32_t)n;
}
SHIM(kernel32_CompareStringA, 6) {
    uint32_t flags = ARG(1), s1p = ARG(2), s2p = ARG(4);
    int32_t n1 = (int32_t)ARG(3), n2 = (int32_t)ARG(5);
    const uint8_t *a = gp(s1p), *b = gp(s2p);
    if (!a || !b) return 0;
    size_t l1 = n1 < 0 ? strlen((const char *)a) : (size_t)n1;
    size_t l2 = n2 < 0 ? strlen((const char *)b) : (size_t)n2;
    size_t m = l1 < l2 ? l1 : l2;
    for (size_t i = 0; i < m; i++) {
        uint8_t c1 = a[i], c2 = b[i];
        if (flags & 1) {
            if (c1 >= 'A' && c1 <= 'Z') c1 += 32;
            if (c2 >= 'A' && c2 <= 'Z') c2 += 32;
        }
        if (c1 != c2) return c1 < c2 ? 1 : 3;
    }
    return l1 == l2 ? 2 : (l1 < l2 ? 1 : 3);
}
