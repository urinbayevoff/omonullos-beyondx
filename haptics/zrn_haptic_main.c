// SPDX-License-Identifier: GPL-2.0
/*
 * The Galaxy S9's vibration motor under mainline, as a rumble input device.
 *
 * The motor is a linear resonant actuator driven by the MAX77705's motor
 * driver, which takes a PWM from the SoC and divides it by 128: 20.48 kHz in,
 * the motor's 160 Hz out. The power chip's core driver (MFD_MAX77705) already
 * makes a "max77705-haptic" platform device; mainline's own driver for it
 * (max77693-haptic) wants a PWM and a regulator from a device tree that
 * describes neither here (there is no PWM controller in ours), so this one
 * does the little there is to do by itself, from the stock tree's values
 * (stock/twrp-live.dts: haptic, vib-pwm, motor-boost-en):
 *
 *  - the PWM is the SoC's timer 1 (0x10510000), out on gpp3-1 (function 2);
 *    its clock is the 26 MHz oscillator (the boot loader leaves a prescaler
 *    of 26 there), so 1270 counts are the stock period of 48828 ns;
 *  - the motor's supply is a boost switched on by gpg1-7;
 *  - MCONFIG (0x10) = 0x82: LRA, PWM divided by 128; bit 6 runs the motor;
 *    MAINCTRL1 (0x02) bit 7 is the driver's bias.
 *
 * The stock duty is 70 % of the period; a rumble's strength scales it.
 *
 * Timing and shape (v2). The first version ran on the kernel's ff-memless,
 * which times a pulse in jiffies (4 ms at HZ=250) from a timer and starts the
 * motor from an ordinary work item: a 7 ms key tick came out 4 to 16 ms long
 * and the motor, a mass on a spring, was still ringing 30 ms after it. This
 * version plays a pulse itself, from one hard hrtimer that only touches the
 * timer's registers, in three parts the way the stock driver's "haptic
 * engine" does (stock drivers/motor/sec_haptic.c, max77705_haptic.c):
 *
 *  - overdrive: the first od_ms at od_boost % of the strength, to bring the
 *    mass up to speed (stock's overdrive_ratio is 95 against 70 normal);
 *  - sustain: the strength asked for, until the pulse's length is up;
 *  - brake: a negative intensity in stock's terms, the duty mirrored about
 *    one half so that the drive opposes the motion, for brake_ms.
 *
 * The chip stays enabled (MCONFIG bit 6) for idle_ms after a pulse so that the
 * next one is started without an I2C transaction. A pulse is a rumble effect
 * whose replay.length is its length in ms; the strength is the larger of its
 * two magnitudes. Playing it again restarts it; stopping it brakes at once.
 * The five knobs are module parameters, writable under /sys/module, and
 * /sys/bus/platform/devices/.../stats tells how long each pulse really was.
 */
#include <linux/delay.h>
#include <linux/hrtimer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/io.h>
#include <linux/kthread.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/sched.h>
#include <linux/spinlock.h>

#ifdef ZH_DEV
#define ZH_DRIVER	"zrn-haptic-dev"	/* a second driver, to try a build beside the loaded one */
#else
#define ZH_DRIVER	"zrn-haptic"
#endif

#define CMU_PERIC0_BASE	0x10400000
#define CMU_PWM_GATE	0x2020	/* CLK_CON_GAT_GOUT_BLK_PERIC0_UID_PWM_IPCLKPORT_I_PCLK_S0 */
#define CMU_PWM_QCH	0x3014	/* QCH_CON_PWM_QCH */
#define CMU_GATE_CG_VAL	BIT(21)
#define CMU_GATE_HWACG	BIT(28)
#define CMU_QCH_ENABLE	BIT(0)

#define OSCCLK_HZ		26000000ULL

