#!/bin/sh
# rx3-board.sh -- what THIS machine is, for everything that used to assume the Orange Pi 4 Pro.
#
# Source it (. rx3-board.sh): it sets and exports the RX3_* variables below. Run it
# (sh rx3-board.sh) and it prints them, which is the first thing to do on a new board.
#
# Rules:
#   - anything already set in the environment wins, then /etc/rx3-board.conf (plain VAR=value
#     lines, sourced), then the board's profile, then what can be read from the machine;
#   - on the Orange Pi 4 Pro (Allwinner A733) every value comes out exactly as it was hard-coded
#     before this file existed -- that board is the reference and must not change behaviour;
#   - a board nobody has profiled still gets sane values from detection (big cores from
#     cpu_capacity, the panel from DRM, the GPU's devfreq node by name), and its GPU clock is left
#     to the kernel's governor.
#
# sh/dash only.

[ -r /etc/rx3-board.conf ] && . /etc/rx3-board.conf

# ---- which board -------------------------------------------------------------------------------
if [ -z "${RX3_BOARD:-}" ]; then
  _c=$(tr '\0' ' ' < /proc/device-tree/compatible 2>/dev/null)
  case "$_c" in
    *sun60iw2*|*a733*|*A733*) RX3_BOARD=opi4pro-a733 ;;
    *rk3399*)                 RX3_BOARD=rk3399 ;;
    *)                        RX3_BOARD=generic ;;
  esac
fi

# ---- CPU cores: the firmware and the presenter get the big cores, everything else the rest ------
# From cpu_capacity (the scheduler's own measure); max frequency as a fallback.
_rx3_cores() {
  _best=0; _list=""
  for _d in /sys/devices/system/cpu/cpu[0-9]*; do
    _n=${_d##*cpu}
    _v=$(cat "$_d/cpu_capacity" 2>/dev/null); [ -n "$_v" ] || _v=$(cat "$_d/cpufreq/cpuinfo_max_freq" 2>/dev/null); [ -n "$_v" ] || _v=1
    _list="$_list $_n:$_v"; [ "$_v" -gt "$_best" ] && _best=$_v
  done
  _big=""; _small=""
  for _e in $(printf '%s\n' $_list | sort -t: -k1,1n); do
    _n=${_e%%:*}; _v=${_e##*:}
    if [ "$_v" -eq "$_best" ]; then _big="${_big:+$_big,}$_n"; else _small="${_small:+$_small,}$_n"; fi
  done
  # all cores equal: keep the last two for the firmware, like a 2+N machine
  if [ -z "$_small" ]; then
    _all=$(printf '%s\n' $_list | sort -t: -k1,1n | sed 's/:.*//' | tr '\n' ' ')
    _cnt=$(printf '%s\n' $_all | wc -w)
    if [ "$_cnt" -gt 2 ]; then
      _big=$(printf '%s\n' $_all | tr ' ' '\n' | grep . | tail -2 | paste -sd, -)
      _small=$(printf '%s\n' $_all | tr ' ' '\n' | grep . | head -n $((_cnt-2)) | paste -sd, -)
    else _small=$_big; fi
  fi
  echo "$_big $_small"
}
if [ -z "${RX3_CORES_BIG:-}" ] || [ -z "${RX3_CORES_SMALL:-}" ]; then
  _r=$(_rx3_cores)
  : "${RX3_CORES_BIG:=${_r%% *}}"
  : "${RX3_CORES_SMALL:=${_r##* }}"
fi
# the control bridge: two small cores of its own (it is real-time; see flx-realtime rule)
: "${RX3_CORES_BRIDGE:=$(echo "$RX3_CORES_SMALL" | cut -d, -f1,2)}"

# ---- display -----------------------------------------------------------------------------------
# The DRM card with a connected connector, and that connector's first (preferred) mode.
if [ -z "${RX3_DRM_CARD:-}" ] || [ -z "${RX3_PANEL:-}" ]; then
  for _s in /sys/class/drm/card[0-9]*-*; do
    [ "$(cat "$_s/status" 2>/dev/null)" = connected ] || continue
    _m=$(head -1 "$_s/modes" 2>/dev/null); [ -n "$_m" ] || continue
    _card=${_s##*/}; _card=${_card%%-*}
    # an internal panel (DSI/eDP/LVDS) beats an external monitor
    case "$_s" in *DSI*|*eDP*|*LVDS*) _pick_card=$_card; _pick_mode=$_m; break ;; esac
    [ -n "${_pick_card:-}" ] || { _pick_card=$_card; _pick_mode=$_m; }
  done
  : "${RX3_DRM_CARD:=/dev/dri/${_pick_card:-card0}}"
  : "${RX3_PANEL:=$(echo "${_pick_mode:-1200x1920}" | sed 's/[^0-9x].*//')}"
fi
# clockwise rotation of the 1920x1200 canvas on the panel: portrait panels 90, landscape 0
if [ -z "${RX3_ROTATE:-}" ]; then
  _w=${RX3_PANEL%x*}; _h=${RX3_PANEL#*x}
  if [ "${_h:-0}" -gt "${_w:-0}" ]; then RX3_ROTATE=90; else RX3_ROTATE=0; fi
fi

# ---- GPU clock and temperature -----------------------------------------------------------------
# RX3_GPU_DEVFREQ   devfreq directory of the GPU ("" = leave the clock alone)
# RX3_GPU_HZ        clock to hold while presenting;  RX3_GPU_MID_HZ  a different one to pass
#                   through when the driver ignores a request (0 = plain request, sane drivers)
# RX3_GPU_COOL_HZ   clock while hot;  RX3_GPU_HOT_C  where "hot" starts
# RX3_GPU_TRIP_MC   raise the GPU zone's passive trip to this while presenting (0 = do not touch)
if [ -z "${RX3_GPU_DEVFREQ+x}" ]; then
  RX3_GPU_DEVFREQ=""
  for _d in /sys/class/devfreq/*; do
    case "${_d##*/}" in *gpu*|*mali*) RX3_GPU_DEVFREQ=$_d; break ;; esac
  done
fi
case "$RX3_BOARD" in
  opi4pro-a733)
    # PowerVR BXM-4-64, vendor driver: see gpu_clock() in gpu-present.c for why the detour
    : "${RX3_GPU_HZ:=1008000000}"; : "${RX3_GPU_MID_HZ:=800000000}"; : "${RX3_GPU_COOL_HZ:=800000000}"
    : "${RX3_GPU_HOT_C:=100}";     : "${RX3_GPU_TRIP_MC:=105000}"
    : "${RX3_HAS_G2D:=1}"
    : "${RX3_USB_REBIND:=xhci-hcd:*.auto sunxi-ehci:4101000.ehci0-controller}"
    ;;
  rk3399)
    # Mali-T860 MP4. Top OPP is 800 MHz on every RK3399 device tree seen; the governor works, but
    # the lesson of the A733 stands (a governor that sees a half-rate presenter as "46 % busy"
    # never clocks up), so hold the top. No vendor quirk known: plain request. UNTESTED on hardware.
    : "${RX3_GPU_HZ:=800000000}";  : "${RX3_GPU_MID_HZ:=0}";  : "${RX3_GPU_COOL_HZ:=600000000}"
    : "${RX3_GPU_HOT_C:=85}";      : "${RX3_GPU_TRIP_MC:=0}"
    : "${RX3_HAS_G2D:=0}"
    : "${RX3_USB_REBIND:=}"
    ;;
  *)
    : "${RX3_GPU_HZ:=0}"; : "${RX3_GPU_MID_HZ:=0}"; : "${RX3_GPU_COOL_HZ:=0}"
    : "${RX3_GPU_HOT_C:=90}"; : "${RX3_GPU_TRIP_MC:=0}"
    : "${RX3_HAS_G2D:=0}"; : "${RX3_USB_REBIND:=}"
    ;;
