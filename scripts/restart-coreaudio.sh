#!/bin/sh
# Restart the Core Audio daemon so it rescans /Library/Audio/Plug-Ins/HAL. Must run as root.
# Audio in running apps drops out for a moment; launchd brings coreaudiod straight back.
launchctl kickstart -k system/com.apple.audio.coreaudiod 2>/dev/null || killall coreaudiod 2>/dev/null || true
# Wait until it answers again so callers can use the new devices immediately.
i=0
while [ $i -lt 50 ]; do
    pgrep -x coreaudiod >/dev/null 2>&1 && break
    sleep 0.1; i=$((i + 1))
done
sleep 1
