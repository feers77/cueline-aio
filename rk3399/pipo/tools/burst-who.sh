#!/bin/sh
# Pipo: ¿quien carga la CPU cuando el presentador pierde cuadros? Cada 2 s, durante ~44 s:
# hilos con mas CPU en ese tramo (ticks, nucleo, nombre) + la linea de fps que escribio el presentador.
# Solo lee. Resultado en /tmp/burst-who.log
exec >/tmp/burst-who.log 2>&1
snap() { cat /proc/[0-9]*/task/*/stat 2>/dev/null | sed 's/^\([0-9]*\) (\(.*\)) /\1 \2|/' | awk -F'|' '{split($1,a," "); n=split($2,f," "); name=$1; sub(/^[0-9]+ /,"",name); gsub(/ /,"_",name); print a[1], name, f[12]+f[13], f[37]}' ; }
snap >/tmp/bw.a
cpus() { grep '^cpu[0-9]' /proc/stat | awk '{print $1, $2+$3, $4, $6, $7, $8}' ; }   # nucleo usuario sistema espera-disco irq softirq
dsk() { awk '$3 ~ /^sd[a-z]$/ {printf "%s %s ", $3, $6}' /proc/diskstats ; }                # sectores leidos
cpus >/tmp/bc.a; D0=$(dsk)
i=0
while [ $i -lt 22 ]; do
  sleep 2
  snap >/tmp/bw.b
  echo "--- $(date +%M:%S) $(grep fps /tmp/gpu-present.log | tail -n 1 | cut -c14-40) | $(grep 'scroll late' /tmp/gpu-present.log | tail -n 1 | cut -c13-28) chico=$(cat /sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq)"
  awk 'NR==FNR{u[$1]=$3; next} {d=$3-u[$1]; if(d>=2) printf "%4d n%s %s(%s)\n", d, $4, $2, $1}' /tmp/bw.a /tmp/bw.b | sort -rn | head -n 16 | tr '\n' ' '
  echo
  cpus >/tmp/bc.b
  awk 'NR==FNR{u[$1]=$2; y[$1]=$3; w[$1]=$4; q[$1]=$5; z[$1]=$6; next} {printf "%s u%d s%d io%d irq%d sirq%d | ", $1, $2-u[$1], $3-y[$1], $4-w[$1], $5-q[$1], $6-z[$1]}' /tmp/bc.a /tmp/bc.b
  D1=$(dsk); echo; echo "    disco antes [$D0] ahora [$D1]"; D0=$D1
  mv /tmp/bc.b /tmp/bc.a
  mv /tmp/bw.b /tmp/bw.a
  i=$((i+1))
done
echo "=== FIN"
