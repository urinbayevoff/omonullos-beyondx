// SPDX-License-Identifier: GPL-2.0
/*
 * DECON scanout for the Galaxy S10 5G (beyondx, Exynos 9820) under mainline.
 *
 * Added for OmonullOS, October 2026, from the S9+ port's s9p-decon.c
 * (third_party/s9plus/src/gpu/drm/s9p), the same idea on the next DPU:
 * S-Boot leaves DECON_F (0x19030000) scanning out its framebuffer at
 * 0xca000000 through DSIM0, panel configured and running (MIPI command mode,
 * hardware TE trigger: stock DT psr_mode 2, trig_mode 0). This driver adopts
 * that pipeline unchanged and owns only the IDMA scanout base address of the
 * live window and the shadow-update request that makes a new one visible at
 * the next TE edge. Window geometry, format, sizes, channel map, DSIM, panel,
 * clocks and power stay S-Boot's and are never written.
 *
 * What is different from the 9810 (docs/s10-5g/log.md, 2026-10-17):
 *  - the IDMA channels are 0x19071000 (GF0, dpp0), 72000 (GF1, dpp2),
 *    73000 (VG, dpp4), 74000 (VGS, dpp5), 75000 (VGF, dpp3), 76000 (VGRFS,
 *    dpp1): in the stock dpp nodes the first reg is the IDMA, the second the
 *    DPP (dpp_drv.c resource 0 = dma_regs);
 *  - there is no +0x800 shadow bank: the normal registers read back, and
 *    S-Boot's window 5 sits on channel 0 (CHMAP 0) with IN_BASE_ADDR_Y
 *    0xca000000, SRC/IMG_SIZE 1440x3040, IN_CON 0x02000000 (ARGB8888);
 *  - writing that base and requesting the window's shadow update moved the
 *    picture on the panel (the owner watched, zdecon-test.sh).
 *
 * A flip completes when DECON clears the window's shadow request at the TE
 * edge that latches it: that is when the new buffer is the one being read,
 * so the event goes out then and the old buffer is only handed back after.
 * No interrupt is used yet. Display off sends one black frame and then the
 * panel DCS display off (tried with the owner watching, 2026-10-17: the
 * panel goes dark and comes back clean). Sleep in / out is there but off:
 * S-Boot's panel setup (DSC, PPS and the rest of Samsung's S6E3HA9
 * init-seq) is not resent after sleep out, and without it the bottom of
 * the panel showed broken dashes until the next boot.
 *
 * The driver name is "exynos" so Mesa pairs it with Panfrost (kmsro).
 *
 * Modified for OmonullOS, December 2026: expose /sys/class/backlight/s9p-panel
 * with a 512-level CIE L*-spaced AOR table for S6E3HA9 (B1 + F7 03), guarded
 * by panel_lock and DECON hardware-trigger masking around DCS writes; add
 * opt-in command-mode PSR trigger masking between frames (psr_mask), one-shot
 * FRAME_START hardware IRQ flip wait (irq_wait), DECON/DSIM idle wait before
 * DCS packets, and read-only psr_stats diagnostics.
 */
#include <linux/aperture.h>
#include <linux/backlight.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/iopoll.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/spinlock.h>

#include <drm/clients/drm_client_setup.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_drv.h>
#include <drm/drm_fbdev_dma.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem.h>
#include <drm/drm_gem_dma_helper.h>
#include <drm/drm_gem_framebuffer_helper.h>
#include <drm/drm_modes.h>
#include <drm/drm_print.h>
#include <drm/drm_probe_helper.h>
#include <drm/drm_simple_kms_helper.h>
#include <drm/drm_vblank.h>

#define DRIVER_NAME "exynos"

/* S-Boot's framebuffer (s3cfb.bootloaderfb=0xca000000 on its command line) */
#define BX_SBOOT_FB_BASE		0xca000000
#define PANEL_W				1440
#define PANEL_H				3040

/* DECON_F, 0x19030000 (cal_9820 regs-decon.h) */
#define DECON_GLOBAL_CONTROL		0x0000
#define  DECON_GLOBAL_IDLE_STATUS	BIT(5)
#define DECON_INTERRUPT_ENABLE		0x0040
#define  DECON_INT_EN			BIT(0)
#define  DECON_FRAME_START_INT_EN	BIT(12)
#define DECON_INTERRUPT_PENDING		0x004c
#define  DECON_FRAME_START_INT_PEND	BIT(12)
#define DECON_SHADOW_REG_UPDATE_REQ	0x0060
#define  DECON_SHADOW_REQ_WIN(win)	BIT(win)
#define DECON_HW_SW_TRIG_CONTROL	0x0070
#define  DECON_HW_TRIG_EN		BIT(0)
#define  DECON_HW_TRIG_MASK_DECON	BIT(4)
#define DECON_DATA_PATH_CONTROL_0	0x0214
#define  DECON_WIN_EN(win)		BIT(4 * (win) + 0)
#define DECON_DATA_PATH_CONTROL_1	0x0218
#define  DECON_WIN_CHMAP(v, win)	(((v) >> (4 * (win))) & 0x7)
#define DECON_MAX_WIN			6
#define WIN_START_POSITION(win)		(0x1008 + (win) * 0x30)
#define WIN_END_POSITION(win)		(0x100c + (win) * 0x30)

/* DPU_DMA, 0x19070000: one IDMA page per channel, by DPP id */
static const u32 bx_idma_offset[DECON_MAX_WIN] = {
	0x1000, 0x6000, 0x2000, 0x5000, 0x3000, 0x4000,
};
#define IDMA_IN_CON			0x0008
#define IDMA_SRC_SIZE			0x0010
#define IDMA_IMG_SIZE			0x0018
#define IDMA_IN_BASE_ADDR_Y		0x0040

