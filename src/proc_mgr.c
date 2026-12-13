#include "proc_mgr.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <errno.h>
#include <libproc.h>
#include <limits.h>
#include <mach/mach_time.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <sys/time.h>

#ifndef P_TRANSLATED
#define P_TRANSLATED 0x00020000
#endif

static mach_timebase_info_data_t g_timebase = {0, 0};

static uint64_t mach_ticks_to_ns(uint64_t ticks) {
    if (g_timebase.denom == 0) (void)mach_timebase_info(&g_timebase);
    if (g_timebase.denom == 0) return ticks;
    return (uint64_t)(((__uint128_t)ticks * g_timebase.numer) / g_timebase.denom);
}

static const char *lookup_username(ProcManager *mgr, uid_t uid) {
    for (int i = 0; i < mgr->uid_cache_count; i++) {
        if (mgr->uid_cache[i].uid == uid) return mgr->uid_cache[i].name;
    }

    struct passwd *pw = getpwuid(uid);
    const char *resolved = pw ? pw->pw_name : "?";
    if (mgr->uid_cache_count < (int)(sizeof(mgr->uid_cache) / sizeof(mgr->uid_cache[0]))) {
        UidCacheEntry *entry = &mgr->uid_cache[mgr->uid_cache_count++];
        entry->uid = uid;
        strlcpy(entry->name, resolved, sizeof(entry->name));
        return entry->name;
    }
    return resolved;
}

static void extract_app_bundle(pid_t pid, char *out_bundle, size_t len) {
    if (len == 0) return;
    out_bundle[0] = '\0';

    char path[PROC_PIDPATHINFO_MAXSIZE];
    if (proc_pidpath(pid, path, sizeof(path)) <= 0) return;
    char *app_suffix = strstr(path, ".app/");
    if (!app_suffix) return;

    char *start = app_suffix;
    while (start > path && start[-1] != '/') start--;
    size_t bundle_len = (size_t)((app_suffix + 4) - start);
    if (bundle_len >= len) bundle_len = len - 1;
    memcpy(out_bundle, start, bundle_len);
    out_bundle[bundle_len] = '\0';
}

static uint64_t make_start_key(struct timeval start_time) {
    return (uint64_t)start_time.tv_sec * 1000000ULL +
           (uint64_t)start_time.tv_usec;
}

static int cmp_cache_by_pid(const void *a, const void *b) {
    pid_t pa = ((const ProcCacheEntry *)a)->pid;
    pid_t pb = ((const ProcCacheEntry *)b)->pid;
    return (pa > pb) - (pa < pb);
}

static int cmp_pid(const void *a, const void *b) {
    pid_t pa = *(const pid_t *)a;
    pid_t pb = *(const pid_t *)b;
    return (pa > pb) - (pa < pb);
}

static bool assertion_prevents_sleep(CFArrayRef assertions) {
    CFIndex count = CFArrayGetCount(assertions);
    for (CFIndex i = 0; i < count; i++) {
        CFTypeRef value = CFArrayGetValueAtIndex(assertions, i);
        if (!value || CFGetTypeID(value) != CFDictionaryGetTypeID()) continue;
        CFDictionaryRef dict = (CFDictionaryRef)value;
        CFTypeRef type = CFDictionaryGetValue(dict, kIOPMAssertionTypeKey);
        CFTypeRef level_value = CFDictionaryGetValue(dict, kIOPMAssertionLevelKey);
        if (!type || CFGetTypeID(type) != CFStringGetTypeID() ||
            !level_value || CFGetTypeID(level_value) != CFNumberGetTypeID()) {
            continue;
        }

        int level = kIOPMAssertionLevelOff;
        if (!CFNumberGetValue((CFNumberRef)level_value, kCFNumberIntType, &level) ||
            level != kIOPMAssertionLevelOn) {
            continue;
        }

        if (CFEqual(type, kIOPMAssertionTypePreventUserIdleSystemSleep) ||
            CFEqual(type, kIOPMAssertionTypePreventSystemSleep) ||
            CFEqual(type, kIOPMAssertionTypePreventUserIdleDisplaySleep) ||
            CFEqual(type, kIOPMAssertionTypeNoIdleSleep) ||
            CFEqual(type, kIOPMAssertionTypeNoDisplaySleep)) {
            return true;
        }
    }
    return false;
}

