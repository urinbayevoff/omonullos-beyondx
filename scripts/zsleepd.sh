#!/bin/bash
# scripts/zsleepd.sh: automatic system sleep (SYS_SLEEP) on the S10 5G (beyondx), as root.
# Installed as /usr/local/bin/zsleepd. The steps of scripts/zsleep-4a.sh STEP=4c
# WIFI_UNBIND=1 HOTPLUG=1, in a loop: once the screen has been off for DELAY s
# (RESLEEP s after a wake that left it off: an SMS), with no call, no sound, no
# USB cable and nothing busy, the phone goes to sleep; the power key, a call or
# an SMS (CP, wake bit 8) wakes it, and so does a charger plugged in (MAX77705's
# INTB, gpa1-6: chg_arm). Never on a charger (see busy). Tested by hand 14.11 (three 4c runs, amps
# set up again by snd-zrn-abox-bx, zcell lights the screen for a call).
# No timer wakes it: alarms and timers do not run while it sleeps (owner: none needed).
# Off switch: /etc/zsleepd.off (looked at every check). Log: /var/lib/zsleep/zsleepd.log,
# state now: /run/zsleepd.status.
set -u
DELAY=${DELAY:-30}
RESLEEP=${RESLEEP:-20}
# step 5 of the app sleep plan (19.11): after a CP wake that brought only
# network news (RIL unsols in NET_UNSOL: network state, signal, data call
# list, cell info, IMS state; with Wi-Fi off and data on these came every
# ~25 s), sleep again once the modem has been quiet QUIET s, at the earliest
# RESLEEP_NET s after the wake. An SMS, a call or anything else: RESLEEP.
RESLEEP_NET=${RESLEEP_NET:-3}
QUIET=${QUIET:-4}
NET_UNSOL=" 1002 1009 1010 1036 1037 "
# 20.11: on a weak 3G cell the CP sent its signal report (IPC DISP_RSSI_INFO,
# 07 06 03, not passed on by the RIL) every ~1.5 s while the AP was awake; the
# wakeup count changed between the read and the write every time and the phone
# did not sleep at all for 30 min (every try also unbound Wi-Fi). When only the
# CP's umts_ipc0 counted and the RIL saw no SMS or call, take the count again
# and write it at once, up to IPC_RETRY times.
IPC_RETRY=${IPC_RETRY:-8}
# 30.11: on mobile data every packet is a wakeup event of rmnet0/rmnet1, and
# those counted as «others» (a key, the charger): with Wi-Fi gone and ~2
# packets a second (29.11 14:09-14:35) every try gave up at once and the phone
# never slept off Wi-Fi (28.11: 4.5 h screen off awake at ~570 mA, 0.7 h
# asleep). The data channels now count as the CP's own, like umts_ipc0.
# The owner (30.11): the SSH tunnel goes with the screen. Stopped when the
# screen goes off, started again when it comes on (and when zsleepd ends), so
# its heartbeats neither keep the phone awake on data nor wake it.
TUNNEL=${TUNNEL:-zphone-tunnel.service}
TUN_MARK=/run/zsleepd.tunnel-off
SENSORD_CTL=/run/ztoscsf-sensord.ctl
sensord_screen=""
# 02.12 (stock Android probe): stock sets spm_lvl=5 (DEV_PWR_DOWN + LINK_OFF)
# on 13d60000.ufs so SYS_SLEEP cleanly isolates the PHY and resume does a fresh
# link startup. Default spm_lvl=3 (Hibern8) failed with "hibern8 exit -110" +
# host-reset on every wake. Set UFS_SPM_LVL="" to leave the kernel default.
UFS_SPM_LVL=${UFS_SPM_LVL:-5}
UFS_SPM=/sys/bus/platform/devices/13d60000.ufs/spm_lvl
UFS_SPM_ORIG=""
# 04.12 (IRQ/cpuidle analysis): Linux 7.1 ufshcd_setup_clocks(true) on resume
# calls ufshcd_pm_qos_update(true) -> cpu_dma_latency=0 us, and because
# exynos9820-ufs has neither clkscaling nor runtime suspend, latency stays
# pinned at 0 us until reboot, disabling C2 (0%) and NO_HZ_IDLE on all 8 CPUs.
# Disable UFS pm_qos (0) at start; set UFS_PM_QOS="" to keep kernel default.
UFS_PM_QOS=${UFS_PM_QOS:-0}
UFS_PM_QOS_PATH=/sys/bus/platform/devices/13d60000.ufs/pm_qos_enable
UFS_PM_QOS_ORIG=""
TICK=5
WIFI_PCI=0000:01:00.0
WIFI_BRIDGE=0000:00:00.0	# its root port
GADGET=/sys/kernel/config/usb_gadget/zboot
# the image keeps it with the other boot modules (updates put it there too)
KO=${KO:-/usr/local/lib/zboot/tools/zrn-system-sleep-bx.ko}
[ -e "$KO" ] || KO=/root/tools/zrn-system-sleep-bx.ko
P=/sys/module/zrn_system_sleep_bx/parameters
IP=/sys/module/zrn_cpuidle_bx/parameters
AMP=/sys/module/snd_zrn_abox_bx/parameters
OFF=/etc/zsleepd.off
LOG=/var/lib/zsleep/zsleepd.log
STATUS=/run/zsleepd.status
DOZE=/run/zdoze/busy
[ "$(id -u)" = 0 ] || { echo "run as root"; exit 1; }
mkdir -p /var/lib/zsleep

