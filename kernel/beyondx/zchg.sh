#!/bin/sh
# zchg: charge the Galaxy S10 5G at the stock TA rate from a wall charger,
# guarded by the battery's own temperature, until a real charger driver is
# in. Owner's «ha» for these charger writes, 2026-10-17 (CLAUDE.md rule 5:
# stock values only).
#
# S-Boot sets the MAX77705's limits for the cable it sees at boot (from the
# PC: input 500 mA, charge 450 mA) and nothing changes them afterwards, so a
# wall charger got the same ~2.5 W (zcharge, 2026-10-17). Every 3 s this
# reads the cable type (USB-C side 0x25:0x08 BC_STATUS) and the NTCs (the
# AP's ADC, as zbatt) and sets:
#
#   DCP (CHGTYP 3), or a USB-C charger that offers 3 A on CC (CC_STATUS0
#     0x25:0x0a CCIStat bits 5:4 = 3, as max77705_cc.c reads it; a PD
#     charger on a C-C cable fails BC1.2 with DCD timeout and reads as SDP,
#     BC_STATUS 0x85, 2026-10-18; owner asked for the TA rate there too),
#     with VBUS, temperatures fine: the stock tree's default
#     (TA) row, input 1800 mA and charge 2100 mA: CNFG_09 (0xc0) CHGIN_ILIM
#     = 1800 / 25 - 1 = 0x47, CNFG_02 (0xb9) CHG_CC = 2100 / 50 = 0x2a, as
#     Samsung's max77705_set_input/charge_current do, other bits kept
#   a PC port (SDP, CHGTYP 1, or CDP, 2), temperatures fine: input 1000 mA,
#     charge 1000 mA (CNFG_09 0x27, CNFG_02 0x14). Not a stock value (stock
#     SDP is 500 mA); owner's «ha» 2026-10-18: with the modems up the phone
#     drew ~610 mA and lost ~110 mA a minute on S-Boot's 500 mA from the PC
#     (ASUS H310 ports are not limited to 500 mA). The charger's own input
#     voltage regulation backs off if the port sags.
#   anything else (no cable, unknown), battery >= 42 C (stock lowers at 46),
#     charger or USB-port NTC >= 60 C, or an NTC that cannot be read: back to
#     the values S-Boot left (read at start); the TA rate returns only once
#     the battery is below 40 C and the others below 55 C
#
# Off the cable (no DCP or PC port seen, no rate of ours set) the NTCs are
# not read, except for the log line once a minute: nothing then depends on
# them, and their ADC reads were most of the loop's CPU.
#
# AFC (Samsung's Adaptive Fast Charging, 9 V), owner's «ha» 2026-10-17: once
# per plug-in, at the TA rate with the battery below 38 C, the input limit
# goes to 1650 mA first, then the USB-C firmware is asked for 9 V the way
# max77705-muic-afc.c does (mailbox opcode 0x21 COMMAND_AFC_RESULT_READ,
# tx byte 0x46; answer at 0x51: opcode, result 0 = success, VBADC). Only if
# USBC_STATUS1's VBADC then reads 7.5-10.5 V does the charge current go to
# the stock 9V_TA row's 3150 mA (input 1650). Hot, or VBUS back at 5 V: ask
# for 5 V (tx 0x08) and drop to the TA or S-Boot values. zboot.afc=off
# keeps it at the TA rate.
#
# USB-PD (owner's «ha» 2026-11-21): a PD source answers AFC with 0x0b and
# stays at 5 V. Then its source capabilities are read (mailbox opcode 0x30
# OPCODE_CURRENT_SRCCAP, as Samsung's max77705_pd.c current_pdo) and its
# fixed 9 V PDO, if it gives at least the stock 9 V input of 1650 mA, is
# asked for (0x32 OPCODE_SRCCAP_REQUEST, as max77705_select_pdo). The same
# VBADC check and the same stock 9V_TA row follow as for AFC (input 1650,
# charge 3150); hot or VBUS back at 5 V, PDO 1 (5 V) is asked for again.
# zboot.pd=off keeps it at 5 V. Tried by hand first on the owner's C-C
# charger (5 V/3 A, 9 V/2.22 A, 12 V/1.67 A, PPS): +1.35 A into the battery
# at 5 V became +2.5-2.7 A at 9 V, the battery NTC peaked at 40.4 C and the
# charger's at 51 C in 10 minutes. PPS (Super Fast Charging) is not done.
#
# Writes only CNFG_09/CNFG_02, only when they differ, and reads them back;
# plus the AFC mailbox commands. zboot.chg=off leaves zchg out (wdt-pet.sh).
#
# Added for OmonullOS, October 2026. Modified for OmonullOS, November 2026:
# NTCs off the cable only once a minute, ntc() without a cut per step.
# Modified for OmonullOS, November 2026: USB-PD 9 V (the fixed PDO), as above;
# the guards' fall-back capped at the stock SDP row (500/450).
# Tested on the phone (bx18) on the
# owner's PD charger: +1.2-1.3 A into the battery, back to S-Boot's values
# within 3 s of unplugging.