/* DSIM0, 0x19080000 (cal_9820 regs-dsim.h, the same as the 9810's) */
#define DSIM_PHYS			0x19080000
#define DSIM_DPHY_STATUS		0x001c
#define  DSIM_DPHY_STOP_STATE_DAT	0xf	/* all four data lanes in LP-11 */
#define DSIM_INTSRC			0x0050
#define  DSIM_INTSRC_PH_FIFO_EMPTY	BIT(28)
#define DSIM_PKTHDR			0x0058
#define  DSIM_PKTHDR_ID(x)		((x) << 0)
#define  DSIM_PKTHDR_DATA0(x)		((x) << 8)
#define  DSIM_PKTHDR_DATA1(x)		((x) << 16)
#define DSIM_PAYLOAD			0x005c
#define MIPI_DCS_SHORT_WRITE		0x05
#define MIPI_DCS_SHORT_WRITE_PARAM	0x15
#define MIPI_DSI_DSC_PRA		0x07	/* compression mode */
#define MIPI_DSI_DSC_PPS		0x0a
#define MIPI_DCS_LONG_WRITE		0x39
#define MIPI_DCS_ENTER_SLEEP_MODE	0x10
#define MIPI_DCS_EXIT_SLEEP_MODE	0x11
#define MIPI_DCS_SET_DISPLAY_OFF	0x28
#define MIPI_DCS_SET_DISPLAY_ON		0x29
#define PANEL_SLEEP_DELAY_MS		120
#define PANEL_FRAME_DELAY_MS		20

static bool bx_panel_dcs = true;
module_param_named(panel_dcs, bx_panel_dcs, bool, 0644);
MODULE_PARM_DESC(panel_dcs, "send the panel DCS display off/on when blanking");

static bool bx_panel_sleep;
module_param_named(panel_sleep, bx_panel_sleep, bool, 0644);
MODULE_PARM_DESC(panel_sleep, "also sleep in/out, with the panel's init sequence on the way out");

static bool bx_bl_enable = true;
module_param_named(bl_enable, bx_bl_enable, bool, 0644);
MODULE_PARM_DESC(bl_enable, "send panel AOR brightness commands via /sys/class/backlight/s9p-panel");

static bool bx_psr_mask;
module_param_named(psr_mask, bx_psr_mask, bool, 0644);
MODULE_PARM_DESC(psr_mask, "mask DECON hardware TE trigger between frames (command-mode PSR)");

static bool bx_irq_wait;
module_param_named(irq_wait, bx_irq_wait, bool, 0644);
MODULE_PARM_DESC(irq_wait, "use one-shot FRAME_START IRQ instead of polling during flips");

static bool bx_fbdev = true;
module_param_named(fbdev, bx_fbdev, bool, 0444);
MODULE_PARM_DESC(fbdev, "create fb0/fbcon framebuffer (uses ~17 MiB CMA; 0 to save CMA)");

struct bx_decon {
	struct drm_device drm;
	struct drm_simple_display_pipe pipe;
	struct drm_connector connector;
	void __iomem *decon;
	void __iomem *dma;		/* DPU_DMA, 0x19070000 */
	void __iomem *dsim;
	unsigned int win;		/* the window S-Boot left scanning */
	unsigned int chan;		/* the IDMA channel behind it */
	bool enabled;
	bool asleep;		/* sleep in sent: the way out re-inits the panel */
	bool black_ready;		/* S-Boot reserved FB (0xca000000) zeroed for display off */
	dma_addr_t black_dma;
	struct backlight_device *bl;
	struct mutex panel_lock;	/* flips and panel commands take turns */
	spinlock_t irq_lock;		/* serializes DECON_INTERRUPT_ENABLE RMW */
	int irq_frame_start;
	struct completion frame_start_done;
	unsigned long flips;
	unsigned long irq_hits;
	unsigned long irq_timeouts;
};

static void __iomem *bx_chan(const struct bx_decon *priv)
{
	return priv->dma + bx_idma_offset[priv->chan];
}

static const u32 bx_formats[] = {
	DRM_FORMAT_XRGB8888,
};

/* --------------------------------------------------------------- scanout */

/* See s9p-decon.c: a quarter-millisecond poll keeps the wait for the next TE
 * (up to 16.7 ms) at 64 wake-ups a frame instead of 1600. */
#define SHADOW_POLL_US		250
#define SHADOW_TIMEOUT_US	50000

static int bx_wait_shadow_idle(struct bx_decon *priv)
{
	u32 v;

	return readl_poll_timeout(priv->decon + DECON_SHADOW_REG_UPDATE_REQ,
				  v, (v & DECON_SHADOW_REQ_WIN(priv->win)) == 0,
				  SHADOW_POLL_US, SHADOW_TIMEOUT_US);
}

static void bx_hw_trigger_unmask(struct bx_decon *priv)
{
	u32 v;

	/* read-modify-write: uniLoader's 0x1281 and S-Boot's bits stay */
	v = readl_relaxed(priv->decon + DECON_HW_SW_TRIG_CONTROL);
	v |= DECON_HW_TRIG_EN;
	v &= ~DECON_HW_TRIG_MASK_DECON;
	writel_relaxed(v, priv->decon + DECON_HW_SW_TRIG_CONTROL);
}

/*
 * Hold the hardware TE trigger off around DCS writes so a new frame transfer
 * cannot start on DSIM's command FIFO mid-sequence (see s9p-decon-backlight).
 */
static void bx_hw_trigger_mask(struct bx_decon *priv)
{
	u32 v;

	v = readl_relaxed(priv->decon + DECON_HW_SW_TRIG_CONTROL);
	v |= DECON_HW_TRIG_EN | DECON_HW_TRIG_MASK_DECON;
	writel_relaxed(v, priv->decon + DECON_HW_SW_TRIG_CONTROL);
}

static void bx_program_address(struct bx_decon *priv, dma_addr_t addr)
{
	writel_relaxed((u32)addr, bx_chan(priv) + IDMA_IN_BASE_ADDR_Y);
	wmb();
	writel_relaxed(readl_relaxed(priv->decon + DECON_SHADOW_REG_UPDATE_REQ) |
		       DECON_SHADOW_REQ_WIN(priv->win),
		       priv->decon + DECON_SHADOW_REG_UPDATE_REQ);
	bx_hw_trigger_unmask(priv);
}

static void bx_frame_start_irq_enable(struct bx_decon *priv, bool on)
{
	unsigned long flags;
	u32 ie;

	spin_lock_irqsave(&priv->irq_lock, flags);
	ie = readl_relaxed(priv->decon + DECON_INTERRUPT_ENABLE);
	if (on) {
		writel_relaxed(DECON_FRAME_START_INT_PEND,
			       priv->decon + DECON_INTERRUPT_PENDING);
		ie |= DECON_INT_EN | DECON_FRAME_START_INT_EN;
	} else {
		ie &= ~DECON_FRAME_START_INT_EN;
	}
	writel_relaxed(ie, priv->decon + DECON_INTERRUPT_ENABLE);
	if (!on)
		writel_relaxed(DECON_FRAME_START_INT_PEND,
			       priv->decon + DECON_INTERRUPT_PENDING);
	spin_unlock_irqrestore(&priv->irq_lock, flags);
}

