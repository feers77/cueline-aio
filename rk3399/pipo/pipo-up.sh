#!/bin/sh
# Levanta TODO en el Pipo (corre EN el Pipo, busybox): governors, firmware, gpu-present,
# touch-bridge y bridge de la FLX6. Requiere /tmp/fw (firmware) y /tmp/deb (chroot Debian
# con libmali, gpu-present y touch-bridge ya compilados por gpu-present-stage.sh).
# Solo RAM; no escribe en la SD ni en la eMMC.
# Uso: sh pipo-up.sh http://HOST:PUERTO [giro]   ("-" en vez de URL = sin red, arranque desde SD; RX3_DEB=ruta del chroot)
set -u
trap '' HUP
SRC=${1:?falta URL base}
ROT=${2:-270}
D=${RX3_DEB:-/tmp/deb}
FW=/tmp/fw
R=$FW/root
S=/root/gpu/src
step() { echo "=== $* ($(date +%H:%M:%S))"; }
C="chroot $D /usr/bin/env PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root DEBIAN_FRONTEND=noninteractive"
O="-o Acquire::Check-Valid-Until=false -o Acquire::Check-Date=false -o APT::Sandbox::User=root"
alive() { ps | grep -v grep | grep -q "$1"; }
# busybox del initramfs no tiene pkill: matar por patron de linea de comandos
kpat() { for p in $(ps | grep "$1" | grep -v grep | awk '{print $1}'); do kill $p 2>/dev/null; done; }
[ -x $D$S/gpu-present ] || { echo "FALLO: falta gpu-present (correr gpu-present-stage.sh)"; exit 1; }
[ -d $R/root/pdj ] || { echo "FALLO: falta el firmware en $FW"; exit 1; }

# Espera con cargador (2026-12-18). Con el cargador enchufado, "poweroff" no deja el equipo apagado:
# el cargador de arranque lo vuelve a prender en modo carga (androidboot.mode=charger en
# /proc/cmdline) y el arranque subia rx3 entero -> el apagado parecia un reinicio. En modo carga
# se deja la pantalla apagada y se espera un toque de POWER antes de seguir. Una vez por arranque
# (/tmp/charger-woke); si el firmware ya corre no se espera. Anular: archivo /data/no-charger-wait.
if grep -q 'androidboot.mode=charger' /proc/cmdline && [ ! -e /tmp/charger-woke ] && [ ! -e /data/no-charger-wait ]; then
  EV=
  for n in /sys/class/input/event*/device/name; do
    [ "$(cat $n 2>/dev/null)" = rk29-keypad ] && EV=/dev/input/$(echo $n | cut -d/ -f5)
  done
  # (sin un hexdump que entienda -e no hay como leer la tecla: no se espera, para no quedar a oscuras)
  if alive 'rbp-pi' || [ -z "$EV" ] || [ ! -e "$EV" ] || [ "$(printf A | hexdump -v -e '1/1 "%02x"' 2>/dev/null)" != 41 ]; then
    : > /tmp/charger-woke
  else
    step "modo carga: pantalla apagada, esperando POWER en $EV"
    for b in /sys/class/backlight/*; do
      [ -e $b/brightness ] || continue
      cat $b/brightness > /tmp/bl-$(basename $b)
      echo 0 > $b/brightness 2>/dev/null
    done
    echo 4 > /sys/class/graphics/fb0/blank 2>/dev/null
    # un evento por vuelta (24 bytes): tipo 1 (tecla), codigo 0x74 (POWER), valor 1 (apretada)
    while :; do
      l=$(dd if=$EV bs=24 count=1 2>/dev/null | hexdump -v -e '24/1 "%02x"')
      case "$l" in
        ????????????????????????????????0100740001*) break;;
        "") sleep 1;;
      esac
    done
    : > /tmp/charger-woke
    echo 0 > /sys/class/graphics/fb0/blank 2>/dev/null
    for b in /sys/class/backlight/*; do
      [ -s /tmp/bl-$(basename $b) ] && cat /tmp/bl-$(basename $b) > $b/brightness 2>/dev/null
    done
    step "POWER: sigue el arranque"
  fi
fi

step governors
echo performance > /sys/class/devfreq/ff9a0000.gpu/governor
# Solo la GPU necesita ir fija (con simple_ondemand el presentador cae a 30 fps). CPU y memoria
# quedan en su modo de fabrica: medido 2026-12-15 con thermal-tune.sh, 60 fps igual y 81 -> 70 C.
# (GPU a 600 MHz: 10 fps con musica sonando. No bajarla.)
echo 800000000 > /sys/class/devfreq/ff9a0000.gpu/max_freq 2>/dev/null
# Nucleos grandes con piso y tope (medido 2026-12-16 con musica sonando): interactive los deja en
# 408-600 MHz y el presentador gasta 10-11 ms/cuadro; con piso 1200 gasta 7,1 ms (52-59 fps).
# Tope 1416 en vez de 1800: a 1800 fijo llega a 81 C y el kernel recorta. Asi queda en 65-68 C.
# 2026-12-16: tope 1200 (a 1416 con la capa GPU de onda llega a 83 C y el kernel recorta: saltos de
# imagen y de audio). Nucleos chicos con piso 816: interactive los dejaba en 408 MHz con el audio
# (JuceALSA, Player:N) corriendo ahi -> avail_max 657 con buffer 128 = cortes.
echo 1200000 > /sys/devices/system/cpu/cpufreq/policy4/scaling_max_freq 2>/dev/null
echo 816000 > /sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq 2>/dev/null
echo 1200000 > /sys/devices/system/cpu/cpufreq/policy4/scaling_min_freq 2>/dev/null

# los hubs raiz USB quedan en autosuspend y (sospecha) no despiertan al enchufar la FLX6: siempre activos
for u in /sys/bus/usb/devices/usb*/power/control; do echo on > $u 2>/dev/null; done

