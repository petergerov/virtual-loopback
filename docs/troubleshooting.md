# Troubleshooting

## The devices don't appear

1. Check that the driver is installed:
   ```sh
   ls /Library/Audio/Plug-Ins/HAL/VirtualLoopback.driver
   ```
2. Check its signature. A bundle whose signature is broken (for example because a file inside it
   was edited by hand) may not load:
   ```sh
   codesign --verify --strict --verbose=2 /Library/Audio/Plug-Ins/HAL/VirtualLoopback.driver
   ```
   If this fails, run `make && sudo make install` again.
3. Restart Core Audio. Installing does this automatically, but it doesn't hurt:
   ```sh
   sudo killall coreaudiod
   ```
4. Look at the driver's log (below) for a line like
   `device Virtual Loopback (VirtualLoopback_2ch): 2 ch @ 48000 Hz`.

## Reading the driver's log

```sh
log stream --predicate 'subsystem == "io.github.virtual-loopback.driver"' --level info
```

Leave that running and restart Core Audio in another terminal (`sudo killall coreaudiod`). The
driver logs every device it creates, every sample-rate change, and every `VLBDevices` entry it
had to skip (for example "has no Name" or "duplicates UID").

If you built with a different `BUNDLE_ID`, use that as the subsystem.

## A device is silent

Run the live test. It tells you whether signal is missing or altered:

```sh
make livetest
```

- **"no signal came back"**: the device's input or output is muted or at minimum volume.
  Open Audio MIDI Setup, select the device, and check both the *Input* and *Output* tabs.
- **PASS, but your app hears nothing**: the app is using a different device. Check its audio
  settings: the player's *output* and the recorder's *input* must both be the same Virtual
  Loopback device.
- **You hear nothing, but recording works**: that's expected. A cable doesn't play to your
  speakers. See [Hearing what goes into a cable](configuration.md#hearing-what-goes-into-a-cable).

## A change to Info.plist has no effect

Run `make && sudo make install` again. The installed copy is what Core Audio reads, and it is
only reread when Core Audio restarts (which `install` does).

If you changed a device's `SampleRate`, note that saved settings take priority. The plist
value only applies to a device with no saved settings. Change the rate in Audio MIDI Setup
instead.

## Audio drops out briefly during install

That's normal. Installing restarts `coreaudiod`, which interrupts every app's audio for about
a second.

## Uninstalling

```sh
sudo make uninstall
```

Or, if you installed from the disk image, double-click **Uninstall Virtual Loopback.command**.
Both remove the driver, forget the installer receipt, and restart Core Audio.
