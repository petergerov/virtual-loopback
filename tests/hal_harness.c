#include "hal_harness.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

AudioServerPlugInDriverRef gDrv;
FakeHost gFakeHost;

/* ========================================================================================== */
/* Fake host                                                                                  */
/* ========================================================================================== */

static OSStatus host_properties_changed(AudioServerPlugInHostRef h, AudioObjectID o, UInt32 n, const AudioObjectPropertyAddress* a)
{
    (void)h; (void)o; (void)a;
    gFakeHost.propertiesChanged += (int)n;
    return noErr;
}

static OSStatus host_copy_from_storage(AudioServerPlugInHostRef h, CFStringRef key, CFPropertyListRef* out)
{
    (void)h;
    CFPropertyListRef v = CFDictionaryGetValue(gFakeHost.storage, key);
    *out = v ? CFRetain(v) : NULL;
    return noErr;
}

static OSStatus host_write_to_storage(AudioServerPlugInHostRef h, CFStringRef key, CFPropertyListRef data)
{
    (void)h;
    CFDictionarySetValue(gFakeHost.storage, key, data);
    return noErr;
}

static OSStatus host_delete_from_storage(AudioServerPlugInHostRef h, CFStringRef key)
{
    (void)h;
    CFDictionaryRemoveValue(gFakeHost.storage, key);
    return noErr;
}

/* Performs the change immediately, from inside the driver's own call. A driver that holds a lock
   while asking for a change deadlocks here instead of in the field. */
static OSStatus host_request_config_change(AudioServerPlugInHostRef h, AudioObjectID device, UInt64 action, void* info)
{
    (void)h;
    gFakeHost.configRequests++;
    return (*gDrv)->PerformDeviceConfigurationChange(gDrv, device, action, info);
}

static AudioServerPlugInHostInterface gHostInterface = {
    .PropertiesChanged                = host_properties_changed,
    .CopyFromStorage                  = host_copy_from_storage,
    .WriteToStorage                   = host_write_to_storage,
    .DeleteFromStorage                = host_delete_from_storage,
    .RequestDeviceConfigurationChange = host_request_config_change,
};

bool hal_load_and_initialize(const char* bundlePath)
{
    if (!gFakeHost.storage)
        gFakeHost.storage = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8*)bundlePath, (CFIndex)strlen(bundlePath), true);
    CFPlugInRef plugin = url ? CFPlugInCreate(NULL, url) : NULL;
    if (url) CFRelease(url);
    if (!plugin) { printf("CFPlugInCreate failed for %s\n", bundlePath); return false; }

    /* Same discovery path as coreaudiod: find factories for the AudioServerPlugIn type. */
    CFArrayRef factories = CFPlugInFindFactoriesForPlugInTypeInPlugIn(kAudioServerPlugInTypeUUID, plugin);
    if (!factories || CFArrayGetCount(factories) != 1) { printf("expected exactly one AudioServerPlugIn factory\n"); return false; }
    IUnknownVTbl** unknown = CFPlugInInstanceCreate(NULL, CFArrayGetValueAtIndex(factories, 0), kAudioServerPlugInTypeUUID);
    CFRelease(factories);
    if (!unknown) { printf("CFPlugInInstanceCreate failed\n"); return false; }

    HRESULT hr = (*unknown)->QueryInterface(unknown, CFUUIDGetUUIDBytes(kAudioServerPlugInDriverInterfaceUUID), (LPVOID*)&gDrv);
    (*unknown)->Release(unknown);
    if (hr != S_OK || !gDrv) { printf("QueryInterface for the driver interface failed\n"); return false; }

    OSStatus status = (*gDrv)->Initialize(gDrv, &gHostInterface);
    if (status != noErr) { printf("Initialize returned %d\n", (int)status); return false; }
    return true;
}

/* ========================================================================================== */
/* Properties                                                                                 */
/* ========================================================================================== */

OSStatus prop_get(AudioObjectID o, AudioObjectPropertySelector s, AudioObjectPropertyScope scope, UInt32 size, void* out, UInt32* outSize)
{
    AudioObjectPropertyAddress a = { s, scope, 0 };
    UInt32 got = 0;
    OSStatus status = (*gDrv)->GetPropertyData(gDrv, o, 0, &a, 0, NULL, size, &got, out);
    if (outSize) *outSize = got;
    return status;
}