step montajes
mkdir -p $D/fw /dev/shm $D/run
for m in proc sys dev; do grep -q " $D/$m " /proc/mounts || mount -o bind /$m $D/$m; done
grep -q " $D/fw " /proc/mounts || mount -o bind $R $D/fw
# el firmware corre chrooteado en $RF (el bind), no en $R: asi ve los montajes de USB que hace
# rx3-hotplug desde el chroot Debian en /fw/media/usbN (mismo arbol de montajes)
RF=$D/fw
grep -q " /dev/shm " /proc/mounts || mount -t tmpfs tmpfs /dev/shm
mdev -s 2>/dev/null

step python y bridge
if [ "$SRC" != "-" ] && [ ! -x $D/usr/bin/python3 ]; then
  $C apt-get $O install -y --no-install-recommends python3 2>&1 | tail -n 3
fi
[ "$SRC" = "-" ] || wget -q -O - $SRC/bridge-src.tar.gz | tar xz -C $D$S || { echo "FALLO fuentes del bridge"; exit 1; }

step FLX6
card=$(awk '/DDJ-FLX6/{gsub(/[^A-Za-z0-9]/,"",$2); print $2; exit}' /proc/asound/cards)
echo "tarjeta FLX6: ${card:-NO DETECTADA}"
ls /dev/snd | tr '\n' ' '; echo

# firmware: se relanza si no corre, o si hay FLX6 y aun no abrio su audio (arranco sin ella)
restart=0
alive 'rbp-pi' || restart=1
# (una sola vez por tarjeta: mientras el audio no abra por el dmix, no relanzar en cada corrida)
if [ -n "$card" ] && [ ! -e /tmp/fw-flx-tried ] && ! grep -q "RUNNING\|owner_pid" /proc/asound/$card/pcm0p/sub0/status 2>/dev/null; then restart=1; fi
for p in $(pidof rbp-pi); do [ "$(readlink /proc/$p/root)" = "$RF" ] || restart=1; done
if [ $restart = 1 ]; then
  step "firmware (relanzar)"
  [ -e /tmp/flx-watch.pid ] && kill $(cat /tmp/flx-watch.pid) 2>/dev/null; rm -f /tmp/flx-watch.pid
  kpat controller-bridge
  killall rbp-pi 2>/dev/null; sleep 2
  [ -n "$card" ] && : > /tmp/fw-flx-tried
  [ -n "$card" ] && [ "$card" != DDJFLX6 ] && sed -i "s/CARD=[A-Za-z0-9]*/CARD=$card/" $RF/etc/asound.conf $RF/etc/rx3-ctl
  # el kernel de fabrica (Android) no tiene SysV IPC y dmix no abre: master directo a la tarjeta
  # (canales 1-2) y cue a null. Sin auriculares hasta tener un mezclador propio. Solo RAM.
  if [ -n "$card" ] && [ ! -d /proc/sysvipc ]; then
    # Ganancia de master, igual que en el 733 (asoundrc-master-gain): el firmware deja su master
    # digital ~14 dB bajo; 3.55 = +11 dB (techo -3.6 dBFS, no satura). Otro valor: /data/master-gain
    # (1.0 = sin ganancia, 5.0 = +14 dB). Se lee al abrir el audio: vale al relanzar el firmware.
    MG=$(cat /data/master-gain 2>/dev/null)
    case "$MG" in [0-9].[0-9]|[0-9].[0-9][0-9]) ;; *) MG=3.55;; esac
    echo "master: ganancia $MG"
    cat > $RF/etc/asound.conf <<EOF
