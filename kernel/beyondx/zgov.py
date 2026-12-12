#!/usr/bin/env python3
"""zgov: a small CPU frequency governor for the Galaxy S10 5G, in user space.

  zgov                 run: every PERIOD s, each cluster to the lowest fvmap
                       level that covers its busiest core's load
  zgov once            one pass, print what it would ask for and why

There is no cpufreq driver yet, so zcpu.service used to put the clusters at
fixed 1950 / 2210 / 2340 MHz for good: at the voltage those levels take, the
phone ran warm and drained its battery doing nothing (2026-10-18: off the
cable it got hot and went flat). zgov asks the APM (zacpm's DVFS: FREQ_REQ to
an fvmap level, the APM picks the voltage) for what the load needs, like
schedutil: next = 1.25 * current * busy, up at once, down only after DOWN_HOLD
quiet passes. Floors are the stock DT cpufreq min-freq (442 / 507 / 520 MHz),
caps the old zcpu levels. zthermal and zgpu keep guarding heat.

Input boost: a touch (any event from a touchscreen, an evdev device with
ABS_MT_POSITION_X) puts every cluster at its cap at once and keeps it there
for BOOST s after the last event; then the load decides again (down after
DOWN_HOLD as always). Load alone left the big clusters at 650/520 MHz through
a flick in Nullgram: a frame's work comes in bursts, too late at that clock,
yet under 80 % of a 250 ms pass (2026-11-03: glide time lost ~2470 ms under
zgov, ~1110 ms with the clusters fixed at the caps). A process can ask the
same through the datagram socket BOOST_SOCK (anyone may send; the payload, if
a number, is the boost in ms, up to BOOST_MAX): for touches that do not come
through evdev (ztmetro.ctl's) or work a touch does not start.

Screen off: the touchscreens are inhibited (the input core closes them:
s6sy761 SENSE_OFF) and their events boost nothing. In a pocket the dark glass
kept reporting touches and every one put the clusters at their caps
(2026-11-11: ~510 mA screen off against ~400 with the glass inhibited). The
screen is the DSI connector's DPMS, read each pass; at start and on the way
out the touchscreens are opened again, so a zgov that dies leaves no dead glass.

Deep idle with the screen off (only while SICD_SWITCH exists): SICD_DELAY s
after the screen goes off, zrn-cpuidle-bx gets its stock lpm_init groups (once
per boot), CPD of cores 6-7 and SICD with no try limit; at screen on (and on
the way out) cpd and sicd go back off. The module's display guard switches
SICD off by itself the moment DECON scans out a new buffer, before zgov sees
the DPMS change (2026-11-12 09:38: SICD across a screen-on hung the phone).
Without the guard zgov leaves SICD alone. 15 min of this by hand
(scripts/zsicd-watch.sh, 2026-11-12 10:23): no hang, 6869 entries, ~345 mA.

Added for OmonullOS, October 2026. Writes nothing but CPU DVFS requests
(the owner's «ha» for those, 2026-10-17; the input boost, 2026-11-03), the
touchscreens' input inhibited flag (2026-11-11) and, behind SICD_SWITCH,
zrn-cpuidle-bx's lpm/cpd/tries/sicd parameters (2026-11-12).
Modified for OmonullOS, December 2026: stock-aligned thermal caps for all
three clusters (read-only TMU + zthermal.hot fallback), lighter per-cluster
touch boost (1456/1690/1820 MHz) / DOWN_HOLD, and optional /etc/zgov.env.
"""

import importlib.machinery
import importlib.util
import mmap
import os
import select
import signal
import socket
import sys
import time


def load_env_file(path="/etc/zgov.env"):
    """Load optional KEY=VALUE overrides without clobbering existing env vars."""
    try:
        with open(path) as f:
            for raw in f:
                line = raw.strip()
                if not line or line.startswith("#") or "=" not in line:
                    continue
                k, v = line.split("=", 1)
                k = k.strip()
                v = v.strip().strip('"').strip("'")
                if k:
                    os.environ.setdefault(k, v)
    except OSError:
        pass


load_env_file()

