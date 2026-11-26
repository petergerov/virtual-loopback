/*
 * test_driver — end-to-end tests of VirtualLoopback.driver with a simulated HAL.
 *
 *   usage: test_driver build/VirtualLoopback.driver
 *
 * The bundle is loaded exactly like coreaudiod loads it (see hal_harness.c). Nothing is installed
 * and no audio hardware is touched. Expects the default Info.plist: a 2-channel device
 * "VirtualLoopback_2ch" and a 16-channel device "VirtualLoopback_16ch".
 */
#include "check.h"
#include "hal_harness.h"

#include <mach/mach_time.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define UID_2CH  "VirtualLoopback_2ch"
#define UID_16CH "VirtualLoopback_16ch"
#define RING     32768   /* kBufferFrames in the driver */

static const char* fourcc(UInt32 v)
{
    static char s[5];
    s[0] = (char)(v >> 24); s[1] = (char)(v >> 16); s[2] = (char)(v >> 8); s[3] = (char)v; s[4] = 0;
    return s;
}

/* ========================================================================================== */
/* Object model                                                                               */
/* ========================================================================================== */

static void test_object_model(void)
{
    SECTION("object model");
    const AudioObjectID plugin = kAudioObjectPlugInObject;
    CHECK(prop_u32(plugin, kAudioObjectPropertyClass, GLOBAL) == kAudioPlugInClassID, "plug-in class");

    AudioObjectID devices[32];
    UInt32 n = prop_ids(plugin, kAudioPlugInPropertyDeviceList, GLOBAL, devices, 32);
    CHECK(n == 2, "device count %u (expected 2 from Info.plist)", n);

    AudioObjectID one[1] = { 0 };
    UInt32 got = 0;
    CHECK(prop_get(plugin, kAudioPlugInPropertyDeviceList, GLOBAL, sizeof(one), one, &got) == noErr && got == sizeof(AudioObjectID),
          "array properties truncate to the caller's buffer");

    TestDevice a = find_device(UID_2CH), b = find_device(UID_16CH), none = find_device("nope");
    CHECK(a.device != kAudioObjectUnknown && b.device != kAudioObjectUnknown && a.device != b.device, "TranslateUIDToDevice");
    CHECK(none.device == kAudioObjectUnknown, "unknown UID → kAudioObjectUnknown");
    CHECK(a.channels == 2 && b.channels == 16, "channel counts %u / %u", a.channels, b.channels);

    CHECK(prop_string_is(a.device, kAudioObjectPropertyName, "Virtual Loopback"), "device name");
    CHECK(prop_string_is(b.device, kAudioObjectPropertyName, "Virtual Loopback 16ch"), "second device name");
    CHECK(prop_string_is(a.device, kAudioDevicePropertyDeviceUID, UID_2CH), "device UID");
    CHECK(prop_u32(a.device, kAudioDevicePropertyTransportType, GLOBAL) == kAudioDeviceTransportTypeVirtual, "transport type");
    CHECK(prop_u32(a.device, kAudioDevicePropertyDeviceCanBeDefaultDevice, OUTPUT) == 1, "can be the default device");
    CHECK(prop_u32(a.device, kAudioDevicePropertyDeviceCanBeDefaultSystemDevice, OUTPUT) == 0, "does not take alert sounds by default");

    CHECK(prop_u32(a.inputStream,  kAudioStreamPropertyDirection, GLOBAL) == 1, "input stream direction");
    CHECK(prop_u32(a.outputStream, kAudioStreamPropertyDirection, GLOBAL) == 0, "output stream direction");
    CHECK(prop_u32(a.inputStream,  kAudioObjectPropertyOwner, GLOBAL) == a.device, "stream owner");

    AudioObjectID owned[16];
    CHECK(prop_ids(a.device, kAudioObjectPropertyOwnedObjects, GLOBAL, owned, 16) == 6, "owned objects (global scope)");
    CHECK(prop_ids(a.device, kAudioObjectPropertyOwnedObjects, INPUT,  owned, 16) == 3, "owned objects (input scope)");
    CHECK(prop_ids(a.device, kAudioDevicePropertyStreams,      GLOBAL, owned, 16) == 2, "streams (global scope)");

    UInt32 stereo[2] = { 0 };
    prop_get(a.device, kAudioDevicePropertyPreferredChannelsForStereo, OUTPUT, sizeof(stereo), stereo, NULL);
    CHECK(stereo[0] == 1 && stereo[1] == 2, "preferred stereo pair");

    UInt8 layoutBytes[4096];
    AudioChannelLayout* layout = (AudioChannelLayout*)layoutBytes;
    CHECK(prop_get(b.device, kAudioDevicePropertyPreferredChannelLayout, OUTPUT, sizeof(layoutBytes), layout, &got) == noErr &&
          layout->mNumberChannelDescriptions == 16 && layout->mChannelDescriptions[0].mChannelLabel == kAudioChannelLabel_Left,
          "16-channel layout");

    AudioObjectPropertyAddress elementName = { kAudioObjectPropertyElementName, OUTPUT, 3 };
    CFStringRef channelName = NULL;
    CHECK((*gDrv)->GetPropertyData(gDrv, b.device, 0, &elementName, 0, NULL, sizeof(channelName), &got, &channelName) == noErr && channelName,
          "channel names");
    if (channelName) {
        CHECK(CFStringCompare(channelName, CFSTR("Channel 3"), 0) == kCFCompareEqualTo, "channel name value");
        CFRelease(channelName);
    }

    AudioValueRange rates[16];
    prop_get(a.device, kAudioDevicePropertyAvailableNominalSampleRates, GLOBAL, sizeof(rates), rates, &got);
    CHECK(got / sizeof(AudioValueRange) == 6 && rates[0].mMinimum == 44100 && rates[5].mMinimum == 192000, "available sample rates");

    CHECK(find_control(a.device, kAudioVolumeControlClassID, OUTPUT) != kAudioObjectUnknown, "output volume control");
    CHECK(find_control(a.device, kAudioMuteControlClassID,   INPUT)  != kAudioObjectUnknown, "input mute control");
}