pcm.rx3out {
 type plug
 slave.pcm {
  type route
  slave { pcm "hw:CARD=$card,DEV=0" channels 4 }
  ttable { 0.0 $MG 1.1 $MG }
 }
}
pcm.rx3cue { type null }
EOF
    # Cue de auriculares sin dmix: el plugin "share" de alsa-lib reparte una tarjeta de 4 canales
    # entre varios PCM del MISMO proceso (hilo propio, sin SysV IPC). Master en canales 1-2 y
    # cue en 3-4. En prueba: se activa con RX3_AUDIO=share o con el archivo /data/audio-share.
    if [ "${RX3_AUDIO:-}" = share ] || [ -e /data/audio-share ]; then
      cat > $RF/etc/asound.conf <<EOF
pcm_slave.rx3hw {
 pcm "hw:CARD=$card,DEV=0"
 channels 4
 rate 44100
 format S24_3LE
 period_time 2902
 buffer_time 11610
}
pcm.rx3out {
 type plug
 slave.pcm {
  type route
  slave { pcm { type share slave rx3hw bindings { 0 0 1 1 } } channels 2 }
  ttable { 0.0 $MG 1.1 $MG }
 }
}
pcm.rx3cue {
 type plug
 slave.pcm { type share slave rx3hw bindings { 0 2 1 3 } }
}
EOF
      echo "audio: master + cue por plugin share"
    fi
  fi
  # Salida nativa de 4 canales (2026-12-18): fbshim abre la tarjeta UNA vez y pone master en 1-2
  # (con la ganancia) y cue de auriculares en 3-4; sin dmix ni share. Se activa con el archivo
  # /data/audio-native4 y necesita el /data/fbshim.so que entiende /etc/rx3-native4. Borrar
  # /data/audio-native4 y relanzar = master solo, como antes.
  rm -f $RF/etc/rx3-native4
  if [ -n "$card" ] && [ -e /data/audio-native4 ] && [ -s /data/fbshim.so ]; then
    MG=$(cat /data/master-gain 2>/dev/null)
    case "$MG" in [0-9].[0-9]|[0-9].[0-9][0-9]) ;; *) MG=3.55;; esac
    Q=$(awk -v g=$MG 'BEGIN{printf "%d", g*65536}')
    cat >> $RF/etc/asound.conf <<EOF