ADC=0x15c40000
TA_ILIM=0x47 TA_CC=0x2a PC_ILIM=0x27 PC_CC=0x14 AFC_ILIM=0x41 AFC_CC=0x3f
AFC_TRY=380
AFC=1; grep -q 'zboot.afc=off' /proc/cmdline && AFC=
PD=1; grep -q 'zboot.pd=off' /proc/cmdline && PD=
BAT_HOT=420 BAT_OK=400 OTHER_HOT=600 OTHER_OK=550

say() { echo "zboot| chg: $*" > /dev/kmsg 2>/dev/null; }
# started from /etc/zboot/early, before pre-usb.sh has loaded the I2C bus
k=0
while :; do
	BUS=$(ls -d /sys/bus/platform/devices/15d60000.i2c/i2c-* 2>/dev/null | head -n1)
	BUS=${BUS##*/i2c-}
	[ -n "$BUS" ] && break
	k=$((k + 1)); [ $k -gt 120 ] && { say "no I2C bus after 120 s, not running"; exit 1; }
	sleep 1
done

r8() { v=$(i2cget -y "$BUS" "$1" "$2" 2>/dev/null) && echo $((v)) || echo -1; }

# the stock tree's NTC tables (battery,temp_table_*, chg_ and usb_; 0.1 C)
T_DATA="900 850 800 750 700 650 600 550 500 450 400 350 300 250 200 150 100 50 0 -50 -100 -150 -200"
T_BAT="293 343 404 474 557 652 764 893 1040 1207 1390 1594 1812 2041 2275 2511 2738 2951 3135 3321 3463 3592 3693"
T_CHG="275 325 388 457 538 633 744 872 1009 1184 1366 1570 1786 2014 2248 2483 2710 2916 3111 3294 3443 3560 3672"
T_USB="293 343 409 479 562 657 770 899 1045 1212 1395 1598 1815 2042 2275 2507 2733 2945 3139 3301 3442 3566 3677"

adc() {	# adc <channel>: raw, or -1; /run/adc.lock keeps zbatt out meanwhile
	k=0
	until mkdir /run/adc.lock 2>/dev/null; do
		k=$((k + 1)); [ $k -gt 20 ] && { echo -1; return; }; sleep 0.1
	done
	c2=$(devmem $((ADC + 4)) 32)
	devmem $((ADC + 4)) 32 $(( (c2 & ~0xf) | $1 ))
	devmem $ADC 32 $(( $(devmem $ADC 32) | 1 ))
	i=0
	while [ $i -lt 100 ]; do
		d=$(devmem $((ADC + 8)) 32)
		[ $((d >> 31)) -eq 1 ] && break
		i=$((i + 1))
	done
	devmem $((ADC + 0x14)) 32 1
	rmdir /run/adc.lock
	[ $i -lt 100 ] && echo $((d & 0xfff)) || echo -1
}

ntc() {	# ntc <raw> <adc table>: 0.1 C, or 9999 when off the table
	raw=$1
	[ "$raw" -ge 0 ] || { echo 9999; return; }
	set -- $2
	[ "$raw" -ge "$1" ] || { echo 9999; return; }
	# T_DATA walked alongside, word by word, without a cut per step
	td="$T_DATA "; pa=; pt=
	for x; do
		ta=${td%% *}; td=${td#* }
		if [ "$raw" -le "$x" ]; then
			[ -z "$pa" ] && { echo "$ta"; return; }
			echo $(( pt + (ta - pt) * (raw - pa) / (x - pa) ))
			return
		fi
		pa=$x; pt=$ta
	done
	echo 9999
}

setreg() {	# setreg <reg> <mask> <value>: update bits, read back
	c=$(r8 0x69 "$1")
	[ "$c" -ge 0 ] || return 1
	n=$(( (c & ~$2) | $3 ))
	[ "$n" -eq "$c" ] && return 0
	i2cset -y "$BUS" 0x69 "$1" "$n" 2>/dev/null
	[ "$(r8 0x69 "$1")" -eq "$n" ]
}

limits() {	# limits <ilim code> <cc code> <why>
	if setreg 0xc0 0x7f "$1" && setreg 0xb9 0x3f "$2"; then
		say "input $(( ($1 + 1) * 25 )) mA, charge $(( $2 * 50 )) mA: $3"
	else
		say "writing the limits failed ($3)"
	fi
}

# S-Boot's values are read once per boot and kept in /run, which the root
# system inherits: zchg starts again there (zboot-guards), when the
# registers may already hold the TA rate, and must not take that for the
# values to fall back to on a PC port.
SAVED=/run/zboot.chg-sboot
if [ -s "$SAVED" ]; then
	read -r s9 s2 < "$SAVED"
else
	s9=$(r8 0x69 0xc0); s2=$(r8 0x69 0xb9)
fi
# a failed read must never become a limit (-1 & 0x7f is 3200 mA)
[ "$s9" -ge 0 ] && [ "$s2" -ge 0 ] || { say "cannot read CNFG_09/02, not running"; exit 1; }
[ -s "$SAVED" ] || echo "$s9 $s2" > "$SAVED"
S_ILIM=$((s9 & 0x7f)) S_CC=$((s2 & 0x3f))
# booted on a wall charger, S-Boot leaves the TA rate (1800/2100), and the
# guards' fall-back would then lower nothing at 5 V: never above the stock
# PC-port (SDP) row, input 500 mA (code 0x13) and S-Boot's 450 mA charge
# (code 0x09) seen when it boots from a PC (owner's «ha» 2026-11-21)
[ $S_ILIM -gt $((0x13)) ] && S_ILIM=$((0x13))
[ $S_CC -gt $((0x09)) ] && S_CC=$((0x09))

vbadc() { v=$(r8 0x25 0x06); [ "$v" -ge 0 ] && echo $((v >> 4)) || echo 0; }

afc() {	# afc <tx byte>: one AFC request, as pre-usb.sh's mbox; prints the answer
	i2cget -y "$BUS" 0x25 0x02 >/dev/null 2>&1	# UIC_INT: clear
	i2ctransfer -y "$BUS" w3@0x25 0x21 0x21 "$1" 2>/dev/null
	i2cset -y "$BUS" 0x25 0x41 0x00 2>/dev/null
	i=0
	while [ $i -lt 150 ]; do	# AFC takes its time: up to 3 s
		u=$(r8 0x25 0x02)
		[ "$u" -ge 0 ] && [ $((u & 0x80)) -ne 0 ] && break
		i=$((i + 1)); sleep 0.02
	done
	i2ctransfer -y "$BUS" w1@0x25 0x51 r3 2>/dev/null
}

mbox() {	# mbox <read length> <opcode> [data]: one USB-C firmware opcode; prints the answer
	n_r=$1; shift
	i2cget -y "$BUS" 0x25 0x02 >/dev/null 2>&1	# UIC_INT: clear
	if [ $# -gt 1 ]; then
		i2ctransfer -y "$BUS" w3@0x25 0x21 "$1" "$2" 2>/dev/null
	else
		i2cset -y "$BUS" 0x25 0x21 "$1" 2>/dev/null
	fi
	i2cset -y "$BUS" 0x25 0x41 0x00 2>/dev/null
	i=0
	while [ $i -lt 100 ]; do
		u=$(r8 0x25 0x02)
		[ "$u" -ge 0 ] && [ $((u & 0x80)) -ne 0 ] && break
		i=$((i + 1)); sleep 0.02
	done
	i2ctransfer -y "$BUS" w1@0x25 0x51 r"$n_r" 2>/dev/null
}

pd9() {	# the PD source's fixed 9 V PDO that gives the stock 9 V input (1650 mA), its number, or nothing
	# OPCODE_CURRENT_SRCCAP 0x30 (Samsung's max77705_current_pdo): data[1] bits 2:0 how many PDOs,
	# then each as a little-endian u32 from data[2]; fixed (bits 31:30 = 0): voltage bits 19:10 in
	# 50 mV, current bits 9:0 in 10 mA
	set -- $(mbox 31 0x30)
	[ $# -ge 6 ] && [ $(($1)) -eq $((0x30)) ] || return 0
	cnt=$(($2 & 7)); shift 2
	k=1
	while [ $k -le $cnt ] && [ $# -ge 4 ]; do
		p=$(( $1 | ($2 << 8) | ($3 << 16) | ($4 << 24) ))
		if [ $(((p >> 30) & 3)) -eq 0 ] && [ $(((p >> 10) & 0x3ff)) -eq 180 ] &&
		   [ $(((p & 0x3ff) * 10)) -ge 1650 ]; then
			echo $k; return 0
		fi
		shift 4; k=$((k + 1))
	done
}

pdreq() {	# pdreq <PDO number>: OPCODE_SRCCAP_REQUEST 0x32, a few tries; true once the request went out
	# (answer data[1]: 0 sent, 0xfe SinkTxNg, 0xff not ready yet)
	want=$(printf 0x%02x "$1") j=0
	while [ $j -lt 5 ]; do
		ans=$(mbox 2 0x32 "$want")
		[ "$ans" = "0x32 0x00" ] && return 0
		j=$((j + 1)); sleep 0.5
	done
	return 1
}

to5v() {	# back to 5 V the way 9 V was had: AFC's 5 V byte, or the PD source's first PDO (5 V)
	if [ "$via" = pd ]; then
		pdreq 1 && echo "PDO 1 asked" || echo "PDO 1 not taken"
	else
		afc 0x08
	fi
}
say "on; S-Boot left input code $S_ILIM, charge code $S_CC"

mode=sboot
while :; do
	bc=$(r8 0x25 0x08)
	cc=$(r8 0x25 0x0a)
	dcp=0 pc=0
	if [ "$bc" -ge 0 ] && [ $((bc >> 7)) -eq 1 ]; then
		# PD 3.0 sources flip Rp 3 A <-> 1.5 A (SinkTxOk/NG) around their
		# messages: 1.5 A keeps the TA rate once it is set, 3 A starts it
		rp=0; [ "$cc" -ge 0 ] && rp=$(((cc >> 4) & 3))
		if [ $((bc & 3)) -eq 3 ] || [ $rp -eq 3 ] ||
		   { [ $rp -eq 2 ] && { [ "$mode" = ta ] || [ "$mode" = afc ]; }; }; then
			dcp=1
		elif [ $((bc & 3)) -ge 1 ]; then
			pc=1
		fi
	fi
	logdue=0; [ $((t = ${t:-0} + 1)) -ge 20 ] && { logdue=1; t=0; }
	# the NTCs only matter with a charger in, or while one of its rates is
	# set; off the cable they were most of this loop's CPU (2026-11-05:
	# ~27 % of a core at idle, three ADC reads every 3 s), so then they are
	# read only for the line a minute
	if [ $dcp -eq 1 ] || [ $pc -eq 1 ] || [ $logdue -eq 1 ] ||
	   [ "$mode" = ta ] || [ "$mode" = afc ] || [ "$mode" = pc ]; then
		tb=$(ntc "$(adc 4)" "$T_BAT")
		tc=$(ntc "$(adc 3)" "$T_CHG")
		tu=$(ntc "$(adc 1)" "$T_USB")
		other=$tc; [ "$tu" -gt "$other" ] && other=$tu
	fi
	if [ "$mode" = afc ]; then
		vb=$(vbadc)
		if [ $dcp -eq 0 ]; then
			limits $S_ILIM $S_CC "no wall charger (BC_STATUS $bc)"; mode=sboot; tried= via=
		elif [ "$tb" -ge $BAT_HOT ] || [ "$other" -ge $OTHER_HOT ]; then
			limits $S_ILIM $S_CC "hot at 9 V: battery $tb, charger/usb $other (0.1 C)"
			say "${via:-afc} 5V: $(to5v), vbadc $(vbadc)"; mode=hot
		elif [ "$vb" -lt 5 ]; then
			limits $TA_ILIM $TA_CC "VBUS back at 5 V (vbadc $vb)"; mode=ta
		fi
	elif [ "$mode" = ta ]; then
		if [ $dcp -eq 0 ]; then
			limits $S_ILIM $S_CC "no wall charger (BC_STATUS $bc)"; mode=sboot; tried= via=
		elif [ "$tb" -ge $BAT_HOT ] || [ "$other" -ge $OTHER_HOT ]; then
			limits $S_ILIM $S_CC "hot: battery $tb, charger/usb $other (0.1 C)"; mode=hot
		elif [ -n "$AFC" ] && [ -z "$tried" ] && [ "$tb" -lt $AFC_TRY ] && [ "$other" -lt $OTHER_OK ]; then
			tried=1
			limits $AFC_ILIM $TA_CC "before asking for 9 V"
			a=$(afc 0x46); sleep 1; vb=$(vbadc)
			say "afc 9V: answer $a, vbadc $vb"
			if [ "$vb" -ge 5 ] && [ "$vb" -le 7 ]; then
				limits $AFC_ILIM $AFC_CC "AFC 9 V"; mode=afc via=afc
			else
				[ "$vb" -gt 7 ] && say "afc: vbadc $vb is above 10.5 V, asking 5 V: $(afc 0x08)"
				# a USB-PD source (AFC answers 0x0b there): its fixed 9 V PDO, if it gives 1650 mA
				pdo=; [ "$vb" -lt 5 ] && [ -n "$PD" ] && pdo=$(pd9)
				if [ -n "$pdo" ] && pdreq "$pdo"; then
					k=0; while [ $k -lt 30 ]; do vb=$(vbadc); [ "$vb" -ge 5 ] && break; k=$((k + 1)); sleep 0.1; done
					say "pd 9V: PDO $pdo asked, vbadc $vb"
					if [ "$vb" -ge 5 ] && [ "$vb" -le 7 ]; then
						limits $AFC_ILIM $AFC_CC "PD 9 V"; mode=afc via=pd
					else
						via=pd; say "pd: vbadc $vb is not 7.5-10.5 V, back to 5 V: $(to5v)"; via=
						limits $TA_ILIM $TA_CC "no PD 9 V, staying at 5 V"
					fi
				else
					[ -n "$PD" ] && [ "$vb" -lt 5 ] && say "pd: no fixed 9 V PDO of 1650 mA or more"
					limits $TA_ILIM $TA_CC "no AFC, staying at 5 V"
				fi
			fi
		fi
	elif [ "$mode" = pc ]; then
		if [ $pc -eq 0 ]; then
			limits $S_ILIM $S_CC "no PC port (BC_STATUS $bc)"; mode=sboot; tried= via=
		elif [ "$tb" -ge $BAT_HOT ] || [ "$other" -ge $OTHER_HOT ]; then
			limits $S_ILIM $S_CC "hot on a PC port: battery $tb, charger/usb $other (0.1 C)"; mode=hot
		fi
	else
		if [ $dcp -eq 1 ] && [ "$tb" -lt $BAT_OK ] && [ "$other" -lt $OTHER_OK ]; then
			limits $TA_ILIM $TA_CC "wall charger, battery $tb, charger/usb $other (0.1 C)"; mode=ta
		elif [ $pc -eq 1 ] && [ "$tb" -lt $BAT_OK ] && [ "$other" -lt $OTHER_OK ]; then
			limits $PC_ILIM $PC_CC "PC port, battery $tb, charger/usb $other (0.1 C)"; mode=pc
		elif [ "$mode" = hot ] && [ $dcp -eq 0 ] && [ $pc -eq 0 ]; then
			mode=sboot; tried= via=
		fi
	fi
	# a line a minute, for the log
	[ $logdue -eq 1 ] && { say "$mode, BC_STATUS $bc, CC_STATUS0 $cc, battery $tb, charger $tc, usb $tu (0.1 C)"; t=0; }
	sleep 3
done
