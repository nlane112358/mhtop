#include "sys_power.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/ps/IOPSKeys.h>
#include <IOKit/ps/IOPowerSources.h>
#include <string.h>
#include <sys/sysctl.h>

void power_sample(PowerStats *out) {
    memset(out, 0, sizeof(*out));
    out->time_remaining_min = -1;
    out->thermal_level = -1;

    int thermal = -1;
    size_t thermal_size = sizeof(thermal);
    if (sysctlbyname("machdep.xcpm.cpu_thermal_level", &thermal,
                     &thermal_size, NULL, 0) == 0) {
        out->thermal_level = thermal;
    }

    CFTypeRef info = IOPSCopyPowerSourcesInfo();
    if (!info) return;
    CFArrayRef list = IOPSCopyPowerSourcesList(info);
    if (!list) {
        CFRelease(info);
        return;
    }

    CFIndex count = CFArrayGetCount(list);
    for (CFIndex i = 0; i < count; i++) {
        CFDictionaryRef desc = IOPSGetPowerSourceDescription(
            info, CFArrayGetValueAtIndex(list, i));
        if (!desc) continue;

        CFTypeRef current_ref = CFDictionaryGetValue(desc, CFSTR(kIOPSCurrentCapacityKey));
        CFTypeRef maximum_ref = CFDictionaryGetValue(desc, CFSTR(kIOPSMaxCapacityKey));
        int current = 0, maximum = 0;
        if (current_ref && maximum_ref &&
            CFGetTypeID(current_ref) == CFNumberGetTypeID() &&
            CFGetTypeID(maximum_ref) == CFNumberGetTypeID()) {
            (void)CFNumberGetValue((CFNumberRef)current_ref, kCFNumberIntType, &current);
            (void)CFNumberGetValue((CFNumberRef)maximum_ref, kCFNumberIntType, &maximum);
            if (maximum > 0) {
                out->has_battery = true;
                out->battery_pct = (current * 100) / maximum;
            }
        }

        CFTypeRef charging_ref = CFDictionaryGetValue(desc, CFSTR(kIOPSIsChargingKey));
        if (charging_ref && CFGetTypeID(charging_ref) == CFBooleanGetTypeID()) {
            out->is_charging = CFBooleanGetValue((CFBooleanRef)charging_ref);
        }

        CFTypeRef state_ref = CFDictionaryGetValue(desc, CFSTR(kIOPSPowerSourceStateKey));
        if (state_ref && CFGetTypeID(state_ref) == CFStringGetTypeID()) {
            out->on_ac = CFStringCompare((CFStringRef)state_ref,
                                         CFSTR(kIOPSACPowerValue), 0) == kCFCompareEqualTo;
        }

        CFTypeRef remaining_ref = CFDictionaryGetValue(desc, CFSTR(kIOPSTimeToEmptyKey));
        if (remaining_ref && CFGetTypeID(remaining_ref) == CFNumberGetTypeID()) {
            int minutes = -1;
            if (CFNumberGetValue((CFNumberRef)remaining_ref, kCFNumberIntType, &minutes) &&
                minutes > 0) {
                out->time_remaining_min = minutes;
            }
        }

        if (out->has_battery) break;
    }

    CFRelease(list);
    CFRelease(info);
}
