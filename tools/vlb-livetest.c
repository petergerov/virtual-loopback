/*
 * vlb-livetest — end-to-end check of the INSTALLED driver through the real HAL.
 *
 * For each Virtual Loopback device (or the device given with -u) it:
 *
 *   1. capture   plays a deterministic noise signal, different on every channel, to the device's
 *                output and records the device's input in the same IOProc
 *   2. align     finds the offset between played and recorded audio (0 for a perfect loopback)
 *   3. compare   checks every channel against what was played at that offset
 *   4. report    prints correlation, deviation, gain, offset and round-trip latency
 *
 * Nothing is sent to speakers: the signal only goes into the virtual device.
 *
 *   usage: vlb-livetest [-u UID] [-r SAMPLERATE] [-s SECONDS] [-l]
 *     -u  test only the device with this UID (any device, not just ours)
 *     -r  switch the device to this sample rate for the test (restored afterwards)
 *     -s  capture length in seconds (default 2)
 *     -l  list Virtual Loopback devices and exit
 */
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MANUFACTURER        "Virtual Loopback"
#define kMaxOffsetFrames    65536    /* largest driver delay we look for */
#define kAlignWindowFrames  4096
#define kMinCorrelation     0.9999

/* ========================================================================================== */
/* Small CoreAudio helpers                                                                    */
/* ========================================================================================== */

static AudioObjectPropertyAddress global_address(AudioObjectPropertySelector s)
{
    AudioObjectPropertyAddress a = { s, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    return a;
}

/* Copies a CFString property into a C buffer ("" on failure). */
static const char* string_property(AudioObjectID o, AudioObjectPropertySelector s, char* buf, size_t size)
{
    AudioObjectPropertyAddress a = global_address(s);
    CFStringRef value = NULL;
    UInt32 sz = sizeof(value);
    buf[0] = 0;
    if (AudioObjectGetPropertyData(o, &a, 0, NULL, &sz, &value) == noErr && value) {
        CFStringGetCString(value, buf, (CFIndex)size, kCFStringEncodingUTF8);
        CFRelease(value);
    }
    return buf;
}

static UInt32 channel_count(AudioObjectID dev, AudioObjectPropertyScope scope)
{
    AudioObjectPropertyAddress a = { kAudioDevicePropertyStreamConfiguration, scope, kAudioObjectPropertyElementMain };
    UInt32 sz = 0;
    if (AudioObjectGetPropertyDataSize(dev, &a, 0, NULL, &sz) != noErr || sz == 0) return 0;
    AudioBufferList* list = malloc(sz);
    UInt32 n = 0;
    if (AudioObjectGetPropertyData(dev, &a, 0, NULL, &sz, list) == noErr)
        for (UInt32 i = 0; i < list->mNumberBuffers; i++) n += list->mBuffers[i].mNumberChannels;
    free(list);
    return n;
}

static Float64 sample_rate(AudioObjectID dev)
{
    AudioObjectPropertyAddress a = global_address(kAudioDevicePropertyNominalSampleRate);
    Float64 rate = 0;
    UInt32 sz = sizeof(rate);
    AudioObjectGetPropertyData(dev, &a, 0, NULL, &sz, &rate);
    return rate;
}

/* Sets the rate and waits for the (asynchronous) change to land. */
static bool set_sample_rate(AudioObjectID dev, Float64 rate)
{
    AudioObjectPropertyAddress a = global_address(kAudioDevicePropertyNominalSampleRate);
    if (AudioObjectSetPropertyData(dev, &a, 0, NULL, sizeof(rate), &rate) != noErr) return false;
    for (int i = 0; i < 50 && sample_rate(dev) != rate; i++) usleep(20000);
    return sample_rate(dev) == rate;
}

/* Devices whose UID matches `uid`, or all Virtual Loopback devices when uid is NULL. */
static UInt32 find_devices(AudioObjectID* out, UInt32 max, const char* uid)
{
    AudioObjectPropertyAddress a = global_address(kAudioHardwarePropertyDevices);
    UInt32 sz = 0;
    AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &a, 0, NULL, &sz);
    AudioObjectID* all = malloc(sz ? sz : 1);
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, &sz, all);

    UInt32 n = 0;
    for (UInt32 i = 0; i < sz / sizeof(AudioObjectID) && n < max; i++) {
        char manufacturer[256], deviceUID[256];
        string_property(all[i], kAudioObjectPropertyManufacturer, manufacturer, sizeof(manufacturer));
        string_property(all[i], kAudioDevicePropertyDeviceUID, deviceUID, sizeof(deviceUID));
        bool match = uid ? strcmp(deviceUID, uid) == 0 : strcmp(manufacturer, MANUFACTURER) == 0;
        if (match) out[n++] = all[i];
    }
    free(all);
    return n;
}

