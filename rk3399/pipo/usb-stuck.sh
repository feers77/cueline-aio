#!/bin/sh
# Corre EN el Pipo. Caza el atasco del USB al enchufar un pendrive (kernel 4.4 de fabrica):
# el alta del dispositivo (hub_event) queda esperando en lru_add_drain_all -> flush_work, es
# decir, esperando a que un hilo del kernel corra en ALGUN nucleo. Esto muestra en cual.
# Durante 56 s, cada 2 s: procesos del kernel/usuario en estado D (bloqueados) o R (queriendo
# correr) con su nucleo, y uso de cada nucleo. Enchufar el pendrive a los ~10 s.
# Solo lee /proc. Salida a /data/usb-stuck.log para que sobreviva si hay que reiniciar.
echo "inicio uptime $(cut -d' ' -f1 /proc/uptime)"
grep -i -E 'Cma|MemFree|^Cached|Shmem' /proc/meminfo | tr '\n' ' '; echo
echo "rt_runtime=$(cat /proc/sys/kernel/sched_rt_runtime_us) hung=$(cat /proc/sys/kernel/hung_task_timeout_secs)"
snap() { grep '^cpu[0-9]' /proc/stat | awk '{print $1, $2+$3+$4+$7+$8, $5}'; }
snap > /tmp/us0
d0=$(dmesg | wc -l)
i=0
while [ $i -lt 28 ]; do
  snap > /tmp/us1
  use=$(paste /tmp/us0 /tmp/us1 2>/dev/null | awk '{b=$5-$2; t=b+$6-$3; printf "%d%% ", t ? 100*b/t : 0}')
  cp /tmp/us1 /tmp/us0
  st=$(cat /proc/[0-9]*/stat 2>/dev/null | awk '$3=="D" || ($3=="R" && $2!="(cat)" && $2!="(awk)") {printf "%s%s@%s ", $3, $2, $39}')
  echo "$((i*2))s nucleos0-5: $use| $st"
  n=$(dmesg | wc -l)
  [ $n -gt $d0 ] && dmesg | tail -n $((n - d0)) | grep -i -E 'usb [0-9]|scsi|sd[a-z]|INFO: task|Workqueue' | cut -c1-100
  d0=$n
  sync
  sleep 2
  i=$((i+1))
done
echo "--- discos: $(grep -o 'sd[a-z]*[0-9]*$' /proc/partitions | tr '\n' ' ')"
tail -n 3 /tmp/hotplug.out
echo "=== FIN"
