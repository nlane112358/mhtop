#ifndef MHTOP_SYS_GPU_H
#define MHTOP_SYS_GPU_H

#include "types.h"
#include <IOKit/IOKitLib.h>

typedef struct {
    io_registry_entry_t service;
    char model[64];
} GpuMonitor;

void gpu_monitor_init(GpuMonitor *mon);
void gpu_monitor_sample(GpuMonitor *mon, GpuStats *out);
void gpu_monitor_destroy(GpuMonitor *mon);

#endif
