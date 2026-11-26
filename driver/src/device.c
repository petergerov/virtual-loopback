/*
 * device.c — device registry, object-ID mapping and sample-rate changes.
 */
#include "driver.h"

#include <string.h>

const Float64 kSupportedSampleRates[kSupportedSampleRateCount] = { 44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0 };

bool is_supported_sample_rate(Float64 rate)
{
    for (UInt32 i = 0; i < kSupportedSampleRateCount; i++)
        if (kSupportedSampleRates[i] == rate) return true;
    return false;
}

Device* device_add(const DeviceConfig* config)
{
    if (gDriver.deviceCount >= kMaxDevices) return NULL;

    Device* d = &gDriver.devices[gDriver.deviceCount];
    memset(d, 0, sizeof(*d));
    d->index        = gDriver.deviceCount;
    d->config       = *config;
    d->modelUID     = CFStringCreateWithFormat(NULL, NULL, CFSTR("VirtualLoopback:%uch"), (unsigned)config->channels);
    d->sampleRate   = is_supported_sample_rate(config->sampleRate) ? config->sampleRate : 48000.0;
    d->inputActive  = true;
    d->outputActive = true;
    gain_init(&d->inputGain, kGainMaxDB, false);
    gain_init(&d->outputGain, kGainMaxDB, false);

    gDriver.deviceCount++;
    return d;
}

Device* device_lookup(AudioObjectID objectID, ObjectRole* outRole)
{
    if (objectID < kFirstDeviceObjectID) return NULL;
    UInt32 offset = objectID - kFirstDeviceObjectID;
    UInt32 index  = offset / kObjectIDsPerDevice;
    UInt32 role   = offset % kObjectIDsPerDevice;
    if (index >= gDriver.deviceCount || role >= kRoleCount) return NULL;
    if (outRole) *outRole = (ObjectRole)role;
    return &gDriver.devices[index];
}

Device* device_lookup_device(AudioObjectID objectID)
{
    ObjectRole role;
    Device* d = device_lookup(objectID, &role);
    return (d && role == kRoleDevice) ? d : NULL;
}

Float64 device_sample_rate(Device* d)
{
    driver_lock();
    Float64 rate = d->sampleRate;
    driver_unlock();
    return rate;
}

AudioStreamBasicDescription device_stream_format(Float64 rate, UInt32 channels)
{
    AudioStreamBasicDescription f;
    memset(&f, 0, sizeof(f));
    f.mSampleRate       = rate;
    f.mFormatID         = kAudioFormatLinearPCM;
    f.mFormatFlags      = kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian | kAudioFormatFlagIsPacked;
    f.mBytesPerPacket   = 4 * channels;
    f.mFramesPerPacket  = 1;
    f.mBytesPerFrame    = 4 * channels;
    f.mChannelsPerFrame = channels;
    f.mBitsPerChannel   = 32;
    return f;
}

/*
 * Sample-rate changes affect IO, so a driver may not just flip the value. It has to ask the host,
 * which stops IO, calls PerformDeviceConfigurationChange (→ device_apply_sample_rate), then
 * re-reads the device and restarts IO. We pass the new rate as the "change action".
 */
OSStatus device_request_sample_rate(Device* d, Float64 rate)
{
    if (!is_supported_sample_rate(rate)) return kAudioDeviceUnsupportedFormatError;
    if (device_sample_rate(d) == rate) return noErr;

    AudioServerPlugInHostRef host = gDriver.host;
    if (!host || !host->RequestDeviceConfigurationChange) return kAudioHardwareUnspecifiedError;
    return host->RequestDeviceConfigurationChange(host, device_object_id(d, kRoleDevice), (UInt64)rate, NULL);
}

void device_apply_sample_rate(Device* d, Float64 rate)
{
    driver_lock();
    d->sampleRate = rate;
    clock_set_sample_rate(&d->clock, rate);
    driver_unlock();

    storage_save_settings(d);
    os_log(gDriver.log, "%{public}@: sample rate -> %.0f Hz", d->config.uid, rate);
}
