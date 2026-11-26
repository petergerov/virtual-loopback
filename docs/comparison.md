# Comparison with VB-Cable

Virtual Loopback and VB-Cable for Mac 1.0.8, installed side by side on the same machine
(macOS 27, Apple silicon) and measured the same way.

| | VB-Cable 1.0.8 | Virtual Loopback |
|---|---|---|
| Cables | 1 | up to 16, defined in `Info.plist` |
| Channels per cable | 2 | 1–64, per cable |
| Delay added by the driver | 1536 frames (32 ms at 48 kHz) | 0 frames |
| Round trip at 48 kHz¹ | 2560 frames = 53.3 ms | 1024 frames = 21.3 ms |
| Bit-perfect | yes | yes |
| Sample rates | 44.1 – 192 kHz | 44.1 – 192 kHz |
| Volume / mute controls | none | input and output, saved across reboots |
| Receives alert sounds | yes, can be the system output | only if enabled per cable |
| Stale audio after the source stops | not measured | silence (covered by tests) |
| Source code | closed | open |

¹ Same HAL buffering for both (1024 frames between output and input). The difference is the
delay each driver adds on top.

## How it was measured

Delay, round trip and bit-perfectness come from the live test, which plays distinct noise on
every channel and correlates what comes back:

```sh
make livetest                                   # Virtual Loopback devices
build/vlb-livetest -l -u <UID>                  # check a device's UID
build/vlb-livetest -u <VB-Cable device UID>     # any other device
```

Channel counts, sample rates, controls and the alert-sound setting were read from each
device's Core Audio properties (`kAudioDevicePropertyStreamConfiguration`,
`kAudioDevicePropertyAvailableNominalSampleRates`, `kAudioObjectPropertyControlList`,
`kAudioDevicePropertyDeviceCanBeDefaultSystemDevice`).