OSStatus prop_set(AudioObjectID o, AudioObjectPropertySelector s, UInt32 size, const void* value)
{
    AudioObjectPropertyAddress a = { s, GLOBAL, 0 };
    return (*gDrv)->SetPropertyData(gDrv, o, 0, &a, 0, NULL, size, value);
}

UInt32 prop_u32(AudioObjectID o, AudioObjectPropertySelector s, AudioObjectPropertyScope scope)
{
    UInt32 v = kNoValue;
    prop_get(o, s, scope, sizeof(v), &v, NULL);
    return v;
}

Float32 prop_f32(AudioObjectID o, AudioObjectPropertySelector s)
{
    Float32 v = NAN;
    prop_get(o, s, GLOBAL, sizeof(v), &v, NULL);
    return v;
}

Float64 prop_f64(AudioObjectID o, AudioObjectPropertySelector s)
{
    Float64 v = -1;
    prop_get(o, s, GLOBAL, sizeof(v), &v, NULL);
    return v;
}

bool prop_string_is(AudioObjectID o, AudioObjectPropertySelector s, const char* expected)
{
    CFStringRef str = NULL;
    if (prop_get(o, s, GLOBAL, sizeof(str), &str, NULL) != noErr || !str) return false;
    char buf[256] = { 0 };
    CFStringGetCString(str, buf, sizeof(buf), kCFStringEncodingUTF8);
    CFRelease(str);
    return strcmp(buf, expected) == 0;
}

UInt32 prop_ids(AudioObjectID o, AudioObjectPropertySelector s, AudioObjectPropertyScope scope, AudioObjectID* ids, UInt32 max)
{
    UInt32 got = 0;
    prop_get(o, s, scope, max * (UInt32)sizeof(AudioObjectID), ids, &got);
    return got / (UInt32)sizeof(AudioObjectID);
}

/* ========================================================================================== */
/* Finding objects                                                                            */
/* ========================================================================================== */

TestDevice find_device(const char* uid)
{
    TestDevice d = { 0 };
    CFStringRef u = CFStringCreateWithCString(NULL, uid, kCFStringEncodingUTF8);
    AudioObjectPropertyAddress a = { kAudioPlugInPropertyTranslateUIDToDevice, GLOBAL, 0 };
    UInt32 got = 0;
    (*gDrv)->GetPropertyData(gDrv, kAudioObjectPlugInObject, 0, &a, sizeof(u), &u, sizeof(d.device), &got, &d.device);
    CFRelease(u);
    if (d.device == kAudioObjectUnknown) return d;

    prop_ids(d.device, kAudioDevicePropertyStreams, INPUT,  &d.inputStream, 1);
    prop_ids(d.device, kAudioDevicePropertyStreams, OUTPUT, &d.outputStream, 1);
    AudioStreamBasicDescription f = { 0 };
    prop_get(d.inputStream, kAudioStreamPropertyPhysicalFormat, GLOBAL, sizeof(f), &f, NULL);
    d.channels = f.mChannelsPerFrame;
    return d;
}

AudioObjectID find_control(AudioObjectID device, AudioClassID cls, AudioObjectPropertyScope scope)
{
    AudioObjectID ids[16];
    UInt32 n = prop_ids(device, kAudioObjectPropertyControlList, GLOBAL, ids, 16);
    for (UInt32 i = 0; i < n; i++)
        if (prop_u32(ids[i], kAudioObjectPropertyClass, GLOBAL) == cls &&
            prop_u32(ids[i], kAudioControlPropertyScope, GLOBAL) == scope) return ids[i];
    return kAudioObjectUnknown;
}

bool stored_number(const char* uid, const char* key, CFNumberType type, void* out)
{
    CFStringRef k = CFStringCreateWithFormat(NULL, NULL, CFSTR("state.%s"), uid);
    CFDictionaryRef saved = CFDictionaryGetValue(gFakeHost.storage, k);
    CFRelease(k);
    if (!saved) return false;
    CFStringRef field = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8);
    CFNumberRef n = CFDictionaryGetValue(saved, field);
    CFRelease(field);
    return n && CFNumberGetValue(n, type, out);
}

/* ========================================================================================== */
/* IO simulation                                                                              */
/* ========================================================================================== */

float test_signal(int64_t t, UInt32 c)
{
    return (float)(((t * 7 + c * 1000) % 20011) + 1) / 20012.0f;
}

Expectation expect_signal(void)
{
    return (Expectation){ INT64_MIN, INT64_MAX, 1.0f, INT64_MAX, 1.0f, 0, 0 };
}