/* ========================================================================================== */
/* 1. Capture                                                                                 */
/* ========================================================================================== */

/* The signal played on channel c at device sample time t: white noise from an integer hash,
   so it can be regenerated exactly for comparison and never repeats within a test. */
static float test_signal(int64_t t, UInt32 c)
{
    uint32_t x = (uint32_t)t * 2654435761u ^ (c + 1) * 0x9E3779B9u;
    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
    return (float)(x & 0xFFFFFF) / 16777216.0f - 0.5f;
}

typedef struct {
    UInt32  inChannels, outChannels;
    float*  recording;          /* capacity × inChannels; frame i = input sample time firstInputTime + i */
    size_t  capacity;
    int64_t firstInputTime;
    bool    started;
    _Atomic size_t recorded;    /* frames recorded so far */
    double  scheduleSum;        /* Σ (output time − input time), to report HAL buffering */
    int     cycles;
} Capture;

static void play(const AudioTimeStamp* outputTime, AudioBufferList* out)
{
    const int64_t t0 = (int64_t)outputTime->mSampleTime;
    UInt32 firstChannel = 0;
    for (UInt32 b = 0; out && b < out->mNumberBuffers; b++) {
        AudioBuffer* buf = &out->mBuffers[b];
        UInt32 nch = buf->mNumberChannels;
        UInt32 frames = nch ? buf->mDataByteSize / (UInt32)(sizeof(float) * nch) : 0;
        float* samples = buf->mData;
        for (UInt32 f = 0; samples && f < frames; f++)
            for (UInt32 c = 0; c < nch; c++) samples[f * nch + c] = test_signal(t0 + f, firstChannel + c);
        firstChannel += nch;
    }
}

static void record(Capture* cap, const AudioTimeStamp* inputTime, const AudioBufferList* in)
{
    const int64_t t0 = (int64_t)inputTime->mSampleTime;
    if (!cap->started) { cap->firstInputTime = t0; cap->started = true; }

    size_t recorded = atomic_load(&cap->recorded);
    UInt32 firstChannel = 0;
    for (UInt32 b = 0; in && b < in->mNumberBuffers; b++) {
        const AudioBuffer* buf = &in->mBuffers[b];
        UInt32 nch = buf->mNumberChannels;
        UInt32 frames = nch ? buf->mDataByteSize / (UInt32)(sizeof(float) * nch) : 0;
        const float* samples = buf->mData;
        for (UInt32 f = 0; samples && f < frames; f++) {
            int64_t index = t0 + f - cap->firstInputTime;
            if (index < 0 || (size_t)index >= cap->capacity) continue;
            for (UInt32 c = 0; c < nch && firstChannel + c < cap->inChannels; c++)
                cap->recording[(size_t)index * cap->inChannels + firstChannel + c] = samples[f * nch + c];
            if ((size_t)index + 1 > recorded) recorded = (size_t)index + 1;
        }
        firstChannel += nch;
    }
    atomic_store(&cap->recorded, recorded);
}

static OSStatus io_proc(AudioObjectID dev, const AudioTimeStamp* now,
                        const AudioBufferList* in, const AudioTimeStamp* inputTime,
                        AudioBufferList* out, const AudioTimeStamp* outputTime, void* context)
{
    (void)dev; (void)now;
    Capture* cap = context;
    play(outputTime, out);
    record(cap, inputTime, in);
    cap->scheduleSum += outputTime->mSampleTime - inputTime->mSampleTime;
    cap->cycles++;
    return noErr;
}