#define PWM_BASE	0x10510000
#define TCFG0		0x00
#define TCFG1		0x04
#define TCON		0x08
#define TCNTB1		0x18
#define TCMPB1		0x1c
#define TCON_T1_START	BIT(8)
#define TCON_T1_MANUAL	BIT(9)
#define TCON_T1_INVERT	BIT(10)
#define TCON_T1_RELOAD	BIT(11)
#define PERIOD_COUNTS_S9 1270	/* 26 MHz / 1270 = 20.47 kHz; / 128 = 160 Hz */
/* S10 5G (dtbo08 haptic,period = 0x9896 = 39062 ns): 26 MHz / 1016 = 25.59 kHz
 * (ultrasonic, zero audible whine) -> / 128 = 200 Hz LRA (confirmed by owner). */
#define PERIOD_COUNTS_BX 1016
#define DUTY_OD_PERCENT	95	/* stock overdrive ratio */

#define PINS_BASE	0x10430000
#define GPP3		0x060
#define GPG1		0x0a0
#define PIN_CON		0x00
#define PIN_DAT		0x04
#define PIN_PUD		0x08
#define PIN_CON_PDN	0x10
#define PIN_PUD_PDN	0x14

#define MAX77705_BUS	0
#define MAX77705_ADDR	0x66
#define REG_PMICID1	0x00
#define REG_MAINCTRL1	0x02
#define MAINCTRL1_BIASEN BIT(7)
#define REG_MCONFIG	0x10
#define MCONFIG_LRA_DIV128 0x82
#define MCONFIG_MEN	BIT(6)

#define MAG_MAX		0xffff
#define LOG_N		8

static unsigned int duty_pct = 75;	/* stock normal duty ceiling (55..95) */
static unsigned int od_ms = 8;		/* overdrive at the start of a pulse */
static unsigned int od_boost = 150;	/* percent of the pulse's strength, at most full */
static unsigned int brake_ms = 10;	/* reverse drive after it; 0 for none */
static unsigned int brake_pct = 70;	/* percent of the pulse's strength (at most) */
static unsigned int idle_ms = 50;	/* the chip stays enabled this long after a pulse */
static unsigned int period_counts;	/* PWM TCNTB1 counts (0 = board default: S9 1270, S10 5G 1016) */
module_param(duty_pct, uint, 0644);
module_param(od_ms, uint, 0644);
module_param(od_boost, uint, 0644);
module_param(brake_ms, uint, 0644);
module_param(brake_pct, uint, 0644);
module_param(idle_ms, uint, 0644);
module_param(period_counts, uint, 0644);
MODULE_PARM_DESC(duty_pct, "normal sustain/brake duty ceiling, percent (stock 75, overdrive 95)");
MODULE_PARM_DESC(od_ms, "overdrive time at a pulse's start, ms");
MODULE_PARM_DESC(od_boost, "overdrive strength, percent of the pulse's");
MODULE_PARM_DESC(brake_ms, "braking time after a pulse, ms (0: none)");
MODULE_PARM_DESC(brake_pct, "braking strength, percent of the pulse's");
MODULE_PARM_DESC(idle_ms, "time the motor chip stays enabled after a pulse, ms");
MODULE_PARM_DESC(period_counts, "PWM timer1 period counts @ 26 MHz (0: S9=1270/160Hz, S10=1016/200Hz)");

enum zh_phase { ZH_IDLE, ZH_OD, ZH_SUSTAIN, ZH_BRAKE };

struct zh_log {
	u32 req_ms, od_us, drive_us, brake_us;
	s64 latency_us;
	s64 total_us;		/* first drive to the end of the brake */
	u32 mag;
};

struct zrn_haptic {
	struct device *dev;
	struct regmap *regmap;		/* S9 MFD path */
	struct i2c_adapter *adap;	/* S10 5G direct i2c_transfer path (0x66 left unbound) */
	void __iomem *pwm, *pins;
	struct input_dev *input;

	struct kthread_worker *worker;
	struct kthread_work start_work;
	struct kthread_delayed_work off_work;
	struct hrtimer timer;
	raw_spinlock_t lock;		/* the fields below; taken in hard irq */
	enum zh_phase phase;
	bool chip_on;			/* MCONFIG's MEN is set */
	bool start_queued;
	u32 mag, od_mag, brake_mag;	/* 0..MAG_MAX */
	u32 req_ms;
	u32 t_od, t_sus, t_brake;	/* us */
	u32 auto_period;		/* period counts computed from CMU clock */
	u64 pwm_clk_hz;			/* measured PWM input clock (Hz) */
	ktime_t phase_end, requested, started, idle_since;
	struct zh_log log[LOG_N];
	unsigned int log_n;
	unsigned long pulses;
};

