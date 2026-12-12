#!/bin/sh
# zgpu: the Galaxy S10 5G's Mali-G76 at boot. Loads gpu-sched and panfrost
# (built by build-boot.sh --gpu, not in the kernel image) and, when there,
# the DECON scanout bx-decon (--decon; simpledrm stays if it fails), puts
# G3D at LEVEL through the APM (zacpm dvfs set g3d: FREQ_REQ, the APM picks
# the voltage from its own table) and then guards its heat, once every 2 s:
# at HOT (75 C) on the hottest G3D sensor (TMU 1-4 and 9, as ztemp) down to
# 260 MHz, back to LEVEL below CLEAR (60 C). zthermal still covers the whole SoC (its 95 C
# reset reads every sensor, G3D included). With the panel off (DSI dpms Off)
# G3D drops to IDLE (156 MHz, its boot level) and comes back when it is on;
# DRAM (MIF) and the internal bus (INT) go with it, from their boot rates
# 2093/534 MHz down to the stock idle 421/100 MHz (~60 mA less, measured on the
# cable 2026-10-18) and back up before the panel is used. With the panel on,
# MIF runs at 1014 MHz, not 2093: ztMETRO stays at 60 Hz (17 ms frames,
# owner's eyes, 2026-10-19); the scanout needs ~1 GB/s of the ~11 GB/s.
#
# Usage: zgpu [LEVEL HOT CLEAR] (MHz, whole degrees); a stock fvmap level up
# to 702 MHz. Writes nothing but the G3D, MIF and INT DVFS requests. zgpu load: the modules
# only (zgpu.service's ExecStartPre, so greetd starts with the render node
# and the DECON card there and wlroots picks them, not llvmpipe on simpledrm).
#
# Added for OmonullOS, October 2026. The owner asked for the GPU at every
# boot (2026-10-17); levels tested by hand first: 702 MHz = 148 fps in
# gputest, 58 C after 20 s (docs/s10-5g/log.md 10:45).
# Modified for OmonullOS, November 2026: calibration read once, no G3D
# reads with the panel off, dpms without cat (~6 % of a core at idle).
# Modified for OmonullOS, December 2026: lower screen-on INT bus from 534 MHz
# (718 mV) to 267 MHz (581 mV floor, stock Android uses 200 MHz), keeping
# 534 MHz while /run/zcall-bus is present; optional /etc/zgpu.env overrides;
# load backlight.ko before bx-decon.ko and expose s9p-panel to group video;
# scale G3D down to IDLE_ON (200 MHz, 537 mV) while Panfrost runtime PM is
# suspended on a static screen, keeping MIF/INT at 1014/267 MHz by default
# (lowering MIF/INT to 546/200 during screen-on idle caused DECON display
# stripes on non-touch frame updates; A-test 2026-12-03/04 passed clean);
# wake immediately on SIGUSR1 (from zgov on screen-on and touch) so
# MIF/INT/G3D never lag behind panel wakeup; raise HOT/CLEAR to 82/70 C.

