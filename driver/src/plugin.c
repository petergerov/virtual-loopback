/*
 * plugin.c — the plug-in object: factory, reference counting, initialization and the
 * configuration-change protocol.
 *
 * Lifecycle, as driven by coreaudiod:
 *
 *   1. VLB_Create(type)          factory named in Info.plist; returns our interface table
 *   2. QueryInterface / AddRef   standard COM-style handshake
 *   3. Initialize(host)          we read the configuration, restore settings, allocate buffers
 *   4. … property calls, IO …    see properties.c and io.c
 *
 * The driver is a process-wide singleton and is never torn down; coreaudiod simply exits.
 */
#include "driver.h"
#include "plugin_interface.h"

/* ---- the interface table and global state ------------------------------------------------ */

static AudioServerPlugInDriverInterface gInterface = {
    ._reserved                        = NULL,
    .QueryInterface                   = VLB_QueryInterface,
    .AddRef                           = VLB_AddRef,
    .Release                          = VLB_Release,
    .Initialize                       = VLB_Initialize,
    .CreateDevice                     = VLB_CreateDevice,
    .DestroyDevice                    = VLB_DestroyDevice,
    .AddDeviceClient                  = VLB_AddDeviceClient,
    .RemoveDeviceClient               = VLB_RemoveDeviceClient,
    .PerformDeviceConfigurationChange = VLB_PerformDeviceConfigurationChange,
    .AbortDeviceConfigurationChange   = VLB_AbortDeviceConfigurationChange,
    .HasProperty                      = VLB_HasProperty,
    .IsPropertySettable               = VLB_IsPropertySettable,
    .GetPropertyDataSize              = VLB_GetPropertyDataSize,
    .GetPropertyData                  = VLB_GetPropertyData,
    .SetPropertyData                  = VLB_SetPropertyData,
    .StartIO                          = VLB_StartIO,
    .StopIO                           = VLB_StopIO,
    .GetZeroTimeStamp                 = VLB_GetZeroTimeStamp,
    .WillDoIOOperation                = VLB_WillDoIOOperation,
    .BeginIOOperation                 = VLB_BeginIOOperation,
    .DoIOOperation                    = VLB_DoIOOperation,
    .EndIOOperation                   = VLB_EndIOOperation,
};
static AudioServerPlugInDriverInterface* gInterfacePtr = &gInterface;

AudioServerPlugInDriverRef gDriverRef = &gInterfacePtr;
Driver gDriver = { .lock = PTHREAD_MUTEX_INITIALIZER };

void driver_notify(AudioObjectID object, UInt32 count, const AudioObjectPropertyAddress* addresses)
{
    AudioServerPlugInHostRef host = gDriver.host;
    if (host && host->PropertiesChanged) host->PropertiesChanged(host, object, count, addresses);
}

/* ---- factory ----------------------------------------------------------------------------- */

__attribute__((visibility("default")))
void* VLB_Create(CFAllocatorRef inAllocator, CFUUIDRef inRequestedTypeUUID)
{
    (void)inAllocator;
    if (!CFEqual(inRequestedTypeUUID, kAudioServerPlugInTypeUUID)) return NULL;
    return gDriverRef;
}

/* ---- IUnknown ---------------------------------------------------------------------------- */

HRESULT VLB_QueryInterface(void* inDriver, REFIID inUUID, LPVOID* outInterface)
{
    if (inDriver != gDriverRef || !outInterface) return kAudioHardwareBadObjectError;

    CFUUIDRef requested = CFUUIDCreateFromUUIDBytes(NULL, inUUID);
    if (!requested) return kAudioHardwareIllegalOperationError;

    bool supported = CFEqual(requested, IUnknownUUID) || CFEqual(requested, kAudioServerPlugInDriverInterfaceUUID);
    CFRelease(requested);
    if (!supported) return E_NOINTERFACE;

    VLB_AddRef(inDriver);
    *outInterface = gDriverRef;
    return S_OK;
}

ULONG VLB_AddRef(void* inDriver)
{
    if (inDriver != gDriverRef) return 0;
    driver_lock();
    ULONG count = ++gDriver.refCount;
    driver_unlock();
    return count;
}

ULONG VLB_Release(void* inDriver)
{
    if (inDriver != gDriverRef) return 0;
    driver_lock();
    if (gDriver.refCount > 0) gDriver.refCount--;
    ULONG count = gDriver.refCount;
    driver_unlock();
    return count;   /* singleton: nothing to free at zero */
}

/* ---- initialization ---------------------------------------------------------------------- */

OSStatus VLB_Initialize(AudioServerPlugInDriverRef inDriver, AudioServerPlugInHostRef inHost)
{
    REQUIRE_OUR_DRIVER(inDriver);
    if (gDriver.host) return noErr;   /* already initialized */

    gDriver.log  = os_log_create(VLB_BUNDLE_ID, "driver");
    gDriver.host = inHost;

    config_load_devices();

    for (UInt32 i = 0; i < gDriver.deviceCount; i++) {
        Device* d = &gDriver.devices[i];
        storage_load_settings(d);
        clock_init(&d->clock, kBufferFrames, d->sampleRate);
        if (!lb_init(&d->buffer, d->config.channels, kBufferFrames)) return kAudioHardwareUnspecifiedError;
        os_log(gDriver.log, "device %{public}@ (%{public}@): %u ch @ %.0f Hz",
               d->config.name, d->config.uid, (unsigned)d->config.channels, d->sampleRate);
    }
    return noErr;
}

/* ---- devices & clients ------------------------------------------------------------------- */

/* Devices come from Info.plist; apps can't create or destroy them at run time. */
OSStatus VLB_CreateDevice(AudioServerPlugInDriverRef inDriver, CFDictionaryRef inDescription, const AudioServerPlugInClientInfo* inClientInfo, AudioObjectID* outDeviceObjectID)
{
    (void)inDriver; (void)inDescription; (void)inClientInfo; (void)outDeviceObjectID;
    return kAudioHardwareUnsupportedOperationError;
}

OSStatus VLB_DestroyDevice(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID)
{
    (void)inDriver; (void)inDeviceObjectID;
    return kAudioHardwareUnsupportedOperationError;
}

/* We treat all clients alike, so there is nothing to track per client. */
OSStatus VLB_AddDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo* inClientInfo)
{
    (void)inClientInfo;
    REQUIRE_OUR_DRIVER(inDriver);
    return device_lookup_device(inDeviceObjectID) ? noErr : kAudioHardwareBadObjectError;
}

OSStatus VLB_RemoveDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo* inClientInfo)
{
    return VLB_AddDeviceClient(inDriver, inDeviceObjectID, inClientInfo);
}

/* ---- configuration changes --------------------------------------------------------------- */

/* Called by the host (IO stopped) after device_request_sample_rate. The action is the new rate. */
OSStatus VLB_PerformDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void* inChangeInfo)
{
    (void)inChangeInfo;
    REQUIRE_OUR_DRIVER(inDriver);
    Device* d = device_lookup_device(inDeviceObjectID);
    if (!d) return kAudioHardwareBadObjectError;

    Float64 rate = (Float64)inChangeAction;
    if (!is_supported_sample_rate(rate)) return kAudioHardwareBadObjectError;
    device_apply_sample_rate(d, rate);
    return noErr;
}

OSStatus VLB_AbortDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void* inChangeInfo)
{
    (void)inDriver; (void)inDeviceObjectID; (void)inChangeAction; (void)inChangeInfo;
    return noErr;   /* nothing was changed yet, so nothing to undo */
}