esac

# ---- touchscreen --------------------------------------------------------------------------------
# RX3_TOUCH_MATCH  regex on the input device's name (the Orange Pi's panel says "Waveshare");
# RX3_TOUCH_EVENT  eventN to use when no name matches: the first device the kernel marks as a
#                  direct-touch screen (INPUT_PROP_DIRECT, bit 1 of `properties`).
# RX3_TOUCH_SWAP / RX3_TOUCH_INVX / RX3_TOUCH_INVY  =1 when the touch axes do not follow the
#                  panel's own orientation (touch-bridge applies them before anything else).
: "${RX3_TOUCH_MATCH:=waveshare}"
if [ -z "${RX3_TOUCH_EVENT:-}" ]; then
  for _e in /sys/class/input/event*; do
    _p=$(cat "$_e/device/properties" 2>/dev/null); [ -n "$_p" ] || continue
    _a=$(cat "$_e/device/capabilities/abs" 2>/dev/null | awk '{print $NF}')
    # direct-touch property, or multi-touch position axes (ABS_MT_POSITION_X = bit 53)
    if [ $(( 0x$_p & 2 )) -ne 0 ] || [ $(( (0x${_a:-0} >> 53) & 1 )) -ne 0 ]; then RX3_TOUCH_EVENT=${_e##*/}; break; fi
  done
fi
: "${RX3_TOUCH_EVENT:=}"; : "${RX3_TOUCH_SWAP:=0}"; : "${RX3_TOUCH_INVX:=0}"; : "${RX3_TOUCH_INVY:=0}"

# ---- Wi-Fi interface (wifi-helper) -------------------------------------------------------------
if [ -z "${RX3_WIFI_IF:-}" ]; then
  for _n in /sys/class/net/*; do [ -d "$_n/wireless" ] && { RX3_WIFI_IF=${_n##*/}; break; }; done
  : "${RX3_WIFI_IF:=wlan0}"
fi

export RX3_BOARD RX3_CORES_BIG RX3_CORES_SMALL RX3_CORES_BRIDGE RX3_DRM_CARD RX3_PANEL RX3_ROTATE \
       RX3_GPU_DEVFREQ RX3_GPU_HZ RX3_GPU_MID_HZ RX3_GPU_COOL_HZ RX3_GPU_HOT_C RX3_GPU_TRIP_MC \
       RX3_HAS_G2D RX3_USB_REBIND RX3_WIFI_IF RX3_TOUCH_MATCH RX3_TOUCH_EVENT RX3_TOUCH_SWAP RX3_TOUCH_INVX RX3_TOUCH_INVY

# run, not sourced: print the profile
case "${0##*/}" in rx3-board.sh)
  for _v in RX3_BOARD RX3_CORES_BIG RX3_CORES_SMALL RX3_CORES_BRIDGE RX3_DRM_CARD RX3_PANEL RX3_ROTATE \
            RX3_GPU_DEVFREQ RX3_GPU_HZ RX3_GPU_MID_HZ RX3_GPU_COOL_HZ RX3_GPU_HOT_C RX3_GPU_TRIP_MC \
            RX3_HAS_G2D RX3_USB_REBIND RX3_WIFI_IF RX3_TOUCH_MATCH RX3_TOUCH_EVENT RX3_TOUCH_SWAP RX3_TOUCH_INVX RX3_TOUCH_INVY; do eval "printf '%s=%s\n' $_v \"\$$_v\""; done ;;
esac
