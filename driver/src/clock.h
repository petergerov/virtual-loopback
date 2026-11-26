/*
 * clock.h — the device's notion of time.
 *
 * A real audio interface has a crystal that ticks at the sample rate. We have none, so we
 * synthesise one from the host clock (mach_absolute_time).
 *
 * The HAL doesn't ask for the time on every sample. It asks for a "zero timestamp": a pair
 * (sample time, host time) recorded each time the device passes the start of its ring buffer,
 * i.e. every `periodFrames` samples. From two consecutive zero timestamps the HAL works out the
 * device's exact rate and schedules IO cycles itself.
 *
 *      host time ──●────────────●────────────●────────────●──▶
 *                  anchor       +1 period    +2 periods   …
 *      sample time 0            P            2P           …
 *
 * Because input and output share this one clock, the loopback can never drift.
 */
#pragma once

#include <CoreAudio/CoreAudioTypes.h>

typedef struct {
    UInt32  periodFrames;       /* frames between zero timestamps (= ring buffer size) */
    Float64 hostTicksPerFrame;
    UInt64  anchorHostTime;     /* host time of sample 0 */
    UInt64  periodsElapsed;     /* zero timestamps issued so far */
} DeviceClock;

/* Host clock ticks per second (mach_absolute_time units). */
Float64 clock_host_ticks_per_second(void);

void clock_init(DeviceClock* c, UInt32 periodFrames, Float64 sampleRate);
void clock_set_sample_rate(DeviceClock* c, Float64 sampleRate);

/* Restart the timeline: sample time 0 is now. */
void clock_start(DeviceClock* c);

/* Real-time safe. Returns the most recent zero timestamp, advancing it if a period has passed. */
void clock_zero_timestamp(DeviceClock* c, Float64* outSampleTime, UInt64* outHostTime);
