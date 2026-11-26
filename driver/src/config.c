/*
 * config.c — builds the device list from the bundle's Info.plist.
 *
 *   <key>VLBDevices</key>
 *   <array>
 *     <dict>
 *       <key>Name</key> <string>Virtual Loopback</string>     required
 *       <key>UID</key>  <string>VirtualLoopback_2ch</string>  default VirtualLoopback_<index>
 *       <key>Channels</key>   <integer>2</integer>            1 … 64, default 2
 *       <key>SampleRate</key> <real>48000</real>              default 48000
 *       <key>CanBeDefault</key>       <true/>                 default true
 *       <key>CanBeDefaultSystem</key> <false/>                default false
 *       <key>Hidden</key>             <false/>                default false
 *     </dict>
 *   </array>
 *
 * Invalid entries are skipped with a log message rather than failing the whole driver.
 */
#include "driver.h"

static CFStringRef copy_string(CFDictionaryRef dict, CFStringRef key)
{
    CFTypeRef v = CFDictionaryGetValue(dict, key);
    if (v && CFGetTypeID(v) == CFStringGetTypeID() && CFStringGetLength(v) > 0) return CFRetain(v);
    return NULL;
}

static bool get_bool(CFDictionaryRef dict, CFStringRef key, bool fallback)
{
    CFTypeRef v = CFDictionaryGetValue(dict, key);
    if (!v) return fallback;
    if (CFGetTypeID(v) == CFBooleanGetTypeID()) return CFBooleanGetValue(v);
    if (CFGetTypeID(v) == CFNumberGetTypeID()) {
        int i = 0;
        CFNumberGetValue(v, kCFNumberIntType, &i);
        return i != 0;
    }
    return fallback;
}

static bool get_number(CFDictionaryRef dict, CFStringRef key, CFNumberType type, void* out)
{
    CFTypeRef v = CFDictionaryGetValue(dict, key);
    return v && CFGetTypeID(v) == CFNumberGetTypeID() && CFNumberGetValue(v, type, out);
}

static bool uid_in_use(CFStringRef uid)
{
    for (UInt32 i = 0; i < gDriver.deviceCount; i++)
        if (CFEqual(gDriver.devices[i].config.uid, uid)) return true;
    return false;
}

/* Parses one VLBDevices entry. Returns false (and logs why) if it must be skipped. */
static bool parse_entry(CFDictionaryRef dict, CFIndex index, DeviceConfig* out)
{
    out->name = copy_string(dict, CFSTR("Name"));
    if (!out->name) {
        os_log_error(gDriver.log, "VLBDevices[%ld] has no Name; skipped", (long)index);
        return false;
    }

    out->uid = copy_string(dict, CFSTR("UID"));
    if (!out->uid) out->uid = CFStringCreateWithFormat(NULL, NULL, CFSTR("VirtualLoopback_%ld"), (long)index);

    /* Duplicate UIDs would make TranslateUIDToDevice ambiguous. */
    if (uid_in_use(out->uid)) {
        os_log_error(gDriver.log, "VLBDevices[%ld] duplicates UID %{public}@; skipped", (long)index, out->uid);
        CFRelease(out->name);
        CFRelease(out->uid);
        return false;
    }

    int channels = 2;
    get_number(dict, CFSTR("Channels"), kCFNumberIntType, &channels);
    if (channels < 1) channels = 1;
    if (channels > (int)kMaxChannels) channels = (int)kMaxChannels;
    out->channels = (UInt32)channels;

    out->sampleRate = 48000.0;
    get_number(dict, CFSTR("SampleRate"), kCFNumberFloat64Type, &out->sampleRate);

    out->canBeDefault       = get_bool(dict, CFSTR("CanBeDefault"), true);
    out->canBeDefaultSystem = get_bool(dict, CFSTR("CanBeDefaultSystem"), false);
    out->hidden             = get_bool(dict, CFSTR("Hidden"), false);
    return true;
}

void config_load_devices(void)
{
    CFBundleRef bundle = CFBundleGetBundleWithIdentifier(CFSTR(VLB_BUNDLE_ID));
    CFTypeRef   list   = bundle ? CFBundleGetValueForInfoDictionaryKey(bundle, CFSTR("VLBDevices")) : NULL;

    if (list && CFGetTypeID(list) == CFArrayGetTypeID()) {
        CFIndex count = CFArrayGetCount(list);
        for (CFIndex i = 0; i < count && gDriver.deviceCount < kMaxDevices; i++) {
            CFDictionaryRef entry = CFArrayGetValueAtIndex(list, i);
            if (!entry || CFGetTypeID(entry) != CFDictionaryGetTypeID()) continue;
            DeviceConfig config;
            if (parse_entry(entry, i, &config)) device_add(&config);
        }
    }

    if (gDriver.deviceCount == 0) {
        os_log(gDriver.log, "no VLBDevices configuration found; using built-in default");
        DeviceConfig fallback = {
            .name = CFSTR("Virtual Loopback"), .uid = CFSTR("VirtualLoopback_2ch"),
            .channels = 2, .sampleRate = 48000.0, .canBeDefault = true,
        };
        device_add(&fallback);
    }
}
