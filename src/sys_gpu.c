#include "sys_gpu.h"

#include <CoreFoundation/CoreFoundation.h>
#include <string.h>

static bool cf_dict_get_i64(CFDictionaryRef dict, CFStringRef key, int64_t *out) {
    CFTypeRef value = CFDictionaryGetValue(dict, key);
    if (!value || CFGetTypeID(value) != CFNumberGetTypeID()) return false;
    return CFNumberGetValue((CFNumberRef)value, kCFNumberSInt64Type, out);
}

static void extract_gpu_model(io_registry_entry_t entry, char *buf, size_t len) {
    if (len == 0) return;
    buf[0] = '\0';
    CFTypeRef prop = IORegistryEntrySearchCFProperty(
        entry, kIOServicePlane, CFSTR("model"), kCFAllocatorDefault,
        kIORegistryIterateRecursively | kIORegistryIterateParents);
    if (!prop) return;

    if (CFGetTypeID(prop) == CFStringGetTypeID()) {
        CFStringGetCString((CFStringRef)prop, buf, (CFIndex)len,
                           kCFStringEncodingUTF8);
    } else if (CFGetTypeID(prop) == CFDataGetTypeID()) {
        CFIndex data_len = CFDataGetLength((CFDataRef)prop);
        CFIndex copy_len = data_len < (CFIndex)(len - 1)
                               ? data_len : (CFIndex)(len - 1);
        if (copy_len > 0) {
            CFDataGetBytes((CFDataRef)prop, CFRangeMake(0, copy_len),
                           (UInt8 *)buf);
        }
        buf[copy_len] = '\0';
    }
    CFRelease(prop);
}

void gpu_monitor_init(GpuMonitor *mon) {
    memset(mon, 0, sizeof(*mon));
    strlcpy(mon->model, "GPU", sizeof(mon->model));

    CFMutableDictionaryRef match = IOServiceMatching("IOAccelerator");
    if (!match) return;

    io_iterator_t iter = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, match, &iter) != KERN_SUCCESS) {
        return;
    }

    io_registry_entry_t entry;
    while ((entry = IOIteratorNext(iter)) != IO_OBJECT_NULL) {
        CFTypeRef prop = IORegistryEntryCreateCFProperty(
            entry, CFSTR("PerformanceStatistics"), kCFAllocatorDefault, 0);
        if (prop && CFGetTypeID(prop) == CFDictionaryGetTypeID()) {
            int64_t probe = 0;
            if (cf_dict_get_i64((CFDictionaryRef)prop,
                                CFSTR("Device Utilization %"), &probe)) {
                mon->service = entry;
                extract_gpu_model(entry, mon->model, sizeof(mon->model));
                if (mon->model[0] == '\0') {
                    strlcpy(mon->model, "Apple GPU", sizeof(mon->model));
                }
                CFRelease(prop);
                break;
            }
        }
        if (prop) CFRelease(prop);
        IOObjectRelease(entry);
    }
    IOObjectRelease(iter);
}

void gpu_monitor_sample(GpuMonitor *mon, GpuStats *out) {
    memset(out, 0, sizeof(*out));
    strlcpy(out->model, mon->model, sizeof(out->model));
    if (mon->service == IO_OBJECT_NULL) return;

    CFTypeRef prop = IORegistryEntryCreateCFProperty(
        mon->service, CFSTR("PerformanceStatistics"), kCFAllocatorDefault, 0);
    if (!prop || CFGetTypeID(prop) != CFDictionaryGetTypeID()) {
        if (prop) CFRelease(prop);
        return;
    }

    CFDictionaryRef dict = (CFDictionaryRef)prop;
    if (cf_dict_get_i64(dict, CFSTR("Device Utilization %"), &out->device_pct)) {
        (void)cf_dict_get_i64(dict, CFSTR("Renderer Utilization %"), &out->renderer_pct);
        (void)cf_dict_get_i64(dict, CFSTR("Tiler Utilization %"), &out->tiler_pct);
        (void)cf_dict_get_i64(dict, CFSTR("In use system memory"), &out->in_use_bytes);
        (void)cf_dict_get_i64(dict, CFSTR("Alloc system memory"), &out->alloc_bytes);
        out->available = true;
    }
    CFRelease(prop);
}

void gpu_monitor_destroy(GpuMonitor *mon) {
    if (mon->service != IO_OBJECT_NULL) {
        IOObjectRelease(mon->service);
        mon->service = IO_OBJECT_NULL;
    }
}
