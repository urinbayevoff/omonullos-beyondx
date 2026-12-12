#!/bin/bash
# scripts/build-nf-modules.sh: iptables NAT modules for the flashed kernel
# (7.1.0-zboot has NETFILTER=y, NF_CONNTRACK=m and IP_NF_IPTABLES=m, but no NF_NAT,
# and ships none of its netfilter modules). Needed by scripts/ztether.sh.
#
# The running kernel's configuration (/proc/config.gz) plus these as modules
# goes to $K/out-nf; the script stops if anything but the NAT options
# changed, or if one of them shapes a core structure. Then
# net/netfilter and net/ipv4/netfilter are copied to $B/nf-modules and built
# there as external modules; the shared linux-7.1 source stays untouched.
#
# Phone builds are slow on purpose (little cores, nice, -j1): a hot build once
# hung the phone. Nothing is installed or loaded here.
set -euo pipefail
B=$HOME/omonullos-src/build K=$B/linux-7.1 O=out-nf W=$B/nf-modules
export PATH=$B/hostbin:$B/toolchain/arm-gnu-toolchain-14.2.rel1-$(uname -m)-aarch64-none-linux-gnu/bin:$PATH
export LC_ALL=C ARCH=arm64 CROSS_COMPILE=aarch64-none-linux-gnu-
export KBUILD_MODPOST_WARN=1	# no vmlinux; symbols are checked below instead
J=${J:-1}
run() { if [ "$(uname -m)" = aarch64 ]; then nice -n 19 taskset -c 0-3 "$@"; else "$@"; fi; }

CFG=${CFG:-/proc/config.gz}
mkdir -p "$K/$O"
case $CFG in *.gz) zcat "$CFG" ;; *) cat "$CFG" ;; esac > "$K/$O/.config.base"
cp "$K/$O/.config.base" "$K/$O/.config"
C="$K/scripts/config --file $K/$O/.config"
# iptables-legacy NAT only. NOT nftables: CONFIG_NF_TABLES adds a member to
# struct net (and a bit to sk_buff), so nf_tables-era modules see the running
# kernel's structures at the wrong offsets (11-20: nfnetlink oopsed in
# nfnetlink_net_init). Every option set here is checked below against the
# core headers.
NEW="NETFILTER_XTABLES_LEGACY IP_NF_IPTABLES_LEGACY NF_NAT IP_NF_NAT NETFILTER_XT_NAT NETFILTER_XT_TARGET_MASQUERADE IP_NF_TARGET_MASQUERADE"
$C -e NETFILTER_XTABLES_LEGACY -m IP_NF_IPTABLES_LEGACY -m NF_NAT -m IP_NF_NAT -m NETFILTER_XT_NAT -m NETFILTER_XT_TARGET_MASQUERADE \
   -m IP_NF_TARGET_MASQUERADE -d NF_TABLES -d NETFILTER_NETLINK \
   -d IP_NF_FILTER -d IP_NF_MANGLE -d IP_NF_RAW -d IP_NF_SECURITY -d IP_NF_ARPTABLES \
   -d IP6_NF_IPTABLES_LEGACY -d IP6_NF_FILTER -d IP6_NF_MANGLE -d IP6_NF_RAW -d IP6_NF_NAT \
   -d BRIDGE_NF_EBTABLES_LEGACY -d IP_NF_ARPTABLES_LEGACY \
   -d IP_NF_TARGET_NETMAP -d IP_NF_TARGET_REDIRECT -d NETFILTER_XT_TARGET_REDIRECT \
   -d NETFILTER_XT_TARGET_NETMAP
run make -s -C "$K" O=$O olddefconfig

