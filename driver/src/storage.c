/*
 * storage.c — persists each device's settings through the host.
 *
 * coreaudiod sandboxes plug-ins, so we don't write files. Instead the host offers a small
 * key → property-list store that survives reboots. Each device stores one dictionary:
 *
 *   "state.<UID>" = { SampleRate = 48000; InputDB = 0; OutputDB = -6; InputMute = 0; OutputMute = 0; }
 *
 * Keying by UID (not by position in Info.plist) means reordering devices keeps their settings.
 */
#include "driver.h"

static CFStringRef copy_key(const Device* d)
{
    return CFStringCreateWithFormat(NULL, NULL, CFSTR("state.%@"), d->config.uid);
}

static void put_number(CFMutableDictionaryRef dict, CFStringRef key, CFNumberType type, const void* value)
{
    CFNumberRef n = CFNumberCreate(NULL, type, value);
    if (n) { CFDictionarySetValue(dict, key, n); CFRelease(n); }
}

static bool get_number(CFDictionaryRef dict, CFStringRef key, CFNumberType type, void* out)
{
    CFTypeRef v = CFDictionaryGetValue(dict, key);
    return v && CFGetTypeID(v) == CFNumberGetTypeID() && CFNumberGetValue(v, type, out);
}

void storage_save_settings(Device* d)
{
    AudioServerPlugInHostRef host = gDriver.host;
    if (!host || !host->WriteToStorage) return;

    Float64 rate       = device_sample_rate(d);
    float   inputDB    = gain_db(&d->inputGain);
    float   outputDB   = gain_db(&d->outputGain);
    int     inputMute  = gain_muted(&d->inputGain);
    int     outputMute = gain_muted(&d->outputGain);

    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFStringRef key = copy_key(d);
    if (dict && key) {
        put_number(dict, CFSTR("SampleRate"), kCFNumberFloat64Type, &rate);
        put_number(dict, CFSTR("InputDB"),    kCFNumberFloat32Type, &inputDB);
        put_number(dict, CFSTR("OutputDB"),   kCFNumberFloat32Type, &outputDB);
        put_number(dict, CFSTR("InputMute"),  kCFNumberIntType,     &inputMute);
        put_number(dict, CFSTR("OutputMute"), kCFNumberIntType,     &outputMute);
        host->WriteToStorage(host, key, dict);
    }
    if (key)  CFRelease(key);
    if (dict) CFRelease(dict);
}

void storage_load_settings(Device* d)
{
    AudioServerPlugInHostRef host = gDriver.host;
    if (!host || !host->CopyFromStorage) return;

    CFStringRef key = copy_key(d);
    if (!key) return;
    CFPropertyListRef stored = NULL;
    host->CopyFromStorage(host, key, &stored);
    CFRelease(key);
    if (!stored) return;

    if (CFGetTypeID(stored) == CFDictionaryGetTypeID()) {
        CFDictionaryRef dict = stored;
        Float64 rate;
        float   db;
        int     mute;
        if (get_number(dict, CFSTR("SampleRate"), kCFNumberFloat64Type, &rate) && is_supported_sample_rate(rate)) d->sampleRate = rate;
        if (get_number(dict, CFSTR("InputDB"),    kCFNumberFloat32Type, &db))   gain_set_db(&d->inputGain, db);
        if (get_number(dict, CFSTR("OutputDB"),   kCFNumberFloat32Type, &db))   gain_set_db(&d->outputGain, db);
        if (get_number(dict, CFSTR("InputMute"),  kCFNumberIntType,     &mute)) gain_set_muted(&d->inputGain, mute != 0);
        if (get_number(dict, CFSTR("OutputMute"), kCFNumberIntType,     &mute)) gain_set_muted(&d->outputGain, mute != 0);
    }
    CFRelease(stored);
}
