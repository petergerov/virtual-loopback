/* clock.c — the device clock, synthesised from mach_absolute_time. See clock.h for the model. */
#include "clock.h"

#include <mach/mach_time.h>

Float64 clock_host_ticks_per_second(void)
{
    static Float64 ticksPerSecond = 0;
    if (ticksPerSecond == 0) {
        mach_timebase_info_data_t tb;
        mach_timebase_info(&tb);
        ticksPerSecond = 1.0e9 * (Float64)tb.denom / (Float64)tb.numer;
    }
    return ticksPerSecond;
}

void clock_init(DeviceClock* c, UInt32 periodFrames, Float64 sampleRate)
{
    c->periodFrames   = periodFrames;
    c->anchorHostTime = 0;
    c->periodsElapsed = 0;
    clock_set_sample_rate(c, sampleRate);
}

void clock_set_sample_rate(DeviceClock* c, Float64 sampleRate)
{
    c->hostTicksPerFrame = clock_host_ticks_per_second() / sampleRate;
}

void clock_start(DeviceClock* c)
{
    c->periodsElapsed = 0;
    c->anchorHostTime = mach_absolute_time();
}

void clock_zero_timestamp(DeviceClock* c, Float64* outSampleTime, UInt64* outHostTime)
{
    const Float64 ticksPerPeriod = c->hostTicksPerFrame * (Float64)c->periodFrames;
    const Float64 ticksSinceStart = (Float64)(mach_absolute_time() - c->anchorHostTime);

    /* The HAL polls often, so advancing at most one period per call is enough. */
    if (ticksSinceStart >= (Float64)(c->periodsElapsed + 1) * ticksPerPeriod)
        c->periodsElapsed++;

    *outSampleTime = (Float64)(c->periodsElapsed * c->periodFrames);
    *outHostTime   = c->anchorHostTime + (UInt64)((Float64)c->periodsElapsed * ticksPerPeriod);
}