static irqreturn_t bx_frame_start_irq(int irq, void *data)
{
	struct bx_decon *priv = data;
	unsigned long flags;
	u32 ie, pend;

	spin_lock_irqsave(&priv->irq_lock, flags);
	pend = readl_relaxed(priv->decon + DECON_INTERRUPT_PENDING);
	/* One-shot: mask FRAME_START immediately so no storm can happen. */
	ie = readl_relaxed(priv->decon + DECON_INTERRUPT_ENABLE);
	ie &= ~DECON_FRAME_START_INT_EN;
	writel_relaxed(ie, priv->decon + DECON_INTERRUPT_ENABLE);
	if (pend & DECON_FRAME_START_INT_PEND)
		writel_relaxed(DECON_FRAME_START_INT_PEND,
			       priv->decon + DECON_INTERRUPT_PENDING);
	spin_unlock_irqrestore(&priv->irq_lock, flags);

	priv->irq_hits++;
	complete(&priv->frame_start_done);
	return IRQ_HANDLED;
}

/*
 * Wait for any frame already in flight to leave DECON and DSIM (LP-11 stop
 * state) after the hardware trigger is masked, so DCS packets never collide
 * with pixel traffic. Non-fatal on timeout.
 */
static void bx_wait_pipeline_idle(struct bx_decon *priv)
{
	u32 v;

	if (readl_poll_timeout(priv->decon + DECON_GLOBAL_CONTROL, v,
			       v & DECON_GLOBAL_IDLE_STATUS, 20, 17000))
		dev_warn_once(priv->drm.dev,
			      "DECON still busy before DCS (GLOBAL=%08x)\n", v);
	if (priv->dsim &&
	    readl_poll_timeout(priv->dsim + DSIM_DPHY_STATUS, v,
			       (v & DSIM_DPHY_STOP_STATE_DAT) ==
			       DSIM_DPHY_STOP_STATE_DAT, 10, 5000))
		dev_warn_once(priv->drm.dev,
			      "DSIM data lanes busy before DCS (DPHY=%08x)\n", v);
}

/* program a buffer and wait until DECON reads it: 0 once latched */
static int bx_flip(struct bx_decon *priv, dma_addr_t addr)
{
	int ret;

	if (bx_wait_shadow_idle(priv)) {
		drm_err_ratelimited(&priv->drm, "previous shadow update stuck, flip skipped\n");
		return -ETIMEDOUT;
	}
	if (bx_irq_wait && priv->irq_frame_start > 0) {
		unsigned long rem;

		reinit_completion(&priv->frame_start_done);
		bx_frame_start_irq_enable(priv, true);
		bx_program_address(priv, addr);
		rem = wait_for_completion_timeout(&priv->frame_start_done,
						  msecs_to_jiffies(50));
		bx_frame_start_irq_enable(priv, false);
		if (!rem)
			priv->irq_timeouts++;
		if (readl_relaxed(priv->decon + DECON_SHADOW_REG_UPDATE_REQ) &
		    DECON_SHADOW_REQ_WIN(priv->win))
			ret = bx_wait_shadow_idle(priv);
		else
			ret = 0;
	} else {
		bx_program_address(priv, addr);
		ret = bx_wait_shadow_idle(priv);
	}
	if (ret) {
		drm_err_ratelimited(&priv->drm, "flip did not latch within 50 ms\n");
		return ret;
	}
	priv->flips++;
	if (bx_psr_mask)
		bx_hw_trigger_mask(priv);
	return 0;
}

/*
 * One DSI packet through DSIM's FIFOs (s9p-decon.c; dsim_write_data in
 * Samsung's dpu20): a long one goes into the payload FIFO four bytes a word,
 * then its header carries the length.
 */
static void bx_dsi_pkt(struct bx_decon *priv, u8 id, const u8 *buf, size_t len)
{
	u32 v, d0 = buf[0], d1 = len > 1 ? buf[1] : 0;
	size_t i;

	if (!priv->dsim || !bx_panel_dcs)
		return;
	writel_relaxed(DSIM_INTSRC_PH_FIFO_EMPTY, priv->dsim + DSIM_INTSRC);
	if (id == MIPI_DSI_DSC_PPS || id == MIPI_DCS_LONG_WRITE) {
		for (i = 0; i < len; i += 4) {
			v = buf[i];
			if (i + 1 < len)
				v |= buf[i + 1] << 8;
			if (i + 2 < len)
				v |= buf[i + 2] << 16;
			if (i + 3 < len)
				v |= buf[i + 3] << 24;
			writel_relaxed(v, priv->dsim + DSIM_PAYLOAD);
		}
		d0 = len & 0xff;
		d1 = len >> 8;
	}
	writel_relaxed(DSIM_PKTHDR_ID(id) | DSIM_PKTHDR_DATA0(d0) |
		       DSIM_PKTHDR_DATA1(d1), priv->dsim + DSIM_PKTHDR);
	if (readl_poll_timeout(priv->dsim + DSIM_INTSRC, v,
			       v & DSIM_INTSRC_PH_FIFO_EMPTY, 10, 20000))
		dev_warn_once(priv->drm.dev, "panel did not take packet %02x %02x (INTSRC=%08x)\n",
			      id, buf[0], v);
}

/* a DCS write, short or long by its length, as Samsung's panel driver picks */
static void bx_dcs_write(struct bx_decon *priv, const u8 *buf, size_t len)
{
	bx_dsi_pkt(priv, len == 1 ? MIPI_DCS_SHORT_WRITE :
		   len == 2 ? MIPI_DCS_SHORT_WRITE_PARAM : MIPI_DCS_LONG_WRITE, buf, len);
}

#define bx_seq(priv, ...) do { \
	static const u8 b_[] = { __VA_ARGS__ }; \
	bx_dcs_write(priv, b_, sizeof(b_)); \
} while (0)

static void bx_dcs(struct bx_decon *priv, u8 command)
{
	bx_dcs_write(priv, &command, 1);
}