LEVEL=${1:-572} HOT=${2:-82} CLEAR=${3:-70}
LOW=${LOW:-325}
IDLE=156
IDLE_ON=${IDLE_ON:-200}	# MHz when screen is ON and Panfrost runtime_status=suspended (537 mV)
IDLE_TICKS=${IDLE_TICKS:-2}	# 0.5 s ticks of continuous GPU suspend before lowering G3D
IDLE_ON_TICK=${IDLE_ON_TICK:-1.5}	# sleep interval (s) while screen is ON and GPU is suspended (SIGUSR1 wakes immediately)
MIF_ON=${MIF_ON:-1014}	# MHz with the panel on and GPU active (550 mV; 2093 at boot)
MIF_IDLE_ON=${MIF_IDLE_ON:-1014}	# MHz with panel on and GPU suspended (546 caused DECON stripes)
INT_ON=${INT_ON:-267}	# MHz with the panel on and GPU active (581 mV floor vs 534 = 718 mV)
INT_IDLE_ON=${INT_IDLE_ON:-267}	# MHz with panel on and GPU suspended (same 581 mV floor as 200)
INT_CALL=534		# MHz while /run/zcall-bus exists (zcell: ABOX VSS DSP)
DISP_ON=${DISP_ON:-333}	# MHz with the panel on (581 mV floor vs boot 534 = 662 mV; 134 caused stripes)
DISP_IDLE=${DISP_IDLE:-134}	# MHz with the panel off (raised to DISP_ON on wake)
BL_SMOOTH=${BL_SMOOTH:-1}	# 1 = /run/ztos-panel-bl (512-step L* ramp in ztMETRO)
DECON_PSR=${DECON_PSR:-1}	# 1 = bx-decon command-mode PSR + FRAME_START IRQ at boot
DECON_FBDEV=${DECON_FBDEV:-0}	# 0 = skip fb0/fbcon to save 16.7 MiB CMA (1 to keep fb0)
[ -r /etc/zgpu.env ] && . /etc/zgpu.env
GPU_PM=/sys/devices/platform/soc@0/18500000.gpu/power/runtime_status
PSR_PARAM=/sys/module/bx_decon/parameters/psr_mask
PIDFILE=/run/zgpu.pid
B=0x10090000
M=/usr/local/lib/zboot/modules

say() {
	echo "zboot| gpu: $*" > /dev/kmsg 2>/dev/null
}

# per-sensor calibration (c25, c85) does not change: read once
G3D_S="1 2 3 4 9"
calib() {
	two=$((($(devmem $B 32) >> 23) & 1))
	for s in $G3D_S; do
		t=$(devmem $((B + 4 * s)) 32)
		eval "a_$s=$((t & 0x1ff)) b_$s=$(((t >> 9) & 0x1ff))"
	done
}

g3d() {	# whole degrees, the hottest G3D sensor (see ztemp)
	max=-100
	lastw=
	for s in $G3D_S; do
		wi=$((s / 2))
		# sensors 2 and 3 share a CURRENT_TEMP word: one read for both
		[ "$wi" = "$lastw" ] || { w=$(devmem $((B + 0x84 + 4 * wi)) 32); lastw=$wi; }
		eval "a=\$a_$s b=\$b_$s"
		code=$(((w >> (16 * (s % 2))) & 0x1ff))
		if [ "$two" -eq 1 ] && [ "$b" -gt "$a" ]; then
			v=$(((code - a) * 60 / (b - a) + 25))
		else
			v=$((code - a + 25))
		fi
		[ $v -gt $max ] && max=$v
	done
	echo $max
}

DPMS_PATH=
for d in /sys/class/drm/card*-DSI-*/dpms; do
	[ -r "$d" ] && { DPMS_PATH=$d; break; }
done

screen_off() {	# the DSI panel's dpms, bx-decon only (simpledrm has none)
	if [ -n "$DPMS_PATH" ] && [ -r "$DPMS_PATH" ]; then
		read -r v < "$DPMS_PATH" && [ "$v" = Off ] && return 0
		return 1
	fi
	for d in /sys/class/drm/card*-DSI-*/dpms; do
		[ -r "$d" ] && { DPMS_PATH=$d; read -r v < "$d" && [ "$v" = Off ] && return 0; return 1; }
	done
	return 1
}

cur_g3d=
cur_mif=
cur_int=
cur_disp=

set_g3d() {
	[ "$1" = "$cur_g3d" ] && return 0
	if zacpm dvfs set g3d "$1" > /dev/null; then
		cur_g3d=$1
	else
		say "g3d $1 MHz: zacpm failed"
	fi
}

set_disp() {	# DISP, MHz (owner's «ha» for DISP DVFS, 2026-12-04)
	[ -z "$1" ] || [ "$1" = "$cur_disp" ] && return 0
	if zacpm dvfs set disp "$1" > /dev/null; then
		cur_disp=$1
	else
		say "disp $1 MHz: zacpm failed"
	fi
}