static pid_t *fetch_sleep_assertion_pids(int *out_count) {
    *out_count = 0;
    CFDictionaryRef assertions = NULL;
    if (IOPMCopyAssertionsByProcess(&assertions) != kIOReturnSuccess || !assertions) {
        return NULL;
    }

    CFIndex count = CFDictionaryGetCount(assertions);
    if (count <= 0 || (uint64_t)count > SIZE_MAX / sizeof(pid_t)) {
        CFRelease(assertions);
        return NULL;
    }

    const void **keys = malloc((size_t)count * sizeof(*keys));
    const void **values = malloc((size_t)count * sizeof(*values));
    pid_t *pids = malloc((size_t)count * sizeof(*pids));
    if (!keys || !values || !pids) {
        free(keys);
        free(values);
        free(pids);
        CFRelease(assertions);
        return NULL;
    }

    CFDictionaryGetKeysAndValues(assertions, keys, values);
    int active_count = 0;
    for (CFIndex i = 0; i < count; i++) {
        if (!keys[i] || !values[i] ||
            CFGetTypeID(keys[i]) != CFNumberGetTypeID() ||
            CFGetTypeID(values[i]) != CFArrayGetTypeID() ||
            !assertion_prevents_sleep((CFArrayRef)values[i])) {
            continue;
        }

        int pid_value = 0;
        if (CFNumberGetValue((CFNumberRef)keys[i], kCFNumberIntType, &pid_value) &&
            pid_value > 0) {
            pids[active_count++] = (pid_t)pid_value;
        }
    }

    free(keys);
    free(values);
    CFRelease(assertions);
    if (active_count == 0) {
        free(pids);
        return NULL;
    }

    qsort(pids, (size_t)active_count, sizeof(*pids), cmp_pid);
    *out_count = active_count;
    return pids;
}

static bool pid_prevents_sleep(const pid_t *pids, int count, pid_t pid) {
    if (!pids || count <= 0) return false;
    return bsearch(&pid, pids, (size_t)count, sizeof(*pids), cmp_pid) != NULL;
}

static const ProcCacheEntry *find_cache_entry(const ProcCacheEntry *cache,
                                               int count, pid_t pid,
                                               uint64_t start_key) {
    if (!cache || count <= 0) return NULL;
    ProcCacheEntry key = {.pid = pid};
    const ProcCacheEntry *hit = bsearch(&key, cache, (size_t)count,
                                        sizeof(*cache), cmp_cache_by_pid);
    return hit && hit->start_key == start_key ? hit : NULL;
}

typedef struct {
    SortField field;
    bool asc;
} SortCtx;

static int cmp_procs_r(void *thunk, const void *a, const void *b) {
    const SortCtx *ctx = thunk;
    const ProcInfo *pa = a;
    const ProcInfo *pb = b;
    int result = 0;

    switch (ctx->field) {
        case SORT_MEM:
            if (pa->mem_bytes != pb->mem_bytes)
                result = pa->mem_bytes > pb->mem_bytes ? -1 : 1;
            break;
        case SORT_DISK:
            if (pa->disk_bps != pb->disk_bps)
                result = pa->disk_bps > pb->disk_bps ? -1 : 1;
            break;
        case SORT_PID:
            if (pa->pid != pb->pid) result = pa->pid < pb->pid ? -1 : 1;
            break;
        case SORT_NAME:
            result = strcasecmp(pa->name, pb->name);
            break;
        case SORT_CPU:
        default:
            if (pa->cpu_pct != pb->cpu_pct)
                result = pa->cpu_pct > pb->cpu_pct ? -1 : 1;
            break;
    }

    if (result == 0 && pa->pid != pb->pid) result = pa->pid < pb->pid ? -1 : 1;
    return ctx->asc ? -result : result;
}