/*
 * S6E3HA9 on beyondx at 1440x3040, from Samsung's
 * panel/s6e3ha9/s6e3ha9_beyondx_a3_s0_panel.h (init_cmdtbl, the 1440x3040
 * rows of its dsc/pps/scaler/caset/paset maps). Sleep in loses the DSC and
 * the window, which is what left the dashes at the bottom before.
 */
static const u8 bx_pps[128] = {
	0x11, 0x00, 0x00, 0x89, 0x30, 0x80, 0x0B, 0xE0,
	0x05, 0xA0, 0x00, 0x28, 0x02, 0xD0, 0x02, 0xD0,
	0x02, 0x00, 0x02, 0x68, 0x00, 0x20, 0x04, 0x6C,
	0x00, 0x0A, 0x00, 0x0C, 0x02, 0x77, 0x01, 0xE9,
	0x18, 0x00, 0x10, 0xF0, 0x03, 0x0C, 0x20, 0x00,
	0x06, 0x0B, 0x0B, 0x33, 0x0E, 0x1C, 0x2A, 0x38,
	0x46, 0x54, 0x62, 0x69, 0x70, 0x77, 0x79, 0x7B,
	0x7D, 0x7E, 0x01, 0x02, 0x01, 0x00, 0x09, 0x40,
	0x09, 0xBE, 0x19, 0xFC, 0x19, 0xFA, 0x19, 0xF8,
	0x1A, 0x38, 0x1A, 0x78, 0x1A, 0xB6, 0x2A, 0xF6,
	0x2B, 0x34, 0x2B, 0x74, 0x3B, 0x74, 0x6B, 0xF4,
};

#define KEY1_ON(p)	bx_seq(p, 0x9F, 0xA5, 0xA5)
#define KEY1_OFF(p)	bx_seq(p, 0x9F, 0x5A, 0x5A)
#define KEY2_ON(p)	bx_seq(p, 0xF0, 0x5A, 0x5A)
#define KEY2_OFF(p)	bx_seq(p, 0xF0, 0xA5, 0xA5)
#define KEY3_ON(p)	bx_seq(p, 0xFC, 0x5A, 0x5A)
#define KEY3_OFF(p)	bx_seq(p, 0xFC, 0xA5, 0xA5)

static void bx_panel_init(struct bx_decon *priv)
{
	static const u8 dsc_on = 0x01;

	KEY1_ON(priv);
	bx_dsi_pkt(priv, MIPI_DSI_DSC_PRA, &dsc_on, 1);
	bx_dsi_pkt(priv, MIPI_DSI_DSC_PPS, bx_pps, sizeof(bx_pps));
	KEY1_OFF(priv);
	bx_dcs(priv, MIPI_DCS_EXIT_SLEEP_MODE);
	msleep(PANEL_SLEEP_DELAY_MS);
	KEY2_ON(priv);
	bx_seq(priv, 0xBA, 0x01, 0x26, 0x08, 0x08, 0xF3);	/* scaler off */
	KEY2_OFF(priv);
	bx_seq(priv, 0x2A, 0x00, 0x00, 0x05, 0x9F);		/* columns 0..1439 */
	bx_seq(priv, 0x2B, 0x00, 0x00, 0x0B, 0xDF);		/* rows 0..3039 */
	KEY1_ON(priv);
	bx_seq(priv, 0x1A, 0x1F, 0x00, 0x00, 0x00, 0x00);	/* set area */
	bx_seq(priv, 0x35, 0x00);				/* TE on */
	KEY1_OFF(priv);
	KEY2_ON(priv);
	bx_seq(priv, 0xED, 0x04, 0x4C);				/* err_fg */
	KEY3_ON(priv);
	bx_seq(priv, 0xC5, 0x0D, 0x10, 0xB4, 0x3E, 0x01);	/* ffc */
	KEY3_OFF(priv);
	bx_seq(priv, 0xB9, 0x01, 0xB0, 0xE1, 0x09, 0x00, 0x00, 0x00, 0x11, 0x03);
	bx_seq(priv, 0xF6, 0x43);				/* isc */
	bx_seq(priv, 0x86, 0x01, 0x08, 0x10, 0x21, 0x11, 0x42, 0x01, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);	/* stm */
	KEY2_OFF(priv);
	/* not Samsung's gamma mode 1 (B1 00 01 00 01 00 00): without the
	 * brightness sequence after it the panel came up red and dim */
}

/*
 * S6E3HA9 (1440x3040) hardware dimming by AOR (register B1, 2 bytes, latched
 * by F7 03), keeping S-Boot's factory gamma/ELVSS/VINT untouched.
 *
 * 512 monotonic levels spaced evenly in CIE L* from floor L*=18.06 (AOR 3002 =
 * 0x0bba, ~2.5% duty over 3080 frame lines, strictly < 3040 active rows and
 * matching ztMETRO's BL_L_FLOOR 18.03) up to L*=100 (AOR 20 = 0x0014, Samsung's
 * S6E3HA9 normal-peak default). Exposed as "s9p-panel" so ztMETRO, ztsettings,
 * and 90-zrn-backlight.rules drive it directly without userspace changes.
 */
#define BX_BL_LEVELS	512