say() {
	[ -f $LOG ] && [ "$(stat -c %s $LOG)" -gt 1048576 ] && mv -f $LOG $LOG.1
	echo "$(date '+%F %T') $*" >> $LOG
}

# ---- once: the backend module and CPU hotplug -------------------------------
if [ -d $P ]; then
	[ "$(cat $P/enable_deep)" = Y ] || { say "module loaded without enable_deep: reboot first"; exit 1; }
else
	SUS=$(awk '$3=="cpu_suspend"{print $1}' /proc/kallsyms)
	RES=$(awk '$3=="cpu_resume"{print $1}' /proc/kallsyms)
	[ -n "$SUS" ] && [ -n "$RES" ] || { say "no cpu_suspend/cpu_resume in kallsyms"; exit 1; }
	insmod "$KO" enable_deep=1 suspend_enter=0x"$SUS" resume=0x"$RES" || { say "insmod $KO failed"; exit 1; }
	say "insmod enable_deep=1"
fi
# zrn-cpuidle.service loads it after multi-user.target, which can come late
# (15.11: network-online waited 100 s, the module came 12 s after the 90 s
# wait; zsleepd.service is not ordered after it, see the unit): wait for it
n=0
while [ ! -e $IP/hotplug ] && [ $n -lt 300 ]; do sleep 2; n=$((n + 2)); done
[ $n -eq 0 ] || say "waited ${n} s for zrn-cpuidle-bx"
echo 0x$(awk '$3=="psci_ops"{print $1}' /proc/kallsyms) > $IP/psci_ops
echo 0x$(awk '$3=="psci_0_2_cpu_off"{print $1}' /proc/kallsyms) > $IP/psci_cpu_off
echo 1 > $IP/hotplug && echo 1 > $IP/hp_cluster || { say "no hotplug/hp_cluster in zrn-cpuidle-bx"; exit 1; }
[ "$(cat $P/dry_run)" = Y ] && [ "$(cat $P/prepare_only)" = Y ] || { say "dry_run/prepare_only off: left over from a broken run, refusing"; exit 1; }
# a charger plugged in wakes it (15.11): the MAX77705's INTB (gpa1-6, EINT bit
# 14; its USB-C attach interrupt is unmasked) held by zgpio as a falling-edge
# EINT, its interrupts read clear first so the line is high. Off with CHG_WAKE=0.
CHG_WAKE=${CHG_WAKE:-1}
ZGPIO=/usr/local/bin/zgpio
I2C=0
EINT_KEY=$(( 0xffffffff & ~(1 << 20) ))		# the power key only (the module's default)
EINT_CHG=$(( 0xffffffff & ~(1 << 20) & ~(1 << 14) ))
chg_pid=""
DPMS=$(ls /sys/class/drm/card*-DSI-1/dpms 2>/dev/null | head -1)
[ -n "$DPMS" ] || { say "no DSI-1 dpms"; exit 1; }

