#!/bin/sh
systemctl stop rx3-wave-present rx3-wave-reader rx3-wave-reader2 2>/dev/null
for u in rx3-wave-present rx3-wave-reader rx3-wave-reader2; do systemctl reset-failed $u 2>/dev/null; done
systemctl start rx3-watchdog
echo "cueline OFF -> stock firmware presenter (watchdog)"
