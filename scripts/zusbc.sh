#!/bin/sh
# zusbc: the MAX77705's USB-C port, through its firmware's mailbox at I2C 0x25
# (the same handshake as kernel/beyondx/pre-usb.sh; opcodes from Samsung's
# drivers/ccic/max77705_usbc.c).
#
#   zusbc status        status registers only (no mailbox)
#   zusbc read          CTRL1_R (0x05, D+/D- switch) and CCCTRL1_R (0x0B, CC modes)
#   zusbc ufp           manual role swap to sink/UFP (opcode 0x37, data 0x04),
#                       then a soft reconnect of the gadget
#   zusbc usb           CTRL1_W 0x09: D+/D- to the AP's USB (as every boot)
#   zusbc watch         loop: do "ufp" by itself when needed (below), and
#                       turn USB tethering / MTP on or off as Settings asks
#
# Why: on a USB-C to USB-C cable to another dual-role device (iPad, an Android
# phone) the port's firmware takes the source role, as Samsung phones prefer,
# and waits for the AP to switch VBUS on. Samsung's kernel would turn on OTG
# boost there; ours has none, so nobody powers the cable and nothing
# enumerates: CC_STATUS0 shows a CC pin (bits 7:6) but CCStat (2:0) stays 0
# and BC_STATUS has no VBUS (bit 7). A USB-A cable or a wall charger presents
# only Rp and is not affected. 2026-11-20: after the role swap the iPad and a
# Redmi Note 7 gave VBUS within a second; the iPad then needed a soft
# reconnect (UDC unbind + bind) before it enumerated the gadget.
#
# watch: every $TICK s two status reads. A CC pin with no role and no VBUS for
# $HOLD s -> one role swap per plug-in (re-armed when the CC pin goes away).
# Nothing is written while VBUS is there, so zchg's AFC mailbox use (only on a
# wall charger, VBUS present) never overlaps with this.
#
# Settings (user alarm) writes 1 or 0 to /var/lib/zusbc/tether and
# /var/lib/zusbc/mtp; watch applies them with ztether / zmtp (root) and keeps
# them across reboots. What is on now: /run/zusbc/state.
set -eu
B=${ZUSBC_BUS:-0}
WANT=/var/lib/zusbc
STATE=/run/zusbc/state
OWNER=${ZUSBC_USER:-alarm}
G=/sys/kernel/config/usb_gadget/zboot
TICK=${ZUSBC_TICK:-4}
HOLD=${ZUSBC_HOLD:-4}

r() { i2cget -y "$B" 0x25 "$1"; }
uic_int() { v=$(i2cget -y "$B" 0x25 0x02 2>/dev/null) || v=0; echo "$v"; }
say() { echo "zusbc: $*"; }