set_bus() {	# MIF INT, MHz (owner's «ha» for MIF/INT DVFS, 2026-10-18)
	if [ "$1" != "$cur_mif" ]; then
		if zacpm dvfs set mif "$1" > /dev/null; then
			cur_mif=$1
		else
			say "mif $1 MHz: zacpm failed"
		fi
	fi
	if [ "$2" != "$cur_int" ]; then
		if zacpm dvfs set int "$2" > /dev/null; then
			cur_int=$2
		else
			say "int $2 MHz: zacpm failed"
		fi
	fi
}

grep -q '^gpu_sched ' /proc/modules || insmod $M/gpu-sched.ko || exit 1
grep -q '^panfrost ' /proc/modules || insmod $M/panfrost.ko || exit 1
# the owner checked bx-decon on the panel (2026-10-17) and asked for it at boot
if [ -f $M/bx-decon.ko ] && ! grep -q '^bx_decon ' /proc/modules; then
	{ grep -q '^drm_dma_helper ' /proc/modules || insmod $M/drm_dma_helper.ko; } &&
		{ [ ! -f $M/backlight.ko ] || grep -q '^backlight ' /proc/modules || insmod $M/backlight.ko; } &&
		{ if [ "$DECON_PSR" = 1 ]; then
			insmod $M/bx-decon.ko psr_mask=1 irq_wait=1 fbdev=$DECON_FBDEV ||
				insmod $M/bx-decon.ko psr_mask=1 irq_wait=1 ||
				insmod $M/bx-decon.ko
		  else
			insmod $M/bx-decon.ko fbdev=$DECON_FBDEV || insmod $M/bx-decon.ko
		  fi; } || say "bx-decon did not load: simpledrm stays"
fi
BL=/sys/class/backlight/s9p-panel/brightness
if [ -e "$BL" ]; then
	chgrp video "$BL" 2>/dev/null
	chmod g+w "$BL" 2>/dev/null
	if [ "$BL_SMOOTH" = 1 ]; then
		touch /run/ztos-panel-bl
	else
		rm -f /run/ztos-panel-bl
	fi
fi
[ "$1" = load ] && exit 0
echo $$ > "$PIDFILE" 2>/dev/null
woke=0
slp=
trap 'woke=1' USR1
trap '[ -n "$slp" ] && kill "$slp" 2>/dev/null; rm -f "$PIDFILE"; exit 0' INT TERM
calib
call_bus=0
[ -e /run/zcall-bus ] && call_bus=1
set_bus "$MIF_ON" "$([ "$call_bus" = 1 ] && echo "$INT_CALL" || echo "$INT_ON")"
set_disp "$DISP_ON"
set_g3d "$LEVEL"
say "panfrost loaded, g3d $LEVEL MHz (idle_on $IDLE_ON), mif $MIF_ON (idle_on $MIF_IDLE_ON if psr) int $INT_ON (idle_on $INT_IDLE_ON if psr) disp $DISP_ON (idle $DISP_IDLE) MHz; down to $LOW at $HOT C, back below $CLEAR C; now $(g3d) C"

gpu_suspended() {
	[ -r "$GPU_PM" ] && read -r st < "$GPU_PM" && [ "$st" = suspended ]
}

psr_active() {
	[ -r "$PSR_PARAM" ] && read -r p < "$PSR_PARAM" && [ "$p" = Y ]
}

wait_tick() {
	if [ "$woke" = 1 ]; then
		woke=0
		return 1
	fi
	sleep "$1" &
	slp=$!
	wait "$slp" 2>/dev/null
	if [ "$woke" = 1 ]; then
		kill "$slp" 2>/dev/null
		wait "$slp" 2>/dev/null
		slp=
		woke=0
		return 1
	fi
	slp=
	return 0
}

