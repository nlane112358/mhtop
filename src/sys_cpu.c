#include "sys_cpu.h"

#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <time.h>

static int read_sysctl_int(const char *name) {
    int val = -1;
    size_t sz = sizeof(val);
    return sysctlbyname(name, &val, &sz, NULL, 0) == 0 ? val : -1;
}

static void read_sysctl_str(const char *name, char *buf, size_t len) {
    if (len == 0) return;
    size_t sz = len;
    if (sysctlbyname(name, buf, &sz, NULL, 0) != 0) {
        buf[0] = '\0';
    } else {
        buf[len - 1] = '\0';
    }
}

void cpu_monitor_init(CpuMonitor *mon) {
    memset(mon, 0, sizeof(*mon));
    read_sysctl_str("machdep.cpu.brand_string", mon->brand, sizeof(mon->brand));
    if (mon->brand[0] == '\0') {
        read_sysctl_str("hw.model", mon->brand, sizeof(mon->brand));
    }
    mon->p_cores = read_sysctl_int("hw.perflevel0.physicalcpu");
    mon->e_cores = read_sysctl_int("hw.perflevel1.physicalcpu");
}

void cpu_monitor_sample(CpuMonitor *mon, CpuInfo *out) {
    memset(out, 0, sizeof(*out));
    strlcpy(out->brand, mon->brand, sizeof(out->brand));
    out->p_cores = mon->p_cores;
    out->e_cores = mon->e_cores;

    (void)getloadavg(out->loadavg, 3);

    struct timeval boot_time = {0, 0};
    size_t boot_size = sizeof(boot_time);
    if (sysctlbyname("kern.boottime", &boot_time, &boot_size, NULL, 0) == 0) {
        time_t now = time(NULL);
        if (now > boot_time.tv_sec) {
            out->uptime_sec = (uint64_t)(now - boot_time.tv_sec);
        }
    }

    natural_t num_cpus = 0;
    processor_info_array_t cpu_info = NULL;
    mach_msg_type_number_t num_info = 0;
    if (host_processor_info(mach_host_self(), PROCESSOR_CPU_LOAD_INFO,
                            &num_cpus, &cpu_info, &num_info) != KERN_SUCCESS) {
        return;
    }

    double *pcts = calloc(num_cpus, sizeof(*pcts));
    if (!pcts) {
        vm_deallocate(mach_task_self(), (vm_address_t)cpu_info,
                      (vm_size_t)num_info * sizeof(integer_t));
        return;
    }

    if (mon->prev_count != num_cpus) {
        integer_t *new_ticks = calloc((size_t)num_cpus * CPU_STATE_MAX,
                                      sizeof(*new_ticks));
        if (!new_ticks) {
            free(pcts);
            vm_deallocate(mach_task_self(), (vm_address_t)cpu_info,
                          (vm_size_t)num_info * sizeof(integer_t));
            return;
        }
        free(mon->prev_ticks);
        mon->prev_ticks = new_ticks;
        mon->prev_count = num_cpus;
    }

    double sum = 0.0;
    for (natural_t i = 0; i < num_cpus; i++) {
        integer_t *cur = &cpu_info[i * CPU_STATE_MAX];
        integer_t *prev = &mon->prev_ticks[i * CPU_STATE_MAX];
        uint64_t user = cur[CPU_STATE_USER] >= prev[CPU_STATE_USER]
                            ? (uint64_t)(cur[CPU_STATE_USER] - prev[CPU_STATE_USER]) : 0;
        uint64_t system = cur[CPU_STATE_SYSTEM] >= prev[CPU_STATE_SYSTEM]
                              ? (uint64_t)(cur[CPU_STATE_SYSTEM] - prev[CPU_STATE_SYSTEM]) : 0;
        uint64_t nice = cur[CPU_STATE_NICE] >= prev[CPU_STATE_NICE]
                            ? (uint64_t)(cur[CPU_STATE_NICE] - prev[CPU_STATE_NICE]) : 0;
        uint64_t idle = cur[CPU_STATE_IDLE] >= prev[CPU_STATE_IDLE]
                            ? (uint64_t)(cur[CPU_STATE_IDLE] - prev[CPU_STATE_IDLE]) : 0;
        uint64_t total = user + system + nice + idle;

        pcts[i] = total > 0
                      ? 100.0 * (double)(user + system + nice) / (double)total
                      : 0.0;
        sum += pcts[i];
        memcpy(prev, cur, CPU_STATE_MAX * sizeof(integer_t));
    }

    vm_deallocate(mach_task_self(), (vm_address_t)cpu_info,
                  (vm_size_t)num_info * sizeof(integer_t));
    out->core_count = num_cpus;
    out->core_pcts = pcts;
    out->avg_pct = num_cpus > 0 ? sum / (double)num_cpus : 0.0;
}

void cpu_monitor_destroy(CpuMonitor *mon) {
    free(mon->prev_ticks);
    mon->prev_ticks = NULL;
    mon->prev_count = 0;
}