static const u16 bx_aor_table[BX_BL_LEVELS] = {
	0x0bba, 0x0bb9, 0x0bb8, 0x0bb7, 0x0bb6, 0x0bb4, 0x0bb3, 0x0bb2,
	0x0bb1, 0x0bb0, 0x0bae, 0x0bad, 0x0bac, 0x0bab, 0x0baa, 0x0ba8,
	0x0ba7, 0x0ba6, 0x0ba4, 0x0ba3, 0x0ba2, 0x0ba1, 0x0b9f, 0x0b9e,
	0x0b9c, 0x0b9b, 0x0b9a, 0x0b98, 0x0b97, 0x0b95, 0x0b94, 0x0b93,
	0x0b91, 0x0b90, 0x0b8e, 0x0b8d, 0x0b8b, 0x0b8a, 0x0b88, 0x0b87,
	0x0b85, 0x0b84, 0x0b82, 0x0b80, 0x0b7f, 0x0b7d, 0x0b7c, 0x0b7a,
	0x0b78, 0x0b77, 0x0b75, 0x0b73, 0x0b72, 0x0b70, 0x0b6e, 0x0b6c,
	0x0b6b, 0x0b69, 0x0b67, 0x0b65, 0x0b63, 0x0b62, 0x0b60, 0x0b5e,
	0x0b5c, 0x0b5a, 0x0b58, 0x0b56, 0x0b55, 0x0b53, 0x0b51, 0x0b4f,
	0x0b4d, 0x0b4b, 0x0b49, 0x0b47, 0x0b45, 0x0b43, 0x0b41, 0x0b3f,
	0x0b3d, 0x0b3a, 0x0b38, 0x0b36, 0x0b34, 0x0b32, 0x0b30, 0x0b2e,
	0x0b2b, 0x0b29, 0x0b27, 0x0b25, 0x0b22, 0x0b20, 0x0b1e, 0x0b1c,
	0x0b19, 0x0b17, 0x0b15, 0x0b12, 0x0b10, 0x0b0d, 0x0b0b, 0x0b09,
	0x0b06, 0x0b04, 0x0b01, 0x0aff, 0x0afc, 0x0afa, 0x0af7, 0x0af5,
	0x0af2, 0x0af0, 0x0aed, 0x0aea, 0x0ae8, 0x0ae5, 0x0ae2, 0x0ae0,
	0x0add, 0x0ada, 0x0ad8, 0x0ad5, 0x0ad2, 0x0acf, 0x0acd, 0x0aca,
	0x0ac7, 0x0ac4, 0x0ac1, 0x0abe, 0x0abc, 0x0ab9, 0x0ab6, 0x0ab3,
	0x0ab0, 0x0aad, 0x0aaa, 0x0aa7, 0x0aa4, 0x0aa1, 0x0a9e, 0x0a9b,
	0x0a98, 0x0a94, 0x0a91, 0x0a8e, 0x0a8b, 0x0a88, 0x0a85, 0x0a81,
	0x0a7e, 0x0a7b, 0x0a78, 0x0a74, 0x0a71, 0x0a6e, 0x0a6a, 0x0a67,
	0x0a64, 0x0a60, 0x0a5d, 0x0a59, 0x0a56, 0x0a53, 0x0a4f, 0x0a4c,
	0x0a48, 0x0a45, 0x0a41, 0x0a3d, 0x0a3a, 0x0a36, 0x0a33, 0x0a2f,
	0x0a2b, 0x0a28, 0x0a24, 0x0a20, 0x0a1c, 0x0a19, 0x0a15, 0x0a11,
	0x0a0d, 0x0a09, 0x0a05, 0x0a02, 0x09fe, 0x09fa, 0x09f6, 0x09f2,
	0x09ee, 0x09ea, 0x09e6, 0x09e2, 0x09de, 0x09da, 0x09d6, 0x09d1,
	0x09cd, 0x09c9, 0x09c5, 0x09c1, 0x09bc, 0x09b8, 0x09b4, 0x09b0,
	0x09ab, 0x09a7, 0x09a3, 0x099e, 0x099a, 0x0996, 0x0991, 0x098d,
	0x0988, 0x0984, 0x097f, 0x097b, 0x0976, 0x0972, 0x096d, 0x0968,
	0x0964, 0x095f, 0x095a, 0x0956, 0x0951, 0x094c, 0x0947, 0x0943,
	0x093e, 0x0939, 0x0934, 0x092f, 0x092a, 0x0925, 0x0921, 0x091c,
	0x0917, 0x0912, 0x090d, 0x0907, 0x0902, 0x08fd, 0x08f8, 0x08f3,
	0x08ee, 0x08e9, 0x08e4, 0x08de, 0x08d9, 0x08d4, 0x08ce, 0x08c9,
	0x08c4, 0x08be, 0x08b9, 0x08b4, 0x08ae, 0x08a9, 0x08a3, 0x089e,
	0x0898, 0x0893, 0x088d, 0x0887, 0x0882, 0x087c, 0x0877, 0x0871,
	0x086b, 0x0865, 0x0860, 0x085a, 0x0854, 0x084e, 0x0848, 0x0842,
	0x083d, 0x0837, 0x0831, 0x082b, 0x0825, 0x081f, 0x0819, 0x0813,
	0x080c, 0x0806, 0x0800, 0x07fa, 0x07f4, 0x07ee, 0x07e7, 0x07e1,
	0x07db, 0x07d4, 0x07ce, 0x07c8, 0x07c1, 0x07bb, 0x07b4, 0x07ae,
	0x07a8, 0x07a1, 0x079a, 0x0794, 0x078d, 0x0787, 0x0780, 0x0779,
	0x0773, 0x076c, 0x0765, 0x075e, 0x0758, 0x0751, 0x074a, 0x0743,
	0x073c, 0x0735, 0x072e, 0x0727, 0x0720, 0x0719, 0x0712, 0x070b,
	0x0704, 0x06fd, 0x06f6, 0x06ee, 0x06e7, 0x06e0, 0x06d9, 0x06d1,
	0x06ca, 0x06c3, 0x06bb, 0x06b4, 0x06ac, 0x06a5, 0x069e, 0x0696,
	0x068e, 0x0687, 0x067f, 0x0678, 0x0670, 0x0668, 0x0661, 0x0659,
	0x0651, 0x0649, 0x0642, 0x063a, 0x0632, 0x062a, 0x0622, 0x061a,
	0x0612, 0x060a, 0x0602, 0x05fa, 0x05f2, 0x05ea, 0x05e2, 0x05d9,
	0x05d1, 0x05c9, 0x05c1, 0x05b8, 0x05b0, 0x05a8, 0x059f, 0x0597,
	0x058e, 0x0586, 0x057e, 0x0575, 0x056c, 0x0564, 0x055b, 0x0553,
	0x054a, 0x0541, 0x0539, 0x0530, 0x0527, 0x051e, 0x0515, 0x050c,
	0x0504, 0x04fb, 0x04f2, 0x04e9, 0x04e0, 0x04d7, 0x04ce, 0x04c4,
	0x04bb, 0x04b2, 0x04a9, 0x04a0, 0x0496, 0x048d, 0x0484, 0x047b,
	0x0471, 0x0468, 0x045e, 0x0455, 0x044b, 0x0442, 0x0438, 0x042f,
	0x0425, 0x041b, 0x0412, 0x0408, 0x03fe, 0x03f4, 0x03eb, 0x03e1,
	0x03d7, 0x03cd, 0x03c3, 0x03b9, 0x03af, 0x03a5, 0x039b, 0x0391,
	0x0387, 0x037d, 0x0372, 0x0368, 0x035e, 0x0354, 0x0349, 0x033f,
	0x0335, 0x032a, 0x0320, 0x0315, 0x030b, 0x0300, 0x02f6, 0x02eb,
	0x02e1, 0x02d6, 0x02cb, 0x02c1, 0x02b6, 0x02ab, 0x02a0, 0x0295,
	0x028a, 0x027f, 0x0275, 0x026a, 0x025f, 0x0253, 0x0248, 0x023d,
	0x0232, 0x0227, 0x021c, 0x0210, 0x0205, 0x01fa, 0x01ef, 0x01e3,
	0x01d8, 0x01cc, 0x01c1, 0x01b5, 0x01aa, 0x019e, 0x0193, 0x0187,
	0x017b, 0x016f, 0x0164, 0x0158, 0x014c, 0x0140, 0x0134, 0x0128,
	0x011d, 0x0111, 0x0105, 0x00f8, 0x00ec, 0x00e0, 0x00d4, 0x00c8,
	0x00bc, 0x00af, 0x00a3, 0x0097, 0x008a, 0x007e, 0x0072, 0x0065,
	0x0059, 0x004c, 0x003f, 0x0033, 0x0026, 0x0019, 0x0014, 0x0014
};