cycles=0; slept=0; fails=0
ASYNC=$(cat /sys/power/pm_async)
say "start: DELAY=$DELAY RESLEEP=$RESLEEP"
if [ -n "$UFS_SPM_LVL" ] && [ -w "$UFS_SPM" ]; then
	UFS_SPM_ORIG=$(cat "$UFS_SPM" 2>/dev/null || true)
	if [ "$UFS_SPM_ORIG" != "$UFS_SPM_LVL" ]; then
		if echo "$UFS_SPM_LVL" > "$UFS_SPM" 2>/dev/null; then
			say "ufs spm_lvl: ${UFS_SPM_ORIG:-?} -> $(cat "$UFS_SPM" 2>/dev/null || echo ?)"
		else
			say "ufs spm_lvl: failed to set $UFS_SPM_LVL (stays ${UFS_SPM_ORIG:-?})"
			UFS_SPM_ORIG=""
		fi
	fi
fi
if [ -n "$UFS_PM_QOS" ] && [ -w "$UFS_PM_QOS_PATH" ]; then
	UFS_PM_QOS_ORIG=$(cat "$UFS_PM_QOS_PATH" 2>/dev/null || true)
	if [ "$UFS_PM_QOS_ORIG" != "$UFS_PM_QOS" ]; then
		if echo "$UFS_PM_QOS" > "$UFS_PM_QOS_PATH" 2>/dev/null; then
			say "ufs pm_qos_enable: ${UFS_PM_QOS_ORIG:-?} -> $(cat "$UFS_PM_QOS_PATH" 2>/dev/null || echo ?)"
		else
			say "ufs pm_qos_enable: failed to set $UFS_PM_QOS (stays ${UFS_PM_QOS_ORIG:-?})"
			UFS_PM_QOS_ORIG=""
		fi
	fi
fi

screen_off() { [ "$(cat $DPMS)" = Off ]; }

# read clear what the MAX77705 has pending (read-to-clear registers: PMIC
# INTSRC, SYSTEM_INT, CHG_INT, USB-C UIC/CC/PD/VDM; nothing is written), so
# INTB goes high and a plug-in is a new falling edge
max_clear() {
	local r
	i2cget -y $I2C 0x66 0x22 >/dev/null 2>&1; i2cget -y $I2C 0x66 0x24 >/dev/null 2>&1
	i2cget -y $I2C 0x69 0xb0 >/dev/null 2>&1
	for r in 0x02 0x03 0x04 0x05; do i2cget -y $I2C 0x25 $r >/dev/null 2>&1; done
}

# arm the charger's wake: 0 armed, 1 not (left to the power key)
chg_arm() {
	[ "$CHG_WAKE" = 1 ] && [ -x $ZGPIO ] || return 1
	local f=/run/zsleepd.intb l
	max_clear
	: > $f
	$ZGPIO hold 1 6 falling > $f 2>&1 &
	chg_pid=$!
	for l in 1 2 3 4 5 6 7 8 9 10; do grep -q level $f && break; sleep 0.1; done
	if grep -q "level 1" $f; then
		echo $EINT_CHG > $P/eint_wake && return 0
	fi
	say "charger wake not armed: $(head -1 $f)"
	chg_disarm
	return 1
}

chg_disarm() {
	echo $EINT_KEY > $P/eint_wake 2>/dev/null
	[ -n "$chg_pid" ] && kill $chg_pid 2>/dev/null && wait $chg_pid 2>/dev/null
	chg_pid=""
}
wifi_bound() { [ -e /sys/bus/pci/devices/$WIFI_PCI/driver ]; }

