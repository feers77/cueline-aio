#!/bin/sh
# Dual-deck Cueline overlay (spectral). HARDCODED soda=deck1 charly=deck2. WAVE_COLOR=3band|rgb|blue. Restaurar: cueline-off.sh
D=/opt/rx3/Rx3-flx4/rx3-handoff
systemctl stop rx3-watchdog rx3-wave-reader rx3-wave-reader2 rx3-wave-present 2>/dev/null
for u in rx3-wave-reader rx3-wave-reader2 rx3-wave-present; do systemctl reset-failed $u 2>/dev/null; done
pgrep -f 'fb-present-atomic /root' | xargs -r kill 2>/dev/null   # free card0 from the stock presenter
sleep 2
systemd-run --unit=rx3-wave-reader  --collect --setenv=RX3_REMAIN=0 --setenv=RX3_DECK=0 --setenv=RX3_OCR_HZ=6 --setenv=RX3_WIN_MS=7800 --setenv=RX3_WAVE_SHM=/dev/shm/rx3-wave  taskset -c 1-4 /usr/bin/python3 $D/rx3-wave-reader.py --rekordbox $D/soda.rxwc
systemd-run --unit=rx3-wave-reader2 --collect --setenv=RX3_REMAIN=0 --setenv=RX3_DECK=1 --setenv=RX3_OCR_HZ=6 --setenv=RX3_WIN_MS=7800 --setenv=RX3_WAVE_SHM=/dev/shm/rx3-wave2 taskset -c 1-4 /usr/bin/python3 $D/rx3-wave-reader.py --rekordbox $D/charly.rxwc
sleep 1
systemd-run --unit=rx3-wave-present --collect \
  --setenv=RX3_WAVE_RECT=397,97,1068,190 --setenv=RX3_WAVE_PHEAD=0.26 \
  --setenv=RX3_WAVE_SHM2=/dev/shm/rx3-wave2 --setenv=RX3_WAVE_RECT2=397,379,1068,190 --setenv=RX3_WAVE_PHEAD2=0.26 \
  ${WAVE_COLOR:+--setenv=WAVE_COLOR=$WAVE_COLOR} taskset -c 6,7 $D/fb-present-atomic-wave /root/rx3-rootfs/dev/fb0 /dev/dri/card0
echo "cueline ON cobertura-total"
