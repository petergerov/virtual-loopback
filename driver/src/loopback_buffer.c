/* loopback_buffer.c — the ring buffer between output and input. See loopback_buffer.h and
   docs/architecture.md §7 for how the valid span works. */
#include "loopback_buffer.h"

#include <stdlib.h>
#include <string.h>

bool lb_init(LoopbackBuffer* b, uint32_t channels, uint32_t capacity)
{
    b->channels = channels;
    b->capacity = capacity;
    b->samples  = calloc((size_t)capacity * channels, sizeof(float));
    atomic_store(&b->validStart, kLoopbackNoAudio);
    atomic_store(&b->validEnd, 0);
    return b->samples != NULL;
}

void lb_free(LoopbackBuffer* b)
{
    free(b->samples);
    b->samples = NULL;
}

void lb_clear(LoopbackBuffer* b)
{
    atomic_store(&b->validStart, kLoopbackNoAudio);
    atomic_store(&b->validEnd, 0);
    memset(b->samples, 0, (size_t)b->capacity * b->channels * sizeof(float));
}

/* ---- slot arithmetic --------------------------------------------------------------------- */

static inline float* slot(LoopbackBuffer* b, int64_t sampleTime)
{
    uint32_t index = (uint32_t)((uint64_t)sampleTime & (b->capacity - 1));
    return b->samples + (size_t)index * b->channels;
}

/* Number of frames from `sampleTime` to the end of the ring, capped at `frames`. */
static inline uint32_t frames_until_wrap(const LoopbackBuffer* b, int64_t sampleTime, uint32_t frames)
{
    uint32_t index = (uint32_t)((uint64_t)sampleTime & (b->capacity - 1));
    uint32_t room  = b->capacity - index;
    return room < frames ? room : frames;
}

static inline void copy_scaled(float* dst, const float* src, size_t count, float gain)
{
    if (gain == 1.0f)      memcpy(dst, src, count * sizeof(float));
    else if (gain == 0.0f) memset(dst, 0, count * sizeof(float));
    else for (size_t i = 0; i < count; i++) dst[i] = src[i] * gain;
}

/* The three loops below walk [t, t + frames) in at most two pieces: up to the end of the ring,
   then from its start. */

static void ring_store(LoopbackBuffer* b, int64_t t, uint32_t frames, const float* src, float gain)
{
    while (frames > 0) {
        uint32_t n = frames_until_wrap(b, t, frames);
        copy_scaled(slot(b, t), src, (size_t)n * b->channels, gain);
        src += (size_t)n * b->channels;
        t += n;
        frames -= n;
    }
}

static void ring_load(LoopbackBuffer* b, int64_t t, uint32_t frames, float* dst, float gain)
{
    while (frames > 0) {
        uint32_t n = frames_until_wrap(b, t, frames);
        copy_scaled(dst, slot(b, t), (size_t)n * b->channels, gain);
        dst += (size_t)n * b->channels;
        t += n;
        frames -= n;
    }
}

static void ring_zero(LoopbackBuffer* b, int64_t t, uint32_t frames)
{
    while (frames > 0) {
        uint32_t n = frames_until_wrap(b, t, frames);
        memset(slot(b, t), 0, (size_t)n * b->channels * sizeof(float));
        t += n;
        frames -= n;
    }
}

static inline void silence(float* dst, uint32_t frames, uint32_t channels)
{
    memset(dst, 0, (size_t)frames * channels * sizeof(float));
}

/* ---- public API -------------------------------------------------------------------------- */

void lb_write(LoopbackBuffer* b, int64_t sampleTime, uint32_t frames, const float* src, float gain)
{
    const int64_t capacity = b->capacity;

    /* A write larger than the ring: only its newest `capacity` frames can be kept. */
    if (frames > b->capacity) {
        uint32_t drop = frames - b->capacity;
        src += (size_t)drop * b->channels;
        sampleTime += drop;
        frames = b->capacity;
    }

    const int64_t start = sampleTime;
    const int64_t end   = sampleTime + frames;
    int64_t validStart  = atomic_load_explicit(&b->validStart, memory_order_relaxed);
    int64_t validEnd    = atomic_load_explicit(&b->validEnd,   memory_order_relaxed);

    const bool nothingYet   = (validStart == kLoopbackNoAudio);
    const bool farAhead     = (start > validEnd + capacity);   /* paused for longer than the ring */
    const bool farBehind    = (end < validEnd - capacity);     /* timeline jumped backwards */

    if (nothingYet || farAhead || farBehind) {
        /* Start a brand-new span; everything outside it already reads as silence. */
        validStart = start;
        validEnd   = start;
    } else if (start > validEnd) {
        /* Short pause: the frames that were skipped must read as silence, not as whatever
           was in those slots one ring-length ago. */
        ring_zero(b, validEnd, (uint32_t)(start - validEnd));
    } else if (start < validStart) {
        /* Writing just before the span (rare): extend it backwards. */
        validStart = start;
    }

    ring_store(b, start, frames, src, gain);

    if (end > validEnd) validEnd = end;
    if (validStart < validEnd - capacity) validStart = validEnd - capacity;  /* oldest frames got overwritten */

    atomic_store_explicit(&b->validEnd,   validEnd,   memory_order_release);
    atomic_store_explicit(&b->validStart, validStart, memory_order_release);
}

void lb_read(LoopbackBuffer* b, int64_t sampleTime, uint32_t frames, float* dst, float gain)
{
    const uint32_t ch = b->channels;
    int64_t validStart = atomic_load_explicit(&b->validStart, memory_order_acquire);
    int64_t validEnd   = atomic_load_explicit(&b->validEnd,   memory_order_acquire);

    if (validStart == kLoopbackNoAudio) { silence(dst, frames, ch); return; }

    /* Intersect the requested range with the valid span. */
    const int64_t want0 = sampleTime, want1 = sampleTime + frames;
    const int64_t have0 = want0 > validStart ? want0 : validStart;
    const int64_t have1 = want1 < validEnd   ? want1 : validEnd;

    if (have0 >= have1) { silence(dst, frames, ch); return; }

    /*  dst: [ silence | audio from the ring | silence ]
             want0     have0                have1     want1  */
    silence(dst, (uint32_t)(have0 - want0), ch);
    ring_load(b, have0, (uint32_t)(have1 - have0), dst + (size_t)(have0 - want0) * ch, gain);
    silence(dst + (size_t)(have1 - want0) * ch, (uint32_t)(want1 - have1), ch);
}