pcm.rx3n4 {
 type plug
 slave.pcm "hw:CARD=$card,DEV=0"
}
EOF
    printf 'rx3n4\n%s\n' "$Q" > $RF/etc/rx3-native4
    echo "audio: nativo 4 canales (master 1-2 x$MG, cue 3-4)"
  fi
  # control-shim busca el LedManager leyendo /hostproc/self/maps (el /proc del chroot es el falso
  # del firmware): sin esto el bridge no recibe la tabla de luces
  mkdir -p $RF/hostproc
  grep -q " $RF/hostproc " /proc/mounts || mount -t proc proc $RF/hostproc
  b() { [ -e "$1" ] || return 0; grep -q " $2 " /proc/mounts || mount -o bind "$1" "$2"; }
  for n in null zero urandom random full tty console; do b /dev/$n $RF/dev/$n; done
  b /dev/snd $RF/dev/snd; b /dev/pts $RF/dev/pts
  grep -q " $RF/dev/shm " /proc/mounts || mount -t tmpfs tmpfs $RF/dev/shm
  # El firmware NO debe poder usar tiempo real. Como root, ulimit -r 0 no lo limita (CAP_SYS_NICE):
  # su hilo de dibujo (gui_task) gira al 100% y, en tiempo real, deja sin correr al kworker de su
  # nucleo; el kernel se queda esperando ahi al dar de alta un USB (usb_stor_probe1 -> cma_alloc ->
  # lru_add_drain_all) y TODO el USB se para decenas de segundos (visto 2026-12-16). Igual que en
  # el i3: se lanza con setpriv sin CAP_SYS_NICE (setpriv y chroot son los del chroot Debian, que
  # ve la raiz del firmware en /fw). El subshell es para que el limite no toque al presentador.
  # noaffinity.so (opcional, /data/noaffinity.so): el firmware deja de mover sus propios hilos de
  # nucleo (sacaba a gui_task del nucleo grande cada tanto -> saltitos hasta que el vigilante lo
  # devolvia). Borrar /data/noaffinity.so para volver atras.
  # Ritmo del dibujo del firmware. Su hilo gui_task dibuja por software ~20 ms por cuadro: nunca
  # llega a 60, nunca duerme y quema un nucleo grande entero (calor). Con la capa GPU la onda la
  # dibuja el presentador a 60, asi que el resto de la pantalla puede ir a 30: /data/vsync-us con
  # 33333 (necesita /data/fbshim.so, el fbshim que entiende RX3_VSYNC_US). Borrar ambos = como antes.
  VS=16666
  if [ -s /data/fbshim.so ] && cp /data/fbshim.so $RF/lib/fbshim.so && [ -s /data/vsync-us ]; then VS=$(cat /data/vsync-us); fi
  # Turnos entre firmware y presentador (/data/fbsync, necesita /data/fbshim.so y gpu-present.fbo
  # nuevos): el firmware avisa cada cuadro terminado y espera a que el presentador lo copie antes
  # de dibujar el siguiente. Sin esto, a 30 Hz, sus copias de memoria se cruzaban con la subida de
  # 4 MB del presentador unos 6 s de cada 17 y la onda saltaba. Borrar /data/fbsync = sin turnos.
  FS=0; [ -e /data/fbsync ] && [ -s /data/fbshim.so ] && FS=1
  PRE=/lib/raceshim.so:/lib/fbshim.so
  if [ -s /data/noaffinity.so ] && cp /data/noaffinity.so $RF/lib/noaffinity.so; then PRE=/lib/noaffinity.so:$PRE; fi
  if [ -x $D/usr/bin/setpriv ] && [ -x $D/usr/sbin/chroot ]; then
    ( ulimit -r 0 2>/dev/null; exec chroot $D /usr/bin/setpriv --bounding-set -sys_nice /usr/sbin/chroot /fw /bin/sh -c 'cd /root/pdj && EDB_BIN=/usr/bin RX3_VSYNC_US='$VS' RX3_FBSYNC='$FS' LD_PRELOAD='$PRE' exec ./rbp-pi -a' ) >$FW/rx3.log 2>&1 </dev/null &
  else
    echo "AVISO: sin setpriv en el chroot; el firmware puede tomar tiempo real"
    ( ulimit -r 0 2>/dev/null; exec chroot $RF /bin/sh -c 'cd /root/pdj && EDB_BIN=/usr/bin RX3_VSYNC_US='$VS' RX3_FBSYNC='$FS' LD_PRELOAD='$PRE' exec ./rbp-pi -a' ) >$FW/rx3.log 2>&1 </dev/null &
  fi
  sleep 8
fi

step "USB de musica (rx3-hotplug)"
if ! alive "rx3-hotplug"; then
  set -- $(pidof rbp-pi); fwp=${1:-0}
  $C env RX3_ROOT=/fw RX3_LOG_DIR=/tmp python3 $S/rx3-hotplug --fw-pid $fwp >/tmp/hotplug.out 2>&1 </dev/null &
fi

