/*
 * hal_harness.h — load the driver bundle and drive it the way coreaudiod would.
 *
 * Three parts:
 *   1. a fake host (AudioServerPlugInHostInterface) that records notifications, keeps storage in
 *      memory, and performs configuration changes synchronously (the strictest legal behaviour)
 *   2. small property helpers: prop_u32(object, selector, scope), prop_set(...), …
 *   3. an IO simulator that runs HAL-style IO cycles and checks every recorded frame against an
 *      Expectation
 */
#pragma once

#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <stdbool.h>
#include <stdint.h>

/* ---- loading & the fake host ------------------------------------------------------------- */

extern AudioServerPlugInDriverRef gDrv;   /* (*gDrv)->Method(gDrv, …) */

typedef struct {
    CFMutableDictionaryRef storage;           /* what the driver persisted */
    int                    propertiesChanged; /* count of PropertiesChanged notifications */
    int                    configRequests;    /* count of RequestDeviceConfigurationChange */
} FakeHost;

extern FakeHost gFakeHost;

/* Loads the bundle through CFPlugIn and calls Initialize with the fake host.
   Anything already in gFakeHost.storage is visible to the driver as saved settings. */
bool hal_load_and_initialize(const char* bundlePath);

/* ---- properties -------------------------------------------------------------------------- */

#define GLOBAL kAudioObjectPropertyScopeGlobal
#define INPUT  kAudioObjectPropertyScopeInput
#define OUTPUT kAudioObjectPropertyScopeOutput

OSStatus prop_get(AudioObjectID o, AudioObjectPropertySelector s, AudioObjectPropertyScope scope, UInt32 size, void* out, UInt32* outSize);
OSStatus prop_set(AudioObjectID o, AudioObjectPropertySelector s, UInt32 size, const void* value);
UInt32   prop_u32(AudioObjectID o, AudioObjectPropertySelector s, AudioObjectPropertyScope scope);   /* 0xDEADBEEF on error */
Float32  prop_f32(AudioObjectID o, AudioObjectPropertySelector s);
Float64  prop_f64(AudioObjectID o, AudioObjectPropertySelector s);
bool     prop_string_is(AudioObjectID o, AudioObjectPropertySelector s, const char* expected);
UInt32   prop_ids(AudioObjectID o, AudioObjectPropertySelector s, AudioObjectPropertyScope scope, AudioObjectID* ids, UInt32 max);

#define kNoValue 0xDEADBEEFu

/* ---- finding objects --------------------------------------------------------------------- */

typedef struct {
    AudioObjectID device, inputStream, outputStream;
    UInt32        channels;
} TestDevice;

TestDevice    find_device(const char* uid);   /* .device == kAudioObjectUnknown if absent */
AudioObjectID find_control(AudioObjectID device, AudioClassID cls, AudioObjectPropertyScope scope);

/* Reads a number from the driver's saved settings for a UID. */
bool stored_number(const char* uid, const char* key, CFNumberType type, void* out);

/* ---- IO simulation ----------------------------------------------------------------------- */

/* The deterministic test signal played on channel c at sample time t. */
float test_signal(int64_t t, UInt32 c);

/*
 * What a recorder should hear at sample time t:
 *   test_signal(t) × gain        if t ∈ [audibleFrom, audibleUntil) and t ∉ [gapFrom, gapUntil)
 *   silence                      otherwise
 * where gain becomes gainAfter from sample time gainChangesAt on.
 * Build one with the helpers below rather than by hand.
 */
typedef struct {
    int64_t audibleFrom, audibleUntil;
    float   gain;
    int64_t gainChangesAt;
    float   gainAfter;
    int64_t gapFrom, gapUntil;
} Expectation;

Expectation expect_signal(void);                               /* everything audible, unity gain */
Expectation expect_silence(void);
Expectation expect_signal_from(int64_t t);
Expectation expect_signal_until(int64_t t);
Expectation with_gain(Expectation e, float gain);
Expectation with_gain_change(Expectation e, int64_t at, float after);
Expectation with_gap(Expectation e, int64_t from, int64_t until);

typedef struct {
    TestDevice dev;
    UInt32     bufferFrames;
    int64_t    latency;   /* output sample time − input sample time, as the HAL schedules it */
    int64_t    now;       /* input sample time of the next cycle */
    float*     input;
} IOSim;

void sim_init(IOSim* s, const char* uid, UInt32 bufferFrames, int64_t latency);
void sim_free(IOSim* s);

/* Frames the output is ahead of the input, rounded up to whole cycles. */
int  sim_latency_cycles(const IOSim* s);

enum { kSilent = false, kPlay = true };

/* Runs `cycles` IO cycles: each reads input (and checks it against `e`), then, if `play`, writes
   the test signal as output. Returns the number of mismatching samples (first few are printed). */
int  sim_run(IOSim* s, int cycles, bool play, Expectation e, const char* label);