mbox() {	# mbox <name> <opcode> [data...]: one opcode, prints the answer
	n=$1
	shift
	uic_int >/dev/null	# clear a stale APCmdResI
	if [ $# -gt 1 ]; then
		i2ctransfer -y "$B" w$(($# + 1))@0x25 0x21 "$@"
	else
		i2cset -y "$B" 0x25 0x21 "$1"
	fi
	i2cset -y "$B" 0x25 0x41 0x00
	i=0
	u=0
	while [ $i -lt 50 ]; do
		u=$(uic_int)
		[ $((u & 0x80)) -ne 0 ] && break
		i=$((i + 1))
		sleep 0.02
	done
	say "$n: UIC_INT $u after $i polls, answer $(i2ctransfer -y "$B" w1@0x25 0x51 r3)"
}

status() {
	echo "bc=$(r 0x08) cc0=$(r 0x0a) cc1=$(r 0x0b) sys=$(r 0x07) pd0=$(r 0x0c) pd1=$(r 0x0d) udc=$(cat /sys/class/udc/*/state 2>/dev/null)"
}

reconnect() {	# soft disconnect + connect, so the host enumerates again
	[ -w "$G/UDC" ] || return 0
	u=$(cat "$G/UDC")
	[ -n "$u" ] || u=$(ls /sys/class/udc | head -n1)
	echo "" > "$G/UDC" 2>/dev/null || true
	sleep 1
	echo "$u" > "$G/UDC"
}

ufp() {
	mbox ROLE_SWAP 0x37 0x04
	i=0
	while [ $i -lt 10 ]; do	# VBUS within ~2 s if the other side can source
		[ $(($(r 0x08) & 0x80)) -ne 0 ] && break
		i=$((i + 1))
		sleep 0.2
	done
	if [ $(($(r 0x08) & 0x80)) -ne 0 ]; then
		say "VBUS after the swap, reconnecting the gadget"
		reconnect
	else
		say "no VBUS after the swap (the other side cannot source?)"
	fi
}

want() { v=$(cat "$WANT/$1" 2>/dev/null) || v=0; [ "$v" = 1 ] && echo 1 || echo 0; }

prepare_wants() {
	mkdir -p "$WANT" "${STATE%/*}"
	# the folder belongs to the user: Settings replaces the files (write a
	# temporary file, rename it); root only reads them, never chowns them
	chown -h "$OWNER" "$WANT"
	chmod 0755 "$WANT"
	# what is on already (a restart of this unit must not toggle anything)
	if [ "$(ztether status 2>/dev/null | head -n1)" = on ]; then tether_now=1; else tether_now=0; fi
	if [ "$(zmtp status 2>/dev/null | head -n1)" = on ]; then mtp_now=1; else mtp_now=0; fi
	udc_file=
	for f in /sys/class/udc/*/state; do
		[ -r "$f" ] && { udc_file=$f; break; }
	done
	last_state=
}

apply_wants() {	# one tool call per change; a failed one is retried after 30 s
	t=0; [ -r "$WANT/tether" ] && read -r t < "$WANT/tether" 2>/dev/null || true
	[ "$t" = 1 ] || t=0
	m=0; [ -r "$WANT/mtp" ] && read -r m < "$WANT/mtp" 2>/dev/null || true
	[ "$m" = 1 ] || m=0
	if [ "$t" != "$tether_now" ] || [ "$m" != "$mtp_now" ]; then
		now=$(date +%s)
		if [ "$t" != "$tether_now" ] && [ "$now" -ge "${tether_retry:-0}" ]; then
			if [ "$t" = 1 ]; then a=on; else a=off; fi
			if ztether $a >/dev/null 2>&1; then tether_now=$t; say "tethering $a"; else
				tether_retry=$((now + 30)); say "ztether $a failed"; fi
		fi
		if [ "$m" != "$mtp_now" ] && [ "$now" -ge "${mtp_retry:-0}" ]; then
			if [ "$m" = 1 ]; then a=on; else a=off; fi
			if zmtp $a >/dev/null 2>&1; then mtp_now=$m; say "MTP $a"; else
				mtp_retry=$((now + 30)); say "zmtp $a failed"; fi
		fi
	fi
	if [ -z "$udc_file" ]; then
		for f in /sys/class/udc/*/state; do
			[ -r "$f" ] && { udc_file=$f; break; }
		done
	fi
	u=
	[ -n "$udc_file" ] && [ -r "$udc_file" ] && read -r u < "$udc_file" 2>/dev/null || true
	case "$u" in *" "*) u=$(printf '%s' "$u" | tr ' ' _) ;; esac
	cur_state="$tether_now:$mtp_now:$u"
	if [ "$cur_state" != "$last_state" ] || [ ! -s "$STATE" ]; then
		printf 'tether %s\nmtp %s\nusb %s\n' "$tether_now" "$mtp_now" "$u" > "$STATE.tmp" &&
			mv "$STATE.tmp" "$STATE"
		last_state=$cur_state
	fi
}

watch() {
	prepare_wants
	armed=1
	stuck=0
	say "watching (tick ${TICK}s, hold ${HOLD}s)"
	while :; do
		apply_wants
		sleep "$TICK"
		raw=$(i2ctransfer -y "$B" w1@0x25 0x08 r3 2>/dev/null) || continue
		set -- $raw
		[ $# -eq 3 ] || continue
		bc=$1 cc=$3
		pin=$((cc >> 6 & 3)) st=$((cc & 7)) vbus=$((bc >> 7 & 1))
		if [ $pin -eq 0 ]; then
			[ $armed -eq 0 ] && say "cable gone, re-armed"
			armed=1
			stuck=0
			continue
		fi
		if [ $st -eq 0 ] && [ $vbus -eq 0 ]; then
			stuck=$((stuck + TICK))
		else
			stuck=0
		fi
		[ $vbus -eq 1 ] && had_vbus=1
		# a quick replug can fall between two ticks: VBUS gone again after
		# it was there means a new plug-in too
		if [ $armed -eq 0 ] && [ $vbus -eq 0 ] && [ "${had_vbus:-0}" -eq 1 ]; then
			say "VBUS gone, re-armed"
			armed=1
		fi
		[ $vbus -eq 0 ] && had_vbus=0
		if [ $armed -eq 1 ] && [ $stuck -ge "$HOLD" ]; then
			say "CC pin $pin, no role, no VBUS for ${stuck}s: swapping to sink ($(status))"
			armed=0
			ufp
			say "after: $(status)"
		fi
	done
}

case "${1:-status}" in
status) status ;;
read) mbox CTRL1_R 0x05; mbox CCCTRL1_R 0x0b; status ;;
ufp) ufp; status ;;
usb) mbox CTRL1_W 0x06 0x09; mbox CTRL1_R 0x05; status ;;
watch) watch ;;
*) echo "usage: zusbc status|read|ufp|usb|watch" >&2; exit 2 ;;
esac