PERIOD = 0.25
DOWN_HOLD = int(os.environ.get("ZGOV_DOWN_HOLD", "2"))	# quiet passes before a step down (0.5 s)
JUMP = 0.90		# a core this busy takes the cluster straight to its cap
BOOST = float(os.environ.get("ZGOV_BOOST", "0.5"))	# s at the boost levels after the last touch
BOOST_MAX = 5.0		# s, the most a BOOST_SOCK datagram can ask
BOOST_SOCK = "/run/zgov.boost"
ZGPU_PIDFILE = "/run/zgpu.pid"	# woken via SIGUSR1 on screen-on and touch
ZGPU_WAKE_MIN = 0.4	# s between touch wake signals to zgpu
HOT = "/run/zthermal.hot"	# zthermal at its HARD level: the big clusters at their floor
BIG = ("cpucl1", "cpucl2")
ABS_MT_POSITION_X = 0x35
SICD_SWITCH = "/etc/zgov-sicd"	# deep idle with the screen off only while this exists
SICD_DELAY = 3.0	# s of screen off before SICD
IDLE_P = "/sys/module/zrn_cpuidle_bx/parameters/"
LPM_GROUPS = (64, 32, 16, 1, 2)	# stock lpm_init, one group per write (= 115)
CLUSTERS = {		# domain: (cpus, floor MHz, cap MHz)
    "cpucl0": ((0, 1, 2, 3), 442, 1950),
    "cpucl1": ((4, 5), 520, 2210),
    "cpucl2": ((6, 7), 520, 2340),
}
# Per-cluster touch boost caps (ASV group 5: cl0 1456=837mV vs 1950=1062mV,
# cl1 1690=756mV vs 2210=925mV, cl2 1820=731mV vs 2340=862mV). Real CPU load
# (pick(busy)) still reaches full caps (1950/2210/2340 MHz) when cool.
BOOST_CAPS = {
    "cpucl0": int(os.environ.get("ZGOV_CL0_BOOST", "1456")),
    "cpucl1": int(os.environ.get("ZGOV_CL1_BOOST", "1690")),
    "cpucl2": int(os.environ.get("ZGOV_CL2_BOOST", "1820")),
}
# Stock-aligned thermal caps per cluster, polled read-only from TMU 0x10090000
# once every TMU_STRIDE passes: (hard_c, hard_clear, hard_mhz), (soft_c, soft_clear, soft_mhz), hard_on_hot.
TMU_BASE = 0x10090000
TMU_SENSORS = 11
TMU_STRIDE = 4		# 4 * 0.25 s = 1.0 s
THERMAL_CAPS = {
    "cpucl0": ((85, 81, 1157), (75, 71, 1456), True),
    "cpucl1": ((78, 74, 1508), (70, 66, 1898), False),
    "cpucl2": ((78, 74, 1456), (70, 66, 1976), False),
}


def load_zacpm():
    for path in ("/usr/local/bin/zacpm", __file__.rsplit("/", 1)[0] + "/zacpm.py"):
        try:
            loader = importlib.machinery.SourceFileLoader("zacpm", path)
            spec = importlib.util.spec_from_loader("zacpm", loader)
            mod = importlib.util.module_from_spec(spec)
            loader.exec_module(mod)
            return mod
        except FileNotFoundError:
            continue
    raise SystemExit("zgov: zacpm not found")


def cpu_times():
    """{cpu: (busy, total)} jiffies from /proc/stat."""
    out = {}
    with open("/proc/stat") as f:
        for line in f:
            if not line.startswith("cpu") or line[3] == " ":
                continue
            p = line.split()
            v = [int(x) for x in p[1:9]]
            idle = v[3] + v[4]
            out[int(p[0][3:])] = (sum(v) - idle, sum(v))
    return out


def say(msg):
    try:
        with open("/dev/kmsg", "w") as k:
            k.write("zboot| gov: %s\n" % msg)
    except OSError:
        pass


def touchscreens():
    """Open fds of the evdev touchscreens (ABS_MT_POSITION_X in their abs bits)."""
    fds = []
    base = "/sys/class/input"
    for ev in sorted(os.listdir(base)) if os.path.isdir(base) else ():
        if not ev.startswith("event"):
            continue
        try:
            with open("%s/%s/device/capabilities/abs" % (base, ev)) as f:
                words = f.read().split()	# hex longs, the highest first
            bits = 0
            for w in words:
                bits = (bits << 64) | int(w, 16)
            if bits >> ABS_MT_POSITION_X & 1:
                fds.append(os.open("/dev/input/" + ev, os.O_RDONLY | os.O_NONBLOCK))
        except (OSError, ValueError):
            continue
    return fds