static const struct regmap_config zrn_haptic_regmap = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0xff,
};

static struct platform_device *own_pdev;

static int zh_reg_read(struct zrn_haptic *h, u8 reg, unsigned int *val)
{
	u8 buf = 0;
	struct i2c_msg msgs[2] = {
		{ .addr = MAX77705_ADDR, .flags = 0, .len = 1, .buf = &reg },
		{ .addr = MAX77705_ADDR, .flags = I2C_M_RD, .len = 1, .buf = &buf },
	};
	int ret;

	if (h->regmap)
		return regmap_read(h->regmap, reg, val);
	ret = i2c_transfer(h->adap, msgs, 2);
	if (ret < 0)
		return ret;
	if (ret != 2)
		return -EIO;
	*val = buf;
	return 0;
}

static int zh_reg_write(struct zrn_haptic *h, u8 reg, u8 val)
{
	u8 buf[2] = { reg, val };
	struct i2c_msg msg = {
		.addr = MAX77705_ADDR, .flags = 0, .len = 2, .buf = buf,
	};
	int ret;

	if (h->regmap)
		return regmap_write(h->regmap, reg, val);
	ret = i2c_transfer(h->adap, &msg, 1);
	if (ret < 0)
		return ret;
	return ret == 1 ? 0 : -EIO;
}

static int zh_reg_update_bits(struct zrn_haptic *h, u8 reg, u8 mask, u8 val)
{
	unsigned int cur = 0;
	u8 next;
	int ret;

	if (h->regmap)
		return regmap_update_bits(h->regmap, reg, mask, val);
	ret = zh_reg_read(h, reg, &cur);
	if (ret)
		return ret;
	next = ((u8)cur & ~mask) | (val & mask);
	if (next == (u8)cur)
		return 0;
	return zh_reg_write(h, reg, next);
}

static u32 zrn_haptic_period(const struct zrn_haptic *h)
{
	u32 p = READ_ONCE(period_counts);

	if (!p)
		p = h->auto_period ? h->auto_period : PERIOD_COUNTS_S9;
	return clamp(p, 200U, 20000U);
}

/* level: -MAG_MAX..MAG_MAX. Zero is a half duty, where the chip is still; a
 * negative level is the same distance from a half on the other side, which
 * drives the motor the other way. max_pct caps the swing (stock: 75 normal,
 * 95 overdrive). */
static void zrn_haptic_pwm(struct zrn_haptic *h, int level, unsigned int max_pct)
{
	u32 tcon = readl(h->pwm + TCON) & ~(TCON_T1_START | TCON_T1_MANUAL | TCON_T1_RELOAD);
	u32 period = zrn_haptic_period(h);
	u32 half = period / 2;
	u32 pct = clamp(max_pct, 55U, 95U);
	u32 span = period * pct / 100 - half;
	u32 duty;

	/* as pwm-samsung does it: the count, and where the output changes; with
	 * the inverter on, the time below the compare value is the high time.
	 * The chip divides this PWM by 128 for the motor's ~160 Hz and takes its
	 * strength from how far the duty is from one half. */
	if (level >= 0)
		duty = half + span * (u32)min(level, MAG_MAX) / MAG_MAX;
	else
		duty = half - span * (u32)min(-level, MAG_MAX) / MAG_MAX;
	writel(readl(h->pwm + TCFG0) & ~0xffU, h->pwm + TCFG0);	/* timers 0 and 1: no prescaler */
	writel(readl(h->pwm + TCFG1) & ~0xf0U, h->pwm + TCFG1);	/* timer 1: no divider */
	writel(period - 1, h->pwm + TCNTB1);
	writel(period - 1 - duty, h->pwm + TCMPB1);
	writel(tcon | TCON_T1_INVERT | TCON_T1_MANUAL, h->pwm + TCON);
	writel(tcon | TCON_T1_INVERT | TCON_T1_RELOAD | TCON_T1_START, h->pwm + TCON);
}