static void test_bad_input(void)
{
    SECTION("bad input is rejected");
    TestDevice a = find_device(UID_2CH);
    AudioObjectPropertyAddress addr = { kAudioObjectPropertyClass, GLOBAL, 0 };
    UInt32 v = 0, got = 0;

    CHECK(!(*gDrv)->HasProperty(gDrv, 9999, 0, &addr), "HasProperty on an unknown object");
    CHECK((*gDrv)->GetPropertyData(gDrv, 9999, 0, &addr, 0, NULL, 4, &got, &v) == kAudioHardwareBadObjectError, "GetPropertyData on an unknown object");
    addr.mSelector = 'zzzz';
    CHECK(!(*gDrv)->HasProperty(gDrv, a.device, 0, &addr), "HasProperty on an unknown selector");

    UInt16 tooSmall = 0;
    CHECK(prop_get(a.device, kAudioDevicePropertyNominalSampleRate, GLOBAL, sizeof(tooSmall), &tooSmall, &got) == kAudioHardwareBadPropertySizeError,
          "undersized buffer");

    AudioObjectID created = 0;
    AudioServerPlugInClientInfo client = { 1, getpid(), true, NULL };
    CFDictionaryRef description = CFDictionaryCreate(NULL, NULL, NULL, 0, NULL, NULL);
    CHECK((*gDrv)->CreateDevice(gDrv, description, &client, &created) == kAudioHardwareUnsupportedOperationError, "CreateDevice is unsupported");
    CFRelease(description);

    UInt32 one = 1;
    CHECK(prop_set(a.device, kAudioObjectPropertyName, sizeof(one), &one) == kAudioHardwareUnsupportedOperationError, "read-only property");
}

