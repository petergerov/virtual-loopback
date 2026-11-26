# Architecture

This document explains how Virtual Loopback works, from the moment macOS loads it down to the
ring buffer that carries the audio. Read it alongside the source: each section names the file
it describes, and every source file opens with a comment that picks up where this document
stops.

- [1. The big picture](#1-the-big-picture)
- [2. Source map](#2-source-map)
- [3. Loading and initialization](#3-loading-and-initialization)
- [4. The object model](#4-the-object-model)
- [5. Properties](#5-properties)
- [6. The IO cycle](#6-the-io-cycle)
- [7. The loopback buffer](#7-the-loopback-buffer)
- [8. The clock](#8-the-clock)
- [9. Volume and mute](#9-volume-and-mute)
- [10. Sample-rate changes](#10-sample-rate-changes)
- [11. Settings that survive a reboot](#11-settings-that-survive-a-reboot)
- [12. Threads and locking](#12-threads-and-locking)
- [13. Limits and design choices](#13-limits-and-design-choices)

---

## 1. The big picture

Apps never talk to an audio driver directly. They talk to the **HAL** (Core Audio's Hardware
Abstraction Layer), which runs inside the system daemon `coreaudiod`. The HAL loads drivers
from `/Library/Audio/Plug-Ins/HAL` and presents each device they publish to every app.

Virtual Loopback publishes devices that have no hardware behind them. Whatever the HAL hands
the driver as **output**, the driver keeps in a ring buffer. When the HAL asks for **input**,
the driver reads it back from the same buffer.

```mermaid
flowchart LR
    subgraph apps [Apps]
        P[Player<br/>e.g. a DAW]
        R[Recorder<br/>e.g. OBS]
    end
    subgraph coreaudiod [coreaudiod]
        HAL[HAL<br/>mixing · format conversion · scheduling]
        subgraph driver [VirtualLoopback.driver]
            OUT[output stream] --> BUF[(loopback buffer)] --> IN[input stream]
        end
    end
    P -- plays --> HAL
    HAL -- WriteMix --> OUT
    IN -- ReadInput --> HAL
    HAL -- records --> R
```

The HAL does a lot of the hard work for us:

- **Mixing.** If several apps play at once, the HAL mixes them and hands us one buffer.
- **Format conversion.** Apps can use any sample format and channel layout. We only ever see
  interleaved Float32 at the device's rate.
- **Scheduling.** The HAL decides when IO happens and which sample times each cycle covers.
  We only have to tell it where our clock is.

That leaves the driver with four jobs: describe its devices, keep time, store output, and
return it as input.

## 2. Source map

| File | Responsibility |
|---|---|
| `plugin_interface.h` | The complete list of functions the HAL calls, grouped by file |
| `plugin.c` | Factory, reference counting, `Initialize`, configuration-change callbacks |
| `driver.h` | Shared types (`Device`, `Driver`), object-ID scheme, locking rules |
| `device.c` | Device registry, object ID → device lookup, sample-rate change requests |
| `config.c` | Reads the `VLBDevices` list from `Info.plist` |
| `storage.c` | Saves and restores per-device settings through the host |
| `properties.c` | The property protocol: what every object reports and accepts |
| `io.c` | Real-time IO: start/stop, zero timestamps, reading and writing audio |
| `loopback_buffer.c` | The ring buffer with valid-span tracking (no CoreAudio dependency) |
| `clock.c` | The device clock, derived from `mach_absolute_time` |
| `gain.c` | Volume/mute state and the scalar ↔ dB curve |

The three bottom modules (`loopback_buffer`, `clock`, `gain`) are self-contained building
blocks. Everything above them is glue between those blocks and the HAL's API.

## 3. Loading and initialization

*`plugin.c`, `config.c`, `storage.c`*

A HAL driver is a **CFPlugIn bundle**. Its `Info.plist` says "I implement the AudioServerPlugIn
type (`443ABAB8-…`), and my factory function is `VLB_Create`":

```xml
<key>CFPlugInTypes</key>     <dict><key>443ABAB8-…</key> <array><string>12F9C1F6-…</string></array></dict>
<key>CFPlugInFactories</key> <dict><key>12F9C1F6-…</key> <string>VLB_Create</string></dict>
```

At startup `coreaudiod` goes through these steps:

1. It loads the bundle and calls `VLB_Create`, which returns a pointer to our
   **interface table**: a struct of function pointers (`AudioServerPlugInDriverInterface`).
   From now on it calls us only through that table.
2. It calls `QueryInterface` and `AddRef` (a COM-style handshake).
3. It calls `Initialize(host)`, handing us the **host interface**: the callbacks *we* can
   use to talk to the HAL (notify changes, read/write storage, request configuration changes).

`VLB_Initialize` then:

1. reads `VLBDevices` from `Info.plist` and creates one `Device` per entry (`config.c`);
2. restores each device's saved sample rate, volumes and mutes (`storage.c`);
3. sets up each device's clock and allocates its loopback buffer.

`VLB_Create` is the only symbol the bundle exports. Everything else is compiled with hidden
visibility.

The driver is a process-wide singleton. It is never torn down: `coreaudiod` simply exits or
restarts.

## 4. The object model

*`driver.h`, `device.c`*

The HAL sees our driver as a tree of **audio objects**, each with a numeric ID:

```
Plug-in                     ID 1   (kAudioObjectPlugInObject, fixed by the API)
 ├─ Device 0                ID 2
 │   ├─ input stream        ID 3   what recorders read
 │   ├─ output stream       ID 4   what players write
 │   ├─ input volume        ID 5
 │   ├─ input mute          ID 6
 │   ├─ output volume       ID 7
 │   └─ output mute         ID 8   (ID 9 unused)
 ├─ Device 1                ID 10 … 17
 └─ …
```

Each device owns a block of eight consecutive IDs. The block's first ID is the device itself;
the rest follow the `ObjectRole` enum. Mapping an ID back to its object is pure arithmetic:

```c
offset = id - kFirstDeviceObjectID;   // kFirstDeviceObjectID = 2
device = offset / kObjectIDsPerDevice;    // which device
role   = offset % kObjectIDsPerDevice;    // which part of it
```

That is `device_lookup()`. There is no table to keep in sync, and an unknown ID is simply out
of range.

## 5. Properties

*`properties.c`*

Everything an app knows about a device (its name, channel count, sample rate, volume…) comes
from **properties**. A property is addressed by object ID plus an address triple:

| Part | Meaning | Example |
|---|---|---|
| selector | which property | `kAudioDevicePropertyNominalSampleRate` |
| scope | which side | global, input or output |
| element | which channel | 0 = the whole object, 1… = channels |

The HAL asks about a property in three ways: does it exist (`HasProperty`), how big is it
(`GetPropertyDataSize`), and what is it (`GetPropertyData`). If the three answers ever
disagree, apps misbehave in confusing ways. So each object type has **exactly one getter**,
and all three questions go through it:

```c
typedef struct { void* data; UInt32 capacity; UInt32 size; } Reply;   // data == NULL → size query

HasProperty          = getter(…, size-only Reply) == noErr
GetPropertyDataSize  = getter(…, size-only Reply).size
GetPropertyData      = getter(…, Reply with the caller's buffer)
```

The getters are `get_plugin_property`, `get_device_property`, `get_stream_property`,
`get_volume_property` and `get_mute_property`. Each is a single `switch` on the selector, so
reading one of them tells you everything that object reports.

Writes go through `is_settable()`, the complete list of writable properties in one function,
and then one setter per object type. Only these properties can be written:

| Object | Writable properties |
|---|---|
| device | nominal sample rate |
| stream | active flag, virtual format, physical format (only the rate can change) |
| volume | scalar value, decibel value |
| mute | value |

After a successful write the driver tells the HAL what changed (`driver_notify` →
`PropertiesChanged`), so apps showing the value update immediately.

## 6. The IO cycle

*`io.c`*

When the first app starts using a device, the HAL calls `StartIO` and starts a real-time IO
thread for that device. Each cycle covers one buffer, typically 512 frames:

```mermaid
sequenceDiagram
    participant HAL as HAL IO thread
    participant D as driver (io.c)
    participant B as loopback buffer
    HAL->>D: GetZeroTimeStamp
    D-->>HAL: (sample time, host time) of the last ring start
    HAL->>D: DoIOOperation(ReadInput, input time Tin)
    D->>B: lb_read(Tin, 512 frames, input gain)
    B-->>HAL: audio played at Tin … Tin+511
    Note over HAL: hands input to recording apps,<br/>collects and mixes output from playing apps
    HAL->>D: DoIOOperation(WriteMix, output time Tout)
    D->>B: lb_write(Tout, 512 frames, output gain)
```

`WillDoIOOperation` tells the HAL we only take part in those two phases (`ReadInput` and
`WriteMix`). The HAL handles every other phase (mixing, format conversion) itself.

**Why there is no added delay.** The HAL always schedules output ahead of input: `Tout` is
roughly two buffers later than `Tin`. Audio for sample time *T* is therefore written into the
buffer a couple of cycles *before* any cycle reads sample time *T*. The driver can store
output at its sample time and read input at its sample time, and the two meet exactly. The
round trip an app sees is just the HAL's own scheduling distance (`Tout − Tin`). The driver
adds nothing to it.

The IO path is real-time code. It takes no locks, allocates no memory, makes no system calls
and does no logging. If it did, the IO thread could miss a deadline and you would hear a click.

`StopIO` decrements the client count. When the next `StartIO` finds no clients running, the
timeline restarts at sample 0 and the buffer is cleared (see below for why).

## 7. The loopback buffer

*`loopback_buffer.c` / `loopback_buffer.h`*

The buffer is a ring of `kBufferFrames` (32768) interleaved frames per device, indexed by
**device sample time**:

```
slot(T) = T mod 32768
```

`lb_write(T, n)` stores frames T … T+n−1 in their slots. `lb_read(T, n)` reads the same slots.

### The stale-audio problem

A plain ring buffer has one flaw. When the player stops, nothing overwrites the ring, but the
recorder keeps reading it. It hears the last 32768 frames (0.7 s) repeating forever. To prevent
this, the buffer tracks which span of sample times currently holds real audio:

```
                 validStart                         validEnd
     ───────────────┬───────────────────────────────────┬──────────────▶ sample time
       silence      │        audio that was played      │  silence
                    └──── at most 32768 frames long ────┘
```

`lb_read` intersects the request with `[validStart, validEnd)`. It copies only the overlap
and fills the rest of the request with silence:

```
     dst:  [ silence | audio from the ring | silence ]
           want0     have0                have1     want1
```

### Write rules

Every `lb_write(start, n)` falls into one of four cases:

| Situation | Action |
|---|---|
| Nothing written yet, or `start` is more than one ring past `validEnd` (long pause), or the timeline jumped backwards | Start a new span at `start`. Everything outside it already reads as silence. |
| `start > validEnd` by less than one ring (short pause) | Zero-fill the skipped slots `[validEnd, start)`. They still hold audio from one ring ago and would otherwise reappear. |
| `start < validStart` (rare) | Extend the span backwards. |
| Otherwise (the normal case: `start == validEnd`) | Just append. |

After the copy, `validEnd` advances. `validStart` is pulled forward so the span is never longer
than the ring, because older slots have just been overwritten.

### Why StartIO clears the buffer

Each new IO session restarts the timeline at sample 0. Without clearing, the previous
session's audio would sit in exactly the slots the new session reads first. `StartIO` therefore
both resets the span and zeroes the memory. Either alone would be enough; both together are
cheap insurance. It's the only place the buffer is cleared, and it runs off the real-time
thread.

### Threading

One writer and one reader, both on the device's IO thread. The span bounds are atomics with
acquire/release ordering, so the buffer stays correct even if the HAL ever split read and
write across threads.

## 8. The clock

*`clock.c`*

A sound card has a crystal ticking at the sample rate. We have none, so the clock is
synthesised from the host clock (`mach_absolute_time`).

The HAL doesn't read the clock sample by sample. It asks for a **zero timestamp**: the
(sample time, host time) pair of the most recent moment the device passed the start of its
ring. That happens every `kBufferFrames` samples:

```
host time    ●──────────────●──────────────●──────────────●──▶
             anchor         +1 period      +2 periods
sample time  0              32768          65536
```

From two consecutive zero timestamps the HAL learns the device's exact rate, and it schedules
everything else itself. `clock_zero_timestamp()` returns the current pair, moving to the next
one once a full period of host time has passed.

Both directions of every device use this one clock. So the loopback can't drift, unlike
routing audio between two real devices with separate crystals.

## 9. Volume and mute

*`gain.c`*

Each device has an input and an output `GainControl`. The HAL expresses volume in two units:

- **scalar** 0.0 … 1.0, what a slider shows;
- **decibels** −96 … 0 dB, what an engineer reads.

The two are related by a cubic taper, `dB = 60 · log10(scalar)`, so mid-slider is about
−18 dB. That sounds like "half as loud", where a linear-in-dB taper would put −48 dB at the
midpoint. The maximum is 0 dB: the cable never amplifies.

The decibel value is the source of truth. Whenever it or the mute flag changes, the
**linear amplitude factor** is recomputed and stored atomically (0 when muted). The IO path
reads that one atomic float, so it never computes a `powf` and never takes a lock.

- **Output gain** applies when audio is written. A change affects audio played from that
  sample on.
- **Input gain and mute** apply when audio is read. A change affects what is recorded
  immediately.

## 10. Sample-rate changes

*`device.c`, `plugin.c`*

A driver may not simply change its sample rate while the HAL is running IO. Anything that
affects IO must go through the HAL's **configuration-change protocol**:

```mermaid
sequenceDiagram
    participant App
    participant HAL
    participant D as driver
    App->>HAL: set NominalSampleRate = 96000
    HAL->>D: SetPropertyData(NominalSampleRate, 96000)
    D->>HAL: RequestDeviceConfigurationChange(device, action = 96000)
    Note over HAL: stops IO if it is running<br/>(may happen right away, on this thread)
    HAL->>D: PerformDeviceConfigurationChange(action = 96000)
    D->>D: device_apply_sample_rate: update rate & clock, save
    Note over HAL: re-reads the device's properties, restarts IO
```

The requested rate travels as the "change action". That is an opaque 64-bit value the HAL
hands back to us unchanged.

The HAL may call `PerformDeviceConfigurationChange` **synchronously, from inside**
`RequestDeviceConfigurationChange`. So the driver must never hold its lock while making the
request, or `device_apply_sample_rate` would deadlock trying to take it. The test harness
deliberately performs changes synchronously so that this mistake shows up as a hung test.

Setting a stream's format works the same way: only the sample rate may differ from the current
format, and the change goes through the same request.

## 11. Settings that survive a reboot

*`storage.c`*

`coreaudiod` runs drivers in a sandbox, so the driver doesn't write files. The host offers a
small key → property-list store instead, which persists across reboots. Each device saves one
dictionary under its UID:

```
"state.VirtualLoopback_2ch" = { SampleRate = 48000; InputDB = 0; OutputDB = -6; InputMute = 0; OutputMute = 0; }
```

Settings are saved whenever they change, and restored in `Initialize` before the buffers are
allocated. Keying by UID means reordering or renaming devices in `Info.plist` keeps their
settings. Changing a UID starts that device fresh.

## 12. Threads and locking

| Thread | Calls | May |
|---|---|---|
| HAL property / configuration threads | `Has/Get/SetPropertyData`, `Perform…Change`, `StartIO`, `StopIO` | take `gDriver.lock` |
| Device IO thread (real-time) | `GetZeroTimeStamp`, `DoIOOperation`, `Begin/EndIOOperation` | touch only the loopback buffer, the clock, and atomic gains |

The rules, also written at the top of `driver.h`:

1. Fields marked *locked* in `Device` (`sampleRate`, `inputActive`, `outputActive`,
   `ioClientCount`) are read and written under `gDriver.lock`.
2. The IO thread never takes the lock.
3. **Never call into the host while holding the lock.** The host may call straight back
   into the driver.

The IO thread reads the sample rate only indirectly, through the clock. Sample-rate changes
happen with IO stopped, so there is no race.

## 13. Limits and design choices

| Choice | Why |
|---|---|
| Float32 only | It's what the HAL mixes in; the HAL converts for apps that use other formats. One format means no conversion code in the driver. |
| Six fixed sample rates (44.1–192 kHz) | Covers every common rate; a closed list keeps format negotiation trivial. |
| Ring of 32768 frames | Must exceed the HAL's scheduling distance (two buffers plus offsets) at the largest IO buffer size. 32768 leaves wide margin even with 4096-frame buffers at 192 kHz. Costs 8 MB for a 64-channel device, 256 KB for stereo. |
| Up to 16 devices, 64 channels | Generous limits that keep memory bounded. Both are constants in `driver.h`. |
| Devices fixed at load time | `CreateDevice` isn't supported. Changing `Info.plist` and restarting Core Audio is simpler and safer than run-time creation. |
| Zero latency and safety offset reported | There's no hardware, so there's nothing to compensate for. |
| No per-app routing | A device is one cable. Use several devices to route several sources. |