static void zrn_haptic_pwm_off(struct zrn_haptic *h)
{
	u32 tcon = readl(h->pwm + TCON) & ~(TCON_T1_START | TCON_T1_MANUAL | TCON_T1_RELOAD);

	writel(tcon | TCON_T1_INVERT, h->pwm + TCON);	/* stopped, the output low */
}

/* gpg1-7: motor boost (output high only while active, low when idle and in
 * SYS_SLEEP: CON_PDN 0, PUD_PDN 0, stock fragment@9 motor-boost-en-sleep);
 * gpp3-1: timer 1 TOUT_1 while active, pulled-down input when idle. */
static void zrn_haptic_pins_setup(struct zrn_haptic *h, bool on)
{
	u32 v;

	v = readl(h->pins + GPG1 + PIN_DAT);
	if (on)
		v |= BIT(7);
	else
		v &= ~BIT(7);
	writel(v, h->pins + GPG1 + PIN_DAT);
	v = readl(h->pins + GPG1 + PIN_CON);
	writel((v & ~(0xfU << 28)) | (1U << 28), h->pins + GPG1 + PIN_CON);
	writel(readl(h->pins + GPG1 + PIN_CON_PDN) & ~(0x3U << 14), h->pins + GPG1 + PIN_CON_PDN);
	writel(readl(h->pins + GPG1 + PIN_PUD_PDN) & ~(0xfU << 28), h->pins + GPG1 + PIN_PUD_PDN);

	v = readl(h->pins + GPP3 + PIN_PUD);
	writel((v & ~(0xfU << 4)) | (1U << 4), h->pins + GPP3 + PIN_PUD);	/* pulled down */
	v = readl(h->pins + GPP3 + PIN_CON);
	writel((v & ~(0xfU << 4)) | (on ? (2U << 4) : 0U), h->pins + GPP3 + PIN_CON);
}

static void zh_arm(struct zrn_haptic *h, u32 us)
{
	h->phase_end = ktime_add_us(ktime_get(), us);
	hrtimer_start(&h->timer, ns_to_ktime(us * 1000ULL), HRTIMER_MODE_REL_HARD);
}

static void zh_finish_log(struct zrn_haptic *h, ktime_t now)
{
	struct zh_log *l = &h->log[(h->log_n - 1) % LOG_N];

	l->total_us = ktime_us_delta(now, h->started);
}

/* hrtimer, hard irq: the next part of the pulse, or the end of it */
static enum hrtimer_restart zh_timer(struct hrtimer *t)
{
	struct zrn_haptic *h = container_of(t, struct zrn_haptic, timer);
	ktime_t now = ktime_get();
	unsigned long flags;

	raw_spin_lock_irqsave(&h->lock, flags);
	if (h->phase == ZH_IDLE || ktime_before(now, h->phase_end))
		goto out;	/* a pulse started again meanwhile: its own timer is queued */
	switch (h->phase) {
	case ZH_OD:
		if (h->t_sus) {
			h->phase = ZH_SUSTAIN;
			zrn_haptic_pwm(h, h->mag, duty_pct);
			zh_arm(h, h->t_sus);
			break;
		}
		fallthrough;
	case ZH_SUSTAIN:
		if (h->t_brake) {
			h->phase = ZH_BRAKE;
			zrn_haptic_pwm(h, -(int)h->brake_mag, duty_pct);
			zh_arm(h, h->t_brake);
			break;
		}
		fallthrough;
	default:
		h->phase = ZH_IDLE;
		zrn_haptic_pwm(h, 0, duty_pct);
		zh_finish_log(h, now);
		h->idle_since = now;
		kthread_queue_delayed_work(h->worker, &h->off_work, msecs_to_jiffies(idle_ms));
	}
out:
	raw_spin_unlock_irqrestore(&h->lock, flags);
	return HRTIMER_NORESTART;
}

