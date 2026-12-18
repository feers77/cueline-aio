#!/bin/sh
# Corre EN el Pipo (busybox). Prueba repartos de nucleos entre firmware (rbp-pi) y presentador
# (gpu-present), mide fps ~14 s en cada uno y deja puesto el mejor. Solo RAM; nada en SD ni eMMC.
# Nucleos: 0-3 chicos (A53), 4-5 grandes (A72).
# Uso: sh affinity-tune.sh   (RX3_DEB=ruta del chroot, por defecto /data/deb)
D=${RX3_DEB:-/data/deb}
C="chroot $D /usr/bin/env PATH=/usr/sbin:/usr/bin:/sbin:/bin"
pin() { for p in $(pidof $1); do $C taskset -a -p -c $2 $p >/dev/null 2>&1 || echo "taskset fallo: $1 $2"; done; }
fps() { sleep 14; tail -n 3 /tmp/gpu-present.log | awk '{s+=$2; n++} END {if (n) printf "%.1f", s/n; else printf "0"}'; }
best=0; bestf=4,5; bestp=4,5
try() {  # $1 = nucleos firmware, $2 = nucleos presentador
  pin rbp-pi $1; pin gpu-present $2
  f=$(fps)
  echo "firmware=$1 presentador=$2 -> $f fps ($(cat /sys/class/thermal/thermal_zone0/temp))"
  if awk "BEGIN {exit !($f > $best + 1)}"; then best=$f; bestf=$1; bestp=$2; fi
}
try 4,5 4,5
try 4 5
try 0-4 5
try 0-3 4,5
pin rbp-pi $bestf; pin gpu-present $bestp
echo "QUEDA: firmware=$bestf presentador=$bestp ($best fps)"
