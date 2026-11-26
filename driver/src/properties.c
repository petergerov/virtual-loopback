/*
 * properties.c — the HAL property protocol.
 *
 * Everything the HAL (and every app, through it) knows about our objects comes from properties:
 * an object ID plus an address (selector, scope, element) yields a value. The HAL asks in three
 * ways — does it exist (Has), how big is it (GetSize), what is it (Get) — and the three answers
 * must always agree.
 *
 * To guarantee that, each object type has exactly one getter (get_device_property, …). It
 * writes into a Reply. A Reply without a data pointer is a size query, so:
 *
 *     HasProperty      = getter succeeds with a size-only Reply
 *     GetPropertySize  = getter's reply.size with a size-only Reply
 *     GetPropertyData  = getter with a real buffer
 *
 * Writes (SetPropertyData) go through is_settable() and one setter per object type.
 */
#include "driver.h"
#include "plugin_interface.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

/* ========================================================================================== */
/* Reply: where a property value is written                                                   */
/* ========================================================================================== */

typedef struct {
    void*  data;       /* NULL → only the size is wanted */
    UInt32 capacity;   /* bytes available at data */
    UInt32 size;       /* bytes written (or that would be written) */
} Reply;

static bool is_size_query(const Reply* r) { return r->data == NULL; }

/* Fixed-size values: the caller's buffer must be big enough. */
static OSStatus reply_bytes(Reply* r, const void* value, UInt32 size)
{
    r->size = size;
    if (is_size_query(r)) return noErr;
    if (r->capacity < size) return kAudioHardwareBadPropertySizeError;
    memcpy(r->data, value, size);
    return noErr;
}

/* Arrays: as many elements as fit are returned (HAL convention). */
static OSStatus reply_array(Reply* r, const void* items, UInt32 itemSize, UInt32 count)
{
    if (is_size_query(r)) { r->size = itemSize * count; return noErr; }
    UInt32 fits = r->capacity / itemSize;
    if (fits > count) fits = count;
    if (fits) memcpy(r->data, items, (size_t)fits * itemSize);
    r->size = fits * itemSize;
    return noErr;
}

static OSStatus reply_none(Reply* r) { return reply_array(r, NULL, sizeof(AudioObjectID), 0); }
static OSStatus reply_u32(Reply* r, UInt32 v)  { return reply_bytes(r, &v, sizeof(v)); }
static OSStatus reply_f32(Reply* r, Float32 v) { return reply_bytes(r, &v, sizeof(v)); }
static OSStatus reply_f64(Reply* r, Float64 v) { return reply_bytes(r, &v, sizeof(v)); }

