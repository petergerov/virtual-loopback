/*
 * gain.h — a volume + mute control, shared between the property thread and the IO thread.
 *
 * The HAL exposes a volume control in two units:
 *   - "scalar"   0.0 … 1.0, what a UI slider shows
 *   - "decibels" kGainMinDB … kGainMaxDB, what an audio engineer reads
 *
 * We use a cubic taper between them (dB = 60·log10(scalar)), so the middle of a slider is about
 * -18 dB, which sounds like "half as loud". A taper linear in decibels would put -48 dB there.
 *
 * The decibel value is the source of truth. Whenever it or the mute flag changes, the linear
 * amplitude factor the IO path multiplies by is recomputed and stored atomically, so the IO path
 * never has to call powf() or take a lock.
 */
#pragma once

#include <stdatomic.h>
#include <stdbool.h>

#define kGainMinDB (-96.0f)   /* at or below this the output is silent */
#define kGainMaxDB (0.0f)     /* unity: the loopback never amplifies */

typedef struct {
    _Atomic float db;
    _Atomic bool  muted;
    _Atomic float linear;     /* amplitude factor for the IO path: 0 when muted */
} GainControl;

void  gain_init(GainControl* g, float db, bool muted);

/* Setters clamp to the valid range and return true if the value actually changed. */
bool  gain_set_db(GainControl* g, float db);
bool  gain_set_muted(GainControl* g, bool muted);

float gain_db(const GainControl* g);
bool  gain_muted(const GainControl* g);

/* Real-time safe: a single atomic load. */
float gain_linear(const GainControl* g);

/* Unit conversions (pure functions). */
float gain_scalar_to_db(float scalar);
float gain_db_to_scalar(float db);