/* caller holds priv->panel_lock */
static void bx_panel_brightness(struct bx_decon *priv, unsigned int level)
{
	u8 aor[3] = { 0xB1 };
	u16 v;

	if (!priv->dsim || !bx_panel_dcs || !bx_bl_enable)
		return;
	if (level >= BX_BL_LEVELS)
		level = BX_BL_LEVELS - 1;
	v = bx_aor_table[level];
	aor[1] = v >> 8;
	aor[2] = v & 0xff;

	bx_hw_trigger_mask(priv);
	bx_wait_shadow_idle(priv);
	bx_wait_pipeline_idle(priv);
	KEY2_ON(priv);
	bx_dcs_write(priv, aor, sizeof(aor));
	bx_seq(priv, 0xF7, 0x03);
	KEY2_OFF(priv);
	if (!bx_psr_mask)
		bx_hw_trigger_unmask(priv);
}

static int bx_bl_update(struct backlight_device *bl)
{
	struct bx_decon *priv = bl_get_data(bl);

	mutex_lock(&priv->panel_lock);
	if (priv->enabled && !backlight_is_blank(bl))
		bx_panel_brightness(priv, bl->props.brightness);
	mutex_unlock(&priv->panel_lock);
	return 0;
}

static const struct backlight_ops bx_bl_ops = {
	.options = BL_CORE_SUSPENDRESUME,
	.update_status = bx_bl_update,
};

static void bx_backlight_init(struct bx_decon *priv, struct device *dev)
{
	struct backlight_properties props = {
		.type = BACKLIGHT_RAW,
		.max_brightness = BX_BL_LEVELS - 1,
		/* S-Boot leaves the panel at its brightest normal AOR (0x0014) */
		.brightness = BX_BL_LEVELS - 1,
		.scale = BACKLIGHT_SCALE_NON_LINEAR,
	};

	priv->bl = devm_backlight_device_register(dev, "s9p-panel", dev, priv,
						  &bx_bl_ops, &props);
	if (IS_ERR(priv->bl)) {
		dev_warn(dev, "no backlight device: %pe\n", priv->bl);
		priv->bl = NULL;
	}
}

static void bx_panel_down(struct bx_decon *priv)
{
	bx_hw_trigger_mask(priv);
	bx_wait_shadow_idle(priv);
	bx_wait_pipeline_idle(priv);
	bx_dcs(priv, MIPI_DCS_SET_DISPLAY_OFF);
	if (bx_panel_dcs && bx_panel_sleep) {
		msleep(PANEL_FRAME_DELAY_MS);
		KEY1_ON(priv);
		bx_dcs(priv, MIPI_DCS_ENTER_SLEEP_MODE);
		KEY1_OFF(priv);
		priv->asleep = true;
		msleep(PANEL_SLEEP_DELAY_MS);
	}
	if (!bx_psr_mask)
		bx_hw_trigger_unmask(priv);
}

/*
 * After a sleep the panel's frame memory holds noise (the white flash), so
 * as upstream does: sleep out, let a frame of the client's buffer go out,
 * brightness, and only then display on. Without the sleep too the frame
 * goes out first: display on before it showed white stripes for a moment
 * when the screen came back on (2026-10-19, at the lock screen).
 */
static void bx_panel_up(struct bx_decon *priv, dma_addr_t addr)
{
	unsigned int level = priv->bl ? priv->bl->props.brightness : BX_BL_LEVELS - 1;

	if (bx_panel_dcs && bx_panel_sleep && priv->asleep) {
		bx_hw_trigger_mask(priv);
		bx_wait_shadow_idle(priv);
		bx_panel_init(priv);
		bx_hw_trigger_unmask(priv);
		bx_flip(priv, addr);
		msleep(PANEL_FRAME_DELAY_MS);
		bx_panel_brightness(priv, level);
		priv->asleep = false;
	} else {
		if (!bx_flip(priv, addr) && bx_panel_dcs)
			msleep(2 * PANEL_FRAME_DELAY_MS);	/* into the panel's memory */
		bx_panel_brightness(priv, level);
	}
	bx_hw_trigger_mask(priv);
	bx_wait_shadow_idle(priv);
	bx_wait_pipeline_idle(priv);
	bx_dcs(priv, MIPI_DCS_SET_DISPLAY_ON);
	if (!bx_psr_mask)
		bx_hw_trigger_unmask(priv);
}

/* ----------------------------------------------------------------- pipe */

static void bx_send_event(struct drm_crtc *crtc)
{
	unsigned long flags;

	if (!crtc->state->event)
		return;
	spin_lock_irqsave(&crtc->dev->event_lock, flags);
	drm_crtc_send_vblank_event(crtc, crtc->state->event);
	crtc->state->event = NULL;
	spin_unlock_irqrestore(&crtc->dev->event_lock, flags);
}

static void bx_pipe_enable(struct drm_simple_display_pipe *pipe,
			   struct drm_crtc_state *crtc_state,
			   struct drm_plane_state *plane_state)
{
	struct bx_decon *priv = container_of(pipe, struct bx_decon, pipe);
	dma_addr_t addr = to_drm_gem_dma_obj(plane_state->fb->obj[0])->dma_addr;