static bool capture(AudioObjectID dev, Float64 rate, double seconds, Capture* cap)
{
    memset(cap, 0, sizeof(*cap));
    cap->inChannels  = channel_count(dev, kAudioObjectPropertyScopeInput);
    cap->outChannels = channel_count(dev, kAudioObjectPropertyScopeOutput);
    cap->capacity    = (size_t)(rate * (seconds + 1));
    cap->recording   = calloc(cap->capacity * (cap->inChannels ? cap->inChannels : 1), sizeof(float));

    AudioDeviceIOProcID proc = NULL;
    OSStatus status = AudioDeviceCreateIOProcID(dev, io_proc, cap, &proc);
    if (status == noErr) status = AudioDeviceStart(dev, proc);
    if (status != noErr) {
        printf("FAIL (could not start IO: %d)\n", (int)status);
        return false;
    }
    usleep((useconds_t)(seconds * 1e6));
    AudioDeviceStop(dev, proc);
    AudioDeviceDestroyIOProcID(dev, proc);
    return true;
}

/* ========================================================================================== */
/* 2. Align & 3. compare                                                                      */
/* ========================================================================================== */

static float recorded_sample(const Capture* cap, size_t frame, UInt32 channel)
{
    return cap->recording[frame * cap->inChannels + channel];
}

static double rms_of_channel0(const Capture* cap, size_t from, size_t to)
{
    double sum = 0;
    for (size_t i = from; i < to; i++) sum += (double)recorded_sample(cap, i, 0) * recorded_sample(cap, i, 0);
    return sqrt(sum / (double)(to - from));
}

/* Cross-correlates the last kAlignWindowFrames of channel 0 against the played signal at every
   delay 0 … kMaxOffsetFrames and returns the best-matching delay. */
static int64_t find_offset(const Capture* cap, size_t recorded)
{
    const size_t start = recorded - kAlignWindowFrames;
    const size_t span  = kAlignWindowFrames + kMaxOffsetFrames;
    float* played = malloc(sizeof(float) * span);
    for (size_t k = 0; k < span; k++)
        played[k] = test_signal(cap->firstInputTime + (int64_t)start - kMaxOffsetFrames + (int64_t)k, 0);

    int64_t best = 0;
    double bestScore = -1;
    for (int64_t offset = 0; offset < kMaxOffsetFrames && (size_t)offset < start; offset++) {
        const float* p = played + (kMaxOffsetFrames - offset);
        double score = 0;
        for (size_t i = 0; i < kAlignWindowFrames; i++) score += (double)recorded_sample(cap, start + i, 0) * p[i];
        if (score > bestScore) { bestScore = score; best = offset; }
    }
    free(played);
    return best;
}

typedef struct {
    UInt32 channels;
    double worstCorrelation;   /* 1.0 = identical shape */
    double worstDeviation;     /* largest |recorded − played| sample difference */
    double gainDB;             /* level of recorded relative to played, channel 0 */
} Comparison;

static Comparison compare(const Capture* cap, size_t from, size_t to, int64_t offset)
{
    Comparison r = { .channels = cap->inChannels < cap->outChannels ? cap->inChannels : cap->outChannels,
                     .worstCorrelation = 1 };
    for (UInt32 c = 0; c < r.channels; c++) {
        double sxy = 0, sxx = 0, syy = 0;
        for (size_t i = from; i < to; i++) {
            double got  = recorded_sample(cap, i, c);
            double want = test_signal(cap->firstInputTime + (int64_t)i - offset, c);
            sxy += got * want; sxx += got * got; syy += want * want;
            if (fabs(got - want) > r.worstDeviation) r.worstDeviation = fabs(got - want);
        }
        double correlation = (sxx > 0 && syy > 0) ? sxy / sqrt(sxx * syy) : 0;
        if (correlation < r.worstCorrelation) r.worstCorrelation = correlation;
        if (c == 0) r.gainDB = 20 * log10(sxy / syy > 1e-9 ? sxy / syy : 1e-9);
    }
    return r;
}

/* ========================================================================================== */
/* 4. Test one device                                                                         */
/* ========================================================================================== */