step presentador
killall present_fb 2>/dev/null
if ! alive 'gpu-present'; then
  # gpu-present.fbo (2026-12-16) = mismo presentador con la ventana de onda sombreada a 892x444
  # (RX3_FWW_FBO=1: 55-60 fps con la capa GPU de onda, contra 45-52) y marcas de beat tambien en
  # zoom lejano (RX3_FWW_FARTICKS=1). La capa GPU (sin destello blanco) se enciende con el archivo
  # $D/root/pdj/rx3-gpu-on; /data/wave-gpu-off la deja apagada (onda dibujada por el firmware).
  GP=gpu-present
  if [ -x $D$S/gpu-present.fbo ] && [ ! -e /data/wave-gpu-off ]; then
    GP=gpu-present.fbo; mkdir -p $D/root/pdj; touch $D/root/pdj/rx3-gpu-on
  else
    rm -f $D/root/pdj/rx3-gpu-on
  fi
  $C env LD_LIBRARY_PATH=/usr/local/lib/mali RX3_ROTATE=$ROT RX3_GPU_FREQ=0 RX3_FWW_FBO=1 RX3_FWW_FARTICKS=1 $S/$GP /fw/dev/fb0 /dev/dri/card0 >/tmp/gpu-present.log 2>&1 </dev/null &
  sleep 3
fi

step touch
if ! alive 'touch-bridge'; then
  $C env RX3_PANEL=1200x1920 RX3_ROTATE=$ROT $S/touch-bridge /dev/input/event0 /fw/dev/tsc2007_2-0048 >/tmp/touch.log 2>&1 </dev/null &
fi

step bridge FLX6
# controller-bridge.py SALE (codigo 4) cuando la FLX6 se desconecta o re-enumera, para rehacer el
# saludo de desbloqueo al volver. Este vigilante lo relanza cada vez que hay FLX6 y no hay bridge
# (enchufada despues del arranque, o reconectada). Registro: /tmp/flx-watch.log
if [ ! -e /tmp/flx-watch.pid ] || ! kill -0 $(cat /tmp/flx-watch.pid) 2>/dev/null; then
  ( trap '' HUP
    while :; do
      if grep -q DDJ-FLX6 /proc/asound/cards && ! alive 'controller-bridge'; then
        echo "$(date +%H:%M:%S) FLX6 presente: lanzo bridge" >>/tmp/flx-watch.log
        $C env RX3_ROOT=/fw RX3_HOME=$S RX3_USER=root RX3_USERHOME=/root RX3_ALLOW_SYSTEM_USER=1 RX3_BRIDGE_LOG=1 python3 $S/controller-bridge.py >/tmp/bridge.log 2>&1 </dev/null
        echo "$(date +%H:%M:%S) bridge salio con $?" >>/tmp/flx-watch.log
      fi
      sleep 3
    done ) >/dev/null 2>&1 </dev/null &
  echo $! > /tmp/flx-watch.pid
fi
[ -n "$card" ] && sleep 8
[ -n "$card" ] || echo "sin FLX6: el vigilante lanza el bridge cuando se enchufe"

step "nucleos: dibujo del firmware en el 4, presentador en el 5, resto del firmware en 0-3"
# Medido 2026-12-16 (thread-list.sh): gui_task (hilo de dibujo del firmware) gasta un nucleo
# entero el solo; el kernel lo dejaba en un nucleo chico. Va solo en el grande 4. El presentador
# va solo en el grande 5, en tiempo real (duerme en el kernel esperando el vblank, ~35% del
# nucleo). El resto del firmware (audio JuceALSA ~13%, lo demas casi nada) en los chicos 0-3.
# Por si setpriv no alcanzo: se le quita el tiempo real a todos los hilos del firmware.
for p in $(pidof rbp-pi); do
  $C chrt -a -o -p 0 $p >/dev/null 2>&1
  for t in /proc/$p/task/*; do
    [ "$(cat $t/comm 2>/dev/null)" = gui_task ] && c=4 || c=0-3
    $C taskset -p -c $c ${t##*/} >/dev/null 2>&1
  done
done
for p in $(pidof gpu-present gpu-present.fbo); do
  $C taskset -a -p -c 5 $p >/dev/null 2>&1 || echo "taskset fallo en gpu-present $p"
  $C chrt -a -f -p 10 $p >/dev/null 2>&1 || echo "chrt fallo en $p"