/* Every property HasProperty admits to must answer GetSize and Get consistently. */
static void test_property_sweep(void)
{
    SECTION("property consistency sweep");
    static const AudioObjectPropertySelector selectors[] = {
        kAudioObjectPropertyBaseClass, kAudioObjectPropertyClass, kAudioObjectPropertyOwner, kAudioObjectPropertyName,
        kAudioObjectPropertyManufacturer, kAudioObjectPropertyOwnedObjects, kAudioObjectPropertyControlList,
        kAudioPlugInPropertyDeviceList, kAudioPlugInPropertyResourceBundle,
        kAudioDevicePropertyDeviceUID, kAudioDevicePropertyModelUID, kAudioDevicePropertyTransportType,
        kAudioDevicePropertyRelatedDevices, kAudioDevicePropertyClockDomain, kAudioDevicePropertyDeviceIsAlive,
        kAudioDevicePropertyDeviceIsRunning, kAudioDevicePropertyDeviceCanBeDefaultDevice,
        kAudioDevicePropertyDeviceCanBeDefaultSystemDevice, kAudioDevicePropertyLatency, kAudioDevicePropertyStreams,
        kAudioDevicePropertySafetyOffset, kAudioDevicePropertyNominalSampleRate, kAudioDevicePropertyAvailableNominalSampleRates,
        kAudioDevicePropertyIsHidden, kAudioDevicePropertyPreferredChannelsForStereo, kAudioDevicePropertyPreferredChannelLayout,
        kAudioDevicePropertyZeroTimeStampPeriod, kAudioDevicePropertyConfigurationApplication,
        kAudioStreamPropertyIsActive, kAudioStreamPropertyDirection, kAudioStreamPropertyTerminalType,
        kAudioStreamPropertyStartingChannel, kAudioStreamPropertyLatency, kAudioStreamPropertyVirtualFormat,
        kAudioStreamPropertyPhysicalFormat, kAudioStreamPropertyAvailableVirtualFormats, kAudioStreamPropertyAvailablePhysicalFormats,
        kAudioControlPropertyScope, kAudioControlPropertyElement, kAudioLevelControlPropertyScalarValue,
        kAudioLevelControlPropertyDecibelValue, kAudioLevelControlPropertyDecibelRange, kAudioBooleanControlPropertyValue,
    };
    static const AudioObjectPropertySelector stringSelectors[] = {
        kAudioObjectPropertyName, kAudioObjectPropertyManufacturer, kAudioDevicePropertyDeviceUID, kAudioDevicePropertyModelUID,
        kAudioPlugInPropertyResourceBundle, kAudioDevicePropertyConfigurationApplication,
    };
    static const AudioObjectPropertyScope scopes[] = { GLOBAL, INPUT, OUTPUT };

    /* Every object: the plug-in, each device and everything each device owns. */
    AudioObjectID objects[64];
    UInt32 count = 0;
    objects[count++] = kAudioObjectPlugInObject;
    AudioObjectID devices[16];
    UInt32 deviceCount = prop_ids(kAudioObjectPlugInObject, kAudioPlugInPropertyDeviceList, GLOBAL, devices, 16);
    for (UInt32 i = 0; i < deviceCount; i++) {
        objects[count++] = devices[i];
        count += prop_ids(devices[i], kAudioObjectPropertyOwnedObjects, GLOBAL, &objects[count], 64 - count);
    }

    int probed = 0;
    for (UInt32 o = 0; o < count; o++) {
        CHECK(prop_u32(objects[o], kAudioObjectPropertyClass, GLOBAL) != kNoValue, "object %u has a class", objects[o]);
        for (size_t s = 0; s < sizeof(selectors) / sizeof(selectors[0]); s++) {
            for (size_t sc = 0; sc < 3; sc++) {
                AudioObjectPropertyAddress a = { selectors[s], scopes[sc], 0 };
                if (!(*gDrv)->HasProperty(gDrv, objects[o], 0, &a)) continue;
                probed++;

                UInt32 size = 0;
                CHECK((*gDrv)->GetPropertyDataSize(gDrv, objects[o], 0, &a, 0, NULL, &size) == noErr,
                      "size of '%s' on %u", fourcc(selectors[s]), objects[o]);

                UInt8* buf = calloc(1, size + 16);
                UInt32 got = 0;
                OSStatus status = (*gDrv)->GetPropertyData(gDrv, objects[o], 0, &a, 0, NULL, size, &got, buf);
                CHECK(status == noErr && got <= size, "data of '%s' on %u: status %d, %u of %u bytes",
                      fourcc(selectors[s]), objects[o], (int)status, got, size);

                for (size_t k = 0; k < sizeof(stringSelectors) / sizeof(stringSelectors[0]); k++) {
                    if (status == noErr && selectors[s] == stringSelectors[k] && got == sizeof(CFStringRef)) {
                        CFStringRef str = *(CFStringRef*)buf;
                        CHECK(str && CFGetTypeID(str) == CFStringGetTypeID(), "'%s' returns a CFString", fourcc(selectors[s]));
                        if (str) CFRelease(str);
                    }
                }

                Boolean settable = 2;
                CHECK((*gDrv)->IsPropertySettable(gDrv, objects[o], 0, &a, &settable) == noErr && settable <= 1, "IsPropertySettable answers");
                free(buf);
            }
        }
    }
    CHECK(probed > 150, "probed %d property/scope pairs", probed);
    printf("  %u objects, %d property/scope pairs probed\n", count, probed);
}