def screen_on():
    """The DSI panel's DPMS state from sysfs; on when it cannot be read."""
    base = "/sys/class/drm"
    try:
        for d in os.listdir(base):
            if "-DSI-" in d:
                with open("%s/%s/dpms" % (base, d)) as f:
                    return f.read().strip() != "Off"
    except OSError:
        pass
    return True


def wake_zgpu():
    """Signal zgpu to leave idle/idle_on immediately so MIF/INT/G3D do not lag."""
    try:
        with open(ZGPU_PIDFILE) as f:
            pid = int(f.read().strip())
        if pid > 1:
            os.kill(pid, signal.SIGUSR1)
    except (OSError, ValueError):
        pass


def touch_inhibit(fds, off):
    """Inhibit (sense off) or reopen each touchscreen behind these evdev fds."""
    for fd in fds:
        try:
            ev = os.path.basename(os.readlink("/proc/self/fd/%d" % fd))
            with open("/sys/class/input/%s/device/inhibited" % ev, "w") as f:
                f.write("1" if off else "0")
        except OSError as e:
            say("touch inhibit %d: %s" % (off, e))


def boost_socket():
    try:
        os.unlink(BOOST_SOCK)
    except FileNotFoundError:
        pass
    try:
        s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
        s.bind(BOOST_SOCK)
        os.chmod(BOOST_SOCK, 0o666)
        s.setblocking(False)
        return s
    except OSError as e:
        say("%s: %s (no boost by socket)" % (BOOST_SOCK, e))
        return None


def idle_param(name, value=None):
    """Read (value None) or write one zrn-cpuidle-bx parameter; None on error."""
    try:
        if value is None:
            with open(IDLE_P + name) as f:
                return f.read().strip()
        with open(IDLE_P + name, "w") as f:
            f.write(str(value))
        return True
    except OSError as e:
        if value is not None:
            say("idle %s=%s: %s" % (name, value, e))
        return None


def deep_idle(on):
    """CPD of cores 6-7 + SICD on (screen off) or off. True if it is now on."""
    if not on:
        if idle_param("sicd") == "Y" or idle_param("cpd") not in (None, "0"):
            idle_param("sicd", 0)
            idle_param("cpd", 0)
            say("deep idle off: sicd %s/%s, disp_blocked %s" % (
                idle_param("attempts"), idle_param("entries"), idle_param("disp_blocked")))
        return False
    if not os.path.exists(SICD_SWITCH) or idle_param("disp_guard") != "Y":
        return False
    try:
        lpm = int(idle_param("lpm") or 0)
    except ValueError:
        lpm = 0
    for g in LPM_GROUPS:
        if not lpm & g and not idle_param("lpm", g):
            return False
    os.sync()	# a hang here should not cost the logs
    if not (idle_param("cpd", 2) and idle_param("tries", 0) and idle_param("sicd", 1)):
        idle_param("cpd", 0)
        return False
    say("deep idle on: lpm %s, cpd 2, sicd %s" % (idle_param("lpm"), idle_param("sicd")))
    return True


