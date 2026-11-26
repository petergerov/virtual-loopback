/*
 * driver.h — shared state of the Virtual Loopback HAL plug-in.
 *
 * What the HAL sees (the "object model"):
 *
 *     Plug-in                          object ID 1 (kAudioObjectPlugInObject)
 *      ├─ Device 0                     object IDs  2 …  9
 *      │   ├─ input stream               what recorders read
 *      │   ├─ output stream              what players write
 *      │   ├─ input volume, input mute
 *      │   └─ output volume, output mute
 *      ├─ Device 1                     object IDs 10 … 17
 *      └─ …                            one per entry in Info.plist → VLBDevices
 *
 * Every device owns a block of kObjectIDsPerDevice consecutive IDs, so any object ID maps back
 * to (device, role) by arithmetic, with no lookup table. See device_lookup().
 *
 * Threads and locking:
 *   - HAL property / configuration calls arrive on arbitrary threads. They take gDriver.lock for
 *     the few mutable fields marked "locked" below.
 *   - The IO thread (StartIO … DoIOOperation) never takes the lock. It only touches the
 *     LoopbackBuffer, the DeviceClock and the atomic gain values.
 *   - Never call into the host while holding the lock: the host may call straight back into us.
 */
#pragma once

#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <os/log.h>
#include <pthread.h>
#include <stdbool.h>

#include "clock.h"
#include "gain.h"
#include "loopback_buffer.h"

#ifndef VLB_BUNDLE_ID
#define VLB_BUNDLE_ID "io.github.virtual-loopback.driver"
#endif
#define VLB_MANUFACTURER "Virtual Loopback"

/* ---- limits & constants ------------------------------------------------------------------ */

#define kMaxDevices          16u
#define kMaxChannels         64u
#define kBufferFrames        32768u   /* loopback ring size; also the zero-timestamp period */
#define kMainElement         0u

#define kSupportedSampleRateCount 6u
extern const Float64 kSupportedSampleRates[kSupportedSampleRateCount];   /* 44.1 … 192 kHz */

/* ---- object IDs -------------------------------------------------------------------------- */

typedef enum {
    kRoleDevice = 0,
    kRoleInputStream,
    kRoleOutputStream,
    kRoleInputVolume,
    kRoleInputMute,
    kRoleOutputVolume,
    kRoleOutputMute,
    kRoleCount
} ObjectRole;

#define kFirstDeviceObjectID  2u
#define kObjectIDsPerDevice   8u     /* ≥ kRoleCount; one spare */

/* ---- state ------------------------------------------------------------------------------- */

typedef struct {
    CFStringRef name;               /* shown in device lists */
    CFStringRef uid;                /* stable identity; apps remember devices by it */
    UInt32      channels;
    Float64     sampleRate;         /* initial rate, before saved settings are applied */
    bool        canBeDefault;
    bool        canBeDefaultSystem;
    bool        hidden;
} DeviceConfig;

typedef struct {
    /* Identity: fixed after Initialize. */
    UInt32          index;
    DeviceConfig    config;
    CFStringRef     modelUID;

    /* Settings. */
    Float64         sampleRate;     /* locked */
    bool            inputActive;    /* locked */
    bool            outputActive;   /* locked */
    GainControl     inputGain;      /* atomic */
    GainControl     outputGain;     /* atomic */

    /* IO. */
    UInt32          ioClientCount;  /* locked */
    DeviceClock     clock;          /* IO thread; reset by StartIO */
    LoopbackBuffer  buffer;         /* IO thread */
} Device;

typedef struct {
    AudioServerPlugInHostRef host;
    pthread_mutex_t          lock;
    os_log_t                 log;
    UInt32                   refCount;
    Device                   devices[kMaxDevices];
    UInt32                   deviceCount;
} Driver;

extern Driver                     gDriver;
extern AudioServerPlugInDriverRef gDriverRef;

static inline void driver_lock(void)   { pthread_mutex_lock(&gDriver.lock); }
static inline void driver_unlock(void) { pthread_mutex_unlock(&gDriver.lock); }

/* Tell the host that properties of `object` changed. Call without the lock held. */
void driver_notify(AudioObjectID object, UInt32 count, const AudioObjectPropertyAddress* addresses);

/* ---- devices (device.c) ------------------------------------------------------------------ */

/* Adds a device; takes ownership of config->name and config->uid. Returns NULL when full. */
Device* device_add(const DeviceConfig* config);

/* Maps an object ID to its device and role; NULL if the ID is not one of ours. */
Device* device_lookup(AudioObjectID objectID, ObjectRole* outRole);

/* Like device_lookup, but only accepts the device object itself. */
Device* device_lookup_device(AudioObjectID objectID);

static inline AudioObjectID device_object_id(const Device* d, ObjectRole role)
{
    return kFirstDeviceObjectID + d->index * kObjectIDsPerDevice + (UInt32)role;
}

bool    is_supported_sample_rate(Float64 rate);
Float64 device_sample_rate(Device* d);

/* The one stream format we support: interleaved native-endian Float32. */
AudioStreamBasicDescription device_stream_format(Float64 rate, UInt32 channels);

/* Asks the host to change the sample rate. The host later calls
   PerformDeviceConfigurationChange → device_apply_sample_rate. Call without the lock held. */
OSStatus device_request_sample_rate(Device* d, Float64 rate);
void     device_apply_sample_rate(Device* d, Float64 rate);

/* ---- configuration & persistence (config.c, storage.c) ----------------------------------- */

/* Reads VLBDevices from the bundle's Info.plist; falls back to one stereo device. */
void config_load_devices(void);

/* Restores / saves sample rate, volumes and mutes through the host's storage. */
void storage_load_settings(Device* d);
void storage_save_settings(Device* d);