static bool matches_filter(const ProcInfo *proc, const char *filter) {
    if (filter[0] == '\0') return true;
    if (strcasestr(proc->name, filter) != NULL) return true;
    if (proc->app_bundle[0] != '\0' &&
        strcasestr(proc->app_bundle, filter) != NULL) return true;
    if (strcasestr(proc->user, filter) != NULL) return true;

    char pid_text[16];
    snprintf(pid_text, sizeof(pid_text), "%d", proc->pid);
    return strstr(pid_text, filter) != NULL;
}

typedef struct {
    pid_t pid;
    int idx;
} PidIdx;

static int cmp_pid_idx(const void *a, const void *b) {
    pid_t pa = ((const PidIdx *)a)->pid;
    pid_t pb = ((const PidIdx *)b)->pid;
    return (pa > pb) - (pa < pb);
}

static int find_pid_idx(const PidIdx *map, int count, pid_t pid) {
    PidIdx key = {.pid = pid};
    const PidIdx *hit = bsearch(&key, map, (size_t)count,
                                sizeof(*map), cmp_pid_idx);
    return hit ? hit->idx : -1;
}

static void build_tree_dfs(const ProcInfo *src, const int *head, const int *next,
                           bool *visited, int node, int depth,
                           ProcInfo *dst, int *dst_count) {
    if (visited[node]) return;
    visited[node] = true;
    ProcInfo copy = src[node];
    copy.tree_depth = depth > 10 ? 10 : depth;
    dst[(*dst_count)++] = copy;

    for (int child = head[node]; child != -1; child = next[child]) {
        build_tree_dfs(src, head, next, visited, child, depth + 1,
                       dst, dst_count);
    }
}

static void reorder_as_tree(ProcInfo *list, int count) {
    if (count <= 1) return;

    PidIdx *map = malloc((size_t)count * sizeof(*map));
    int *head = malloc((size_t)count * sizeof(*head));
    int *tail = malloc((size_t)count * sizeof(*tail));
    int *next = malloc((size_t)count * sizeof(*next));
    bool *is_root = malloc((size_t)count * sizeof(*is_root));
    ProcInfo *ordered = calloc((size_t)count, sizeof(*ordered));
    bool *visited = calloc((size_t)count, sizeof(*visited));

    if (!map || !head || !tail || !next || !is_root || !ordered || !visited) {
        goto cleanup;
    }

    for (int i = 0; i < count; i++) {
        map[i].pid = list[i].pid;
        map[i].idx = i;
        head[i] = -1;
        tail[i] = -1;
        next[i] = -1;
        is_root[i] = true;
    }
    qsort(map, (size_t)count, sizeof(*map), cmp_pid_idx);

    for (int i = 0; i < count; i++) {
        int parent_idx = find_pid_idx(map, count, list[i].ppid);
        if (parent_idx >= 0 && parent_idx != i) {
            is_root[i] = false;
            if (head[parent_idx] == -1) {
                head[parent_idx] = i;
                tail[parent_idx] = i;
            } else {
                next[tail[parent_idx]] = i;
                tail[parent_idx] = i;
            }
        }
    }

    int out_idx = 0;
    for (int i = 0; i < count; i++) {
        if (is_root[i]) {
            build_tree_dfs(list, head, next, visited, i, 0, ordered, &out_idx);
        }
    }
    for (int i = 0; i < count; i++) {
        if (!visited[i]) {
            build_tree_dfs(list, head, next, visited, i, 0, ordered, &out_idx);
        }
    }

    memcpy(list, ordered, (size_t)count * sizeof(*list));

cleanup:
    free(map);
    free(head);
    free(tail);
    free(next);
    free(is_root);
    free(ordered);
    free(visited);
}

