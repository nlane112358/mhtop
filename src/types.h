#ifndef MHTOP_TYPES_H
#define MHTOP_TYPES_H

#include <mach/mach.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#define MHTOP_HIST_LEN 40

typedef struct {
    char brand[128];
    int p_cores;
    int e_cores;
    natural_t core_count;
    double *core_pcts;
    double avg_pct;
    double loadavg[3];
    uint64_t uptime_sec;
} CpuInfo;

typedef struct {
    char model[64];
    int64_t device_pct;
    int64_t renderer_pct;
    int64_t tiler_pct;
    int64_t in_use_bytes;
    int64_t alloc_bytes;
    bool available;
} GpuStats;

typedef struct {
    uint64_t total;
    uint64_t app_mem;
    uint64_t wired;
    uint64_t active;
    uint64_t inactive;
    uint64_t compressed;
    uint64_t cached_files;
    uint64_t swap_total;
    uint64_t swap_used;
    int pressure_level;
} MemStats;

typedef struct {
    bool has_battery;
    int battery_pct;
    bool is_charging;
    bool on_ac;
    int time_remaining_min;
    int thermal_level;
} PowerStats;

typedef struct {
    double cpu[MHTOP_HIST_LEN];
    double gpu[MHTOP_HIST_LEN];
    double mem[MHTOP_HIST_LEN];
    int count;
    int head;
} MetricHistory;

typedef struct {
    pid_t pid;
    pid_t ppid;
    uid_t uid;
    char user[32];
    char name[64];
    char app_bundle[64];
    int threads;
    uint64_t cpu_ticks;
    double cpu_pct;
    uint64_t mem_bytes;
    double disk_bps;
    double wkups_per_sec;
    bool is_rosetta;
    bool prevents_sleep;
    bool metrics_available;
    int tree_depth;
} ProcInfo;

typedef enum {
    SORT_CPU = 0,
    SORT_MEM,
    SORT_DISK,
    SORT_PID,
    SORT_NAME
} SortField;

typedef struct {
    SortField sort_field;
    bool sort_asc;
    bool tree_mode;
    bool filter_editing;
    char filter[64];
    bool show_help;
    bool show_inspect;
    bool frozen;
    bool kill_prompt;
    bool view_dirty;
    int selected;
    pid_t selected_pid;
    int scroll;
    int refresh_ms;
    char status_msg[128];
} UiState;

#endif
