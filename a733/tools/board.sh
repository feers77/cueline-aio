#!/bin/sh
# board.sh 'CMD' -- run one command as root on the deck over ssh.
# Set RX3_BOARD to your board, e.g.  export RX3_BOARD=root@192.168.0.10
#
# The command travels base64-encoded and is decoded by a shell on the board, so no layer in between
# (your shell, ssh, a jump host) gives a meaning to < > $ or quotes.
# One SSH connection at a time: the board's sshd and a WiFi link do not cope with parallel ones.
[ $# -ge 1 ] || { echo "usage: board.sh 'CMD...'" >&2; exit 2; }
: "${RX3_BOARD:?set RX3_BOARD=root@board-ip}"
B=$(printf '%s' "$*" | base64 -w0)
exec timeout 300 ssh -o ConnectTimeout=15 "$RX3_BOARD" "printf %s $B | base64 -d | sh"
