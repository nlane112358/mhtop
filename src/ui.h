#ifndef MHTOP_UI_H
#define MHTOP_UI_H

#include "proc_inspect.h"
#include "types.h"

void ui_init(UiState *ui, int refresh_ms);
void ui_shutdown(void);
void ui_sync_selection(UiState *ui, const ProcInfo *procs, int nprocs);
void ui_render(UiState *ui, const CpuInfo *cpu, const GpuStats *gpu,
               const MemStats *mem, const PowerStats *pwr,
               const MetricHistory *hist, const ProcInfo *procs,
               int nprocs, int total_procs, const ProcDetail *detail);
bool ui_handle_input(UiState *ui, const ProcInfo *procs, int nprocs,
                     bool *had_input);

#endif
