#ifndef MHTOP_SYS_CPU_H
#define MHTOP_SYS_CPU_H

#include "types.h"

typedef struct {
    char brand[128];
    int p_cores;
    int e_cores;
    integer_t *prev_ticks;
    natural_t prev_count;
} CpuMonitor;

void cpu_monitor_init(CpuMonitor *mon);
void cpu_monitor_sample(CpuMonitor *mon, CpuInfo *out);
void cpu_monitor_destroy(CpuMonitor *mon);

#endif