	mutex_lock(&priv->panel_lock);
	bx_panel_up(priv, addr);	/* flips the buffer, brightness, then display on */
	priv->enabled = true;
	mutex_unlock(&priv->panel_lock);
	bx_send_event(&pipe->crtc);
}

/*
 * A command-mode panel keeps showing the last frame it got, so display off
 * first sends an all-black one (on AMOLED black pixels do not emit), then,
 * when switched on, the DCS display off and sleep. The black frame stays
 * programmed: the client's old buffer goes back to it once the output is
 * off and is drawn into on the way back on (enable flips its own buffer).
 */
/*
 * Reuse S-Boot's nomap reserved framebuffer at BX_SBOOT_FB_BASE (20 MiB,
 * outside Linux RAM and CMA) as the all-black display-off frame instead of
 * pinning 16.7 MiB of CMA. Zeroed lazily on the first blank so the boot splash
 * stays intact until userspace draws its first frame.
 */
static bool bx_prepare_black(struct bx_decon *priv)
{
	void __iomem *va;

	if (priv->black_ready)
		return true;
	va = ioremap_wc(BX_SBOOT_FB_BASE, PANEL_W * PANEL_H * 4);
	if (!va)
		return false;
	memset_io(va, 0, PANEL_W * PANEL_H * 4);
	wmb();
	iounmap(va);
	priv->black_dma = BX_SBOOT_FB_BASE;
	priv->black_ready = true;
	return true;
}

static void bx_pipe_disable(struct drm_simple_display_pipe *pipe)
{
	struct bx_decon *priv = container_of(pipe, struct bx_decon, pipe);

	mutex_lock(&priv->panel_lock);
	priv->enabled = false;
	if (bx_prepare_black(priv) && !bx_flip(priv, priv->black_dma)) {
		msleep(PANEL_FRAME_DELAY_MS + 30);	/* one frame leaves */
		bx_panel_down(priv);
	}
	mutex_unlock(&priv->panel_lock);
	bx_send_event(&pipe->crtc);
}

static void bx_pipe_update(struct drm_simple_display_pipe *pipe,
			   struct drm_plane_state *old_state)
{
	struct bx_decon *priv = container_of(pipe, struct bx_decon, pipe);
	struct drm_framebuffer *fb = pipe->plane.state->fb;

	/* the event goes out once DECON reads the new buffer, not before:
	 * otherwise the old one is handed back and drawn into while scanned.
	 * Under command-mode PSR (bx_psr_mask), single-buffer fallback
	 * (fb == old_state->fb) must still pulse one frame out to the panel. */
	mutex_lock(&priv->panel_lock);
	if (fb && priv->enabled && (fb != old_state->fb || bx_psr_mask))
		bx_flip(priv, to_drm_gem_dma_obj(fb->obj[0])->dma_addr);
	mutex_unlock(&priv->panel_lock);
	bx_send_event(&pipe->crtc);
}

static const struct drm_simple_display_pipe_funcs bx_pipe_funcs = {
	.enable = bx_pipe_enable,
	.disable = bx_pipe_disable,
	.update = bx_pipe_update,
};

/* ------------------------------------------------------------- connector */

static int bx_get_modes(struct drm_connector *connector)
{
	struct drm_display_mode *mode;

	mode = drm_cvt_mode(connector->dev, PANEL_W, PANEL_H, 60, false, false, false);
	if (!mode)
		return 0;
	mode->type |= DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED;
	drm_mode_set_name(mode);
	drm_mode_probed_add(connector, mode);

	/* 6.7 inch, 1440x3040 at about 505 ppi */
	connector->display_info.width_mm = 72;
	connector->display_info.height_mm = 153;
	return 1;
}

static enum drm_connector_status bx_detect(struct drm_connector *connector, bool force)
{
	return connector_status_connected;
}

static const struct drm_connector_helper_funcs bx_conn_help = {
	.get_modes = bx_get_modes,
};

static const struct drm_connector_funcs bx_conn_funcs = {
	.reset = drm_atomic_helper_connector_reset,
	.detect = bx_detect,
	.fill_modes = drm_helper_probe_single_connector_modes,
	.destroy = drm_connector_cleanup,
	.atomic_duplicate_state = drm_atomic_helper_connector_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_connector_destroy_state,
};

/* ------------------------------------------------------------- drm device */

static const struct drm_mode_config_funcs bx_mode_funcs = {
	.fb_create = drm_gem_fb_create,
	.atomic_check = drm_atomic_helper_check,
	.atomic_commit = drm_atomic_helper_commit,
};

DEFINE_DRM_GEM_FOPS(bx_fops);

static const struct drm_driver bx_drm_driver = {
	.driver_features = DRIVER_GEM | DRIVER_MODESET | DRIVER_ATOMIC,
	DRM_GEM_DMA_DRIVER_OPS,
	.fbdev_probe = drm_fbdev_dma_driver_fbdev_probe,
	.fops = &bx_fops,
	.name = DRIVER_NAME,
	.desc = "Galaxy S10 5G DECON scanout",
	.major = 1,
	.minor = 0,
};

/* ---------------------------------------------------------------- probe */

static ssize_t psr_stats_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	struct bx_decon *priv = dev_get_drvdata(dev);
	u32 trig, glob, dphy = 0;

	mutex_lock(&priv->panel_lock);
	trig = readl_relaxed(priv->decon + DECON_HW_SW_TRIG_CONTROL);
	glob = readl_relaxed(priv->decon + DECON_GLOBAL_CONTROL);
	if (priv->dsim)
		dphy = readl_relaxed(priv->dsim + DSIM_DPHY_STATUS);
	mutex_unlock(&priv->panel_lock);

	return sysfs_emit(buf,
			  "flips=%lu psr_mask=%d irq=%d irq_wait=%d irq_hits=%lu irq_timeouts=%lu trig=0x%x global=0x%x dphy=0x%x\n",
			  priv->flips, bx_psr_mask, priv->irq_frame_start,
			  bx_irq_wait, priv->irq_hits, priv->irq_timeouts,
			  trig, glob, dphy);
}
static DEVICE_ATTR_RO(psr_stats);

static struct attribute *bx_decon_attrs[] = {
	&dev_attr_psr_stats.attr,
	NULL,
};

static const struct attribute_group bx_decon_attr_group = {
	.attrs = bx_decon_attrs,
};