Expectation expect_silence(void)               { Expectation e = expect_signal(); e.audibleFrom = e.audibleUntil = 0; return e; }
Expectation expect_signal_from(int64_t t)      { Expectation e = expect_signal(); e.audibleFrom = t; return e; }
Expectation expect_signal_until(int64_t t)     { Expectation e = expect_signal(); e.audibleUntil = t; return e; }
Expectation with_gain(Expectation e, float g)  { e.gain = e.gainAfter = g; return e; }
Expectation with_gain_change(Expectation e, int64_t at, float after) { e.gainChangesAt = at; e.gainAfter = after; return e; }
Expectation with_gap(Expectation e, int64_t from, int64_t until)    { e.gapFrom = from; e.gapUntil = until; return e; }

static float expected_sample(const Expectation* e, int64_t t, UInt32 c)
{
    bool audible = t >= e->audibleFrom && t < e->audibleUntil && !(t >= e->gapFrom && t < e->gapUntil);
    if (!audible) return 0.0f;
    return test_signal(t, c) * (t < e->gainChangesAt ? e->gain : e->gainAfter);
}

void sim_init(IOSim* s, const char* uid, UInt32 bufferFrames, int64_t latency)
{
    memset(s, 0, sizeof(*s));
    s->dev = find_device(uid);
    s->bufferFrames = bufferFrames;
    s->latency = latency;
    s->input = calloc((size_t)bufferFrames * (s->dev.channels ? s->dev.channels : 1), sizeof(float));
}

void sim_free(IOSim* s) { free(s->input); s->input = NULL; }

int sim_latency_cycles(const IOSim* s)
{
    return (int)((s->latency + s->bufferFrames - 1) / s->bufferFrames);
}

static AudioServerPlugInIOCycleInfo cycle_info(const IOSim* s)
{
    AudioServerPlugInIOCycleInfo info;
    memset(&info, 0, sizeof(info));
    info.mNominalIOBufferFrameSize = s->bufferFrames;
    info.mInputTime.mSampleTime    = (Float64)s->now;
    info.mOutputTime.mSampleTime   = (Float64)(s->now + s->latency);
    info.mInputTime.mFlags = info.mOutputTime.mFlags = kAudioTimeStampSampleTimeValid;
    return info;
}

static void read_input(IOSim* s, const AudioServerPlugInIOCycleInfo* info)
{
    const UInt32 n = s->bufferFrames;
    const UInt32 op = kAudioServerPlugInIOOperationReadInput;
    (*gDrv)->BeginIOOperation(gDrv, s->dev.device, 1, op, n, info);
    (*gDrv)->DoIOOperation(gDrv, s->dev.device, s->dev.inputStream, 1, op, n, info, s->input, NULL);
    (*gDrv)->EndIOOperation(gDrv, s->dev.device, 1, op, n, info);
}

static void write_output(IOSim* s, const AudioServerPlugInIOCycleInfo* info)
{
    const UInt32 n = s->bufferFrames, ch = s->dev.channels;
    const int64_t t0 = s->now + s->latency;
    float* out = malloc((size_t)n * ch * sizeof(float));
    for (UInt32 f = 0; f < n; f++)
        for (UInt32 c = 0; c < ch; c++) out[(size_t)f * ch + c] = test_signal(t0 + f, c);
    (*gDrv)->DoIOOperation(gDrv, s->dev.device, s->dev.outputStream, 1, kAudioServerPlugInIOOperationWriteMix, n, info, out, NULL);
    free(out);
}

int sim_run(IOSim* s, int cycles, bool play, Expectation e, const char* label)
{
    int mismatches = 0;
    for (int k = 0; k < cycles; k++) {
        AudioServerPlugInIOCycleInfo info = cycle_info(s);
        read_input(s, &info);
        for (UInt32 f = 0; f < s->bufferFrames; f++) {
            for (UInt32 c = 0; c < s->dev.channels; c++) {
                int64_t t = s->now + f;
                float got = s->input[(size_t)f * s->dev.channels + c];
                float want = expected_sample(&e, t, c);
                if (fabsf(got - want) > 1e-6f) {
                    if (mismatches < 3) printf("    %s: t=%lld ch=%u got %.7f want %.7f\n", label, (long long)t, c, got, want);
                    mismatches++;
                }
            }
        }
        if (play) write_output(s, &info);
        s->now += s->bufferFrames;
    }
    return mismatches;
}