# nothing may change except the NAT options above (and their sub-bools):
# compare every =y and =m, then make sure none of the changed names is
# tested in a header that describes a core structure
cs() { grep -E '^CONFIG_[A-Z0-9_]+=[ym]' "$1" | grep -vE '^CONFIG_(RUSTC_HAS_|OPENSSL_SUPPORTS_)' | sort; }
diff <(cs "$K/$O/.config.base") <(cs "$K/$O/.config") > "$K/$O/config.diff" || true
cat "$K/$O/config.diff"
changed=$(grep -E '^[<>] CONFIG_' "$K/$O/config.diff" | sed -E 's/^[<>] CONFIG_([A-Z0-9_]+)=.*/\1/' | sort -u)
for c in $changed; do
	case " $NEW NF_NAT_MASQUERADE NF_NAT_REDIRECT " in *" $c "*) ;; *) echo "unexpected change: $c"; exit 1 ;; esac
	if grep -rqE "CONFIG_${c}([^A-Z0-9_]|$)" "$K"/include/linux/skbuff.h "$K"/include/linux/netdevice.h \
		"$K"/include/net/net_namespace.h "$K"/include/net/netns "$K"/include/net/sock.h; then
		echo "$c is tested in a core structure header: modules would not match"; exit 1
	fi
done
grep -E '^CONFIG_(NF_NAT|IP_NF_|NETFILTER_XT_(NAT|TARGET_MASQ)|NF_CONNTRACK=|NF_DEFRAG|NETFILTER_XTABLES=)' "$K/$O/.config"

# always: regenerates include/generated/autoconf.h from this .config
run make -s -C "$K" O=$O -j"$J" modules_prepare
grep -q 'define CONFIG_NF_TABLES' "$K/$O/include/generated/autoconf.h" && { echo "stale autoconf.h"; exit 1; }

if [ -z "${KEEP:-}" ]; then
rm -rf "$W"; mkdir -p "$W"
# same layout as the source: ip_tables.c includes ../../netfilter/xt_repldata.h
mkdir -p "$W/net/ipv4" "$W/net/ipv6"
cp -r "$K/net/netfilter" "$W/net/netfilter"
cp -r "$K/net/ipv4/netfilter" "$W/net/ipv4/netfilter"
cp -r "$K/net/ipv6/netfilter" "$W/net/ipv6/netfilter"	# nf_defrag_ipv6 (conntrack needs it)
# short names, as scripts/ztether.sh looks them up
ln -s net/netfilter "$W/netfilter"; ln -s net/ipv4/netfilter "$W/ipv4"; ln -s net/ipv6/netfilter "$W/ipv6"
fi	# KEEP=1: rebuild in place (make is incremental)

run make -s -C "$K" O=$O M="$W/net/netfilter" -j"$J" modules
run make -s -C "$K" O=$O M="$W/net/ipv6/netfilter" KBUILD_EXTRA_SYMBOLS="$W/netfilter/Module.symvers" -j"$J" modules
run make -s -C "$K" O=$O M="$W/net/ipv4/netfilter" KBUILD_EXTRA_SYMBOLS="$W/netfilter/Module.symvers $W/ipv6/Module.symvers" -j"$J" modules
find "$W" -name '*.ko' -printf '%P %s\n' | sort
for m in netfilter/x_tables ipv4/ip_tables ipv4/nf_defrag_ipv4 ipv6/nf_defrag_ipv6 \
	netfilter/nf_conntrack netfilter/nf_nat ipv4/iptable_nat netfilter/xt_MASQUERADE; do
	[ -e "$W/$m.ko" ] || { echo "missing $m.ko (scripts/ztether.sh needs it)"; exit 1; }
done

# every symbol the modules need must be exported by the running kernel or by
# one of these modules
if [ -r /proc/kallsyms ] && [ "$(uname -r)" = 7.1.0-zboot ]; then
	have=$(mktemp); need=$(mktemp)
	{ awk '$3 ~ /^__ksymtab_/ {sub(/^__ksymtab_/, "", $3); print $3}' /proc/kallsyms
	  for m in $(find "$W" -name '*.ko'); do aarch64-none-linux-gnu-nm "$m" | awk '$3 ~ /^__ksymtab_/ {sub(/^__ksymtab_/, "", $3); print $3}'; done
	} | sort -u > "$have"
	for m in $(find "$W" -name '*.ko'); do aarch64-none-linux-gnu-nm -u "$m" | awk '{print $2}'; done | sort -u > "$need"
	miss=$(comm -23 "$need" "$have")
	rm -f "$have" "$need"
	if [ -n "$miss" ]; then echo "unresolved on the running kernel:"; echo "$miss"; exit 1; fi
	echo "all symbols resolve on the running kernel"
fi
modinfo -F vermagic "$W/netfilter/nf_nat.ko"
echo "flashed: $(uname -r 2>/dev/null)"