/* with h->lock held and the chip enabled: drive the planned pulse */
static void zh_begin(struct zrn_haptic *h)
{
	struct zh_log *l = &h->log[h->log_n % LOG_N];
	ktime_t now = ktime_get();

	h->pulses++;
	h->log_n++;
	h->started = now;
	l->req_ms = h->req_ms;
	l->od_us = h->t_od;
	l->drive_us = h->t_sus;
	l->brake_us = h->t_brake;
	l->mag = h->mag;
	l->latency_us = ktime_us_delta(now, h->requested);
	l->total_us = 0;
	if (h->t_od) {
		h->phase = ZH_OD;
		zrn_haptic_pwm(h, h->od_mag, DUTY_OD_PERCENT);
		zh_arm(h, h->t_od);
	} else {
		h->phase = ZH_SUSTAIN;
		zrn_haptic_pwm(h, h->mag, duty_pct);
		zh_arm(h, h->t_sus);
	}
}

/* what the pulse is made of: input_event_lock held, may not sleep */
static void zh_plan(struct zrn_haptic *h, u32 mag, u32 len_ms)
{
	u32 total = len_ms * 1000, od = min(od_ms * 1000, total);
	u32 boosted = min_t(u64, (u64)mag * max(od_boost, 100U) / 100, MAG_MAX);
	u32 brake = brake_ms * 1000;

	/* nothing brakes for longer than the pulse drove: a tick the mass has
	 * barely begun to follow needs only a moment of it */
	brake = min(brake, max(total / 2, 3000U));
	if (!brake_pct)
		brake = 0;
	h->req_ms = len_ms;
	h->mag = mag;
	h->od_mag = boosted;
	h->brake_mag = min_t(u64, (u64)mag * brake_pct / 100, MAG_MAX);
	h->t_od = od;
	h->t_sus = total - od;
	h->t_brake = brake;
}

/* the worker: enable the chip if it is not, then start what is planned */
static void zh_start_work(struct kthread_work *work)
{
	struct zrn_haptic *h = container_of(work, struct zrn_haptic, start_work);
	unsigned long flags;
	bool need;

	raw_spin_lock_irqsave(&h->lock, flags);
	need = !h->chip_on;
	raw_spin_unlock_irqrestore(&h->lock, flags);
	if (need) {
		zrn_haptic_pins_setup(h, true);
		zh_reg_update_bits(h, REG_MAINCTRL1, MAINCTRL1_BIASEN, MAINCTRL1_BIASEN);
		zh_reg_write(h, REG_MCONFIG, MCONFIG_LRA_DIV128 | MCONFIG_MEN);
		usleep_range(200, 400);
	}

	raw_spin_lock_irqsave(&h->lock, flags);
	h->chip_on = true;
	h->start_queued = false;
	if (h->mag)
		zh_begin(h);
	raw_spin_unlock_irqrestore(&h->lock, flags);
}

static void zh_off_work(struct kthread_work *work)
{
	struct zrn_haptic *h = container_of(work, struct zrn_haptic, off_work.work);
	unsigned long flags;
	bool off;

	raw_spin_lock_irqsave(&h->lock, flags);
	off = h->phase == ZH_IDLE && h->chip_on && !h->start_queued;
	if (off) {
		s64 left = (s64)idle_ms * 1000 - ktime_us_delta(ktime_get(), h->idle_since);

		if (left > 1000) {	/* a pulse ended since this was queued */
			kthread_queue_delayed_work(h->worker, &h->off_work, usecs_to_jiffies(left));
			off = false;
		} else {
			h->chip_on = false;
		}
	}
	raw_spin_unlock_irqrestore(&h->lock, flags);
	if (off) {
		zh_reg_write(h, REG_MCONFIG, MCONFIG_LRA_DIV128);
		zrn_haptic_pwm_off(h);
		zrn_haptic_pins_setup(h, false);
	}
}

