#ifndef MHTOP_PROC_MGR_H
#define MHTOP_PROC_MGR_H

#include "types.h"

typedef struct {
    pid_t pid;
    uint64_t start_key;
    uint64_t cpu_ticks;
    uint64_t disk_bytes;
    uint64_t wkups;
    char app_bundle[64];
    bool metrics_available;
    bool rusage_available;
} ProcCacheEntry;

typedef struct {
    uid_t uid;
    char name[32];
} UidCacheEntry;

typedef struct {
    ProcCacheEntry *cache;
    int cache_count;
    ProcInfo *raw;
    int raw_count;
    uint64_t prev_wall_ticks;
    UidCacheEntry uid_cache[64];
    int uid_cache_count;
} ProcManager;

void proc_mgr_init(ProcManager *mgr);
int proc_mgr_sample(ProcManager *mgr);
int proc_mgr_build_view(const ProcManager *mgr, const UiState *ui,
                        ProcInfo **out_list);
int proc_mgr_send_signal(pid_t pid, int sig);
void proc_mgr_destroy(ProcManager *mgr);

#endif
