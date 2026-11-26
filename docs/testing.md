# Testing

There are four layers of tests. The first three need nothing installed.

| Command | What it tests | Needs |
|---|---|---|
| `make test` (part 1) | the loopback buffer, as a plain C module | nothing |
| `make test` (part 2) | the whole driver, loaded the way `coreaudiod` loads it, against a simulated HAL | nothing |
| `make mutation-test` | that the tests above actually catch bugs | nothing |
| `make livetest` | the installed driver, through the real HAL | `sudo make install` |

## Unit tests: the loopback buffer

`tests/test_loopback_buffer.c` compiles `driver/src/loopback_buffer.c` on its own, with a tiny
16-frame buffer. Each frame's value is its sample time + 1, so a failure shows exactly where
the wrong data came from. It covers:

- reads before anything was written, reads straddling either end of the valid span
- wrap-around at the ring boundary, overwritten frames reading as silence
- write and read gain
- the player stopping, a short pause (gap zero-filled), a long pause (new span), the timeline
  jumping backwards
- stale slots inside a gap (the bug the valid-span tracking exists to prevent)
- writes larger than the ring, multi-channel interleaving across a wrap, `lb_clear`

## Driver tests: a simulated HAL

`tests/test_driver.c` loads `build/VirtualLoopback.driver` through CFPlugIn: same factory
lookup, same interface handshake, same `Initialize` call as `coreaudiod`. It then plays the
HAL's role with `tests/hal_harness.c`, which has three parts.

**A fake host.** It records `PropertiesChanged` notifications, keeps storage in an in-memory
dictionary (so persistence can be tested and pre-seeded), and performs configuration changes
**synchronously**. The real HAL is allowed to do that, and it's the strictest case: a driver
that holds a lock while requesting a change deadlocks in the test instead of on a user's
machine.

**Property helpers.** `prop_u32(object, selector, scope)`, `prop_set(…)`, `find_device(uid)`,
`find_control(device, class, scope)`, …

**An IO simulator.** It runs HAL-style cycles: read input at time *t*, check every sample,
then write the test signal as output at *t + latency*. What a recorder should hear is
described with an `Expectation`, built from readable helpers:

```c
/* After a short pause, the skipped stretch must be silence and everything else the signal. */
sim_run(&s, cycles, kPlay, with_gap(expect_signal(), gapFrom, gapUntil), "after pause");

/* Output volume -6 dB from sample `at` onwards. */
sim_run(&s, cycles, kPlay, with_gain_change(expect_signal(), at, 0.501f), "gain");

/* The player has stopped: audio until `lastPlayed`, silence after. */
sim_run(&s, cycles, kSilent, expect_signal_until(lastPlayed), "stopped");
```

Every recorded sample is compared exactly (within 1e-6). The suite covers:

| Area | Checks |
|---|---|
| Object model | device list, UID lookup, names, streams per scope, owned objects, controls, channel layout and names, sample-rate list |
| Robustness | unknown objects and selectors, undersized buffers, unsupported operations, read-only properties |
| Consistency sweep | every property on every object in every scope: `Has`, `GetSize` and `Get` agree, strings are real CFStrings, `IsSettable` answers (550+ combinations) |
| Settings | restore from pre-seeded storage, saving on change |
| Sample rate | change via the configuration protocol, no-op on the same rate, invalid rates and formats rejected, change via stream format |
| Controls | cubic taper, scalar ↔ dB round-trip, conversion properties, clamping, notifications |
| IO | sample-exact loopback over several ring wraps; gain at the exact sample; mute; short pause; long stop; resume; restart after a short session; at buffer sizes 32–4096 including odd sizes that straddle the ring boundary, on 2 and 16 channels |
| Isolation | audio on one device never reaches another |
| Clock | zero timestamps advance one period after one period of real time, to within a microsecond |

## Mutation tests

A test suite that always passes proves little. `tests/mutation_test.py` introduces one
deliberate bug at a time, rebuilds the driver, and requires the tests to fail:

| Mutant | Caught by |
|---|---|
| reads ignore the valid span (stale audio replays) | unit + driver IO tests |
| short pauses not zero-filled | unit + driver "short pause" test |
| wrong ring index mask | unit + driver "ring wraps" test |
| StartIO keeps the previous session's audio | driver "restart" test |
| output volume ignored / input volume and mute ignored / mute ignored | driver control & IO tests |
| linear instead of cubic volume curve | driver controls test |
| clock advances two periods at a time | driver clock test |
| sample rate changed without asking the host | driver sample-rate test |
| lock held while asking the host | driver sample-rate test (deadlock, caught by a timeout) |
| settings never saved / never restored | driver settings tests |
| UID lookup inverted | driver object-model test |

```sh
$ make mutation-test
  ✓  caught    reads ignore the valid span (stale audio replays)
  …
14/14 mutants caught
```

When you fix a bug the tests missed, add a mutant for it here as well as a test.

## Live test: the real HAL

`tools/vlb-livetest.c` runs against the installed driver through the public CoreAudio API, the
way any app would:

1. **capture:** an IOProc plays deterministic noise, different on every channel, into the
   device's output and records the device's input;
2. **align:** cross-correlation finds the offset between played and recorded audio;
3. **compare:** every channel is checked against what was played at that offset;
4. **report:** correlation, maximum deviation, gain, offset and round-trip latency.

```
$ make livetest
Virtual Loopback [VirtualLoopback_2ch]: 2 in / 2 out ch @ 48000 Hz … PASS
    2 channels, correlation ≥ 1.000000, max deviation 0.00e+00, gain 0.00 dB
    timeline offset 0 frames (sample-aligned)
    round-trip latency 1024 frames = 21.33 ms (HAL buffering 1024 + driver 0)
```

A Virtual Loopback device passes only if it is bit-perfect **and** sample-aligned (offset 0).
Nothing is played to the speakers.

| Option | |
|---|---|
| `-u UID` | test only this device (works for any device, not just ours) |
| `-r RATE` | switch to this sample rate for the test, then restore the previous rate |
| `-s SECONDS` | capture length (default 2) |
| `-l` | list Virtual Loopback devices |