static int bx_decon_probe(struct platform_device *pdev)
{
	struct bx_decon *priv;
	struct drm_device *drm;
	u32 path0, path1, end, base;
	int ret, i;

	priv = devm_drm_dev_alloc(&pdev->dev, &bx_drm_driver, struct bx_decon, drm);
	if (IS_ERR(priv))
		return PTR_ERR(priv);
	mutex_init(&priv->panel_lock);
	spin_lock_init(&priv->irq_lock);
	init_completion(&priv->frame_start_done);
	priv->irq_frame_start = -1;
	drm = &priv->drm;

	priv->decon = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(priv->decon))
		return PTR_ERR(priv->decon);
	priv->dma = devm_platform_ioremap_resource(pdev, 1);
	if (IS_ERR(priv->dma))
		return PTR_ERR(priv->dma);

	/*
	 * The live window: enabled and fullscreen. Only the DECON block is
	 * read here, and then the one IDMA channel that window is mapped to
	 * (the active fetch): reading an idle DPU block can wedge the SoC.
	 */
	path0 = readl_relaxed(priv->decon + DECON_DATA_PATH_CONTROL_0);
	path1 = readl_relaxed(priv->decon + DECON_DATA_PATH_CONTROL_1);
	priv->win = DECON_MAX_WIN;
	for (i = 0; i < DECON_MAX_WIN; i++) {
		if (!(path0 & DECON_WIN_EN(i)))
			continue;
		end = readl_relaxed(priv->decon + WIN_END_POSITION(i));
		dev_info(&pdev->dev, "window %d: enabled, chmap %u, start %08x end %08x\n",
			 i, DECON_WIN_CHMAP(path1, i),
			 readl_relaxed(priv->decon + WIN_START_POSITION(i)), end);
		if (!readl_relaxed(priv->decon + WIN_START_POSITION(i)) &&
		    end == ((PANEL_H - 1) << 16 | (PANEL_W - 1))) {
			priv->win = i;
			priv->chan = DECON_WIN_CHMAP(path1, i);
		}
	}
	if (priv->win == DECON_MAX_WIN || priv->chan >= DECON_MAX_WIN) {
		dev_err(&pdev->dev, "no fullscreen DECON window (path0 %08x path1 %08x)\n",
			path0, path1);
		return -ENODEV;
	}
	base = readl_relaxed(bx_chan(priv) + IDMA_IN_BASE_ADDR_Y);
	dev_info(&pdev->dev, "window %u on IDMA channel %u: base %08x src %08x img %08x con %08x trig %08x\n",
		 priv->win, priv->chan, base,
		 readl_relaxed(bx_chan(priv) + IDMA_SRC_SIZE),
		 readl_relaxed(bx_chan(priv) + IDMA_IMG_SIZE),
		 readl_relaxed(bx_chan(priv) + IDMA_IN_CON),
		 readl_relaxed(priv->decon + DECON_HW_SW_TRIG_CONTROL));
	if (base != BX_SBOOT_FB_BASE) {
		dev_err(&pdev->dev, "channel %u does not scan out S-Boot's framebuffer\n",
			priv->chan);
		return -ENODEV;
	}

	priv->dsim = devm_ioremap(&pdev->dev, DSIM_PHYS, 0x100);

	priv->irq_frame_start = platform_get_irq_byname_optional(pdev, "frame_start");
	if (priv->irq_frame_start > 0) {
		bx_frame_start_irq_enable(priv, false);
		ret = devm_request_irq(&pdev->dev, priv->irq_frame_start,
				       bx_frame_start_irq, 0, "bx-decon-fs",
				       priv);
		if (ret) {
			dev_warn(&pdev->dev, "frame_start irq %d unavailable (%d), using poll\n",
				 priv->irq_frame_start, ret);
			priv->irq_frame_start = -1;
		}
	}

	priv->black_dma = BX_SBOOT_FB_BASE;

	/* simpledrm gives the display up; fbcon moves to this driver's fbdev (if enabled) */
	aperture_remove_conflicting_devices(BX_SBOOT_FB_BASE, PANEL_W * PANEL_H * 4,
					    DRIVER_NAME);

	ret = drmm_mode_config_init(drm);
	if (ret)
		return ret;
	drm->mode_config.min_width = PANEL_W;
	drm->mode_config.max_width = PANEL_W;
	drm->mode_config.min_height = PANEL_H;
	drm->mode_config.max_height = PANEL_H;
	drm->mode_config.funcs = &bx_mode_funcs;

	ret = drm_connector_init(drm, &priv->connector, &bx_conn_funcs,
				 DRM_MODE_CONNECTOR_DSI);
	if (ret)
		return ret;
	drm_connector_helper_add(&priv->connector, &bx_conn_help);

	ret = drm_simple_display_pipe_init(drm, &priv->pipe, &bx_pipe_funcs,
					   bx_formats, ARRAY_SIZE(bx_formats), NULL,
					   &priv->connector);
	if (ret)
		return ret;
	drm_mode_config_reset(drm);

	platform_set_drvdata(pdev, priv);
	ret = drm_dev_register(drm, 0);
	if (ret)
		return ret;
	bx_backlight_init(priv, &pdev->dev);
	if (devm_device_add_group(&pdev->dev, &bx_decon_attr_group))
		dev_warn(&pdev->dev, "no psr_stats sysfs file\n");
	if (bx_fbdev)
		drm_client_setup_with_fourcc(drm, bx_formats[0]);
	drm_info(drm, "DECON scanout %ux%u, window %u, channel %u%s, irq %d, fbdev=%s, black=sboot\n",
		 PANEL_W, PANEL_H, priv->win, priv->chan,
		 priv->bl ? ", backlight s9p-panel (512 levels)" : "",
		 priv->irq_frame_start, bx_fbdev ? "on" : "off");
	return 0;
}

static const struct of_device_id bx_decon_of_match[] = {
	{ .compatible = "samsung,exynos9820-decon" },
	{ },
};
MODULE_DEVICE_TABLE(of, bx_decon_of_match);

static struct platform_driver bx_decon_driver = {
	.probe = bx_decon_probe,
	.driver = {
		.name = "bx-decon",
		.of_match_table = bx_decon_of_match,
		.suppress_bind_attrs = true,	/* no unbind: rmmod is not done here */
	},
};
module_platform_driver(bx_decon_driver);

MODULE_DESCRIPTION("Galaxy S10 5G DECON scanout (bootloader display takeover)");
MODULE_LICENSE("GPL v2");
