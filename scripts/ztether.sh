#!/bin/sh
# ztether: share the phone's internet (Wi-Fi or mobile data) with the computer
# on the USB cable, over the NCM gadget that is always there (usb0).
#
#   ztether on | off | status        (root)
#
# Normally usb0 is a private link to the build host: no router, no DNS, so a
# computer plugged in for SSH never sends its traffic through the phone. "on"
# changes that until "off" or the next reboot. Everything lives under /run:
#   /run/systemd/network/10-zboot-usb.network.d/ztether.conf   drop-in for the
#       /etc file (a same-named file in /run would lose to /etc): DHCP now
#       hands out 172.16.42.1 as router+DNS
#   /run/systemd/resolved.conf.d/ztether.conf   resolved also answers DNS on
#       172.16.42.1, so names follow whatever uplink the phone has
#   iptables-legacy nat chain ZTETHER          masquerade 172.16.42.0/24 out
#   net.ipv4.ip_forward = 1
set -eu
NET=/run/systemd/network/10-zboot-usb.network.d/ztether.conf
RES=/run/systemd/resolved.conf.d/ztether.conf
SUBNET=172.16.42.0/24

# The flashed kernel has no NAT; scripts/build-nf-modules.sh builds the
# iptables (legacy) NAT modules. NOT nftables: CONFIG_NF_TABLES changes
# struct net, those modules oops on this kernel. Loaded once per boot with
# insmod (never rmmod; a reboot unloads).
MODDIR=${MODDIR:-/usr/local/lib/ztether}
[ -d "$MODDIR" ] || MODDIR=/home/alarm/omonullos-src/build/nf-modules
MODS="netfilter/x_tables ipv4/ip_tables ipv4/nf_defrag_ipv4 ipv6/nf_defrag_ipv6
	netfilter/nf_conntrack netfilter/nf_nat ipv4/iptable_nat netfilter/xt_MASQUERADE"
IPT=iptables-legacy

modules() {
	[ "$(uname -r)" = 7.1.0-zboot ] || { echo "ztether: modules are for 7.1.0-zboot" >&2; exit 1; }
	grep -qE '^(nfnetlink|nf_tables) ' /proc/modules && { echo "ztether: an nftables module from the bad build is loaded: reboot first" >&2; exit 1; }
	for m in $MODS; do
		n=$(basename "$m")
		grep -q "^$n " /proc/modules && continue
		ko=$MODDIR/$m.ko
		[ -e "$ko" ] || ko=$MODDIR/$n.ko	# flat install dir
		insmod "$ko"
	done
}

on() {
	modules
	mkdir -p "${NET%/*}" "${RES%/*}"
	cat > "$NET" <<-'EOF'
		# ztether on: drop-in for /etc/systemd/network/10-zboot-usb.network
		[Network]
		IPv4Forwarding=yes

		[DHCPServer]
		EmitRouter=yes
		EmitDNS=yes
		DNS=_server_address
	EOF
	cat > "$RES" <<-'EOF'
		[Resolve]
		DNSStubListenerExtra=172.16.42.1
	EOF
	sysctl -q -w net.ipv4.ip_forward=1
	$IPT -t nat -N ZTETHER 2>/dev/null || $IPT -t nat -F ZTETHER
	$IPT -t nat -A ZTETHER -s $SUBNET ! -o usb0 -j MASQUERADE
	$IPT -t nat -C POSTROUTING -j ZTETHER 2>/dev/null || $IPT -t nat -A POSTROUTING -j ZTETHER
	systemctl restart systemd-resolved
	networkctl reload
	networkctl reconfigure usb0
	echo "ztether: on (unplug and replug the cable if the computer was already connected)"
}

off() {
	rm -f "$NET" "$RES"
	rmdir "${NET%/*}" 2>/dev/null || true
	if grep -q '^iptable_nat ' /proc/modules; then
		$IPT -t nat -D POSTROUTING -j ZTETHER 2>/dev/null || true
		$IPT -t nat -F ZTETHER 2>/dev/null || true
		$IPT -t nat -X ZTETHER 2>/dev/null || true
	fi
	sysctl -q -w net.ipv4.ip_forward=0
	systemctl restart systemd-resolved
	networkctl reload
	networkctl reconfigure usb0
	echo "ztether: off (usb0 is a private link again)"
}

status() {
	if [ -e "$NET" ] && $IPT -t nat -S ZTETHER >/dev/null 2>&1; then
		echo "on"
	else
		echo "off"
	fi
	printf 'usb0: %s\n' "$(cat /sys/class/net/usb0/operstate 2>/dev/null)"
	printf 'gadget: %s\n' "$(cat /sys/class/udc/*/state 2>/dev/null)"
	ip -4 route show default | sed 's/^/uplink: /'
}

case "${1:-status}" in
on) on ;;
off) off ;;
status) status ;;
*) echo "usage: ztether on|off|status" >&2; exit 2 ;;
esac
