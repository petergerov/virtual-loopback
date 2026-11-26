/*
 * io.c — real-time audio IO.
 *
 * While at least one app has the device running, the HAL runs an IO thread for it. On every
 * cycle (every buffer, e.g. 512 frames) it calls, in order:
 *
 *     GetZeroTimeStamp            "where is the device's clock?"        → clock.c
 *     ReadInput   (input stream)  "give me input for sample time Tin"   → lb_read
 *        … the HAL hands input to recording apps, collects and mixes output from playing apps …
 *     WriteMix    (output stream) "here is the mix for sample time Tout" → lb_write
 *
 * The HAL schedules Tout ahead of Tin by about two buffers, so each frame is written before the
 * cycle that reads it. That is what makes a zero-delay loopback possible.
 *
 * Everything here is called on the real-time IO thread: no locks, no allocation, no logging.
 * StartIO / StopIO are the exception; they run on a normal thread before and after IO.
 */
#include "driver.h"
#include "plugin_interface.h"

#include <math.h>

OSStatus VLB_StartIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID)
{
    (void)inClientID;
    REQUIRE_OUR_DRIVER(inDriver);
    Device* d = device_lookup_device(inDeviceObjectID);
    if (!d) return kAudioHardwareBadObjectError;

    driver_lock();
    if (d->ioClientCount == UINT32_MAX) { driver_unlock(); return kAudioHardwareIllegalOperationError; }
    if (d->ioClientCount++ == 0) {
        /* First client: restart the timeline at sample 0 and forget audio from earlier sessions,
           which would otherwise sit exactly at the sample times the new session reads. */
        clock_set_sample_rate(&d->clock, d->sampleRate);
        clock_start(&d->clock);
        lb_clear(&d->buffer);
    }
    driver_unlock();
    return noErr;
}

OSStatus VLB_StopIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID)
{
    (void)inClientID;
    REQUIRE_OUR_DRIVER(inDriver);
    Device* d = device_lookup_device(inDeviceObjectID);
    if (!d) return kAudioHardwareBadObjectError;

    driver_lock();
    OSStatus status = noErr;
    if (d->ioClientCount == 0) status = kAudioHardwareIllegalOperationError;   /* unbalanced */
    else d->ioClientCount--;
    driver_unlock();
    return status;
}

OSStatus VLB_GetZeroTimeStamp(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, Float64* outSampleTime, UInt64* outHostTime, UInt64* outSeed)
{
    (void)inClientID;
    REQUIRE_OUR_DRIVER(inDriver);
    Device* d = device_lookup_device(inDeviceObjectID);
    if (!d) return kAudioHardwareBadObjectError;

    clock_zero_timestamp(&d->clock, outSampleTime, outHostTime);
    *outSeed = 1;   /* the timeline never jumps while running */
    return noErr;
}

/* We only take part in two phases of the cycle; the HAL handles mixing and format conversion. */
OSStatus VLB_WillDoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, Boolean* outWillDo, Boolean* outWillDoInPlace)
{
    (void)inClientID;
    REQUIRE_OUR_DRIVER(inDriver);
    if (!device_lookup_device(inDeviceObjectID)) return kAudioHardwareBadObjectError;

    bool willDo = inOperationID == kAudioServerPlugInIOOperationReadInput ||
                  inOperationID == kAudioServerPlugInIOOperationWriteMix;
    if (outWillDo)        *outWillDo = willDo;
    if (outWillDoInPlace) *outWillDoInPlace = true;
    return noErr;
}

OSStatus VLB_BeginIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo)
{
    (void)inDeviceObjectID; (void)inClientID; (void)inOperationID; (void)inIOBufferFrameSize; (void)inIOCycleInfo;
    REQUIRE_OUR_DRIVER(inDriver);
    return noErr;
}

OSStatus VLB_EndIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo)
{
    return VLB_BeginIOOperation(inDriver, inDeviceObjectID, inClientID, inOperationID, inIOBufferFrameSize, inIOCycleInfo);
}

OSStatus VLB_DoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, AudioObjectID inStreamObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo, void* ioMainBuffer, void* ioSecondaryBuffer)
{
    (void)inClientID; (void)ioSecondaryBuffer;
    REQUIRE_OUR_DRIVER(inDriver);
    Device* d = device_lookup_device(inDeviceObjectID);
    if (!d || !inIOCycleInfo) return kAudioHardwareBadObjectError;
    if (!ioMainBuffer || inIOBufferFrameSize == 0) return noErr;

    switch (inOperationID) {
    case kAudioServerPlugInIOOperationReadInput: {
        if (inStreamObjectID != device_object_id(d, kRoleInputStream)) return kAudioHardwareBadObjectError;
        int64_t sampleTime = (int64_t)floor(inIOCycleInfo->mInputTime.mSampleTime);
        lb_read(&d->buffer, sampleTime, inIOBufferFrameSize, ioMainBuffer, gain_linear(&d->inputGain));
        break;
    }
    case kAudioServerPlugInIOOperationWriteMix: {
        if (inStreamObjectID != device_object_id(d, kRoleOutputStream)) return kAudioHardwareBadObjectError;
        int64_t sampleTime = (int64_t)floor(inIOCycleInfo->mOutputTime.mSampleTime);
        lb_write(&d->buffer, sampleTime, inIOBufferFrameSize, ioMainBuffer, gain_linear(&d->outputGain));
        break;
    }
    default:
        break;
    }
    return noErr;
}