/* ========================================================================================== */
/* Settings                                                                                   */
/* ========================================================================================== */

/* main() seeded storage for the 16ch device with 96 kHz, output -12 dB, input muted. */
static void test_settings_restored(void)
{
    SECTION("settings restored from host storage");
    TestDevice b = find_device(UID_16CH);
    AudioObjectID outVolume = find_control(b.device, kAudioVolumeControlClassID, OUTPUT);
    AudioObjectID inMute    = find_control(b.device, kAudioMuteControlClassID, INPUT);

    CHECK(prop_f64(b.device, kAudioDevicePropertyNominalSampleRate) == 96000.0, "sample rate restored");
    CHECK(fabsf(prop_f32(outVolume, kAudioLevelControlPropertyDecibelValue) - (-12.0f)) < 1e-4f, "output volume restored");
    CHECK(prop_u32(inMute, kAudioBooleanControlPropertyValue, GLOBAL) == 1, "input mute restored");

    /* Back to defaults for the IO tests. */
    Float32 unity = 0; UInt32 off = 0; Float64 rate = 48000;
    prop_set(outVolume, kAudioLevelControlPropertyDecibelValue, sizeof(unity), &unity);
    prop_set(inMute, kAudioBooleanControlPropertyValue, sizeof(off), &off);
    prop_set(b.device, kAudioDevicePropertyNominalSampleRate, sizeof(rate), &rate);
}

static void test_sample_rate(void)
{
    SECTION("sample-rate changes");
    TestDevice a = find_device(UID_2CH);
    CHECK(prop_f64(a.device, kAudioDevicePropertyNominalSampleRate) == 48000.0, "starts at 48 kHz");

    int requests = gFakeHost.configRequests;
    Float64 rate = 96000;
    CHECK(prop_set(a.device, kAudioDevicePropertyNominalSampleRate, sizeof(rate), &rate) == noErr, "set 96 kHz");
    CHECK(gFakeHost.configRequests == requests + 1, "went through RequestDeviceConfigurationChange");
    CHECK(prop_f64(a.device, kAudioDevicePropertyNominalSampleRate) == 96000.0, "now 96 kHz");

    AudioStreamBasicDescription f = { 0 };
    prop_get(a.outputStream, kAudioStreamPropertyVirtualFormat, GLOBAL, sizeof(f), &f, NULL);
    CHECK(f.mSampleRate == 96000.0 && f.mChannelsPerFrame == 2 && (f.mFormatFlags & kAudioFormatFlagIsFloat), "stream format follows");

    requests = gFakeHost.configRequests;
    CHECK(prop_set(a.device, kAudioDevicePropertyNominalSampleRate, sizeof(rate), &rate) == noErr && gFakeHost.configRequests == requests,
          "setting the current rate is a no-op");

    rate = 12345;
    CHECK(prop_set(a.device, kAudioDevicePropertyNominalSampleRate, sizeof(rate), &rate) != noErr, "unsupported rate rejected");

    f.mSampleRate = 44100;
    CHECK(prop_set(a.inputStream, kAudioStreamPropertyPhysicalFormat, sizeof(f), &f) == noErr, "set stream format to 44.1 kHz");
    CHECK(prop_f64(a.device, kAudioDevicePropertyNominalSampleRate) == 44100.0, "device rate follows the stream format");

    AudioStreamBasicDescription wrong = f;
    wrong.mChannelsPerFrame = 3; wrong.mBytesPerFrame = wrong.mBytesPerPacket = 12;
    CHECK(prop_set(a.inputStream, kAudioStreamPropertyPhysicalFormat, sizeof(wrong), &wrong) == kAudioDeviceUnsupportedFormatError,
          "wrong channel count rejected");

    Float64 saved = 0;
    stored_number(UID_2CH, "SampleRate", kCFNumberFloat64Type, &saved);
    CHECK(saved == 44100.0, "rate saved to host storage (%.0f)", saved);

    rate = 48000;
    prop_set(a.device, kAudioDevicePropertyNominalSampleRate, sizeof(rate), &rate);
}

