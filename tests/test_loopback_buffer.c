/*
 * test_loopback_buffer — unit tests for driver/src/loopback_buffer.c.
 *
 * Uses a tiny 16-frame, 1-channel buffer so every edge case (wrap-around, gaps, overwrite of the
 * oldest audio) can be written out by hand.
 */
#include "../driver/src/loopback_buffer.h"
#include "check.h"

#include <math.h>
#include <string.h>

enum { kCap = 16 };

/* Frame value = its sample time + 1, so a mismatch shows exactly where the data came from. */
static void fill(float* dst, int64_t t, uint32_t n) { for (uint32_t i = 0; i < n; i++) dst[i] = (float)(t + i + 1); }

static void write_at(LoopbackBuffer* b, int64_t t, uint32_t n)
{
    float src[64];
    fill(src, t, n);
    lb_write(b, t, n, src, 1.0f);
}

/* Reads [t, t+n) and compares with "signal where [lo, hi), else silence". */
static bool read_matches(LoopbackBuffer* b, int64_t t, uint32_t n, int64_t lo, int64_t hi)
{
    float dst[64];
    lb_read(b, t, n, dst, 1.0f);
    for (uint32_t i = 0; i < n; i++) {
        int64_t st = t + i;
        float want = (st >= lo && st < hi) ? (float)(st + 1) : 0.0f;
        if (dst[i] != want) { printf("    t=%lld got %g want %g\n", (long long)st, dst[i], want); return false; }
    }
    return true;
}

int main(void)
{
    LoopbackBuffer b;
    CHECK(lb_init(&b, 1, kCap), "init");

    SECTION("empty buffer");
    CHECK(read_matches(&b, 0, 8, 0, 0), "reads silence before anything is written");

    SECTION("basic write / read");
    write_at(&b, 0, 8);
    CHECK(read_matches(&b, 0, 8, 0, 8), "reads back what was written");
    CHECK(read_matches(&b, 4, 8, 0, 8), "read straddling the end: audio then silence");
    CHECK(read_matches(&b, -4, 8, 0, 8), "read straddling the start: silence then audio");

    SECTION("wrap-around");
    write_at(&b, 8, 8);
    write_at(&b, 16, 8);                 /* slots 0–7 again */
    CHECK(read_matches(&b, 12, 8, 8, 24), "read across the ring boundary");
    CHECK(read_matches(&b, 0, 8, 8, 24), "frames overwritten by the wrap read as silence");

    SECTION("gain");
    {
        float src[4] = { 1, 2, 3, 4 }, dst[4];
        lb_clear(&b);
        lb_write(&b, 0, 4, src, 0.5f);
        lb_read(&b, 0, 4, dst, 1.0f);
        CHECK(dst[0] == 0.5f && dst[3] == 2.0f, "write gain");
        lb_read(&b, 0, 4, dst, 0.0f);
        CHECK(dst[0] == 0 && dst[3] == 0, "read gain 0 silences");
        lb_read(&b, 0, 4, dst, 2.0f);
        CHECK(dst[1] == 2.0f, "read gain");
    }

    SECTION("player stops");
    lb_clear(&b);
    write_at(&b, 0, 8);
    CHECK(read_matches(&b, 8, 8, 0, 8), "frames after the last write are silence");
    CHECK(read_matches(&b, 16, 8, 0, 8), "…even one ring-length later, when the slots still hold old audio");

    SECTION("short pause (gap smaller than the ring)");
    lb_clear(&b);
    write_at(&b, 0, 8);
    write_at(&b, 12, 4);                 /* skipped 8–11 */
    CHECK(read_matches(&b, 8, 4, 0, 0), "skipped frames are zero-filled");
    {
        float dst[12];
        lb_read(&b, 4, 12, dst, 1.0f);
        bool ok = dst[0] == 5 && dst[3] == 8 && dst[4] == 0 && dst[7] == 0 && dst[8] == 13 && dst[11] == 16;
        CHECK(ok, "audio | gap of silence | audio");
    }

    SECTION("stale slots inside a short gap");
    lb_clear(&b);
    write_at(&b, 0, 16);                 /* fill the whole ring */
    write_at(&b, 16, 4);
    write_at(&b, 28, 4);                 /* gap 20–27 reuses slots 4–11, which hold audio from t=4–11 */
    CHECK(read_matches(&b, 20, 8, 0, 0), "gap reads as silence, not as audio from one ring ago");

    SECTION("long pause (gap larger than the ring)");
    lb_clear(&b);
    write_at(&b, 0, 8);
    write_at(&b, 100, 8);
    CHECK(read_matches(&b, 92, 16, 100, 108), "a new span starts; everything before it is silence");

    SECTION("timeline jumps backwards");
    lb_clear(&b);
    write_at(&b, 1000, 8);
    write_at(&b, 0, 8);
    CHECK(read_matches(&b, 0, 8, 0, 8), "new span at the earlier time");
    CHECK(read_matches(&b, 1000, 8, 0, 0), "old span forgotten");

    SECTION("write larger than the ring");
    {
        float src[40], dst[16];
        fill(src, 0, 40);
        lb_clear(&b);
        lb_write(&b, 0, 40, src, 1.0f);
        lb_read(&b, 24, 16, dst, 1.0f);
        CHECK(dst[0] == 25 && dst[15] == 40, "keeps the newest frames");
        CHECK(read_matches(&b, 0, 24, 0, 0), "older frames are silence");
    }

    SECTION("multi-channel interleaving");
    {
        LoopbackBuffer m;
        lb_init(&m, 3, kCap);
        float src[3 * 20], dst[3 * 20];
        for (int i = 0; i < 3 * 20; i++) src[i] = (float)i;
        lb_write(&m, 10, 20, src, 1.0f);          /* wraps inside the write */
        lb_read(&m, 14, 16, dst, 1.0f);
        CHECK(memcmp(dst, src + 3 * 4, sizeof(float) * 3 * 16) == 0, "channels stay interleaved across the wrap");
        lb_free(&m);
    }

    SECTION("clear");
    write_at(&b, 0, 8);
    lb_clear(&b);
    CHECK(read_matches(&b, 0, 8, 0, 0), "clear forgets everything");

    lb_free(&b);
    return check_summary();
}