state=normal
susp_ticks=0
wake_boost=0
t_tick=0
T=$(g3d)
while :; do
	in_call=0
	[ -e /run/zcall-bus ] && in_call=1
	# panel off: G3D sits at IDLE and zthermal watches every sensor, so the
	# temperature is read only for the log line when going idle
	if screen_off && [ "$in_call" = 0 ]; then	# zcell: a call keeps MIF/INT up
		want=idle
		susp_ticks=0
		wake_boost=0
		[ "$state" != idle ] && T=$(g3d)
	else
		if [ "$t_tick" -eq 0 ]; then
			T=$(g3d)
		fi
		if [ "$state" = idle_on ]; then
			t_tick=$(((t_tick + 1) % 6))
		else
			t_tick=$(((t_tick + 1) % 4))
		fi
		if [ "$T" -ge "$HOT" ] || { [ "$state" = hot ] && [ "$T" -ge "$CLEAR" ]; }; then
			want=hot
			susp_ticks=0
			wake_boost=0
		elif [ "$wake_boost" -gt 0 ]; then
			wake_boost=$((wake_boost - 1))
			susp_ticks=0
			want=normal
		elif { [ "$IDLE_ON" -lt "$LEVEL" ] || { psr_active && { [ "$MIF_IDLE_ON" -lt "$MIF_ON" ] || [ "$INT_IDLE_ON" -lt "$INT_ON" ]; }; }; } && gpu_suspended; then
			susp_ticks=$((susp_ticks + 1))
			if [ "$susp_ticks" -ge "$IDLE_TICKS" ]; then
				want=idle_on
			else
				want="$state"
				[ "$want" = idle ] && want=normal
			fi
		else
			susp_ticks=0
			want=normal
		fi
	fi
	case $want in
	idle)
		want_g3d=$IDLE
		want_mif=421
		want_int=100
		want_disp=$DISP_IDLE
		;;
	idle_on)
		want_g3d=$IDLE_ON
		want_disp=$DISP_ON
		if [ "$in_call" = 1 ]; then
			want_mif=$MIF_ON
			want_int=$INT_CALL
		elif psr_active; then
			want_mif=$MIF_IDLE_ON
			want_int=$INT_IDLE_ON
		else
			want_mif=$MIF_ON
			want_int=$INT_ON
		fi
		;;
	hot)
		want_g3d=$LOW
		want_mif=$MIF_ON
		want_int=$([ "$in_call" = 1 ] && echo "$INT_CALL" || echo "$INT_ON")
		want_disp=$DISP_ON
		;;
	*)
		want_g3d=$LEVEL
		want_mif=$MIF_ON
		want_int=$([ "$in_call" = 1 ] && echo "$INT_CALL" || echo "$INT_ON")
		want_disp=$DISP_ON
		;;
	esac
	if [ "$want" != "$state" ] || [ "$want_mif" != "$cur_mif" ] || [ "$want_int" != "$cur_int" ] || [ "$want_disp" != "$cur_disp" ]; then
		if [ "$state" = idle ] || [ "$want_mif" -gt "${cur_mif:-0}" ] || [ "$want_int" -gt "${cur_int:-0}" ]; then
			set_bus "$want_mif" "$want_int"
			set_disp "$want_disp"
			set_g3d "$want_g3d"
		else
			set_g3d "$want_g3d"
			set_disp "$want_disp"
			set_bus "$want_mif" "$want_int"
		fi
		if [ "$want" != "$state" ] && [ "$want" != idle_on ] && [ "$state" != idle_on ]; then
			say "$T C, $want: g3d $want_g3d MHz"
		fi
		if [ "$state" = idle_on ] && [ "$want" != idle_on ]; then
			t_tick=0
		fi
		state=$want
	fi
	if [ "$state" = idle ]; then
		wait_tick 2 || { wake_boost=$IDLE_TICKS; t_tick=0; }
	elif [ "$state" = idle_on ]; then
		wait_tick "$IDLE_ON_TICK" || { wake_boost=$IDLE_TICKS; t_tick=0; }
	else
		wait_tick 0.5 || { wake_boost=$IDLE_TICKS; t_tick=0; }
	fi
done