done
# El firmware vuelve a mandar gui_task a un nucleo chico por su cuenta (visto 2026-12-16: a los
# minutos estaba otra vez en el 3 gastando 405/400 ticks). Vigilante: cada 5 s lo devuelve al 4.
if [ ! -e /tmp/pin-watch.pid ] || ! kill -0 $(cat /tmp/pin-watch.pid) 2>/dev/null; then
  ( trap '' HUP
    while :; do
      for p in $(pidof rbp-pi); do
        for t in /proc/$p/task/*; do
          n=$(cat $t/comm 2>/dev/null)
          # audio a tiempo real desde afuera (el firmware corre sin CAP_SYS_NICE y no puede solo);
          # este hilo duerme entre periodos, no trae el bloqueo de USB que traia gui_task
          case "$n" in JuceALSA*) grep -q '^policy.*: *1$' $t/sched 2>/dev/null || $C chrt -f -p 5 ${t##*/} >/dev/null 2>&1;; esac
          [ "$n" = gui_task ] || continue
          grep -q 'Cpus_allowed_list:[[:space:]]*4$' $t/status 2>/dev/null && continue
          $C taskset -p -c 4 ${t##*/} >/dev/null 2>&1
          echo "$(date +%H:%M:%S) gui_task ${t##*/} devuelto al nucleo 4" >>/tmp/pin-watch.log
        done
      done
      sleep 5
    done ) >/dev/null 2>&1 </dev/null &
  echo $! > /tmp/pin-watch.pid
fi
# Color de onda (BLUE/RGB/3BAND) igual en ambos decks: el firmware lo guarda por slot de USB y
# SHORTCUT solo toca el del ultimo USB. wavecolor-sync.py iguala los slots montados; sigue solo
# al firmware si se relanza. Registro: /tmp/wavecolor-sync.log
if [ -e $D/root/wavecolor-sync.py ] && ! alive 'wavecolor-sync'; then
  $C python3 /root/wavecolor-sync.py >/tmp/wavecolor-sync.log 2>&1 </dev/null &
fi
# interrupciones de pantalla y GPU al nucleo del presentador (de fabrica caen todas en el 0)
for n in $(grep -E 'ff9a0000.gpu|ff8f0000.vop|ff900000.vop' /proc/interrupts | cut -d: -f1); do
  echo 20 > /proc/irq/$n/smp_affinity 2>/dev/null
done
# Wi-Fi (panel WI-FI): solo si existe /data/wifi-on. Driver, wpa_supplicant y wifi-helper los
# levanta /data/wifi-up.sh (pipo/wifi/wifi-up.sh); va en segundo plano para no frenar el arranque.
if [ -e /data/wifi-on ] && [ -f /data/wifi-up.sh ]; then
  ( sh /data/wifi-up.sh >>/tmp/wifi-up.log 2>&1 </dev/null & )
fi

# Boton POWER (2026-12-18): mantenido 4 s = reposo (luz de pantalla a 0 y tactil retenido; rx3 y
# la musica siguen; un toque despierta). Mantenido 7 s -> /data/pipo-off.sh (antes del corte duro de fabrica, ~10 s) (para todo, muestra
# el mensaje de arranque, desmonta y apaga). Con cargador el equipo vuelve en modo carga (arriba).
# pwr-watch.py solo lee el teclado; sin los dos archivos no se activa. Registro: /tmp/pwr-watch.log
if [ -f $D/root/pwr-watch.py ] && [ -f /data/pipo-off.sh ]; then
  if [ ! -e /tmp/pwr-watch.pid ] || ! kill -0 $(cat /tmp/pwr-watch.pid) 2>/dev/null; then
    ( trap '' HUP
      while :; do
        $C python3 /root/pwr-watch.py 4 7 >>/tmp/pwr-watch.log 2>&1 </dev/null && RX3_DEB=$D exec sh /data/pipo-off.sh
        sleep 30
      done ) >/dev/null 2>&1 </dev/null &
    echo $! > /tmp/pwr-watch.pid
    echo "POWER: 4 s reposo, 7 s apagado limpio"
  fi
fi

step estado
ps | grep -E 'rbp-pi|gpu-present|touch-bridge|controller-bridge|present_fb' | grep -v grep
[ -n "$card" ] && { echo "--- audio"; cat /proc/asound/$card/pcm0p/sub0/status 2>&1 | head -n 6; cat /proc/asound/$card/pcm0p/sub0/hw_params 2>&1 | head -n 6; }
echo "--- bridge.log"; grep -v ' midi ' /tmp/bridge.log 2>/dev/null | tail -n 15
echo "--- rx3.log (audio)"; grep -i -E 'PCM|CTL|ALSA|snd' $FW/rx3.log | tail -n 8
echo "--- gpu-present"; tail -n 2 /tmp/gpu-present.log
echo "=== FIN"