static void test_controls(void)
{
    SECTION("volume and mute controls");
    TestDevice a = find_device(UID_2CH);
    AudioObjectID volume = find_control(a.device, kAudioVolumeControlClassID, OUTPUT);
    AudioObjectID mute   = find_control(a.device, kAudioMuteControlClassID, OUTPUT);

    CHECK(prop_f32(volume, kAudioLevelControlPropertyScalarValue) == 1.0f, "default scalar 1.0");
    CHECK(prop_f32(volume, kAudioLevelControlPropertyDecibelValue) == 0.0f, "default 0 dB");

    int notifications = gFakeHost.propertiesChanged;
    Float32 half = 0.5f;
    CHECK(prop_set(volume, kAudioLevelControlPropertyScalarValue, sizeof(half), &half) == noErr, "set scalar 0.5");
    float db = prop_f32(volume, kAudioLevelControlPropertyDecibelValue);
    CHECK(fabsf(db - (-18.06f)) < 0.05f, "cubic taper: 0.5 → %.2f dB", db);
    CHECK(fabsf(prop_f32(volume, kAudioLevelControlPropertyScalarValue) - 0.5f) < 1e-5f, "scalar round-trips");
    CHECK(gFakeHost.propertiesChanged > notifications, "PropertiesChanged sent");

    Float32 value = 0.5f; UInt32 got = 0;
    AudioObjectPropertyAddress convert = { kAudioLevelControlPropertyConvertScalarToDecibels, GLOBAL, 0 };
    (*gDrv)->GetPropertyData(gDrv, volume, 0, &convert, 0, NULL, sizeof(value), &got, &value);
    CHECK(fabsf(value - db) < 1e-4f, "ConvertScalarToDecibels agrees");
    convert.mSelector = kAudioLevelControlPropertyConvertDecibelsToScalar;
    (*gDrv)->GetPropertyData(gDrv, volume, 0, &convert, 0, NULL, sizeof(value), &got, &value);
    CHECK(fabsf(value - 0.5f) < 1e-4f, "ConvertDecibelsToScalar agrees");

    Float32 tooLoud = 20.0f;
    prop_set(volume, kAudioLevelControlPropertyDecibelValue, sizeof(tooLoud), &tooLoud);
    CHECK(prop_f32(volume, kAudioLevelControlPropertyDecibelValue) == 0.0f, "dB clamped to the range");

    UInt32 on = 1, off = 0;
    CHECK(prop_set(mute, kAudioBooleanControlPropertyValue, sizeof(on), &on) == noErr &&
          prop_u32(mute, kAudioBooleanControlPropertyValue, GLOBAL) == 1, "mute on");
    int saved = 0;
    stored_number(UID_2CH, "OutputMute", kCFNumberIntType, &saved);
    CHECK(saved == 1, "mute saved to host storage");
    prop_set(mute, kAudioBooleanControlPropertyValue, sizeof(off), &off);
}

/* ========================================================================================== */
/* IO                                                                                         */
/* ========================================================================================== */

