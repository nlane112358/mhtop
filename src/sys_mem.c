#include "sys_mem.h"

#include <mach/mach.h>
#include <string.h>
#include <sys/sysctl.h>

void mem_sample(MemStats *out) {
    memset(out, 0, sizeof(*out));
    out->pressure_level = -1;

    size_t total_size = sizeof(out->total);
    (void)sysctlbyname("hw.memsize", &out->total, &total_size, NULL, 0);

    int pressure = -1;
    size_t pressure_size = sizeof(pressure);
    if (sysctlbyname("kern.memorystatus_vm_pressure_level", &pressure,
                     &pressure_size, NULL, 0) == 0) {
        out->pressure_level = pressure;
    }

    struct xsw_usage swap = {0};
    size_t swap_size = sizeof(swap);
    if (sysctlbyname("vm.swapusage", &swap, &swap_size, NULL, 0) == 0) {
        out->swap_total = swap.xsu_total;
        out->swap_used = swap.xsu_used;
    }

    vm_size_t page_size = 0;
    if (host_page_size(mach_host_self(), &page_size) != KERN_SUCCESS || page_size == 0) {
        return;
    }

    vm_statistics64_data_t vm = {0};
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    if (host_statistics64(mach_host_self(), HOST_VM_INFO64,
                          (host_info64_t)&vm, &count) != KERN_SUCCESS) {
        return;
    }

    uint64_t ps = (uint64_t)page_size;
    uint64_t app_pages = vm.internal_page_count > vm.purgeable_count
                             ? vm.internal_page_count - vm.purgeable_count : 0;
    out->app_mem = app_pages * ps;
    out->wired = (uint64_t)vm.wire_count * ps;
    out->active = (uint64_t)vm.active_count * ps;
    out->inactive = (uint64_t)vm.inactive_count * ps;
    out->compressed = (uint64_t)vm.compressor_page_count * ps;
    out->cached_files = ((uint64_t)vm.external_page_count +
                         (uint64_t)vm.purgeable_count) * ps;
}