static bool test_device(AudioObjectID dev, Float64 requestedRate, double seconds)
{
    char name[256], uid[256], manufacturer[256];
    string_property(dev, kAudioObjectPropertyName, name, sizeof(name));
    string_property(dev, kAudioDevicePropertyDeviceUID, uid, sizeof(uid));
    string_property(dev, kAudioObjectPropertyManufacturer, manufacturer, sizeof(manufacturer));
    const bool ours = strcmp(manufacturer, MANUFACTURER) == 0;

    const Float64 originalRate = sample_rate(dev);
    const bool changeRate = requestedRate > 0 && requestedRate != originalRate;
    if (changeRate && !set_sample_rate(dev, requestedRate)) {
        printf("%s: could not set %.0f Hz\n", name, requestedRate);
        return false;
    }
    const Float64 rate = sample_rate(dev);

    printf("%s [%s]: %u in / %u out ch @ %.0f Hz … ", name, uid,
           channel_count(dev, kAudioObjectPropertyScopeInput), channel_count(dev, kAudioObjectPropertyScopeOutput), rate);
    fflush(stdout);

    Capture cap;
    bool started = capture(dev, rate, seconds, &cap);
    if (changeRate) set_sample_rate(dev, originalRate);
    if (!started) { free(cap.recording); return false; }

    const size_t recorded = atomic_load(&cap.recorded);
    size_t from = (size_t)(0.25 * rate);   /* skip the start-up transient */
    if (recorded <= from + kAlignWindowFrames) {
        printf("FAIL (only %zu frames recorded)\n", recorded);
        free(cap.recording);
        return false;
    }

    const bool silent = rms_of_channel0(&cap, from, recorded) <= 1e-6;
    const int64_t offset = silent ? 0 : find_offset(&cap, recorded);
    if ((size_t)offset + from < recorded) from += (size_t)offset;
    const Comparison cmp = compare(&cap, from, recorded, offset);

    /* Bit-perfect is required for every device; ours must also be sample-aligned. */
    bool pass = !silent && cmp.worstCorrelation >= kMinCorrelation && !(ours && offset != 0);

    const double hal = cap.cycles ? cap.scheduleSum / cap.cycles : 0;
    const double total = hal + (double)offset;
    printf("%s\n", pass ? "PASS" : "FAIL");
    if (silent) {
        printf("    no signal came back — is the device muted or its volume at minimum?\n");
    } else {
        printf("    %u channels, correlation ≥ %.6f, max deviation %.2e, gain %.2f dB\n",
               cmp.channels, cmp.worstCorrelation, cmp.worstDeviation, cmp.gainDB);
        printf("    timeline offset %lld frames%s\n", (long long)offset,
               offset == 0 ? " (sample-aligned)" : " (the driver adds its own delay)");
        printf("    round-trip latency %.0f frames = %.2f ms (HAL buffering %.0f + driver %lld)\n",
               total, 1000.0 * total / rate, hal, (long long)offset);
        if (cmp.worstCorrelation < kMinCorrelation) printf("    signal is altered (resampled, mixed or processed)\n");
    }
    free(cap.recording);
    return pass;
}

/* ========================================================================================== */

static void list_devices(const AudioObjectID* devs, UInt32 n)
{
    for (UInt32 i = 0; i < n; i++) {
        char name[256], uid[256];
        printf("%-32s %-28s %2u in / %2u out\n",
               string_property(devs[i], kAudioObjectPropertyName, name, sizeof(name)),
               string_property(devs[i], kAudioDevicePropertyDeviceUID, uid, sizeof(uid)),
               channel_count(devs[i], kAudioObjectPropertyScopeInput),
               channel_count(devs[i], kAudioObjectPropertyScopeOutput));
    }
}

int main(int argc, char** argv)
{
    const char* uid = NULL;
    Float64 rate = 0;
    double seconds = 2.0;
    bool list = false;

    int opt;
    while ((opt = getopt(argc, argv, "u:r:s:lh")) != -1) {
        switch (opt) {
        case 'u': uid = optarg; break;
        case 'r': rate = atof(optarg); break;
        case 's': seconds = atof(optarg); break;
        case 'l': list = true; break;
        default:
            fprintf(stderr, "usage: %s [-u UID] [-r SAMPLERATE] [-s SECONDS] [-l]\n", argv[0]);
            return 2;
        }
    }

    AudioObjectID devs[64];
    UInt32 n = find_devices(devs, 64, uid);
    if (n == 0) {
        if (uid) fprintf(stderr, "no device with UID %s\n", uid);
        else     fprintf(stderr, "no Virtual Loopback devices found — is the driver installed? (sudo make install)\n");
        return 1;
    }
    if (list) { list_devices(devs, n); return 0; }

    int failures = 0;
    for (UInt32 i = 0; i < n; i++) if (!test_device(devs[i], rate, seconds)) failures++;
    if (failures) printf("\n%d device(s) FAILED\n", failures);
    else          printf("\nALL DEVICES PASSED\n");
    return failures ? 1 : 0;
}