static void test_io(const char* uid, UInt32 bufferFrames, int64_t latency)
{
    SECTION("IO on %s (buffer %u, output %lld frames ahead of input)", uid, bufferFrames, (long long)latency);

    IOSim s;
    sim_init(&s, uid, bufferFrames, latency);
    const int lag = sim_latency_cycles(&s);   /* cycles until played audio reaches the input */
    const AudioObjectID device    = s.dev.device;
    const AudioObjectID outVolume = find_control(device, kAudioVolumeControlClassID, OUTPUT);
    const AudioObjectID inMute    = find_control(device, kAudioMuteControlClassID, INPUT);
    int bad;

    Boolean willDo = 0, inPlace = 0;
    (*gDrv)->WillDoIOOperation(gDrv, device, 1, kAudioServerPlugInIOOperationWriteMix, &willDo, &inPlace);
    CHECK(willDo && inPlace, "takes part in WriteMix, in place");
    (*gDrv)->WillDoIOOperation(gDrv, device, 1, kAudioServerPlugInIOOperationProcessOutput, &willDo, &inPlace);
    CHECK(!willDo, "skips ProcessOutput");

    CHECK((*gDrv)->StartIO(gDrv, device, 1) == noErr, "StartIO");
    CHECK(prop_u32(device, kAudioDevicePropertyDeviceIsRunning, GLOBAL) == 1, "reports running");
    Float64 sampleTime = -1; UInt64 hostTime = 0, seed = 0;
    (*gDrv)->GetZeroTimeStamp(gDrv, device, 1, &sampleTime, &hostTime, &seed);
    CHECK(sampleTime == 0 && hostTime != 0 && seed == 1, "first zero timestamp is sample 0");

    /* Playback starts at output time `latency`; before that the input is silent. */
    bad = sim_run(&s, lag + 1, kPlay, expect_signal_from(latency), "warm-up");
    CHECK(bad == 0, "silence until the first played frame arrives, then signal (%d bad samples)", bad);

    bad = sim_run(&s, 3 * RING / (int)bufferFrames + 7, kPlay, expect_signal(), "steady");
    CHECK(bad == 0, "sample-exact loopback across several ring wraps (%d bad samples)", bad);

    /* Output volume applies to audio played from the change onwards. */
    const float minus6dB = powf(10.0f, -6.0f / 20.0f);
    Float32 db = -6.0f;
    prop_set(outVolume, kAudioLevelControlPropertyDecibelValue, sizeof(db), &db);
    bad = sim_run(&s, lag + 20, kPlay, with_gain_change(expect_signal(), s.now + latency, minus6dB), "gain");
    CHECK(bad == 0, "output gain takes effect at the exact sample (%d bad samples)", bad);

    db = 0;
    prop_set(outVolume, kAudioLevelControlPropertyDecibelValue, sizeof(db), &db);
    bad = sim_run(&s, lag + 5, kPlay, with_gain_change(with_gain(expect_signal(), minus6dB), s.now + latency, 1.0f), "ungain");
    CHECK(bad == 0, "back to unity gain (%d bad samples)", bad);

    /* Input mute applies immediately, to what is being recorded. */
    UInt32 on = 1, off = 0;
    prop_set(inMute, kAudioBooleanControlPropertyValue, sizeof(on), &on);
    bad = sim_run(&s, 10, kPlay, expect_silence(), "muted");
    CHECK(bad == 0, "input mute (%d bad samples)", bad);
    prop_set(inMute, kAudioBooleanControlPropertyValue, sizeof(off), &off);
    bad = sim_run(&s, 10, kPlay, expect_signal(), "unmuted");
    CHECK(bad == 0, "unmute restores the signal (%d bad samples)", bad);

    /* Short pause (longer than the latency, shorter than the ring): the skipped stretch must be
       silence, not audio left over from one ring-length ago. */
    {
        const int pauseCycles = (RING / 2) / (int)bufferFrames;
        const int64_t gapFrom = s.now + latency;
        bad  = sim_run(&s, pauseCycles, kSilent, expect_signal_until(gapFrom), "pausing");
        const int64_t gapUntil = s.now + latency;
        bad += sim_run(&s, pauseCycles + 10, kPlay, with_gap(expect_signal(), gapFrom, gapUntil), "after pause");
        CHECK(bad == 0, "a short pause reads back as silence (%d bad samples)", bad);
    }

    /* Player stops: what was already played drains, then silence, even after the ring wraps. */
    const int64_t lastPlayed = s.now + latency;
    bad = sim_run(&s, 3 * RING / (int)bufferFrames + 5, kSilent, expect_signal_until(lastPlayed), "stopped");
    CHECK(bad == 0, "no stale audio after the player stops (%d bad samples)", bad);

    /* Player resumes after the long stop. */
    bad = sim_run(&s, 50, kPlay, expect_signal_from(s.now + latency), "resumed");
    CHECK(bad == 0, "clean resume (%d bad samples)", bad);

    CHECK((*gDrv)->StopIO(gDrv, device, 1) == noErr, "StopIO");
    CHECK(prop_u32(device, kAudioDevicePropertyDeviceIsRunning, GLOBAL) == 0, "reports stopped");
    CHECK((*gDrv)->StopIO(gDrv, device, 1) != noErr, "unbalanced StopIO rejected");

    /* A short session, then a restart: the timeline goes back to 0, exactly where the previous
       session's audio sits, and that audio must not come back. */
    (*gDrv)->StartIO(gDrv, device, 1);
    s.now = 0;
    sim_run(&s, lag + 4, kPlay, expect_signal_from(latency), "short session");
    (*gDrv)->StopIO(gDrv, device, 1);

    (*gDrv)->StartIO(gDrv, device, 1);
    s.now = 0;
    bad = sim_run(&s, lag + 4, kSilent, expect_silence(), "restart");
    CHECK(bad == 0, "a restart forgets the previous session's audio (%d bad samples)", bad);
    (*gDrv)->StopIO(gDrv, device, 1);

    sim_free(&s);
}

