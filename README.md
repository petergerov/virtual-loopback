# Virtual Loopback

**A virtual audio cable for macOS.** Whatever an app plays to a Virtual Loopback device comes
straight back out of that device's input, so one app can record or stream what another plays:
DAW → OBS, browser → recorder, synth → video call.

It is a native Core Audio driver (an *AudioServerPlugIn*). There's no kernel extension and no
background app, and you don't need to lower macOS security. Universal binary for Apple silicon
and Intel, macOS 11 or later.

## Features

- **Zero added delay.** Audio comes back at the exact sample time it was played. The only
  latency is macOS's own IO buffering, about 21 ms at 48 kHz.
- **Bit-perfect.** Float32 end to end, no resampling, no drift. Input and output share one clock.
- **As many cables as you need.** Up to 16 devices, each with 1–64 channels, defined in one
  plist.
- **44.1 – 192 kHz**, switchable while running.
- **No stale audio.** When the source stops, recorders get clean silence, never a loop of
  whatever was last in the buffer.
- **Volume and mute** on both input and output. These and the sample rate are restored after
  a reboot.
- **Stays out of the way.** Alert sounds never go to a cable unless you allow it. Cables can be
  hidden or kept out of the default-device menus.

## Quick start

```sh
make                 # build build/VirtualLoopback.driver
make test            # unit tests + driver tests against a simulated HAL (no install needed)
sudo make install    # install into /Library/Audio/Plug-Ins/HAL and restart Core Audio
make livetest        # loop a test signal through every installed device and verify it
```

Sound drops out for a second while Core Audio restarts. Then **Virtual Loopback** and
**Virtual Loopback 16ch** appear in System Settings → Sound, in Audio MIDI Setup, and in every
app's device menu.

Pick *Virtual Loopback* as the **output** of the app that plays and as the **input** of the
app that records. To hear the audio as well, open Audio MIDI Setup, create a
*Multi-Output Device* that combines your speakers with Virtual Loopback, and play to that
instead.

To remove the driver: `sudo make uninstall`.

## Documentation

| | |
|---|---|
| [Configuration](docs/configuration.md) | Adding cables, channel counts, default-device behaviour |
| [Architecture](docs/architecture.md) | How the driver works, from the HAL down to the ring buffer |
| [Testing](docs/testing.md) | Unit tests, simulated-HAL tests, live tests, mutation tests |
| [Releasing](docs/releasing.md) | Signing, installer package, notarization |
| [Troubleshooting](docs/troubleshooting.md) | Devices missing, silence, logs |
| [Comparison](docs/comparison.md) | Measured side by side with another virtual cable |

## Project layout

```
driver/
  Info.plist.in          bundle metadata and the device list (VLBDevices)
  src/
    plugin.c             entry point: factory, lifecycle, configuration changes
    plugin_interface.h   every function the HAL can call, and which file implements it
    properties.c         the property protocol (what apps can ask and set)
    io.c                 real-time IO: start/stop, timestamps, read/write
    loopback_buffer.c    the ring buffer that connects output to input
    clock.c              the device clock, derived from the host clock
    gain.c               volume/mute controls and the volume curve
    device.c             device registry, object IDs, sample-rate changes
    config.c             reading VLBDevices from Info.plist
    storage.c            saving settings through Core Audio
    driver.h             shared types, object model, locking rules
tests/
  test_loopback_buffer.c unit tests for the ring buffer
  test_driver.c          driver tests against a simulated HAL
  hal_harness.c/.h       the simulated HAL: fake host, property helpers, IO simulator
  mutation_test.py       checks that the tests catch deliberately broken drivers
tools/
  vlb-livetest.c         end-to-end test through the real HAL
scripts/                 install, uninstall, packaging
```
