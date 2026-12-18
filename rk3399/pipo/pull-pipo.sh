#!/bin/bash
# Respalda del Pipo (Android, por adb en red via el Mac) las particiones de
# arranque de la eMMC, para armar un Linux en SD.
# La eMMC SOLO SE LEE. Para que la copia salga binaria exacta se usa un temporal:
#   Pipo  /data/local/tmp/rx3pull   (se borra al final, ~80 MB)
#   Mac   /tmp/rx3pull              (se borra al final)
# (La primera version mandaba los datos por la salida de `su`, que pasa por una
#  terminal: convertia LF en CRLF y perdia bytes. Por eso ahora adb pull + md5.)
# Uso (en el PC de compilación, desde the work folder):  bash pipo/pull-pipo.sh [IP-MAC] [IP-PIPO]
# Salida: pipo/pipo-dump/{uboot,trust,resource,kernel,boot,recovery}.img
set -u
MAC="${1:?usage: pull-pipo.sh MAC-IP PIPO-IP}"
PIPO="${2:?usage: pull-pipo.sh MAC-IP PIPO-IP}"
ADB=/opt/homebrew/bin/adb
DEV="$PIPO:5555"
OUT="$(cd "$(dirname "$0")" && pwd)/pipo-dump"
BYNAME=/dev/block/platform/fe330000.sdhci/by-name
T=/data/local/tmp/rx3pull
MT=/tmp/rx3pull
SSH="ssh -o BatchMode=yes -o ConnectTimeout=12 user@$MAC"

onpipo() {  # corre como root en el Pipo; devuelve texto sin \r
    $SSH "$ADB -s $DEV exec-out \"su -c '$1'\"" < /dev/null | tr -d '\r'
}

mkdir -p "$OUT"
$SSH "$ADB connect $DEV" || { echo "FALLO: no llego al Mac $MAC"; exit 1; }
who=$(onpipo "id -u" | tr -d '\n')
if [ "$who" != "0" ]; then
    echo "FALLO: su no dio root por adb (respuesta: '$who'). Repetir el comando de Termux."
    exit 1
fi
onpipo "mkdir -p $T; chmod 755 $T"
$SSH "mkdir -p $MT"

fail=0
for p in uboot trust resource kernel boot recovery; do
    node=$(onpipo "readlink $BYNAME/$p" | tr -d '\n')
    blocks=$(onpipo "cat /sys/class/block/${node##*/}/size" | tr -d '\n')
    want=$(( ${blocks:-0} * 512 ))
    md5dev=$(onpipo "dd if=$BYNAME/$p of=$T/$p.img bs=1048576 2>/dev/null; chmod 644 $T/$p.img; md5sum $T/$p.img" | cut -d' ' -f1 | tr -d '\n')
    $SSH "$ADB -s $DEV pull $T/$p.img $MT/$p.img >/dev/null && cat $MT/$p.img" < /dev/null > "$OUT/$p.img.part"
    got=$(stat -c %s "$OUT/$p.img.part")
    md5loc=$(md5sum "$OUT/$p.img.part" | cut -d' ' -f1)
    if [ "$got" = "$want" ] && [ -n "$md5dev" ] && [ "$md5loc" = "$md5dev" ]; then
        mv "$OUT/$p.img.part" "$OUT/$p.img"
        echo "ok    $p.img  $got bytes  md5 $md5loc"
    else
        echo "MAL   $p.img  $got bytes (esperado $want)  md5 local $md5loc / pipo $md5dev"
        fail=1
    fi
    onpipo "rm -f $T/$p.img"
    $SSH "rm -f $MT/$p.img"
done
onpipo "rmdir $T"
$SSH "rmdir $MT"
[ "$fail" = 0 ] && echo "LISTO: todo verificado en $OUT" || echo "INCOMPLETO: revisar lineas MAL"
exit "$fail"