static struct kinfo_proc *fetch_all_kinfo_procs(size_t *out_count) {
    *out_count = 0;
    int mib[3] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL};

    for (int attempt = 0; attempt < 4; attempt++) {
        size_t bytes = 0;
        if (sysctl(mib, 3, NULL, &bytes, NULL, 0) != 0 || bytes == 0) return NULL;

        size_t extra = bytes / 4 + 16 * sizeof(struct kinfo_proc);
        if (bytes > SIZE_MAX - extra) return NULL;
        size_t alloc_bytes = bytes + extra;
        struct kinfo_proc *buf = malloc(alloc_bytes);
        if (!buf) return NULL;

        size_t actual_bytes = alloc_bytes;
        if (sysctl(mib, 3, buf, &actual_bytes, NULL, 0) == 0 &&
            actual_bytes <= alloc_bytes) {
            *out_count = actual_bytes / sizeof(*buf);
            return buf;
        }

        int err = errno;
        free(buf);
        if (err != ENOMEM) return NULL;
    }
    return NULL;
}

void proc_mgr_init(ProcManager *mgr) {
    memset(mgr, 0, sizeof(*mgr));
}

int proc_mgr_sample(ProcManager *mgr) {
    size_t kinfo_count = 0;
    struct kinfo_proc *kinfo = fetch_all_kinfo_procs(&kinfo_count);
    if (!kinfo || kinfo_count == 0 || kinfo_count > INT_MAX) {
        free(kinfo);
        return mgr->raw_count;
    }

    uint64_t now_ticks = mach_absolute_time();
    uint64_t wall_ns = mgr->prev_wall_ticks > 0 && now_ticks > mgr->prev_wall_ticks
                           ? mach_ticks_to_ns(now_ticks - mgr->prev_wall_ticks) : 0;
    double wall_sec = wall_ns > 0 ? (double)wall_ns / 1e9 : 0.0;
    int sleep_count = 0;
    pid_t *sleep_pids = fetch_sleep_assertion_pids(&sleep_count);

    ProcInfo *raw = calloc(kinfo_count, sizeof(*raw));
    ProcCacheEntry *next_cache = calloc(kinfo_count, sizeof(*next_cache));
    if (!raw || !next_cache) {
        free(kinfo);
        free(sleep_pids);
        free(raw);
        free(next_cache);
        return mgr->raw_count;
    }

    int count = 0;
    for (size_t i = 0; i < kinfo_count; i++) {
        pid_t pid = kinfo[i].kp_proc.p_pid;
        if (pid <= 0) continue;

        uint64_t start_key = make_start_key(kinfo[i].kp_proc.p_starttime);
        const ProcCacheEntry *cached = find_cache_entry(mgr->cache,
                                                        mgr->cache_count,
                                                        pid, start_key);

        ProcInfo current = {0};
        current.pid = pid;
        current.ppid = kinfo[i].kp_eproc.e_ppid;
        current.uid = kinfo[i].kp_eproc.e_ucred.cr_uid;
        current.is_rosetta = (kinfo[i].kp_proc.p_flag & P_TRANSLATED) != 0;
        current.prevents_sleep = pid_prevents_sleep(sleep_pids, sleep_count, pid);
        strlcpy(current.user, lookup_username(mgr, current.uid), sizeof(current.user));
        strlcpy(current.name, kinfo[i].kp_proc.p_comm, sizeof(current.name));

        if (cached) {
            strlcpy(current.app_bundle, cached->app_bundle, sizeof(current.app_bundle));
        } else {
            extract_app_bundle(pid, current.app_bundle, sizeof(current.app_bundle));
        }

        uint64_t current_disk_bytes = 0;
        uint64_t current_wkups = 0;
        bool rusage_available = false;
        struct proc_taskallinfo task_info;
        if (proc_pidinfo(pid, PROC_PIDTASKALLINFO, 0, &task_info,
                         sizeof(task_info)) == (int)sizeof(task_info)) {
            current.metrics_available = true;
            current.threads = task_info.ptinfo.pti_threadnum;
            if (task_info.pbsd.pbi_name[0] != '\0') {
                strlcpy(current.name, task_info.pbsd.pbi_name, sizeof(current.name));
            }

            current.cpu_ticks = task_info.ptinfo.pti_total_user +
                                task_info.ptinfo.pti_total_system;
            if (cached && cached->metrics_available && wall_ns > 0 &&
                current.cpu_ticks >= cached->cpu_ticks) {
                uint64_t delta_ns = mach_ticks_to_ns(current.cpu_ticks - cached->cpu_ticks);
                current.cpu_pct = 100.0 * (double)delta_ns / (double)wall_ns;
            }

            struct rusage_info_v4 usage4;
            if (proc_pid_rusage(pid, RUSAGE_INFO_V4, (rusage_info_t *)&usage4) == 0) {
                current.mem_bytes = usage4.ri_phys_footprint;
                current_disk_bytes = usage4.ri_diskio_bytesread +
                                     usage4.ri_diskio_byteswritten;
                current_wkups = usage4.ri_interrupt_wkups;
                rusage_available = true;
                if (cached && cached->rusage_available && wall_sec > 0.0) {
                    if (current_disk_bytes >= cached->disk_bytes) {
                        current.disk_bps =
                            (double)(current_disk_bytes - cached->disk_bytes) / wall_sec;
                    }
                    if (current_wkups >= cached->wkups) {
                        current.wkups_per_sec =
                            (double)(current_wkups - cached->wkups) / wall_sec;
                    }
                }
            } else {
                struct rusage_info_v2 usage2;
                if (proc_pid_rusage(pid, RUSAGE_INFO_V2, (rusage_info_t *)&usage2) == 0) {
                    current.mem_bytes = usage2.ri_phys_footprint;
                } else {
                    current.mem_bytes = task_info.ptinfo.pti_resident_size;
                }
            }
        }

        ProcCacheEntry *entry = &next_cache[count];
        entry->pid = pid;
        entry->start_key = start_key;
        entry->cpu_ticks = current.cpu_ticks;
        entry->disk_bytes = current_disk_bytes;
        entry->wkups = current_wkups;
        entry->metrics_available = current.metrics_available;
        entry->rusage_available = rusage_available;
        strlcpy(entry->app_bundle, current.app_bundle, sizeof(entry->app_bundle));
        raw[count++] = current;
    }

    free(sleep_pids);
    free(kinfo);
    qsort(next_cache, (size_t)count, sizeof(*next_cache), cmp_cache_by_pid);

    free(mgr->cache);
    free(mgr->raw);
    mgr->cache = next_cache;
    mgr->cache_count = count;
    mgr->raw = raw;
    mgr->raw_count = count;
    mgr->prev_wall_ticks = now_ticks;
    return count;
}

int proc_mgr_build_view(const ProcManager *mgr, const UiState *ui,
                        ProcInfo **out_list) {
    *out_list = NULL;
    if (!mgr->raw || mgr->raw_count <= 0) return 0;

    ProcInfo *list = calloc((size_t)mgr->raw_count, sizeof(*list));
    if (!list) return 0;

    int visible_count = 0;
    for (int i = 0; i < mgr->raw_count; i++) {
        if (matches_filter(&mgr->raw[i], ui->filter)) {
            list[visible_count++] = mgr->raw[i];
        }
    }

    SortCtx sort = {.field = ui->sort_field, .asc = ui->sort_asc};
    qsort_r(list, (size_t)visible_count, sizeof(*list), &sort, cmp_procs_r);
    if (ui->tree_mode) reorder_as_tree(list, visible_count);

    *out_list = list;
    return visible_count;
}

int proc_mgr_send_signal(pid_t pid, int sig) {
    return kill(pid, sig);
}

void proc_mgr_destroy(ProcManager *mgr) {
    free(mgr->cache);
    free(mgr->raw);
    mgr->cache = NULL;
    mgr->cache_count = 0;
    mgr->raw = NULL;
    mgr->raw_count = 0;
}