static void test_devices_independent(void)
{
    SECTION("devices are independent");
    IOSim a, b;
    sim_init(&a, UID_2CH, 512, 1024);
    sim_init(&b, UID_16CH, 512, 1024);
    (*gDrv)->StartIO(gDrv, a.dev.device, 1);
    (*gDrv)->StartIO(gDrv, b.dev.device, 2);

    int bad = 0;
    for (int k = 0; k < 40; k++) {
        bad += sim_run(&a, 1, kPlay,   expect_signal_from(1024), "device A");
        bad += sim_run(&b, 1, kSilent, expect_silence(), "device B");
    }
    CHECK(bad == 0, "audio played on one device never reaches another (%d bad samples)", bad);

    (*gDrv)->StopIO(gDrv, a.dev.device, 1);
    (*gDrv)->StopIO(gDrv, b.dev.device, 2);
    sim_free(&a);
    sim_free(&b);
}

static void test_clock(void)
{
    SECTION("zero timestamps follow the host clock");
    TestDevice a = find_device(UID_2CH);
    UInt32  period = prop_u32(a.device, kAudioDevicePropertyZeroTimeStampPeriod, GLOBAL);
    Float64 rate   = prop_f64(a.device, kAudioDevicePropertyNominalSampleRate);

    (*gDrv)->StartIO(gDrv, a.device, 1);
    Float64 t0, t1; UInt64 h0, h1, seed;
    (*gDrv)->GetZeroTimeStamp(gDrv, a.device, 1, &t0, &h0, &seed);
    usleep((useconds_t)(1.15e6 * period / rate));          /* a bit more than one period */
    (*gDrv)->GetZeroTimeStamp(gDrv, a.device, 1, &t1, &h1, &seed);
    (*gDrv)->StopIO(gDrv, a.device, 1);

    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    double seconds = (double)(h1 - h0) * tb.numer / tb.denom / 1e9;
    CHECK(t1 == t0 + period, "advanced by one period (%.0f → %.0f)", t0, t1);
    CHECK(fabs(seconds - period / rate) < 1e-6, "period lasted %.6f s (expected %.6f)", seconds, period / rate);
}

/* ========================================================================================== */

static void seed_saved_settings(void)
{
    gFakeHost.storage = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFMutableDictionaryRef state = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    Float64 rate = 96000; Float32 db = -12; int muted = 1;
    CFNumberRef n;
    n = CFNumberCreate(NULL, kCFNumberFloat64Type, &rate); CFDictionarySetValue(state, CFSTR("SampleRate"), n); CFRelease(n);
    n = CFNumberCreate(NULL, kCFNumberFloat32Type, &db);   CFDictionarySetValue(state, CFSTR("OutputDB"),   n); CFRelease(n);
    n = CFNumberCreate(NULL, kCFNumberIntType,     &muted);CFDictionarySetValue(state, CFSTR("InputMute"),  n); CFRelease(n);
    CFDictionarySetValue(gFakeHost.storage, CFSTR("state." UID_16CH), state);
    CFRelease(state);
}

int main(int argc, char** argv)
{
    if (argc < 2) { fprintf(stderr, "usage: %s path/to/VirtualLoopback.driver\n", argv[0]); return 2; }

    seed_saved_settings();
    printf("Loading %s\n", argv[1]);
    if (!hal_load_and_initialize(argv[1])) { printf("FAIL: could not load the driver\n"); return 1; }

    test_object_model();
    test_bad_input();
    test_property_sweep();
    test_settings_restored();
    test_sample_rate();
    test_controls();
    test_io(UID_2CH,  512,  1024);
    test_io(UID_2CH,  333,  777);    /* odd sizes straddle the ring boundary */
    test_io(UID_16CH, 4096, 8192);   /* large buffers, many channels */
    test_io(UID_16CH, 32,   64);     /* tiny buffers */
    test_devices_independent();
    test_clock();

    return check_summary();
}