# why it must stay awake now; empty: it may sleep
busy() {
	[ -e $OFF ] && { echo "$OFF"; return; }
	screen_off || { echo "screen on"; return; }
	local c; c=$(sed -n 's/^call=//p' /run/ztoscorenetworking/status 2>/dev/null)
	[ -n "$c" ] && [ "$c" != idle ] && { echo "call $c"; return; }
	[ "$(cat $AMP/call 2>/dev/null)" = 0 ] || { echo "call audio"; return; }
	grep -qs RUNNING /proc/asound/card*/pcm*/sub*/status && { echo "sound"; return; }
	local u; u=$(cat /sys/class/udc/*/state 2>/dev/null | head -1)
	# 19.11: "default" stayed after a charger was pulled out and kept the
	# phone awake 12 min; with no VBUS (zlowbatt, below) there is no cable
	if [ -n "$u" ] && [ "$u" != "not attached" ]; then
		[ "$u" = default ] && [ "$(cat /run/zbatt/online 2>/dev/null)" = 0 ] || { echo "usb $u"; return; }
	fi
	# a charger: the MAX77705's charger watchdog is kicked only while awake
	# (wdt-pet.sh, every 20 s); asleep it runs out and charging stops (owner
	# 15.11: asleep on the charger, no charge). zlowbatt writes /run/zbatt/online
	# (CHGIN valid) every 10 s.
	[ "$(cat /run/zbatt/online 2>/dev/null)" = 1 ] && { echo "charger"; return; }
	# a terminal with work running (zdoze, the owner's rule of 18.11): it
	# rewrites the file every 5 s while busy, so one left behind does not count
	[ -n "$(find $DOZE -newermt '-15 seconds' 2>/dev/null)" ] && { echo "terminal $(head -c 120 $DOZE)"; return; }
	# ztoscsf-sensorhub / ztoscoru: hold sleep off while the sensor hub resets
	# and downloads its firmware patch (mtime is the expiry timestamp)
	local h; h=$(stat -c %Y /run/zrn-sleepd/inhibit/timed-hub 2>/dev/null || echo 0)
	[ "$h" -gt "$(date +%s)" ] && { echo "sensorhub init"; return; }
	pgrep -x pacman >/dev/null && { echo "pacman"; return; }
	pgrep -f zsleep-4a.sh >/dev/null && { echo "zsleep-4a"; return; }
	systemctl -q is-active zfield-push.service && { echo "zfield push"; return; }
	# a download in the background (Settings > theme): Wi-Fi goes with the sleep
	systemctl -q is-active ztos-media.service zcommons-walls.service 2>/dev/null && { echo "download"; return; }
	systemd-inhibit --list --no-legend --no-pager 2>/dev/null | awk '$NF == "block" && /sleep/' | grep -q . && { echo "inhibitor"; return; }
}

sleep_once() {
	local udc="" t0 t1 rc wake why unbound=0 armed=1 intsrc=""
	echo deep > /sys/power/mem_sleep
	echo 0 > /sys/power/pm_async
	if [ -w $GADGET/UDC ]; then
		udc=$(cat $GADGET/UDC)
		[ -n "$udc" ] && echo "" > $GADGET/UDC
	fi
	/usr/local/bin/ztouch off >/dev/null 2>&1
	# the last look: a key, a call or a sound meanwhile. Wi-Fi goes only after
	# it, last of all: once unbound, giving up loses it (14.11 15:26 and 15:44,
	# the screen lit in that second: FLR + bind "MMIO read failed"; a dry-run
	# suspend did not bring it back and left the 5G modem in D3cold)
	# the kernel's wakeup event count from here (Android's libsuspend way): an
	# incoming call 0.4 s after the last look below was slept through for 14 s
	# (19.11 13:54:07); the count written back before the suspend fails if a
	# wakeup event (the CP's umts_ipc0 and others) came since, and the kernel
	# aborts a suspend for one after it. Blocks while a source is active.
	local oc wc tries=0 ok=0; oc=$(others_count)	# before the count: one in between is seen
	wc=$(timeout 3 cat /sys/power/wakeup_count 2>/dev/null)
	why=$(busy)
	[ -z "$why" ] && [ -z "$wc" ] && why="a wakeup source active"
	if [ -z "$why" ]; then
		echo $WIFI_PCI > /sys/bus/pci/drivers/brcmfmac/unbind 2>/dev/null; unbound=1
		why=$(busy)
	fi
	if [ -z "$why" ]; then
		chg_arm; armed=$?
		while :; do
			echo "$wc" > /sys/power/wakeup_count 2>/dev/null && { ok=1; break; }
			[ $tries -lt $IPC_RETRY ] || break
			[ "$(others_count)" = "$oc" ] || break	# a key, the charger, ...
			sleep 0.3
			screen_off || break
			cp_other_news $att && break
			[ -z "$(sed -n 's/^call=//p' /run/ztoscorenetworking/status 2>/dev/null | grep -v '^idle$')" ] || break
			tries=$((tries + 1))
			oc=$(others_count)
			wc=$(timeout 1 cat /sys/power/wakeup_count 2>/dev/null)
			[ -n "$wc" ] || break
		done
		if [ "$ok" = 1 ]; then
			echo 0 > $P/dry_run && echo 0 > $P/prepare_only
			sync
			t0=$(date +%s.%N)
			echo mem > /sys/power/state; rc=$?
			t1=$(date +%s.%N)
			# the kernel aborted it for a wakeup event that came after the
			# count was written (19.11 15:39:16, 0.0 s): not a failure
			if [ "$rc" != 0 ] && [ "$(timeout 1 cat /sys/power/wakeup_count 2>/dev/null)" != "$wc" ]; then
				why="a wakeup event while suspending"; rc=-1
			fi
			echo 1 > $P/prepare_only; echo 1 > $P/dry_run
			# what woke it: INTSRC set = the MAX77705 (a key leaves it 0)
			intsrc=$(i2cget -y $I2C 0x66 0x22 2>/dev/null)
		else
			why="a wakeup event since count $wc (ipc retries $tries)"; rc=-1; t0=0; t1=0
		fi
		chg_disarm
	else
		rc=-1; t0=0; t1=0
	fi
	/usr/local/bin/ztouch on >/dev/null 2>&1
	if [ "$unbound" = 1 ]; then
		# a function-level reset first: the rebound brcmfmac read a stale RX
		# ring and oopsed (12.11 13:40). Not slept, the FLR finds the chip gone
		# (MMIO read failed) but that fails clean; without it, the oops.
		# the chip's own config as it woke (BAR0, command): 0 = it lost power
		local cfg; cfg=$(setpci -s $WIFI_PCI BASE_ADDRESS_0 COMMAND 2>/dev/null | tr '\n' ' ')
		echo 1 > /sys/bus/pci/devices/$WIFI_PCI/reset 2>/dev/null
		echo $WIFI_PCI > /sys/bus/pci/drivers/brcmfmac/bind 2>/dev/null
		if ! wifi_bound; then
			# 15.11 22:21, 16.11 07:48: "MMIO read failed 0xffffffff" after a
			# wake; the reset saved and put back a config the chip had lost.
			# Enumerate it afresh, as at boot.
			say "Wi-Fi bind failed after wake (cfg $cfg): remove + rescan"
			echo 1 > /sys/bus/pci/devices/$WIFI_PCI/remove 2>/dev/null
			sleep 1
			echo 1 > /sys/bus/pci/devices/$WIFI_BRIDGE/rescan 2>/dev/null
			for i in 1 2 3 4 5 6 7 8 9 10; do wifi_bound && break; sleep 1; done
			say "Wi-Fi after rescan: $(wifi_bound && echo bound || echo DEAD)"
			# 17.11 17:14: still DEAD after the rescan. A rescan does not
			# power the chip; zwlan-guard recover cycles WL_REG_ON and
			# retrains the link, which brought it back on 13:11 the same day.
			if ! wifi_bound && [ -x /usr/local/bin/zwlan-guard ]; then
				/usr/local/bin/zwlan-guard recover >/dev/null 2>&1
				say "Wi-Fi after zwlan-guard recover: $(wifi_bound && echo bound || echo DEAD)"
			fi
		fi
	fi
	local wifi=ok; [ -e /sys/bus/pci/devices/$WIFI_PCI/driver ] || wifi=DEAD
	[ -n "$udc" ] && echo "$udc" > $GADGET/UDC
	echo s2idle > /sys/power/mem_sleep
	echo "$ASYNC" > /sys/power/pm_async
	local touch=0; [ -e /sys/bus/i2c/devices/1-0048/driver ] && touch=1	# either driver
	if [ "$rc" = -1 ]; then
		say "not slept: $why (unbound $unbound, touch $touch wifi $wifi)"
		return 2
	fi
	wake=$(cat $P/wake_stat)
	local d; d=$(awk "BEGIN{printf \"%.1f\", $t1 - $t0}")
	cycles=$((cycles + 1))
	if [ "$rc" = 0 ]; then
		slept=$(awk "BEGIN{printf \"%.0f\", $slept + $d}")
		fails=0
		local by=other
		[ "$wake" = 256 ] && by=cp
		[ "$wake" = 4096 ] && { by=key; [ "$armed" = 0 ] && [ -n "$intsrc" ] && [ "$intsrc" != 0x00 ] && by="charger/usb $intsrc"; }
		say "slept ${d} s wake=$wake ($by) chg_wake=$([ "$armed" = 0 ] && echo on || echo off) intsrc=${intsrc:-?} err=$(cat $P/last_error) restore=$(cat $P/last_restore_error) cpus=$(cat /sys/devices/system/cpu/online) ipc_retries=$tries touch=$touch wifi=$wifi amps=$(cat $AMP/amp_rescues)/$(cat $AMP/amp_rescue_ret)"
	else
		fails=$((fails + 1))
		say "suspend failed rc=$rc after ${d} s: $(cat /sys/power/suspend_stats/last_failed_dev 2>/dev/null | head -1) $(cat /sys/power/suspend_stats/last_failed_step 2>/dev/null | head -1) (fail $fails)"
	fi
	echo "cycles=$cycles slept_s=$slept fails=$fails last=$(date +%T) wake=$wake" > $STATUS
	return 0
}

# wakeup events of every source but the CP's IPC channel (umts_ipc0) and its
# mobile data channels (rmnet*)
others_count() {
	local s=0 d n c
	for d in /sys/class/wakeup/wakeup*; do
		read -r n < $d/name 2>/dev/null || continue
		case "$n" in umts_ipc0|rmnet*) continue ;; esac
		read -r c < $d/event_count 2>/dev/null && s=$((s + c))
	done
	echo $s
}

# 0 if the RIL got anything but network news since $1 (epoch s): an SMS, a call
cp_other_news() {
	journalctl -u zril -o short-unix -q --since "@$1" 2>/dev/null | awk -v net="$NET_UNSOL" \
		'$4 == "!" && index(net, " " $5 " ") == 0 { f = 1 } END { exit !f }'
}

# the RIL unsols since $1 (epoch s): 0 = only network news and the modem
# quiet for QUIET s, 1 = something else came (or none: not known), 2 = wait
net_only() {
	journalctl -u zril -o short-unix -q --since "@$1" 2>/dev/null | awk -v net="$NET_UNSOL" \
		-v now="$(date +%s.%N)" -v quiet="$QUIET" '
		$4 == "!" { n++; last = $1; if (index(net, " " $5 " ") == 0) other = 1 }
		END { if (other || !n) exit 1; if (now - last < quiet) exit 2; exit 0 }'
}

# the tunnel with the screen (see TUNNEL); only one this daemon stopped is started
tunnel_off() {
	[ -e $TUN_MARK ] && return 0
	systemctl -q is-enabled $TUNNEL 2>/dev/null || return 0
	case "$(systemctl is-active $TUNNEL 2>/dev/null || true)" in
		active|activating|reloading) ;;
		*) return 0 ;;
	esac
	systemctl stop $TUNNEL && : > $TUN_MARK && say "tunnel off (screen off)"
}
tunnel_on() {
	[ -e $TUN_MARK ] || return 0
	rm -f $TUN_MARK
	systemctl start --no-block $TUNNEL && say "tunnel on"
}
# on S10 5G zrnperfd does not run, so nobody told ztoscsf-sensord "screen off":
# accel + light kept streaming across SYS_SLEEP, raising HOST_REQ (EINT bit 15,
# masked) until the BCM4775 wedged (02.12 14:43:45). Tell sensord non-blocking.
sensord_tell() {
	[ "$sensord_screen" = "$1" ] && return 0
	[ -p "$SENSORD_CTL" ] || { sensord_screen=""; return 0; }
	if printf 'screen %s\n' "$1" | dd of="$SENSORD_CTL" oflag=nonblock status=none 2>/dev/null; then
		sensord_screen="$1"
		say "sensord: screen $1"
	fi
}
cleanup() {
	if [ -n "$UFS_SPM_ORIG" ] && [ -w "$UFS_SPM" ]; then
		echo "$UFS_SPM_ORIG" > "$UFS_SPM" 2>/dev/null || true
	fi
	if [ -n "$UFS_PM_QOS_ORIG" ] && [ -w "$UFS_PM_QOS_PATH" ]; then
		echo "$UFS_PM_QOS_ORIG" > "$UFS_PM_QOS_PATH" 2>/dev/null || true
	fi
	sensord_tell on
	tunnel_on
}
trap cleanup EXIT
trap 'exit 0' TERM INT

off_since=0; woke=0; wifi_said=0; held=""; fast=0; att=0
while :; do
	# after a wake that may be network news only, look every second
	if [ "$fast" = 1 ]; then sleep 1; else sleep $TICK; fi
	now=$(date +%s)
	if ! screen_off; then
		tunnel_on
		sensord_tell on
		off_since=0; woke=0; held=""; fast=0
		continue
	fi
	[ "$off_since" = 0 ] && { off_since=$now; tunnel_off; sensord_tell off; }
	wait=$DELAY; [ "$woke" = 1 ] && wait=$RESLEEP
	[ $((now - off_since)) -ge $RESLEEP ] && fast=0	# no journal reads every second while busy
	if [ "$fast" = 1 ] && [ $((now - off_since)) -ge $RESLEEP_NET ]; then
		net_only $((att - 1)); case $? in
		0) wait=$RESLEEP_NET; fast=0; fastn=1 ;;
		1) fast=0 ;;	# not network news only: RESLEEP
		esac
	fi
	[ $((now - off_since)) -ge $wait ] || continue
	why=$(busy)
	# what keeps it awake, once per kind (19.11: a stuck USB state went unseen)
	if [ "${why%% *}" != "${held%% *}" ]; then
		[ -n "$why" ] && say "awake: $why"
		held=$why
	fi
	if [ -n "$why" ]; then
		continue
	fi
	# never with Wi-Fi gone: that suspend hung (14.11 15:2x); awake until a reboot
	if ! wifi_bound; then
		[ "$wifi_said" = 1 ] || say "Wi-Fi has no driver: no sleep until a reboot"
		wifi_said=1
		continue
	fi
	if [ "$fails" -ge 5 ]; then
		say "5 failures in a row: resting 5 min"
		sleep 300; fails=0; continue
	fi
	att=$(date +%s)
	[ "${fastn:-0}" = 1 ] && say "resleep: network news only"
	fastn=0
	sleep_once
	# back from sleep (or not slept): count the screen-off time again from now
	off_since=$(date +%s); woke=1; fast=1
done
