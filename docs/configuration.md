# Configuration

Devices are declared in [`driver/Info.plist.in`](../driver/Info.plist.in), under the
`VLBDevices` key. Edit the list, then rebuild and reinstall:

```sh
make && sudo make install
```

The defaults are a stereo **Virtual Loopback** and a 16-channel **Virtual Loopback 16ch**.

## Device options

| Key | Type | Default | Meaning |
|---|---|---|---|
| `Name` | string | *(required)* | Name shown in Sound settings and device menus |
| `UID` | string | `VirtualLoopback_<n>` | Stable identifier; see [UIDs](#uids) |
| `Channels` | integer | `2` | 1–64 channels, the same for input and output |
| `SampleRate` | real | `48000` | Initial rate: 44100, 48000, 88200, 96000, 176400 or 192000 |
| `CanBeDefault` | bool | `true` | May be chosen as the default input or output device |
| `CanBeDefaultSystem` | bool | `false` | May be chosen for alert and system sounds |
| `Hidden` | bool | `false` | Hidden from device lists; apps can still open it by UID |

Entries without a `Name`, or with a UID already used by an earlier entry, are skipped and a
message is logged (see [Troubleshooting](troubleshooting.md#reading-the-drivers-log)). If no
valid entry is left, the driver falls back to one stereo device.

At most 16 devices are created.

## Examples

A dedicated 8-channel feed for a streaming app:

```xml
<dict>
    <key>Name</key>      <string>Stream Feed</string>
    <key>UID</key>       <string>VirtualLoopback_stream</string>
    <key>Channels</key>  <integer>8</integer>
</dict>
```

A mono cable that can never become the default device, so it can't accidentally take over
your speakers or microphone:

```xml
<dict>
    <key>Name</key>          <string>Voice Bus</string>
    <key>UID</key>           <string>VirtualLoopback_voice</string>
    <key>Channels</key>      <integer>1</integer>
    <key>CanBeDefault</key>  <false/>
</dict>
```

A cable for alert sounds (route system sounds into a recording without hearing them):

```xml
<dict>
    <key>Name</key>                <string>System Sounds</string>
    <key>UID</key>                 <string>VirtualLoopback_alerts</string>
    <key>CanBeDefaultSystem</key>  <true/>
</dict>
```

A 96 kHz, 32-channel cable for a DAW:

```xml
<dict>
    <key>Name</key>        <string>DAW Bus 32</string>
    <key>UID</key>         <string>VirtualLoopback_daw32</string>
    <key>Channels</key>    <integer>32</integer>
    <key>SampleRate</key>  <real>96000</real>
</dict>
```

## UIDs

Apps and macOS remember devices by UID, not by name. For example, "use *Stream Feed* as my
input" is stored as "use `VirtualLoopback_stream`".

- **Renaming** a device (changing `Name`) keeps every app's selection and the device's saved
  settings.
- **Changing a UID** makes it a new device: apps forget it and its settings start fresh.
- **Never reuse** an old UID for a different cable, or apps will pick up the old cable's
  settings.

## Settings that are saved automatically

Sample rate, input/output volume and input/output mute are saved by Core Audio per device UID
whenever they change, and restored when the driver loads. Change them in Audio MIDI Setup, or
from any app that exposes device settings. `SampleRate` in `Info.plist` is only the starting
value for a device that has no saved settings yet.

## Hearing what goes into a cable

A cable only carries audio between apps; you don't hear it. To listen at the same time:

1. Open **Audio MIDI Setup**.
2. Click **+** → **Create Multi-Output Device**.
3. Tick your speakers or headphones **and** Virtual Loopback. Make your speakers the primary
   device.
4. Play to the Multi-Output Device; record from Virtual Loopback.

## Changing the bundle identifier

If you distribute your own build, give it its own identity so it can't clash with another
copy:

```sh
make BUNDLE_ID=com.example.my-loopback
```

The identifier is used for the bundle, the installer package and the log subsystem.