class Tmu:
    """Read-only Exynos 9820 TMU (0x10090000, sensors 0..10), same formula as zthermal."""

    def __init__(self):
        self.fd = self.m = self.w = None
        try:
            self.fd = os.open("/dev/mem", os.O_RDONLY | os.O_SYNC)
            self.m = mmap.mmap(self.fd, 0x1000, mmap.MAP_SHARED,
                               mmap.PROT_READ, offset=TMU_BASE)
            self.w = memoryview(self.m).cast("I")
            self.two = (self.w[0] >> 23) & 1
            self.cal = []
            for s in range(TMU_SENSORS):
                t = self.w[s]
                self.cal.append((t & 0x1ff, (t >> 9) & 0x1ff))
        except OSError:
            self.close()

    def hottest(self):
        if self.w is None:
            return None
        mx = -100
        for s in range(TMU_SENSORS):
            if s % 2 == 0:
                word = self.w[(0x84 + 2 * s) // 4]
            code = (word >> (16 * (s % 2))) & 0x1ff
            a, b = self.cal[s]
            if self.two == 1 and b > a:
                v = (code - a) * 60 // (b - a) + 25
            else:
                v = code - a + 25
            if v > mx:
                mx = v
        return mx

    def close(self):
        if self.w is not None:
            self.w.release()
            self.w = None
        if self.m is not None:
            self.m.close()
            self.m = None
        if self.fd is not None:
            os.close(self.fd)
            self.fd = None


def cluster_thermal_cap(name, prev_cap, temp, hot):
    """Hysteresis thermal cap (MHz) for a cluster, or None when cool."""
    spec = THERMAL_CAPS.get(name)
    if spec is None:
        return None
    (hc, hclr, hmhz), (sc, sclr, smhz), hard_on_hot = spec
    if (hard_on_hot and hot) or (temp is not None and temp >= hc):
        return hmhz
    if temp is None:
        return None
    if prev_cap == hmhz:
        return hmhz if temp >= hclr else (smhz if temp >= sclr else None)
    if temp >= sc:
        return smhz
    if prev_cap == smhz and temp >= sclr:
        return smhz
    return None


class Cluster:
    def __init__(self, name, cpus, floor, cap, table, boost_cap=None):
        self.name, self.cpus = name, cpus
        self.levels = sorted(r // 1000 for r, _ in table if floor <= r // 1000 <= cap)
        if not self.levels:
            raise SystemExit("zgov: %s has no fvmap level in %d..%d MHz" % (name, floor, cap))
        self.boost_mhz = self.cap_to(boost_cap) if boost_cap else self.levels[-1]
        self.cur, self.quiet = None, 0

    def cap_to(self, limit):
        """Highest fvmap level <= limit (or floor if all levels exceed limit)."""
        best = self.levels[0]
        for mhz in self.levels:
            if mhz <= limit:
                best = mhz
        return best

    def pick(self, busy):
        """The level for this load (busy 0..1 of the busiest core)."""
        cur = self.cur or self.levels[-1]
        if busy >= JUMP:
            return self.levels[-1]
        want = 1.25 * cur * busy
        for mhz in self.levels:
            if mhz >= want:
                return mhz
        return self.levels[-1]


def main(argv):
    once = argv[1:] == ["once"]
    if argv[1:] and not once:
        print(__doc__.split("\n\n")[0])
        return 2
    z = load_zacpm()
    fv = z.fvmap(z.Acpm())
    apm = z.Acpm(z.DVFS_CHANNEL)
    cl = [Cluster(n, c, lo, hi, fv[n][1], BOOST_CAPS.get(n))
          for n, (c, lo, hi) in CLUSTERS.items()]
    tmu = Tmu()

    def request(c, mhz):
        r = apm.call([z.DVFS_DOMAINS.index(c.name), mhz * 1000, z.FREQ_REQ, 0])
        if r is None:
            say("%s %d MHz: no answer from the APM" % (c.name, mhz))
            return False
        c.cur = mhz
        return True

    prev = cpu_times()
    touch, sock, boost_until = [], None, 0.0
    last_zgpu_wake = 0.0
    lit = None		# the screen as last seen: None until the first pass
    dark_since = None	# screen off since (monotonic), until deep idle goes on
    was_hot = False	# $HOT as last seen
    t_caps = {c.name: None for c in cl}	# per-cluster thermal cap (MHz) or None
    temp = tmu.hottest()
    tmu_tick = 0
    if not once:
        for c in cl:	# start low; load brings it up within one pass
            request(c, c.levels[0])
        touch, sock = touchscreens(), boost_socket()
        touch_inhibit(touch, False)	# a zgov before us may have died with them off
        signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))
        say("running: %s; boost %.2f s (%s MHz), hold %d, tmu=%s (%d touchscreen(s)%s)" % (
            ", ".join("%s %d..%d MHz" % (c.name, c.levels[0], c.levels[-1]) for c in cl),
            BOOST, "/".join(str(c.boost_mhz) for c in cl), DOWN_HOLD,
            "%dC" % temp if temp is not None else "off",
            len(touch), ", " + BOOST_SOCK if sock else ""))
    t = time.monotonic()
    next_pass, rescan = t + PERIOD, t + 10
    try:
        while True:
            fds = touch + ([sock] if sock else [])
            wait = max(0.0, next_pass - time.monotonic())
            if fds:
                ready = select.select(fds, [], [], wait)[0]
            else:
                time.sleep(wait)
                ready = []
            t = time.monotonic()
            for r in ready:
                want = BOOST
                if r is sock:
                    try:
                        data = sock.recv(64).strip()
                        if data:
                            want = min(max(float(data) / 1000, 0.0), BOOST_MAX)
                    except OSError:
                        continue
                    except ValueError:
                        pass
                else:
                    try:
                        while os.read(r, 4096):	# events: their content does not matter
                            pass
                        raise OSError("gone")	# EOF
                    except BlockingIOError:
                        pass
                    except OSError:
                        touch.remove(r)
                        os.close(r)
                        continue
                    if lit is False:
                        continue	# the dark glass (and its release on inhibit)
                boost_until = max(boost_until, t + want)
            boosted = t < boost_until
            if ready and boosted:	# at once, not at the next pass
                if not once and t - last_zgpu_wake >= ZGPU_WAKE_MIN:
                    wake_zgpu()
                    last_zgpu_wake = t
                hot = os.path.exists(HOT)
                for c in cl:
                    if hot and c.name in BIG:
                        continue
                    target = c.boost_mhz
                    cap = cluster_thermal_cap(c.name, t_caps[c.name], temp, hot)
                    if cap is not None:
                        target = min(target, c.cap_to(cap))
                    if c.cur is None or c.cur < target:
                        c.quiet = 0
                        request(c, target)
            if not touch and not once and t >= rescan:	# the touch driver came up after us
                touch, rescan = touchscreens(), t + 10
                if touch:
                    say("%d touchscreen(s) now" % len(touch))
                    lit = None	# set them as the screen is at the next pass
            if t < next_pass:
                continue
            next_pass += PERIOD
            if next_pass <= t:	# fell behind (an APM call stalled): start the passes anew
                next_pass = t + PERIOD
            lit_now = screen_on() if not once else lit
            if lit_now != lit:
                lit = lit_now
                if lit and not once:
                    wake_zgpu()
                    last_zgpu_wake = t
                    deep_idle(False)
                touch_inhibit(touch, not lit)
                dark_since = None if lit else t
            if dark_since is not None and t - dark_since >= SICD_DELAY:
                dark_since = None
                deep_idle(True)
            now = cpu_times()
            hot = os.path.exists(HOT)
            if tmu_tick == 0:
                temp = tmu.hottest()
            tmu_tick = (tmu_tick + 1) % TMU_STRIDE
            for c in cl:
                new_cap = cluster_thermal_cap(c.name, t_caps[c.name], temp, hot)
                if new_cap != t_caps[c.name] and not once:
                    t_caps[c.name] = new_cap
                    if new_cap is None:
                        say("%s thermal cap cleared (%s)" % (
                            c.name, "%d C" % temp if temp is not None else "hot gone"))
                    else:
                        say("%s thermal cap %d MHz (%s)" % (
                            c.name, new_cap, "%d C" % temp if temp is not None else "hot"))
                else:
                    t_caps[c.name] = new_cap
            if hot != was_hot and not once:
                was_hot = hot
                say("hot: cpucl1/cpucl2 at their floor" if hot else "cool again: cpucl1/cpucl2 free")
            for c in cl:
                busy = 0.0
                for cpu in c.cpus:
                    if cpu in now and cpu in prev:
                        db, dt = now[cpu][0] - prev[cpu][0], now[cpu][1] - prev[cpu][1]
                        if dt > 0:
                            busy = max(busy, db / dt)
                mhz = max(c.boost_mhz, c.pick(busy)) if boosted else c.pick(busy)
                force_drop = False
                cap = t_caps[c.name]
                if hot and c.name in BIG:
                    mhz = c.levels[0]
                    force_drop = True
                elif cap is not None:
                    capped = c.cap_to(cap)
                    if mhz > capped:
                        mhz = capped
                    if c.cur is not None and c.cur > capped:
                        force_drop = True
                if once:
                    extra = " cap %d" % cap if cap else ""
                    print("%s busy %3.0f%% -> %d MHz%s (levels %s)" % (
                        c.name, 100 * busy, mhz, extra, " ".join(map(str, c.levels))))
                    continue
                if force_drop and c.cur != mhz:	# at once, no DOWN_HOLD
                    c.quiet = 0
                    request(c, mhz)
                    continue
                if c.cur is None or mhz > c.cur:
                    c.quiet = 0
                    request(c, mhz)
                elif mhz < c.cur:
                    c.quiet += 1
                    if c.quiet >= DOWN_HOLD:
                        c.quiet = 0
                        request(c, mhz)
                else:
                    c.quiet = 0
            if once:
                return 0
            prev = now
    finally:
        tmu.close()


def run(argv):
    try:
        return main(argv)
    finally:	# whatever ends us, the glass works again
        if argv[1:] != ["once"]:
            touch_inhibit(touchscreens(), False)
            deep_idle(False)


if __name__ == "__main__":
    sys.exit(run(sys.argv))
