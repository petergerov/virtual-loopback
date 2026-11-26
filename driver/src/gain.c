/* gain.c — volume/mute state and the scalar ↔ dB curve. See gain.h for the model. */
#include "gain.h"

#include <math.h>

static float clamp_db(float db)
{
    return fminf(kGainMaxDB, fmaxf(kGainMinDB, db));
}

static float db_to_amplitude(float db)
{
    if (db <= kGainMinDB) return 0.0f;
    if (db >= kGainMaxDB) return 1.0f;
    return powf(10.0f, db / 20.0f);
}

static void update_linear(GainControl* g)
{
    float linear = atomic_load(&g->muted) ? 0.0f : db_to_amplitude(atomic_load(&g->db));
    atomic_store(&g->linear, linear);
}

void gain_init(GainControl* g, float db, bool muted)
{
    atomic_store(&g->db, clamp_db(db));
    atomic_store(&g->muted, muted);
    update_linear(g);
}

bool gain_set_db(GainControl* g, float db)
{
    db = clamp_db(db);
    float old = atomic_exchange(&g->db, db);
    update_linear(g);
    return old != db;
}

bool gain_set_muted(GainControl* g, bool muted)
{
    bool old = atomic_exchange(&g->muted, muted);
    update_linear(g);
    return old != muted;
}

float gain_db(const GainControl* g)     { return atomic_load(&((GainControl*)g)->db); }
bool  gain_muted(const GainControl* g)  { return atomic_load(&((GainControl*)g)->muted); }
float gain_linear(const GainControl* g) { return atomic_load_explicit(&((GainControl*)g)->linear, memory_order_relaxed); }

float gain_scalar_to_db(float scalar)
{
    if (scalar <= 0.0f) return kGainMinDB;
    if (scalar >= 1.0f) return kGainMaxDB;
    return clamp_db(60.0f * log10f(scalar));
}

float gain_db_to_scalar(float db)
{
    if (db <= kGainMinDB) return 0.0f;
    if (db >= kGainMaxDB) return 1.0f;
    return powf(10.0f, db / 60.0f);
}