static int zrn_haptic_upload(struct input_dev *input, struct ff_effect *effect,
			     struct ff_effect *old)
{
	return effect->type == FF_RUMBLE ? 0 : -EINVAL;
}

/* input event_lock held (irqs off): start or stop an effect */
static int zrn_haptic_playback(struct input_dev *input, int id, int value)
{
	struct zrn_haptic *h = input_get_drvdata(input);
	struct ff_effect *e = &input->ff->effects[id];
	unsigned long flags;
	u32 mag = max(e->u.rumble.strong_magnitude, e->u.rumble.weak_magnitude);
	u32 len = e->replay.length ? e->replay.length : 20;

	raw_spin_lock_irqsave(&h->lock, flags);
	if (!value) {
		/* stopped: brake now if it is running */
		if (h->phase == ZH_OD || h->phase == ZH_SUSTAIN) {
			if (h->t_brake && h->brake_mag) {
				h->phase = ZH_BRAKE;
				zrn_haptic_pwm(h, -(int)h->brake_mag, duty_pct);
				zh_arm(h, h->t_brake);
			} else {
				h->phase = ZH_IDLE;
				zrn_haptic_pwm(h, 0, duty_pct);
				h->idle_since = ktime_get();
				kthread_queue_delayed_work(h->worker, &h->off_work,
							   msecs_to_jiffies(idle_ms));
			}
		}
	} else if (mag) {
		zh_plan(h, mag, min(len, 5000U));
		h->requested = ktime_get();
		if (h->chip_on) {
			zh_begin(h);	/* already enabled: within this call */
		} else if (!h->start_queued) {
			h->start_queued = true;
			kthread_queue_work(h->worker, &h->start_work);
		}
	}
	raw_spin_unlock_irqrestore(&h->lock, flags);
	return 0;
}

static ssize_t stats_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct zrn_haptic *h = dev_get_drvdata(dev);
	unsigned long flags;
	int n = 0, i;

	raw_spin_lock_irqsave(&h->lock, flags);
	n += sysfs_emit_at(buf, n, "pulses %lu  period %u (clk %llu Hz) od_ms %u od_boost %u brake_ms %u brake_pct %u idle_ms %u\n",
			   h->pulses, zrn_haptic_period(h), h->pwm_clk_hz,
			   od_ms, od_boost, brake_ms, brake_pct, idle_ms);
	n += sysfs_emit_at(buf, n, "newest first: asked_ms mag od_us drive_us brake_us start_latency_us first_drive_to_end_us\n");
	for (i = 1; i <= LOG_N && i <= h->log_n; i++) {
		struct zh_log *l = &h->log[(h->log_n - i) % LOG_N];

		n += sysfs_emit_at(buf, n, "%u %u %u %u %u %lld %lld\n", l->req_ms, l->mag, l->od_us,
				   l->drive_us, l->brake_us, l->latency_us, l->total_us);
	}
	raw_spin_unlock_irqrestore(&h->lock, flags);
	return n;
}
static DEVICE_ATTR_RO(stats);

static void zrn_haptic_close(struct input_dev *input)
{
	/* the last one to close it leaves the motor still: flush has stopped the effects */
}

static int zrn_haptic_check_pwm_clk(struct device *dev, struct zrn_haptic *h)
{
	void __iomem *cmu = ioremap(CMU_PERIC0_BASE, 0x4000);
	u32 gate, qch;

	if (!cmu)
		return -ENOMEM;
	gate = readl(cmu + CMU_PWM_GATE);
	qch = readl(cmu + CMU_PWM_QCH);
	iounmap(cmu);
	dev_info(dev, "CMU_PERIC0 PWM gate=0x%08x qch=0x%08x\n", gate, qch);
	if (!(gate & CMU_GATE_CG_VAL) && !((gate & CMU_GATE_HWACG) && (qch & CMU_QCH_ENABLE))) {
		dev_err(dev, "CMU_PERIC0 PWM clock is gated off; refusing to touch 0x%x\n", PWM_BASE);
		return -ENODEV;
	}
	/* Timer 1 counts on OSCCLK (26 MHz, pwm_sclk); PERIC0_BUS (66.67 MHz)
	 * is the APB register bus clock only. */
	h->pwm_clk_hz = OSCCLK_HZ;
	h->auto_period = PERIOD_COUNTS_BX;
	return 0;
}

