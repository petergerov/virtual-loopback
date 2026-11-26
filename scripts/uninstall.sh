#!/bin/sh
# Remove VirtualLoopback.driver and restart Core Audio.   usage: sudo scripts/uninstall.sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
dest=/Library/Audio/Plug-Ins/HAL/VirtualLoopback.driver
if [ "$(id -u)" -ne 0 ]; then echo "Uninstalling needs root: sudo $0" >&2; exit 1; fi
if [ ! -d "$dest" ]; then echo "Virtual Loopback is not installed."; exit 0; fi
rm -rf "$dest"
# Forget the installer receipt, if it was installed from the .pkg.
for id in $(pkgutil --pkgs 2>/dev/null | grep -i 'virtual-loopback' || true); do pkgutil --forget "$id" >/dev/null 2>&1 || true; done
echo "Removed $dest; restarting Core Audio…"
if [ -x "$here/restart-coreaudio.sh" ]; then "$here/restart-coreaudio.sh"; else killall coreaudiod 2>/dev/null || true; fi
echo "Done."
