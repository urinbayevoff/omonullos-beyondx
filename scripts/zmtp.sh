#!/bin/sh
# zmtp: show the phone's pictures, downloads, music and videos to a computer
# on the USB cable as an MTP device ("Galaxy S10 5G" in the file manager),
# next to the NCM network and ACM console the zboot gadget already has.
#
#   zmtp on | off | status        (root)
#
# The responder is uMTP-Responder (viveris/uMTP-Responder, GPLv3), installed
# as /usr/local/bin/umtprd. "on" re-enumerates the gadget once (an SSH session
# over USB drops for a few seconds): unbind the UDC, add an ffs.mtp function,
# mount its FunctionFS, start umtprd (it writes the descriptors), bind again.
# Runtime only: the unit is transient and the function goes at reboot.
# Only media folders are shared, never the whole home (keys, passwords).
set -eu
G=/sys/kernel/config/usb_gadget/zboot
F=$G/functions/ffs.mtp
FFS=/dev/ffs-mtp
RUN=/run/zmtp
U=alarm
H=/home/$U

udc() { ls /sys/class/udc | head -n1; }

conf() {
	uid=$(id -u $U) gid=$(id -g $U)
	mkdir -p "$RUN"
	{
		echo 'loop_on_disconnect 1'
		for d in Pictures Downloads Music Videos; do
			[ -d "$H/$d" ] && echo "storage \"$H/$d\" \"$d\" \"rw,uid=$uid,gid=$gid\""
		done
		echo 'manufacturer "Samsung"'
		echo 'product "Galaxy S10 5G (omonullOS)"'
		echo 'serial "beyondx"'
		echo 'firmware_version "omonullOS"'
		echo 'mtp_extensions "microsoft.com: 1.0; android.com: 1.0;"'
		echo 'interface "MTP"'
		echo 'usb_functionfs_mode 0x1'
		echo "usb_dev_path \"$FFS/ep0\""
		echo "usb_epin_path \"$FFS/ep1\""
		echo "usb_epout_path \"$FFS/ep2\""
		echo "usb_epint_path \"$FFS/ep3\""
		echo 'usb_max_packet_size 0x200'
	} > "$RUN/umtprd.conf"
}

on() {
	[ -d "$G" ] || { echo "zmtp: no zboot gadget" >&2; exit 1; }
	command -v umtprd >/dev/null || { echo "zmtp: umtprd not installed" >&2; exit 1; }
	[ -d "$F" ] && { echo "zmtp: already on"; exit 0; }
	conf
	echo "" > "$G/UDC" 2>/dev/null || true
	mkdir "$F"
	ln -s "$F" "$G/configs/c.1/"
	mkdir -p "$FFS"
	mountpoint -q "$FFS" || mount -t functionfs mtp "$FFS"
	systemd-run --unit=zmtp --description="MTP responder (zmtp)" \
		-p Type=notify /usr/local/bin/umtprd -conf "$RUN/umtprd.conf"
	i=0
	while [ ! -e "$FFS/ep1" ] && [ $i -lt 40 ]; do i=$((i + 1)); sleep 0.1; done
	[ -e "$FFS/ep1" ] || echo "zmtp: umtprd wrote no descriptors (journalctl -u zmtp)" >&2
	echo "$(udc)" > "$G/UDC"
	echo "zmtp: on"
}

off() {
	echo "" > "$G/UDC" 2>/dev/null || true
	systemctl stop zmtp 2>/dev/null || true
	rm -f "$G/configs/c.1/ffs.mtp"
	mountpoint -q "$FFS" && umount "$FFS"
	[ -d "$F" ] && rmdir "$F"
	echo "$(udc)" > "$G/UDC"
	echo "zmtp: off"
}

status() {
	if [ -d "$F" ] && systemctl -q is-active zmtp; then echo on; else echo off; fi
	printf 'gadget: %s\n' "$(cat /sys/class/udc/*/state 2>/dev/null)"
	ls "$G/configs/c.1/" | grep -E '\.' | sed 's/^/function: /'
}

case "${1:-status}" in
on) on ;;
off) off ;;
status) status ;;
*) echo "usage: zmtp on|off|status" >&2; exit 2 ;;
esac