static int zrn_haptic_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct zrn_haptic *h;
	unsigned int id = 0;
	int ret;

	h = devm_kzalloc(dev, sizeof(*h), GFP_KERNEL);
	if (!h)
		return -ENOMEM;
	h->dev = dev;
	if (pdev == own_pdev) {
		ret = zrn_haptic_check_pwm_clk(dev, h);
		if (ret)
			return ret;
		h->adap = i2c_get_adapter(MAX77705_BUS);
		if (!h->adap)
			return dev_err_probe(dev, -ENODEV, "no i2c-%d adapter\n", MAX77705_BUS);
		ret = zh_reg_read(h, REG_PMICID1, &id);
		if (ret) {
			i2c_put_adapter(h->adap);
			return dev_err_probe(dev, ret, "MAX77705 @0x%02x did not answer\n",
					     MAX77705_ADDR);
		}
		dev_info(dev, "MAX77705 @i2c-%d:0x%02x id=0x%02x (unbound direct transfer)\n",
			 MAX77705_BUS, MAX77705_ADDR, id);
	} else {
		struct i2c_client *i2c = to_i2c_client(dev->parent);

		h->regmap = devm_regmap_init_i2c(i2c, &zrn_haptic_regmap);
		if (IS_ERR(h->regmap))
			return dev_err_probe(dev, PTR_ERR(h->regmap), "no regmap\n");
		h->pwm_clk_hz = OSCCLK_HZ;
		h->auto_period = PERIOD_COUNTS_S9;
	}
	h->pwm = devm_ioremap(dev, PWM_BASE, 0x100);
	h->pins = devm_ioremap(dev, PINS_BASE, 0x100);
	if (!h->pwm || !h->pins) {
		ret = -ENOMEM;
		goto err_adap;
	}
	raw_spin_lock_init(&h->lock);
	hrtimer_setup(&h->timer, zh_timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL_HARD);
	h->worker = kthread_run_worker(0, "zrn-haptic");
	if (IS_ERR(h->worker)) {
		ret = PTR_ERR(h->worker);
		goto err_adap;
	}
	sched_set_fifo(h->worker->task);	/* a pulse starts the moment it is asked for */
	kthread_init_work(&h->start_work, zh_start_work);
	kthread_init_delayed_work(&h->off_work, zh_off_work);

	zrn_haptic_pwm_off(h);
	zrn_haptic_pins_setup(h, false);

	ret = zh_reg_update_bits(h, REG_MAINCTRL1, MAINCTRL1_BIASEN, MAINCTRL1_BIASEN);
	if (!ret)
		ret = zh_reg_write(h, REG_MCONFIG, MCONFIG_LRA_DIV128);
	if (ret) {
		kthread_destroy_worker(h->worker);
		if (h->adap)
			i2c_put_adapter(h->adap);
		return dev_err_probe(dev, ret, "the power chip did not take the motor's settings\n");
	}

	h->input = devm_input_allocate_device(dev);
	if (!h->input) {
		ret = -ENOMEM;
		goto err;
	}
	h->input->name = "zrn-haptic";
	h->input->id.bustype = BUS_I2C;
	h->input->close = zrn_haptic_close;
	input_set_drvdata(h->input, h);
	input_set_capability(h->input, EV_FF, FF_RUMBLE);
	ret = input_ff_create(h->input, 16);
	if (ret)
		goto err;
	h->input->ff->upload = zrn_haptic_upload;
	h->input->ff->playback = zrn_haptic_playback;
	ret = input_register_device(h->input);
	if (ret)
		goto err;
	platform_set_drvdata(pdev, h);
	device_create_file(dev, &dev_attr_stats);
	dev_info(dev, "vibration motor ready (period %u counts @ %llu Hz -> ~%llu Hz LRA, %u %% duty / %d %% od, overdrive %u ms, brake %u ms, idle %u ms)\n",
		 zrn_haptic_period(h), h->pwm_clk_hz,
		 div_u64(h->pwm_clk_hz, (u64)zrn_haptic_period(h) * 128ULL),
		 duty_pct, DUTY_OD_PERCENT, od_ms, brake_ms, idle_ms);
	return 0;
