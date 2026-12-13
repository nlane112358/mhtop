#include "proc_inspect.h"
#include "proc_mgr.h"
#include "sys_cpu.h"
#include "sys_gpu.h"
#include "sys_mem.h"
#include "sys_power.h"
#include "types.h"
#include "ui.h"

#include <mach/mach_time.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static volatile sig_atomic_t keep_running = 1;

static void handle_exit_signal(int sig) {
    (void)sig;
    keep_running = 0;
}

static uint64_t monotonic_ms(void) {
    static mach_timebase_info_data_t timebase = {0, 0};
    if (timebase.denom == 0) (void)mach_timebase_info(&timebase);
    if (timebase.denom == 0) return 0;
    uint64_t ns = (uint64_t)(((__uint128_t)mach_absolute_time() *
                              timebase.numer) / timebase.denom);
    return ns / 1000000ULL;
}

static void history_push(MetricHistory *history, double cpu_pct,
                         double gpu_pct, double mem_pct) {
    history->cpu[history->head] = cpu_pct;
    history->gpu[history->head] = gpu_pct;
    history->mem[history->head] = mem_pct;
    history->head = (history->head + 1) % MHTOP_HIST_LEN;
    if (history->count < MHTOP_HIST_LEN) history->count++;
}

static void print_usage(const char *program) {
    fprintf(stderr, "Usage: %s [-d refresh_ms] [-h]\n", program);
}

static int parse_refresh_ms(const char *text) {
    char *end = NULL;
    errno = 0;
    long value = strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0') return -1;
    if (value < 200) value = 200;
    if (value > 60000) value = 60000;
    return (int)value;
}

int main(int argc, char **argv) {
    int refresh_ms = 1000;
    int option;
    while ((option = getopt(argc, argv, "d:h")) != -1) {
        switch (option) {
            case 'd':
                refresh_ms = parse_refresh_ms(optarg);
                if (refresh_ms < 0) {
                    print_usage(argv[0]);
                    return 1;
                }
                break;
            case 'h':
                print_usage(argv[0]);
                return 0;
            default:
                print_usage(argv[0]);
                return 1;
        }
    }

    (void)signal(SIGINT, handle_exit_signal);
    (void)signal(SIGTERM, handle_exit_signal);

    CpuMonitor cpu_monitor;
    GpuMonitor gpu_monitor;
    ProcManager proc_manager;
    UiState ui;

    cpu_monitor_init(&cpu_monitor);
    gpu_monitor_init(&gpu_monitor);
    proc_mgr_init(&proc_manager);
    ui_init(&ui, refresh_ms);

    CpuInfo cpu = {0};
    GpuStats gpu = {0};
    MemStats memory = {0};
    PowerStats power = {0};
    MetricHistory history = {0};
    ProcDetail detail = {0};
    pid_t detail_pid = 0;
    ProcInfo *processes = NULL;
    int process_count = 0;
    int total_processes = 0;
    uint64_t last_sample_ms = 0;
    bool have_sample = false;
    bool needs_redraw = true;

    while (keep_running) {
        uint64_t now_ms = monotonic_ms();
        bool sampled = false;
        if (!have_sample || (!ui.frozen &&
            now_ms - last_sample_ms >= (uint64_t)ui.refresh_ms)) {
            free(cpu.core_pcts);
            cpu.core_pcts = NULL;

            cpu_monitor_sample(&cpu_monitor, &cpu);
            gpu_monitor_sample(&gpu_monitor, &gpu);
            mem_sample(&memory);
            power_sample(&power);
            total_processes = proc_mgr_sample(&proc_manager);

            uint64_t used_memory = memory.app_mem + memory.wired + memory.compressed;
            double memory_pct = memory.total > 0
                                    ? 100.0 * (double)used_memory / (double)memory.total
                                    : 0.0;
            history_push(&history, cpu.avg_pct,
                         gpu.available ? (double)gpu.device_pct : 0.0,
                         memory_pct);

            last_sample_ms = now_ms;
            have_sample = true;
            sampled = true;
            ui.view_dirty = true;
            needs_redraw = true;
        }

        if (ui.view_dirty) {
            free(processes);
            processes = NULL;
            process_count = proc_mgr_build_view(&proc_manager, &ui, &processes);
            ui_sync_selection(&ui, processes, process_count);
            ui.view_dirty = false;
            needs_redraw = true;
        }

        if (ui.show_inspect && ui.selected_pid > 0 &&
            (sampled || ui.selected_pid != detail_pid)) {
            proc_inspect_fetch(ui.selected_pid, &detail);
            detail_pid = ui.selected_pid;
        }

        if (needs_redraw) {
            ui_render(&ui, &cpu, &gpu, &memory, &power, &history,
                      processes, process_count, total_processes, &detail);
            needs_redraw = false;
        }

        bool had_input = false;
        if (!ui_handle_input(&ui, processes, process_count, &had_input)) {
            keep_running = 0;
        }
        if (!ui.show_inspect) detail_pid = 0;
        if (had_input) needs_redraw = true;
    }

    free(cpu.core_pcts);
    free(processes);
    ui_shutdown();
    proc_mgr_destroy(&proc_manager);
    gpu_monitor_destroy(&gpu_monitor);
    cpu_monitor_destroy(&cpu_monitor);
    return 0;
}
