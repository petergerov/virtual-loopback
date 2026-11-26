/*
 * loopback_buffer.h — the ring buffer that connects a device's output to its input.
 *
 * Audio is stored by *device sample time*: the frame played at sample time T is stored at slot
 * T mod capacity, and a recorder asking for sample time T reads that same slot. Since the HAL
 * always schedules output ahead of input, the frame is there by the time it is read, so audio
 * comes back exactly at the sample time it was played. The driver adds no delay of its own.
 *
 * A plain ring buffer has one flaw: when the player stops, the old audio stays in the ring, and
 * a recorder that keeps reading hears the last `capacity` frames on repeat. To prevent that the
 * buffer remembers which span of sample times currently holds real audio:
 *
 *                 validStart                       validEnd
 *      ───────────────┬─────────────────────────────────┬──────────▶ sample time
 *        silence      │      audio that was played      │  silence (not played yet,
 *       (overwritten  │                                 │  or the player stopped)
 *        or never     └──── at most `capacity` frames ──┘
 *        written)
 *
 * Reads outside [validStart, validEnd) return silence. When the writer resumes after a short
 * pause, the skipped frames are zero-filled. After a long pause it simply starts a new span.
 *
 * Threading: one writer and one reader, both on the device's IO thread. Lock-free and
 * allocation-free after lb_init().
 */
#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#define kLoopbackNoAudio INT64_MIN   /* validStart when nothing has been written yet */

typedef struct {
    float*   samples;          /* capacity × channels, interleaved Float32 */
    uint32_t channels;
    uint32_t capacity;         /* frames; a power of two */
    _Atomic int64_t validStart;
    _Atomic int64_t validEnd;  /* one past the newest frame written */
} LoopbackBuffer;

/* Allocates the storage. `capacity` must be a power of two. Returns false on allocation failure. */
bool lb_init(LoopbackBuffer* b, uint32_t channels, uint32_t capacity);
void lb_free(LoopbackBuffer* b);

/* Forgets all audio. Not real-time safe (touches the whole buffer). */
void lb_clear(LoopbackBuffer* b);

/* Stores `frames` interleaved frames played at `sampleTime`, multiplied by `gain`. */
void lb_write(LoopbackBuffer* b, int64_t sampleTime, uint32_t frames, const float* src, float gain);

/* Fills `dst` with the frames for [sampleTime, sampleTime + frames) multiplied by `gain`.
   Frames that hold no valid audio come back as silence. */
void lb_read(LoopbackBuffer* b, int64_t sampleTime, uint32_t frames, float* dst, float gain);
