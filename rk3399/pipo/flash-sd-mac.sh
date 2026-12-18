#!/bin/bash
# Graba una imagen Linux en la microSD del Pipo (lector USB en el Mac) y la
# verifica leyendo de vuelta. Solo escribe si el disco es externo, USB, de
# ~63.9 GB y NO es el DataTraveler.
# Uso: bash pipo/flash-sd-mac.sh [usuario@ip] [diskN] [imagen.img] ["31.9 GB"]
set -euo pipefail
HERE="$(dirname "$(readlink -f "$0")")"
MAC=${1:?usage: flash-sd-mac.sh user@mac-ip [diskN] [image] [size]}
DISK=${2:-disk5}
IMG=${3:-$HERE/images/Armbian_26.11.3_Orangepi4-lts_trixie_current_6.18.65_minimal.img}
SIZE=${4:-63.9 GB}   # tamano que debe mostrar diskutil (la SD de Android es "31.9 GB")
case "$SIZE" in [0-9]*.[0-9]\ GB) ;; *) echo "tamano raro: $SIZE" >&2; exit 1;; esac
SIZE_RE=${SIZE//./\\.}
SSH=(ssh -o BatchMode=yes -o ConnectTimeout=12 "$MAC")

case "$DISK" in disk[0-9]|disk[0-9][0-9]) ;; *) echo "disco raro: $DISK" >&2; exit 1;; esac
[ -f "$IMG" ] || { echo "no existe la imagen $IMG" >&2; exit 1; }

BYTES=$(stat -c %s "$IMG")
echo "==> hash local ($BYTES bytes)"
WANT=$(sha256sum "$IMG" | cut -d' ' -f1)
echo "$WANT"

echo "==> comprobando $DISK en $MAC"
INFO=$("${SSH[@]}" "diskutil info $DISK") || { echo "no llego al Mac o no existe $DISK: no se graba" >&2; exit 1; }
printf '%s\n' "$INFO" | grep -E 'Device / Media Name|Disk Size|Protocol|Device Location' || true
printf '%s\n' "$INFO" | grep -q 'Device Location:.*External' || { echo "$DISK no es externo: no se graba" >&2; exit 1; }
printf '%s\n' "$INFO" | grep -q 'Protocol:.*USB'             || { echo "$DISK no es USB: no se graba" >&2; exit 1; }
printf '%s\n' "$INFO" | grep -q "Disk Size:.*$SIZE_RE"       || { echo "$DISK no mide $SIZE: no se graba" >&2; exit 1; }
if printf '%s\n' "$INFO" | grep -q 'DataTraveler'; then echo "$DISK es el DataTraveler: no se graba" >&2; exit 1; fi
"${SSH[@]}" "sudo -n true" || { echo "sudo sin clave no disponible en el Mac: no se graba" >&2; exit 1; }

echo "==> grabando"
# caffeinate: que el Mac no se duerma ni suspenda el USB a mitad de la copia.
"${SSH[@]}" "diskutil unmountDisk $DISK && caffeinate -dims sudo -n dd of=/dev/r$DISK bs=4m && sync" < "$IMG" \
  || { echo "GRABACION CORTADA: la SD quedo con una copia parcial, no usar" >&2; exit 1; }

echo "==> verificando (lectura de vuelta)"
COUNT=$(( (BYTES + 4194303) / 4194304 ))
GOT=$("${SSH[@]}" "diskutil unmountDisk $DISK >/dev/null; sudo -n dd if=/dev/r$DISK bs=4m count=$COUNT 2>/dev/null | head -c $BYTES | shasum -a 256 | cut -d' ' -f1")
echo "$GOT"
if [ "$GOT" = "$WANT" ]; then
  echo "COINCIDE"
  "${SSH[@]}" "diskutil eject $DISK"
  echo "LISTO: SD expulsada"
else
  echo "DISTINTO: copia danada, no usar" >&2
  exit 1
fi
