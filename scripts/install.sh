#!/bin/sh
# Install VirtualLoopback.driver into the system HAL plug-in folder.   usage: sudo scripts/install.sh [path/to/VirtualLoopback.driver]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
src=${1:-"$here/../build/VirtualLoopback.driver"}
dest=/Library/Audio/Plug-Ins/HAL/VirtualLoopback.driver

if [ "$(id -u)" -ne 0 ]; then echo "Installing into /Library needs root: sudo $0 $*" >&2; exit 1; fi
if [ ! -d "$src" ]; then echo "No driver at $src — run 'make' first." >&2; exit 1; fi
codesign --verify --strict "$src" || { echo "Driver signature is invalid; rebuild with 'make'." >&2; exit 1; }

mkdir -p /Library/Audio/Plug-Ins/HAL
rm -rf "$dest"
ditto "$src" "$dest"
chown -R root:wheel "$dest"
chmod -R u=rwX,go=rX "$dest"

echo "Installed $dest"
echo "Restarting Core Audio (sound will drop out for a second)…"
"$here/restart-coreaudio.sh"
echo "Done. The devices now appear in System Settings → Sound and in Audio MIDI Setup."