/* CFString values are returned retained; the HAL releases them. */
static OSStatus reply_string(Reply* r, CFStringRef s)
{
    r->size = sizeof(CFStringRef);
    if (is_size_query(r)) return noErr;
    if (r->capacity < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
    *(CFStringRef*)r->data = CFRetain(s);
    return noErr;
}

static bool scope_includes_input(AudioObjectPropertyScope s)  { return s == kAudioObjectPropertyScopeGlobal || s == kAudioObjectPropertyScopeInput; }
static bool scope_includes_output(AudioObjectPropertyScope s) { return s == kAudioObjectPropertyScopeGlobal || s == kAudioObjectPropertyScopeOutput; }

/* ========================================================================================== */
/* Getters                                                                                    */
/* ========================================================================================== */

/* ---- plug-in ----------------------------------------------------------------------------- */

static OSStatus get_plugin_property(const AudioObjectPropertyAddress* a, UInt32 qualifierSize, const void* qualifier, Reply* r)
{
    switch (a->mSelector) {
    case kAudioObjectPropertyBaseClass:      return reply_u32(r, kAudioObjectClassID);
    case kAudioObjectPropertyClass:          return reply_u32(r, kAudioPlugInClassID);
    case kAudioObjectPropertyOwner:          return reply_u32(r, kAudioObjectUnknown);
    case kAudioObjectPropertyManufacturer:   return reply_string(r, CFSTR(VLB_MANUFACTURER));
    case kAudioPlugInPropertyResourceBundle: return reply_string(r, CFSTR(""));

    case kAudioObjectPropertyOwnedObjects:
    case kAudioPlugInPropertyDeviceList: {
        AudioObjectID ids[kMaxDevices];
        for (UInt32 i = 0; i < gDriver.deviceCount; i++) ids[i] = device_object_id(&gDriver.devices[i], kRoleDevice);
        return reply_array(r, ids, sizeof(AudioObjectID), gDriver.deviceCount);
    }

    /* Qualifier: a CFString UID. Answer: the matching device, or kAudioObjectUnknown. */
    case kAudioPlugInPropertyTranslateUIDToDevice: {
        if (is_size_query(r)) { r->size = sizeof(AudioObjectID); return noErr; }
        if (qualifierSize != sizeof(CFStringRef) || !qualifier) return kAudioHardwareBadPropertySizeError;
        CFStringRef uid = *(const CFStringRef*)qualifier;
        AudioObjectID found = kAudioObjectUnknown;
        for (UInt32 i = 0; uid && i < gDriver.deviceCount; i++)
            if (CFEqual(gDriver.devices[i].config.uid, uid)) found = device_object_id(&gDriver.devices[i], kRoleDevice);
        return reply_u32(r, found);
    }
    default: return kAudioHardwareUnknownPropertyError;
    }
}

/* ---- device ------------------------------------------------------------------------------ */

static OSStatus reply_channel_layout(Reply* r, UInt32 channels)
{
    UInt32 size = (UInt32)(offsetof(AudioChannelLayout, mChannelDescriptions) + channels * sizeof(AudioChannelDescription));
    r->size = size;
    if (is_size_query(r)) return noErr;
    if (r->capacity < size) return kAudioHardwareBadPropertySizeError;

    AudioChannelLayout* layout = r->data;
    memset(layout, 0, size);
    layout->mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelDescriptions;
    layout->mNumberChannelDescriptions = channels;
    for (UInt32 i = 0; i < channels; i++) {
        AudioChannelLabel label = (channels == 1) ? kAudioChannelLabel_Mono
                                : (i == 0)        ? kAudioChannelLabel_Left
                                : (i == 1)        ? kAudioChannelLabel_Right
                                :                   kAudioChannelLabel_Discrete_0 + i;
        layout->mChannelDescriptions[i].mChannelLabel = label;
    }
    return noErr;
}

static OSStatus get_device_property(Device* d, const AudioObjectPropertyAddress* a, Reply* r)
{
    const DeviceConfig* c = &d->config;
    const AudioObjectPropertyScope scope = a->mScope;

    switch (a->mSelector) {
    /* identity */
    case kAudioObjectPropertyBaseClass:     return reply_u32(r, kAudioObjectClassID);
    case kAudioObjectPropertyClass:         return reply_u32(r, kAudioDeviceClassID);
    case kAudioObjectPropertyOwner:         return reply_u32(r, kAudioObjectPlugInObject);
    case kAudioObjectPropertyName:          return reply_string(r, c->name);
    case kAudioObjectPropertyManufacturer:  return reply_string(r, CFSTR(VLB_MANUFACTURER));
    case kAudioDevicePropertyDeviceUID:     return reply_string(r, c->uid);
    case kAudioDevicePropertyModelUID:      return reply_string(r, d->modelUID);
    case kAudioDevicePropertyTransportType: return reply_u32(r, kAudioDeviceTransportTypeVirtual);
    case kAudioDevicePropertyConfigurationApplication: return reply_string(r, CFSTR("com.apple.audio.AudioMIDISetup"));

    /* children: streams and controls, filtered by scope */
    case kAudioObjectPropertyOwnedObjects: {
        AudioObjectID ids[6]; UInt32 n = 0;
        if (scope_includes_input(scope)) {
            ids[n++] = device_object_id(d, kRoleInputStream);
            ids[n++] = device_object_id(d, kRoleInputVolume);
            ids[n++] = device_object_id(d, kRoleInputMute);
        }
        if (scope_includes_output(scope)) {
            ids[n++] = device_object_id(d, kRoleOutputStream);
            ids[n++] = device_object_id(d, kRoleOutputVolume);
            ids[n++] = device_object_id(d, kRoleOutputMute);
        }
        return reply_array(r, ids, sizeof(AudioObjectID), n);
    }
    case kAudioDevicePropertyStreams: {
        AudioObjectID ids[2]; UInt32 n = 0;
        if (scope_includes_input(scope))  ids[n++] = device_object_id(d, kRoleInputStream);
        if (scope_includes_output(scope)) ids[n++] = device_object_id(d, kRoleOutputStream);
        return reply_array(r, ids, sizeof(AudioObjectID), n);
    }
    case kAudioObjectPropertyControlList: {
        AudioObjectID ids[4] = {
            device_object_id(d, kRoleInputVolume),  device_object_id(d, kRoleInputMute),
            device_object_id(d, kRoleOutputVolume), device_object_id(d, kRoleOutputMute),
        };
        return reply_array(r, ids, sizeof(AudioObjectID), 4);
    }
    case kAudioDevicePropertyRelatedDevices: {
        AudioObjectID self = device_object_id(d, kRoleDevice);
        return reply_array(r, &self, sizeof(self), 1);
    }

    /* state */
    case kAudioDevicePropertyDeviceIsAlive: return reply_u32(r, 1);
    case kAudioDevicePropertyDeviceIsRunning: {
        driver_lock();
        UInt32 running = d->ioClientCount > 0;
        driver_unlock();
        return reply_u32(r, running);
    }
    case kAudioDevicePropertyDeviceCanBeDefaultDevice:       return reply_u32(r, c->canBeDefault && !c->hidden);
    case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice: return reply_u32(r, c->canBeDefaultSystem && !c->hidden);
    case kAudioDevicePropertyIsHidden:                       return reply_u32(r, c->hidden);

    /* timing: no hardware, so no latency or safety offset; one shared clock domain */
    case kAudioDevicePropertyLatency:             return reply_u32(r, 0);
    case kAudioDevicePropertySafetyOffset:        return reply_u32(r, 0);
    case kAudioDevicePropertyClockDomain:         return reply_u32(r, 0);
    case kAudioDevicePropertyZeroTimeStampPeriod: return reply_u32(r, kBufferFrames);
    case kAudioDevicePropertyNominalSampleRate:   return reply_f64(r, device_sample_rate(d));
    case kAudioDevicePropertyAvailableNominalSampleRates: {
        AudioValueRange ranges[kSupportedSampleRateCount];
        for (UInt32 i = 0; i < kSupportedSampleRateCount; i++) ranges[i].mMinimum = ranges[i].mMaximum = kSupportedSampleRates[i];
        return reply_array(r, ranges, sizeof(AudioValueRange), kSupportedSampleRateCount);
    }

    /* channels */
    case kAudioDevicePropertyPreferredChannelsForStereo: {
        UInt32 pair[2] = { 1, c->channels >= 2 ? 2 : 1 };
        return reply_bytes(r, pair, sizeof(pair));
    }
    case kAudioDevicePropertyPreferredChannelLayout:
        return reply_channel_layout(r, c->channels);
    case kAudioObjectPropertyElementName: {   /* "Channel N" for each input/output channel */
        if (scope != kAudioObjectPropertyScopeInput && scope != kAudioObjectPropertyScopeOutput) return kAudioHardwareUnknownPropertyError;
        if (a->mElement < 1 || a->mElement > c->channels) return kAudioHardwareUnknownPropertyError;
        if (is_size_query(r)) { r->size = sizeof(CFStringRef); return noErr; }
        CFStringRef name = CFStringCreateWithFormat(NULL, NULL, CFSTR("Channel %u"), (unsigned)a->mElement);
        if (!name) return kAudioHardwareUnspecifiedError;
        OSStatus status = reply_string(r, name);
        CFRelease(name);
        return status;
    }
    default: return kAudioHardwareUnknownPropertyError;
    }
}

/* ---- streams ----------------------------------------------------------------------------- */

static OSStatus reply_available_formats(Reply* r, UInt32 channels)
{
    AudioStreamRangedDescription formats[kSupportedSampleRateCount];
    for (UInt32 i = 0; i < kSupportedSampleRateCount; i++) {
        formats[i].mFormat = device_stream_format(kSupportedSampleRates[i], channels);
        formats[i].mSampleRateRange.mMinimum = formats[i].mSampleRateRange.mMaximum = kSupportedSampleRates[i];
    }
    return reply_array(r, formats, sizeof(AudioStreamRangedDescription), kSupportedSampleRateCount);
}

static OSStatus get_stream_property(Device* d, bool isInput, const AudioObjectPropertyAddress* a, Reply* r)
{
    switch (a->mSelector) {
    case kAudioObjectPropertyBaseClass:       return reply_u32(r, kAudioObjectClassID);
    case kAudioObjectPropertyClass:           return reply_u32(r, kAudioStreamClassID);
    case kAudioObjectPropertyOwner:           return reply_u32(r, device_object_id(d, kRoleDevice));
    case kAudioObjectPropertyOwnedObjects:    return reply_none(r);
    case kAudioObjectPropertyName:            return reply_string(r, isInput ? CFSTR("Loopback Input") : CFSTR("Loopback Output"));
    case kAudioStreamPropertyDirection:       return reply_u32(r, isInput ? 1 : 0);
    case kAudioStreamPropertyTerminalType:    return reply_u32(r, kAudioStreamTerminalTypeLine);
    case kAudioStreamPropertyStartingChannel: return reply_u32(r, 1);
    case kAudioStreamPropertyLatency:         return reply_u32(r, 0);
    case kAudioStreamPropertyIsActive: {
        driver_lock();
        UInt32 active = isInput ? d->inputActive : d->outputActive;
        driver_unlock();
        return reply_u32(r, active);
    }
    /* Virtual (what clients see) and physical (what we process) formats are the same. */
    case kAudioStreamPropertyVirtualFormat:
    case kAudioStreamPropertyPhysicalFormat: {
        AudioStreamBasicDescription f = device_stream_format(device_sample_rate(d), d->config.channels);
        return reply_bytes(r, &f, sizeof(f));
    }
    case kAudioStreamPropertyAvailableVirtualFormats:
    case kAudioStreamPropertyAvailablePhysicalFormats:
        return reply_available_formats(r, d->config.channels);
    default: return kAudioHardwareUnknownPropertyError;
    }
}

/* ---- controls ---------------------------------------------------------------------------- */

/* Properties shared by every control: class hierarchy, owner, which side it belongs to. */
static OSStatus get_common_control_property(Device* d, bool isInput, AudioClassID baseClass, AudioClassID cls,
                                            const AudioObjectPropertyAddress* a, Reply* r)
{
    switch (a->mSelector) {
    case kAudioObjectPropertyBaseClass:    return reply_u32(r, baseClass);
    case kAudioObjectPropertyClass:        return reply_u32(r, cls);
    case kAudioObjectPropertyOwner:        return reply_u32(r, device_object_id(d, kRoleDevice));
    case kAudioObjectPropertyOwnedObjects: return reply_none(r);
    case kAudioControlPropertyScope:       return reply_u32(r, isInput ? kAudioObjectPropertyScopeInput : kAudioObjectPropertyScopeOutput);
    case kAudioControlPropertyElement:     return reply_u32(r, kMainElement);
    default: return kAudioHardwareUnknownPropertyError;
    }
}

static OSStatus get_volume_property(Device* d, bool isInput, const AudioObjectPropertyAddress* a, Reply* r)
{
    GainControl* g = isInput ? &d->inputGain : &d->outputGain;
    switch (a->mSelector) {
    case kAudioLevelControlPropertyScalarValue:  return reply_f32(r, gain_db_to_scalar(gain_db(g)));
    case kAudioLevelControlPropertyDecibelValue: return reply_f32(r, gain_db(g));
    case kAudioLevelControlPropertyDecibelRange: {
        AudioValueRange range = { kGainMinDB, kGainMaxDB };
        return reply_bytes(r, &range, sizeof(range));
    }
    /* Unit converters: the value to convert arrives in the output buffer and is replaced. */
    case kAudioLevelControlPropertyConvertScalarToDecibels:
    case kAudioLevelControlPropertyConvertDecibelsToScalar: {
        if (is_size_query(r)) { r->size = sizeof(Float32); return noErr; }
        if (r->capacity < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
        Float32 v = *(Float32*)r->data;
        if (isnan(v)) v = 0;
        v = (a->mSelector == kAudioLevelControlPropertyConvertScalarToDecibels) ? gain_scalar_to_db(v) : gain_db_to_scalar(v);
        return reply_f32(r, v);
    }
    default:
        return get_common_control_property(d, isInput, kAudioLevelControlClassID, kAudioVolumeControlClassID, a, r);
    }
}

static OSStatus get_mute_property(Device* d, bool isInput, const AudioObjectPropertyAddress* a, Reply* r)
{
    GainControl* g = isInput ? &d->inputGain : &d->outputGain;
    if (a->mSelector == kAudioBooleanControlPropertyValue) return reply_u32(r, gain_muted(g) ? 1 : 0);
    return get_common_control_property(d, isInput, kAudioBooleanControlClassID, kAudioMuteControlClassID, a, r);
}

/* ---- dispatch ---------------------------------------------------------------------------- */

static OSStatus get_property(AudioObjectID object, const AudioObjectPropertyAddress* a,
                             UInt32 qualifierSize, const void* qualifier, Reply* r)
{
    if (!a) return kAudioHardwareIllegalOperationError;
    if (object == kAudioObjectPlugInObject) return get_plugin_property(a, qualifierSize, qualifier, r);

    ObjectRole role;
    Device* d = device_lookup(object, &role);
    if (!d) return kAudioHardwareBadObjectError;

    switch (role) {
    case kRoleDevice:       return get_device_property(d, a, r);
    case kRoleInputStream:  return get_stream_property(d, true, a, r);
    case kRoleOutputStream: return get_stream_property(d, false, a, r);
    case kRoleInputVolume:  return get_volume_property(d, true, a, r);
    case kRoleOutputVolume: return get_volume_property(d, false, a, r);
    case kRoleInputMute:    return get_mute_property(d, true, a, r);
    case kRoleOutputMute:   return get_mute_property(d, false, a, r);
    default:                return kAudioHardwareBadObjectError;
    }
}

/* ========================================================================================== */
/* Setters                                                                                    */
/* ========================================================================================== */

/* The complete list of writable properties. */
static bool is_settable(ObjectRole role, AudioObjectPropertySelector selector)
{
    switch (role) {
    case kRoleDevice:
        return selector == kAudioDevicePropertyNominalSampleRate;
    case kRoleInputStream:
    case kRoleOutputStream:
        return selector == kAudioStreamPropertyIsActive ||
               selector == kAudioStreamPropertyVirtualFormat ||
               selector == kAudioStreamPropertyPhysicalFormat;
    case kRoleInputVolume:
    case kRoleOutputVolume:
        return selector == kAudioLevelControlPropertyScalarValue ||
               selector == kAudioLevelControlPropertyDecibelValue;
    case kRoleInputMute:
    case kRoleOutputMute:
        return selector == kAudioBooleanControlPropertyValue;
    default:
        return false;
    }
}

static void notify_one(AudioObjectID object, AudioObjectPropertySelector selector)
{
    AudioObjectPropertyAddress a = { selector, kAudioObjectPropertyScopeGlobal, kMainElement };
    driver_notify(object, 1, &a);
}

/* A requested format is acceptable if it is our Float32 format at a supported rate;
   only the sample rate can actually change. */
static bool format_is_acceptable(const AudioStreamBasicDescription* f, UInt32 channels)
{
    const AudioStreamBasicDescription ours = device_stream_format(f->mSampleRate, channels);
    const UInt32 layoutFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsBigEndian | kAudioFormatFlagIsNonInterleaved;
    return f->mFormatID         == ours.mFormatID &&
           f->mChannelsPerFrame == ours.mChannelsPerFrame &&
           f->mBitsPerChannel   == ours.mBitsPerChannel &&
           f->mBytesPerFrame    == ours.mBytesPerFrame &&
           f->mFramesPerPacket  == ours.mFramesPerPacket &&
           (f->mFormatFlags & layoutFlags) == (ours.mFormatFlags & layoutFlags);
}

static OSStatus set_device_property(Device* d, const AudioObjectPropertyAddress* a, UInt32 size, const void* data)
{
    (void)a;   /* only NominalSampleRate is settable */
    if (size != sizeof(Float64)) return kAudioHardwareBadPropertySizeError;
    return device_request_sample_rate(d, *(const Float64*)data);
}

static OSStatus set_stream_property(Device* d, AudioObjectID object, bool isInput,
                                    const AudioObjectPropertyAddress* a, UInt32 size, const void* data)
{
    if (a->mSelector == kAudioStreamPropertyIsActive) {
        if (size != sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
        bool active = *(const UInt32*)data != 0;
        driver_lock();
        bool* field = isInput ? &d->inputActive : &d->outputActive;
        bool changed = (*field != active);
        *field = active;
        driver_unlock();
        if (changed) notify_one(object, kAudioStreamPropertyIsActive);
        return noErr;
    }

    /* Virtual or physical format. */
    if (size != sizeof(AudioStreamBasicDescription)) return kAudioHardwareBadPropertySizeError;
    const AudioStreamBasicDescription* f = data;
    if (!format_is_acceptable(f, d->config.channels)) return kAudioDeviceUnsupportedFormatError;
    return device_request_sample_rate(d, f->mSampleRate);
}

static OSStatus set_volume_property(Device* d, AudioObjectID object, bool isInput,
                                    const AudioObjectPropertyAddress* a, UInt32 size, const void* data)
{
    if (size != sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
    Float32 v = *(const Float32*)data;
    if (isnan(v)) return kAudioHardwareIllegalOperationError;

    float db = (a->mSelector == kAudioLevelControlPropertyScalarValue) ? gain_scalar_to_db(v) : v;
    if (gain_set_db(isInput ? &d->inputGain : &d->outputGain, db)) {
        AudioObjectPropertyAddress changed[2] = {
            { kAudioLevelControlPropertyScalarValue,  kAudioObjectPropertyScopeGlobal, kMainElement },
            { kAudioLevelControlPropertyDecibelValue, kAudioObjectPropertyScopeGlobal, kMainElement },
        };
        driver_notify(object, 2, changed);
        storage_save_settings(d);
    }
    return noErr;
}

static OSStatus set_mute_property(Device* d, AudioObjectID object, bool isInput, UInt32 size, const void* data)
{
    if (size != sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
    bool muted = *(const UInt32*)data != 0;
    if (gain_set_muted(isInput ? &d->inputGain : &d->outputGain, muted)) {
        notify_one(object, kAudioBooleanControlPropertyValue);
        storage_save_settings(d);
    }
    return noErr;
}

/* ========================================================================================== */
/* HAL entry points                                                                           */
/* ========================================================================================== */

Boolean VLB_HasProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress)
{
    (void)inClientProcessID;
    if (inDriver != gDriverRef) return false;
    Reply sizeOnly = { 0 };
    return get_property(inObjectID, inAddress, 0, NULL, &sizeOnly) == noErr;
}

OSStatus VLB_GetPropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32* outDataSize)
{
    (void)inClientProcessID;
    REQUIRE_OUR_DRIVER(inDriver);
    if (!outDataSize) return kAudioHardwareIllegalOperationError;
    Reply sizeOnly = { 0 };
    OSStatus status = get_property(inObjectID, inAddress, inQualifierDataSize, inQualifierData, &sizeOnly);
    if (status == noErr) *outDataSize = sizeOnly.size;
    return status;
}

OSStatus VLB_GetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, UInt32* outDataSize, void* outData)
{
    (void)inClientProcessID;
    REQUIRE_OUR_DRIVER(inDriver);
    if (!outDataSize || !outData) return kAudioHardwareIllegalOperationError;
    Reply reply = { .data = outData, .capacity = inDataSize };
    OSStatus status = get_property(inObjectID, inAddress, inQualifierDataSize, inQualifierData, &reply);
    if (status == noErr) *outDataSize = reply.size;
    return status;
}

OSStatus VLB_IsPropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, Boolean* outIsSettable)
{
    (void)inClientProcessID;
    REQUIRE_OUR_DRIVER(inDriver);
    if (!outIsSettable) return kAudioHardwareIllegalOperationError;

    Reply sizeOnly = { 0 };
    OSStatus status = get_property(inObjectID, inAddress, 0, NULL, &sizeOnly);   /* must exist */
    if (status != noErr) return status;

    ObjectRole role;
    *outIsSettable = inObjectID != kAudioObjectPlugInObject &&
                     device_lookup(inObjectID, &role) && is_settable(role, inAddress->mSelector);
    return noErr;
}

OSStatus VLB_SetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, const void* inData)
{
    (void)inQualifierDataSize; (void)inQualifierData;
    REQUIRE_OUR_DRIVER(inDriver);
    if (!inAddress || !inData) return kAudioHardwareIllegalOperationError;

    Boolean settable = false;
    OSStatus status = VLB_IsPropertySettable(inDriver, inObjectID, inClientProcessID, inAddress, &settable);
    if (status != noErr) return status;
    if (!settable) return kAudioHardwareUnsupportedOperationError;

    ObjectRole role;
    Device* d = device_lookup(inObjectID, &role);
    if (!d) return kAudioHardwareBadObjectError;

    switch (role) {
    case kRoleDevice:       return set_device_property(d, inAddress, inDataSize, inData);
    case kRoleInputStream:  return set_stream_property(d, inObjectID, true,  inAddress, inDataSize, inData);
    case kRoleOutputStream: return set_stream_property(d, inObjectID, false, inAddress, inDataSize, inData);
    case kRoleInputVolume:  return set_volume_property(d, inObjectID, true,  inAddress, inDataSize, inData);
    case kRoleOutputVolume: return set_volume_property(d, inObjectID, false, inAddress, inDataSize, inData);
    case kRoleInputMute:    return set_mute_property(d, inObjectID, true,  inDataSize, inData);
    case kRoleOutputMute:   return set_mute_property(d, inObjectID, false, inDataSize, inData);
    default:                return kAudioHardwareUnknownPropertyError;
    }
}