err:
	kthread_destroy_worker(h->worker);
err_adap:
	if (h->adap)
		i2c_put_adapter(h->adap);
	return dev_err_probe(dev, ret, "no rumble device\n");
}

static void zrn_haptic_quiesce(struct zrn_haptic *h)
{
	unsigned long flags;

	hrtimer_cancel(&h->timer);
	kthread_cancel_work_sync(&h->start_work);
	kthread_cancel_delayed_work_sync(&h->off_work);
	raw_spin_lock_irqsave(&h->lock, flags);
	h->phase = ZH_IDLE;
	h->chip_on = false;
	h->start_queued = false;
	raw_spin_unlock_irqrestore(&h->lock, flags);
	zh_reg_write(h, REG_MCONFIG, MCONFIG_LRA_DIV128);
	zrn_haptic_pwm_off(h);
	zrn_haptic_pins_setup(h, false);
}

static int zrn_haptic_suspend(struct device *dev)
{
	struct zrn_haptic *h = dev_get_drvdata(dev);

	if (h)
		zrn_haptic_quiesce(h);
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(zrn_haptic_pm_ops, zrn_haptic_suspend, NULL);

static void zrn_haptic_remove(struct platform_device *pdev)
{
	struct zrn_haptic *h = platform_get_drvdata(pdev);

	device_remove_file(&pdev->dev, &dev_attr_stats);
	zrn_haptic_quiesce(h);
	kthread_destroy_worker(h->worker);
	if (h->adap)
		i2c_put_adapter(h->adap);
}

static const struct platform_device_id zrn_haptic_ids[] = {
	{ "max77705-haptic" },
	{ }
};
MODULE_DEVICE_TABLE(platform, zrn_haptic_ids);

static struct platform_driver zrn_haptic_driver = {
	.driver = {
		.name = ZH_DRIVER,
		.pm = pm_sleep_ptr(&zrn_haptic_pm_ops),
	},
	.probe = zrn_haptic_probe,
	.remove = zrn_haptic_remove,
	.id_table = zrn_haptic_ids,
};

static int __init zrn_haptic_init(void)
{
	struct device *d;
	int ret;

	/* On S9 (starlte), MFD_MAX77705 creates max77705-haptic. On S10 5G
	 * (beyondx), i2c-0 (15d60000.i2c) has no MFD client bound so charger,
	 * fuel-gauge, and zsleepd stay untouched; create a standalone platform
	 * device and talk to 0x66 via i2c_transfer without claiming 0x66. */
	d = bus_find_device_by_name(&platform_bus_type, NULL, "max77705-haptic");
	if (d) {
		put_device(d);
	} else {
		own_pdev = platform_device_register_simple("max77705-haptic",
							   PLATFORM_DEVID_NONE, NULL, 0);
		if (IS_ERR(own_pdev)) {
			ret = PTR_ERR(own_pdev);
			own_pdev = NULL;
			return ret;
		}
	}

	ret = platform_driver_register(&zrn_haptic_driver);
	if (!ret && own_pdev && !platform_get_drvdata(own_pdev)) {
		platform_driver_unregister(&zrn_haptic_driver);
		ret = -ENODEV;
	}
	if (ret) {
		platform_device_unregister(own_pdev);
		own_pdev = NULL;
	}
	return ret;
}

static void __exit zrn_haptic_exit(void)
{
	platform_driver_unregister(&zrn_haptic_driver);
	platform_device_unregister(own_pdev);
	own_pdev = NULL;
}

module_init(zrn_haptic_init);
module_exit(zrn_haptic_exit);

MODULE_DESCRIPTION("Galaxy S9 / S10 5G vibration motor (MAX77705 LRA driver, SoC timer PWM)");
MODULE_LICENSE("GPL");
