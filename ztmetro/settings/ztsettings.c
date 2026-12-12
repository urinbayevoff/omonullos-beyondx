// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * ztsettings: the comprehensive settings application of ztMETRO, built on
 * ZrnMetroCore (../core), which owns the window, the motion and the widgets.
 *
 * Designed in the authentic Windows Phone 8.1 Metro aesthetic.
 * All settings pages feature 60 FPS turnstile/slide page transitions,
 * animated toggle switches, interactive sliders, and live hardware telemetry
 * for the Samsung Galaxy S9 (SM-G960N starlte, Exynos 9810, Mali-G72).
 *
 * Modified for OmonullOS, October 2026: the system name on the about page.
 * Modified for OmonullOS, October 2026: the language page, and the text put
 * together with snprintf passed through ZT_() (see core/ztlang.h).
 * Modified for OmonullOS, October 2026: the default background photos are our own set.
 * Modified for OmonullOS, November 2026: the emoji picker on the theme page (Google or Apple).
 * Modified for OmonullOS, November 2026: the theme page installs the user's own Segoe UI Symbol.
 * Modified for OmonullOS, November 2026: the theme page downloads ztOS's Segoe fonts and Apple Color Emoji.
 * Modified for OmonullOS, November 2026: the navigation page picks buttons or the iPhone-like line.
 * Modified for OmonullOS, November 2026: ztOS's wallpapers download in the background with a
 *   progress bar in the accent colour (size, speed, time left), found again when reopened.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <ctype.h>
#include "../retro/dm-chrome.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include "ztos-hw.h"
#include "zrnvibe.h"
#include "../audio_rules.h"
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <sys/sysinfo.h>
#include <time.h>
#include <unistd.h>

#include <cairo.h>
#include <dirent.h>
#include <fontconfig/fontconfig.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <pango/pangocairo.h>
#include <wayland-client.h>

#include "zrnmetrocore.h"
#include "zrnboard.h"
#include "../background-apps.h"

/* A file in the session's runtime directory: $XDG_RUNTIME_DIR, or
 * /run/user/<our UID> when whatever started us did not set it. */
static const char *runtime_file(char *out, size_t size, const char *name) {
	const char *runtime = getenv("XDG_RUNTIME_DIR");
	if (runtime) snprintf(out, size, "%s/%s", runtime, name);
	else snprintf(out, size, "/run/user/%u/%s", (unsigned)getuid(), name);
	return out;
}

#define MAX_NETWORKS	24
enum page {
	PAGE_MAIN,
	PAGE_THEME,
	PAGE_DISPLAY,
	PAGE_WIFI,
	PAGE_MOBILE,
	PAGE_AUDIO,
	PAGE_BATTERY,
	PAGE_CPU,
	PAGE_VM,
	PAGE_GPU,
	PAGE_KEYBOARD,
	PAGE_ABOUT,
	PAGE_PERF,
	PAGE_DEV,
	PAGE_APPS,	/* the second tab of the hub */
	PAGE_INSTALLED_APPS,
	PAGE_APP_DETAIL,
	PAGE_HAPTICS,
	PAGE_QUICK,
	PAGE_APN,
	PAGE_WIFI_JOIN,	/* a network's password, the first time */
	PAGE_WIFI_NET,	/* one network: its state, its address, forgetting it */
	PAGE_PASSWORD,	/* OmonullOS: the user's own password */
	PAGE_LANGUAGE,
	PAGE_DATE,
	PAGE_BLUETOOTH,
	PAGE_ACCENTS,	/* the accent picker, full screen */
	PAGE_WALLS,	/* the background photo picker: categories, then one */
	PAGE_NAVIGATION,
	PAGE_BOOST,	/* Dynamic Boost System: RapidBoost and IntelligentBoost */
	PAGE_USB,	/* OmonullOS: USB tethering and file transfer (zusbc) */
	PAGE_POWER,	/* Power Management: the category over Performance, Boost, Battery + sleep */
	PAGE_PASSCODE,	/* the lock screen's passcode (zrn-passcoded): passcodepage.h */
	PAGE_PASSCODE_ENTRY,	/* typing one: new, confirm, current */
	PAGE_PASSCODE_KEY,	/* the recovery key, shown once */
	PAGE_ANIMATION,		/* OmonullOS: animation speed & turnstile presets */
};

enum action {
	ACT_PC_TOGGLE = 800, ACT_PC_CHANGE, ACT_PC_KEY, ACT_PC_BOX, ACT_PC_SUBMIT, ACT_PC_KIND, ACT_PC_ARCHIVE,
	ACT_PC_KEY_DONE, ACT_PC_KEY_SAVE,
	ACT_RINGTONE = 700,
	ACT_APP_SELECT = 600, ACT_APP_BACKGROUND, ACT_APP_BATCH,
	ACT_DATE_AUTO = 500, ACT_DATE_FIELD, ACT_DATE_REGION, ACT_DATE_SAVE, ACT_DATE_SYNC, ACT_DATE_LANG,
	ACT_NONE = 0,
	ACT_OPEN_PAGE,
	ACT_BACK,
	ACT_ACCENT,
	ACT_ACCENT_OPEN,	/* the theme page's box: the picker swivels in over it */
	ACT_PALETTE,	/* the DotMatrix style's palette, as the accent is Metro's */
	ACT_WALL,		/* arg: 0 none, else the photo walls[arg - 1] */
	ACT_WALL_TARGET,	/* arg: 0 start and lock, 1 start, 2 lock */
	ACT_WALL_CAT,		/* arg: the category to open (a folder of photos) */
	ACT_BT_POWER,
	ACT_BT_DEVICE,		/* arg: which device: pair, connect or disconnect it */
	ACT_BT_FORGET,		/* arg: which device */
	ACT_BT_SCAN,
	ACT_BT_MENU,		/* an item of a held device's menu */
	ACT_BT_MENU_CLOSE,
	ACT_COLUMNS,
	ACT_STYLE,		/* arg: the shell's style, 0 Metro, 1 DotMatrix */
	ACT_THEME,		/* arg: Metro's theme, 0 dark, 1 light */
	ACT_FROST,		/* the frosted diffusion switch, toggled */
	ACT_HAPTICS,
	ACT_WIFI_RADIO,
	ACT_WIFI_SUSPEND,
	ACT_WIFI_CONNECT,
	ACT_WIFI_RESCAN,
	ACT_WIFI_PASSWORD,	/* the box */
	ACT_WIFI_SHOW,		/* show what is typed */
	ACT_WIFI_JOIN,
	ACT_WIFI_MENU,		/* an item of the menu a held network opens */
	ACT_WIFI_MENU_CLOSE,
	ACT_WIFI_DETAILS,	/* arg: which network */
	ACT_WIFI_FORGET,
	ACT_WIFI_DISCONNECT,
	ACT_WIFI_AUTO,
	ACT_BRIGHTNESS_STEP,
	ACT_AUTOBRIGHTNESS,
	ACT_OPENTONE,
	ACT_TIMEOUT_CYCLE,
	ACT_SCALE_CYCLE,
	ACT_NAV_SIZE_CYCLE,
	ACT_NAV_ICON,
	ACT_NAV_STYLE,	/* OmonullOS: arg 0 buttons, 1 the line */
	ACT_NAV_HIDE,	/* OmonullOS: the line goes after: arg 0 never, 1 3 s, 2 5 s, 3 10 s */
	ACT_NAV_INK,	/* OmonullOS: the line's colour: arg 0 auto, 1 white, 2 black, 3 accent */
	ACT_PILL_STYLE,	/* OmonullOS: the camera hole's pill: arg an index in PILL_KEYS */
	ACT_KEY_HEIGHT,
	ACT_KEY_SOUND,
	ACT_MOBILE_DATA,
	ACT_USB_TETHER,	/* OmonullOS: /var/lib/zusbc/tether, applied by zusbc (root) */
	ACT_USB_MTP,	/* OmonullOS: /var/lib/zusbc/mtp */
	ACT_ROAMING,
	ACT_NETWORK_MODE,
	ACT_MEDIA_VOL_STEP,
	ACT_RING_VOL_STEP,
	ACT_NOTIFY_VOL_STEP,
	ACT_SYSTEM_VOL_STEP,
	ACT_VOL_KEYS_MEDIA,
	ACT_NOTIFY_DUCK,
	ACT_APP_AUDIO_SINK,
	ACT_APP_AUDIO_RESET,
	ACT_APP_AUDIO_VOL,	/* a slider each: this + 1000 * index in merged audio apps */
	ACT_VIBRATE_RING,
	ACT_VIBRATE_SILENT,
	ACT_VIBE_PATTERN,
	ACT_VIBE_PREVIEW,
	ACT_OPEN_SOUND,
	ACT_BATTERY_SAVER,
	ACT_CPU_GOVERNOR,
	ACT_ZRAM_TOGGLE,
	ACT_SWAPPINESS_STEP,
	ACT_COMP_ALGO_CYCLE,
	ACT_GPU_GOVERNOR,
	ACT_PERF_PROFILE,
	ACT_PERF_DEEPSLEEP,
	ACT_SLEEPD_TOGGLE,	/* SoC-sleep helper (zrn-sleepd) on/off */
	ACT_WOWLAN_TOGGLE,	/* wake Waydroid on a push (WoWLAN) on/off */
	ACT_TICKLE_BATTERY,	/* then _CHARGING, _SAVER, in that order */
	ACT_TICKLE_CHARGING,
	ACT_TICKLE_SAVER,
	ACT_DEV_DEMO_TILES,
	ACT_DEV_SLOW,
	ACT_DEV_MENU_SPEED,
	ACT_ANIM_PRESET,	/* OmonullOS: animation preset (0..4) */
	ACT_LAUNCH_ANIM,	/* OmonullOS: launch_animation on/off */
	ACT_LINE_CARD,		/* OmonullOS: line_card on/off */
	ACT_DEV_TOUCHES,
	ACT_DEV_LOCK,
	ACT_DEV_DEMOLOOP,
	ACT_DEV_DEMOLOOP_STOP,
	ACT_DEV_OPEN_TEST,
	ACT_HAPTIC_STRENGTH,
	ACT_HAPTIC_GROUP,	/* a slider each: this + 1000 * its index into HAPTIC_GROUPS */
	ACT_HAPTIC_TRY,		/* arg: which pulse */
	ACT_APN_FIELD,		/* arg: which box */
	ACT_APN_AUTH,
	ACT_APN_SAVE,
	ACT_PW_FIELD,		/* arg: which box */
	ACT_PW_SHOW,
	ACT_PW_SAVE,
	ACT_LANGUAGE,		/* arg: an enum zt_lang */
	ACT_EMOJI,		/* arg: 0 Google (Noto), 1 Apple */
	ACT_SYMFONT,		/* arg: 0 the user's seguisym.ttf from a file, 1 download from ztOS */
	ACT_EMOJI_DOWNLOAD,	/* Apple Color Emoji, downloaded */
	ACT_MEDIA_DOWNLOAD,	/* ztOS's wallpapers and ringtones, downloaded */
	ACT_COMMONS_DOWNLOAD,	/* the rest of the Commons wallpapers, downloaded */
	ACT_ABOUT_REPO,
	ACT_IB_MODE,		/* arg: 0 off, 1 shadow, 2 on */
	ACT_IB_ENGINE,		/* arg: 0 the processor, 1 SCORE */
	ACT_QUICK_SLOT,		/* then one for each of the eight places */
	ACT_QUICK_LAST = ACT_QUICK_SLOT + 7,
};

/* The kinds of touch that can be felt, each with a switch of its own; the
 * shell reads the same keys. */
static const struct { const char *key, *title, *about; } HAPTIC_GROUPS[] = {
	{ "haptic_system", "System", "Quick actions, volume, notifications, the status bar held" },
	{ "haptic_nav", "Navigation bar", "Back, Start and search; the app switcher" },
	{ "haptic_tiles", "Tiles and lists", "Opening, moving, resizing and pinning" },
	{ "haptic_slide", "Sliders and unlocking", "A notch every tenth of a slider, and the lock screen letting go" },
	{ "haptic_apps", "Inside apps", "Rows, switches and pickers in ztMETRO's own apps" },
	{ "haptic_keys", "Keyboard", "A short, light tick for every key" },
};
#define N_HAPTIC_GROUPS 6

/* The quick actions there are, as the shell names them in `quick`. */
static const char *const QUICK_IDS[] = { "wifi", "data", "bluetooth", "airplane", "rotation",
	"flashlight", "location", "brightness", "settings", "vibrate", "none" };
static const char *const QUICK_NAMES[] = { "Wi-Fi", "Mobile data", "Bluetooth", "Airplane mode",
	"Rotation lock", "Flashlight", "Location", "Brightness", "All settings", "Vibration", "(empty)" };
#define N_QUICK 11

struct network {
	char ssid[64];
	int signal;
	bool secured, in_use, known;
	char security[24];
};

static const struct { const char *name; unsigned color; } ACCENTS[] = {
	{ "lime", 0xa4c400 }, { "green", 0x60a917 }, { "emerald", 0x008a00 },
	{ "teal", 0x00aba9 }, { "cyan", 0x1ba1e2 }, { "cobalt", 0x0050ef },
	{ "indigo", 0x6a00ff }, { "violet", 0xaa00ff }, { "pink", 0xf472d0 },
	{ "magenta", 0xd80073 }, { "crimson", 0xa20025 }, { "red", 0xe51400 },
	{ "orange", 0xfa6800 }, { "amber", 0xf0a30a }, { "yellow", 0xe3c800 },
	{ "brown", 0x825a2c }, { "olive", 0x6d8764 }, { "steel", 0x647687 },
	{ "mauve", 0x76608a }, { "taupe", 0x87794e },
};
#define N_ACCENTS (int)(sizeof(ACCENTS) / sizeof(ACCENTS[0]))

#define MARGIN ZMC_MARGIN

static struct {
	/* Settings state */
	int accent;
	int palette;		/* dotmatrix_palette */
	char start_wall[256], lock_wall[256];	/* the photos, or "" */
	int wall_target;			/* 0 both, 1 Start, 2 lock screen */
	int columns;
	int style;				/* ztRetrofit's look: 0 Metro, 1 DotMatrix */
	int theme;				/* Metro theme: 0 dark (ZMC_THEME_DARK), 1 light */
	int frost;				/* config `frost`: the frosted diffusion of the shell's and the apps' bars, 1 on */
	bool haptics;
	char scale_text[16];

	int brightness;
	bool autobrightness;
	bool opentone;
	int timeout_idx;
	int nav_size_idx;
	int nav_icon_idx;
	int nav_style;		/* OmonullOS: 0 buttons, 1 the line */
	int nav_hide;		/* OmonullOS: index in NAV_HIDE_KEYS */
	int nav_ink;		/* OmonullOS: index in NAV_INK_KEYS */
	int pill_style;		/* OmonullOS: index in PILL_KEYS (the app's name in the camera hole) */
	int scale_idx;

	bool wifi_on, wifi_loading;
	bool wifi_suspend;
	struct network networks[MAX_NETWORKS];
	int n_networks;
	char wifi_status[128];	/* OmonullOS: room for the Uzbek */

	bool mobile_data;
	bool roaming;
	int network_mode;

	int key_height;
	bool key_sound;
	int media_vol;
	int ring_vol;
	int notify_vol;
	int system_vol;
	bool vol_keys_media;
	bool notify_duck;
	bool vibrate_ring;
	bool vibrate_silent;

	bool battery_saver;
	char cpu_gov[32];
	bool zram_enabled;
	int swappiness;
	int comp_algo_idx;
	char gpu_gov[32];

	int perf_profile;	/* 0 power saver, 1 balanced, 2 performance */
	bool perf_deepsleep;
	int tickle[3];		/* mode on battery, plugged in, power saver: 0 none .. 3 high */
	char tickle_now[96];	/* what zrnperfd says it is doing */
	bool sleepd_on;		/* the SoC-sleep helper (zrn-sleepd) is switched on */
	bool wowlan_on;		/* wake Waydroid on a push, to decode the notification */
	char sleep_status[160];	/* the live line from `zrn-sleepd status` */
	bool dev_demo_tiles, dev_slow, dev_touches, dev_lock;
	bool about_show_repo;
	int menu_speed_idx;	/* the UI's animation speed: an index into menu_speeds */
	bool launch_anim;	/* launch_animation: on/off */
	bool line_card;		/* line_card: shrink app into card on gesture */
	int turn_out, turn_gap, turn_app;	/* turnstile timings (ms) */
	int haptic_strength;	/* percent */
	int haptic_group[N_HAPTIC_GROUPS];	/* percent of the strength; 0 off */
	int quick[8];		/* indexes into QUICK_IDS */
} app = {
	/* our default photos (OmonullOS), until a choice is saved (an empty choice is
	 * "none" and is saved as such) */
	.start_wall = "/usr/local/share/backgrounds/ztos/Togʻlar/02.jpg",
	.lock_wall = "/usr/local/share/backgrounds/ztos/Oʻzbekiston/01.jpg",
	.haptic_strength = 80,
	.haptic_group = { 100, 100, 100, 100, 100, 100 },
	.quick = { 0, 1, 2, 3, 4, 5, 7, 8 },
	.accent = 5,
	.frost = 1,
	.columns = 3,
	.haptics = true,
	.brightness = 50,
	.autobrightness = true,
	.timeout_idx = 1,
	.nav_hide = 1,	/* 3 s, as before the setting */
	.nav_size_idx = 0,
	.scale_idx = 1,
	.mobile_data = true,
	.roaming = false,
	.network_mode = 0,
	.key_height = 56,
	.key_sound = true,
	.media_vol = 80,
	.ring_vol = 70,
	.notify_vol = -1,
	.system_vol = 70,
	.vol_keys_media = false,
	.notify_duck = true,
	.vibrate_ring = true,
	.vibrate_silent = true,
	.battery_saver = false,
	.swappiness = 60,
	.comp_algo_idx = 0,
	.perf_profile = 1,
	.perf_deepsleep = true,
	.wowlan_on = true,	/* default: a push thaws Android at once (current behaviour) */
	.menu_speed_idx = 3,	/* 125 % (OmonullOS preset C) */
	.launch_anim = true,
	.line_card = false,
	.turn_out = 110,
	.turn_gap = 60,
	.turn_app = 280,
	.tickle = { 2, 1, 3 },
	.dev_lock = true,
};


static void config_path(char *path, size_t size) {
	const char *home = getenv("HOME");
	snprintf(path, size, "%s/.config/ztmetro/config", home ? home : "");
}

/* OmonullOS: the emoji the whole session draws. Apple's are chosen by a
 * fontconfig file in the user's own configuration (50-user.conf reads it), so
 * no password is asked: it puts "Apple Color Emoji" before the "emoji" family
 * (Pango asks for it on every emoji run, lang und-zsye) and before Noto Color
 * Emoji where that is named. Without the font, fontconfig skips the name and
 * Noto is drawn as before. Programs read fontconfig when they start, so the
 * phone is restarted for it to reach everything. */
#define EMOJI_CONF "60-omonullos-emoji.conf"

static void emoji_conf_dir(char *path, size_t size) {
	const char *config = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
	if (config && config[0] == '/') snprintf(path, size, "%s/fontconfig/conf.d", config);
	else snprintf(path, size, "%s/.config/fontconfig/conf.d", home ? home : "");
}

/* 1 when Apple's are chosen, 0 for Google's */
static int emoji_style(void) {
	char dir[400], path[480];
	emoji_conf_dir(dir, sizeof(dir));
	snprintf(path, sizeof(path), "%s/" EMOJI_CONF, dir);
	return access(path, F_OK) == 0;
}

static void emoji_set(int apple) {
	char dir[400], path[480], tmp[500];
	emoji_conf_dir(dir, sizeof(dir));
	snprintf(path, sizeof(path), "%s/" EMOJI_CONF, dir);
	if (!apple) {
		unlink(path);
		return;
	}
	for (char *p = dir + 1; *p; p++) {	/* mkdir -p */
		if (*p != '/') continue;
		*p = 0;
		mkdir(dir, 0755);
		*p = '/';
	}
	mkdir(dir, 0755);
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	FILE *f = fopen(tmp, "w");
	if (!f) return;
	fputs("<?xml version=\"1.0\"?>\n"
	      "<!DOCTYPE fontconfig SYSTEM \"urn:fontconfig:fonts.dtd\">\n"
	      "<!-- omonullOS Settings > theme > Emoji: Apple. Written by ztsettings;\n"
	      "     choosing Google removes it. Without Apple Color Emoji installed,\n"
	      "     fontconfig skips the name and Noto Color Emoji is drawn. -->\n"
	      "<fontconfig>\n"
	      " <match target=\"pattern\">\n"
	      "  <test qual=\"any\" name=\"family\"><string>emoji</string></test>\n"
	      "  <edit name=\"family\" mode=\"prepend\" binding=\"strong\"><string>Apple Color Emoji</string></edit>\n"
	      " </match>\n"
	      " <match target=\"pattern\">\n"
	      "  <test qual=\"any\" name=\"family\"><string>Noto Color Emoji</string></test>\n"
	      "  <edit name=\"family\" mode=\"prepend\" binding=\"strong\"><string>Apple Color Emoji</string></edit>\n"
	      " </match>\n"
	      "</fontconfig>\n", f);
	if (fclose(f) == 0) rename(tmp, path);
	else unlink(tmp);
}

/* whether fontconfig has the font FAMILY itself, not a stand-in; asked
 * afresh, as it may have been installed since this program started */
static bool font_has(const char *name) {
	FcInitBringUptoDate();
	FcPattern *pattern = FcNameParse((const FcChar8 *)name);
	if (!pattern) return false;
	FcConfigSubstitute(NULL, pattern, FcMatchPattern);
	FcDefaultSubstitute(pattern);
	FcResult result;
	FcPattern *match = FcFontMatch(NULL, pattern, &result);
	FcChar8 *family = NULL;
	bool ok = match && FcPatternGetString(match, FC_FAMILY, 0, &family) == FcResultMatch &&
		strcmp((const char *)family, name) == 0;
	if (match) FcPatternDestroy(match);
	FcPatternDestroy(pattern);
	return ok;
}

/* whether fontconfig has Apple Color Emoji */
static bool emoji_apple_installed(void) {
	return font_has("Apple Color Emoji");
}

/* OmonullOS: something downloaded in the background by a script (ztos-fonts,
 * ztos-emoji: pinned sources, sha256 checked, into the user's own fonts;
 * ztos-media: ztOS's wallpapers and ringtones); its last line says how it
 * went, into NOTE, and INSTALLED says whether it is there now. */
struct font_job {
	const char *command;
	bool (*installed)(void);
	const char *busy, *done;
	char *note;
	size_t note_size;
	FILE *pipe;
	char buf[256];
	size_t len;
};

static void font_job_ready(int fd, void *data) {
	struct font_job *j = data;
	ssize_t n = read(fd, j->buf + j->len, sizeof(j->buf) - 1 - j->len);
	if (n > 0) {
		j->len += (size_t)n;
		if (j->len < sizeof(j->buf) - 1) return;	/* more to come */
	}
	zmc_watch_fd(fd, NULL, NULL);
	pclose(j->pipe);
	j->pipe = NULL;
	j->buf[j->len] = 0;
	char *end = j->buf + strlen(j->buf);
	while (end > j->buf && (end[-1] == '\n' || end[-1] == ' ')) *--end = 0;
	char *last = strrchr(j->buf, '\n');
	last = last ? last + 1 : j->buf;
	if (strcmp(last, "ok") == 0 && j->installed()) {
		snprintf(j->note, j->note_size, "%s", ZT_(j->done));
	} else {
		snprintf(j->note, j->note_size, ZT_("Could not download it (%.80s). Check the internet and try again."),
			strncmp(last, "error: ", 7) == 0 ? last + 7 : last);
	}
	zmc_busy(false);
	zmc_redraw();
}

static void font_job_start(struct font_job *j) {
	if (j->pipe) return;	/* already on its way */
	j->pipe = popen(j->command, "r");
	if (!j->pipe) {
		snprintf(j->note, j->note_size, "%s", ZT_("The font could not be installed."));
		return;
	}
	j->len = 0;
	snprintf(j->note, j->note_size, "%s", ZT_(j->busy));
	zmc_watch_fd(fileno(j->pipe), font_job_ready, j);
	zmc_busy(true);
}

static char emoji_note[200];
static struct font_job emoji_job = {
	"ztos-emoji 2>&1", emoji_apple_installed, "Downloading Apple Color Emoji (116 MB)...",
	"Installed. Restart the phone to see the new emoji everywhere.", emoji_note, sizeof(emoji_note),
	NULL, "", 0,
};

/* OmonullOS: the system apps' glyphs (Phone, Messaging, Camera...) are drawn
 * from Segoe UI Symbol, seguisym.ttf: Microsoft's, so it cannot ship with the
 * system. Every Windows PC has it in C:\Windows\Fonts. The user copies it to
 * the phone (Downloads, the home folder or a USB stick); "install" puts it
 * among their own fonts (no password), and the app list draws its glyphs
 * again. Without it ztapps uses the apps' theme icons. */
static char symfont_note[200];

static bool symfont_installed(void) {
	return font_has("Segoe UI Symbol");
}

/* seguisym.ttf (any case) in DIR, or below it by DEPTH folders */
static bool symfont_find(const char *dir, int depth, char *out, size_t size) {
	DIR *d = opendir(dir);
	if (!d) return false;
	struct dirent *e;
	bool found = false;
	while (!found && (e = readdir(d))) {
		if (e->d_name[0] == '.') continue;
		char path[700];
		snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
		struct stat st;
		if (stat(path, &st) < 0) continue;
		if (S_ISREG(st.st_mode) && strcasecmp(e->d_name, "seguisym.ttf") == 0 && st.st_size > 100000) {
			snprintf(out, size, "%s", path);
			found = true;
		} else if (S_ISDIR(st.st_mode) && depth > 0) {
			found = symfont_find(path, depth - 1, out, size);
		}
	}
	closedir(d);
	return found;
}

/* "download from ztOS": ztos-fonts fetches ztOS's Segoe fonts from its public
 * repository (pinned commit, sha256 checked) in the background. */
static struct font_job symfont_job = {
	"ztos-fonts 2>&1", symfont_installed, "Downloading the fonts from ztOS (7 MB)...",
	"Installed. Restart the phone to see it on Start too.", symfont_note, sizeof(symfont_note),
	NULL, "", 0,
};

/* OmonullOS: ztOS's wallpapers and ringtones (Nokia, Lumia, Windows Phone)
 * are Microsoft's and Nokia's, so omonullOS does not ship them; ztos-media
 * has ztos-media.service fetch them from ztOS's public repository (pinned
 * commit, sha256 checked, 184 MB). It leaves a mark when done. */
static bool media_installed(void) {
	return access("/usr/local/share/backgrounds/ztos/.ztos-media", F_OK) == 0;
}

static char media_note[200];
static struct font_job media_job = {
	"ztos-media 2>&1", media_installed, "Downloading the wallpapers and ringtones from ztOS (184 MB)...",
	"Installed. The new wallpapers and ringtones are in the lists now.", media_note, sizeof(media_note),
	NULL, "", 0,
};

/* OmonullOS, November 2026: the Wikimedia Commons wallpapers. The image
 * ships three; zcommons-walls has zcommons-walls.service fetch the rest
 * (11 series of 16) from Commons and crop them on the phone. It leaves a
 * mark when done. Only where the helper is installed. */
static bool commons_available(void) {
	/* or a status file given for --render (ZTSETTINGS_COMMONS_STATUS) */
	return access("/usr/local/bin/zcommons-walls", X_OK) == 0 || getenv("ZTSETTINGS_COMMONS_STATUS");
}

static bool commons_installed(void) {
	return access("/usr/local/share/backgrounds/ztos/.commons", F_OK) == 0;
}

static char commons_note[200];
static struct font_job commons_job = {
	"zcommons-walls 2>&1", commons_installed, "Downloading the wallpapers from Wikimedia Commons...",
	"Installed. The new wallpapers are in the list now.", commons_note, sizeof(commons_note),
	NULL, "", 0,
};
/* OmonullOS, November 2026: the downloads run in their services whether
 * Settings is open or not; the fetch scripts write how far they are into
 * their status file once a second ("progress DONE TOTAL", in bytes for
 * ztos-media, "progress DONE TOTAL files" for the Commons wallpapers, then
 * "unpack", "ok" or "error: ..."). The theme page shows it as a bar in the
 * accent colour with the size, the speed and the time left, and finds a
 * download already under way when it is opened again. */
struct dl_progress {
	const char *status, *env;	/* the status file; another one for --render */
	struct font_job *job;
	bool (*installed)(void);
	const char *done_text;
	bool running, unpacking, files;
	double done, total;	/* bytes, or files */
	double speed;		/* a second, smoothed */
	double last_done;
	uint32_t last_ms;
};
static struct dl_progress media_dl = {
	"/run/ztos-media.status", "ZTSETTINGS_MEDIA_STATUS", &media_job, media_installed,
	"Installed. The new wallpapers and ringtones are in the lists now.",
};
static struct dl_progress commons_dl = {
	"/run/zcommons-walls.status", "ZTSETTINGS_COMMONS_STATUS", &commons_job, commons_installed,
	"Installed. The new wallpapers are in the list now.",
};

/* read the status file; whether a download is under way */
static bool dl_read(struct dl_progress *p) {
	char line[160] = "", unit[16] = "";
	struct stat st;
	const char *path = getenv(p->env) ? getenv(p->env) : p->status;
	FILE *f = fopen(path, "r");
	if (!f || stat(path, &st) < 0) {
		if (f) fclose(f);
		p->running = p->unpacking = false;
		return p->job->pipe != NULL;
	}
	if (!fgets(line, sizeof(line), f)) line[0] = 0;
	fclose(f);
	/* a fetch that died leaves its last line behind: once a second, or stale */
	bool fresh = time(NULL) - st.st_mtime < 30;
	double d, t;
	p->unpacking = false;
	int n = sscanf(line, "progress %lf %lf %15s", &d, &t, unit);
	if (n >= 2 && fresh) {
		uint32_t now = zmc_now_ms();
		if (p->last_ms && d > p->last_done && now > p->last_ms) {
			double inst = (d - p->last_done) * 1000.0 / (now - p->last_ms);
			p->speed = p->speed > 0 ? p->speed * 0.7 + inst * 0.3 : inst;
		}
		if (d != p->last_done || !p->last_ms) { p->last_done = d; p->last_ms = now; }
		p->done = d;
		p->total = t;
		p->files = n == 3 && !strcmp(unit, "files");
		p->running = true;
	} else if (!strncmp(line, "unpack", 6) && fresh) {
		p->running = p->unpacking = true;
		p->done = p->total;
	} else if (!strncmp(line, "busy", 4) && fresh) {
		p->running = true;
	} else {
		p->running = false;
	}
	return p->running || p->job->pipe != NULL;
}

/* one timer for both: it stops when neither is under way */
static bool dl_tick_one(struct dl_progress *p) {
	bool was = p->running;
	bool on = dl_read(p);
	if (!on) {
		/* finished while Settings was not waiting on it (opened again) */
		if (was && !p->job->pipe && !p->job->note[0]) {
			snprintf(p->job->note, p->job->note_size, "%s", p->installed() ?
				ZT_(p->done_text) : ZT_("The download stopped. Check the internet and try again."));
		}
		p->last_ms = 0;
		p->speed = 0;
	}
	return on;
}

static void media_tick(void) {
	if (zmc.page != PAGE_THEME) {	/* only that page shows it; arrived() starts it again */
		zmc_every(0, NULL);
		return;
	}
	bool a = dl_tick_one(&media_dl);
	bool b = dl_tick_one(&commons_dl);
	if (!a && !b) zmc_every(0, NULL);
	zmc_redraw();
}

static void media_watch(void) {
	bool a = dl_read(&media_dl);
	bool b = dl_read(&commons_dl);
	if (a || b) zmc_every(1000, media_tick);
}

static void fmt_bytes(char *out, size_t size, double b) {
	if (b >= 1e6) snprintf(out, size, "%.1f MB", b / 1e6);
	else snprintf(out, size, "%.0f KB", b / 1e3);
}

static void fmt_amount(const struct dl_progress *p, char *out, size_t size, double v) {
	if (p->files) snprintf(out, size, "%.0f", v);
	else fmt_bytes(out, size, v);
}

/* the bar and its lines; returns the y below */
static double dl_draw(cairo_t *cr, const struct dl_progress *p, double y) {
	double w = zmc.width - 2 * MARGIN;
	double frac = p->total > 0 ? fmin(1.0, p->done / p->total) : 0;
	char head[96];
	if (p->unpacking) {
		snprintf(head, sizeof(head), "%s", ZT_("Unpacking..."));
	} else if (p->total > 0) {
		snprintf(head, sizeof(head), ZT_("Downloading: %d%%"), (int)(frac * 100));
	} else {
		snprintf(head, sizeof(head), "%s", ZT_("Starting the download..."));
	}
	zmc_fg(cr);
	zmc_text(cr, head, FONT_REGULAR, 15, MARGIN, y, w);
	y += 26;
	/* the track, and the accent filling it */
	cairo_set_source_rgb(cr, 0.22, 0.22, 0.22);
	cairo_rectangle(cr, MARGIN, y, w, 6);
	cairo_fill(cr);
	zmc_set_rgb(cr, ACCENTS[app.accent].color);
	cairo_rectangle(cr, MARGIN, y, p->unpacking ? w : w * frac, 6);
	cairo_fill(cr);
	y += 16;
	if (p->total > 0 && !p->unpacking) {
		char done[24], total[24], line[160];
		fmt_amount(p, done, sizeof(done), p->done);
		fmt_amount(p, total, sizeof(total), p->total);
		int n = p->files ? snprintf(line, sizeof(line), ZT_("%s of %s wallpapers"), done, total) :
			snprintf(line, sizeof(line), "%s / %s", done, total);
		if (p->speed > 0) {
			if (!p->files) {
				char sp[24];
				fmt_bytes(sp, sizeof(sp), p->speed);
				n += snprintf(line + n, sizeof(line) - (size_t)n, "  ·  %s/s", sp);
			}
			double left = (p->total - p->done) / p->speed;
			if (left >= 90) {
				snprintf(line + n, sizeof(line) - (size_t)n, ZT_("  ·  about %d min left"), (int)(left / 60 + 0.5));
			} else if (left >= 1) {
				snprintf(line + n, sizeof(line) - (size_t)n, ZT_("  ·  about %d s left"), (int)left);
			}
		}
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, line, FONT_REGULAR, 12, MARGIN, y, w);
		y += 20;
	}
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	y += zmc_text(cr, "It goes on in the background: you can leave Settings.", FONT_REGULAR, 12, MARGIN, y, w) + 12;
	return y;
}

static void symfont_install(void) {
	const char *home = getenv("HOME"), *user = getenv("USER");
	char dir[600], src[700] = "";
	snprintf(dir, sizeof(dir), "%s/Downloads", home ? home : "");
	bool found = symfont_find(dir, 2, src, sizeof(src));
	if (!found) {
		snprintf(dir, sizeof(dir), "%s", home ? home : "");
		found = symfont_find(dir, 0, src, sizeof(src));
	}
	if (!found && user) {	/* a USB stick */
		snprintf(dir, sizeof(dir), "/run/media/%s", user);
		found = symfont_find(dir, 2, src, sizeof(src));
	}
	if (!found) {
		snprintf(symfont_note, sizeof(symfont_note), "%s",
			ZT_("seguisym.ttf was not found in Downloads, the home folder or a USB stick."));
		return;
	}
	if (strchr(src, '\'')) {
		snprintf(symfont_note, sizeof(symfont_note), "%s", ZT_("The file's name cannot be used. Rename it to seguisym.ttf."));
		return;
	}
	char command[1600];
	snprintf(command, sizeof(command),
		"d=\"$HOME/.local/share/fonts/omonullos\" && mkdir -p \"$d\" && "
		"cp -f '%s' \"$d/seguisym.ttf\" && fc-cache -f \"$HOME/.local/share/fonts\" >/dev/null 2>&1 && "
		"rm -f \"${XDG_CACHE_HOME:-$HOME/.cache}/ztmetro/icons\"/segoe-v1-*.a8 && "
		"{ ztapps --once >/dev/null 2>&1 & }", src);
	int rc = system(command);
	snprintf(symfont_note, sizeof(symfont_note), "%s", rc == 0 && symfont_installed()
		? ZT_("Installed. Restart the phone to see it on Start too.")
		: ZT_("The font could not be installed."));
}

static char *trim(char *s) {
	while (*s == ' ' || *s == '\t') s++;
	for (char *e = s + strlen(s) - 1; e >= s && (*e == ' ' || *e == '\t' || *e == '\n'); e--) *e = 0;
	return s;
}

static void read_sys_file(const char *path, char *out, size_t size) {
	out[0] = 0;
	FILE *f = fopen(path, "r");
	if (f) {
		if (fgets(out, (int)size, f)) {
			out[strcspn(out, "\n\r")] = 0;
		}
		fclose(f);
	}
}

/* The whole UI's animation speed, percent of what was measured on the Lumia */
static const int menu_speeds[] = { 50, 75, 100, 125, 150, 200 };
#define N_MENU_SPEEDS 6

static void perf_load(void);
static void auto_load(void);

/* The hub tab last shown: PAGE_MAIN (system) or PAGE_APPS (applications). */
static int hub_tab;

/* The list picker that is open, by its action; 0 when none is. */
static int open_picker;

/* OmonullOS: the line's settings, as the shell reads them */
static const char *const NAV_HIDE_KEYS[] = { "never", "3", "5", "10" };
static const char *const NAV_INK_KEYS[] = { "auto", "white", "black", "accent" };
/* ztMETRO's cutout_pill: E (the default), C, H of the 19.11.2026 designs, or none */
static const char *const PILL_KEYS[] = { "outline", "icon", "dot", "off" };
static int key_index(const char *const *keys, int n, const char *val, int fallback) {
	for (int i = 0; i < n; i++) {
		if (strcmp(keys[i], val) == 0) return i;
	}
	return fallback;
}

static double picker(cairo_t *cr, double y, const char *caption, const char *const *options,
		int count, int selected, int action) {
	return zmc_picker(cr, y, caption, options, count, selected, open_picker == action, action);
}

static void config_load(void) {
	char path[512], line[256];
	config_path(path, sizeof(path));
	FILE *f = fopen(path, "r");
	while (f && fgets(line, sizeof(line), f)) {
		char *eq = strchr(line, '=');
		if (line[0] == '#' || !eq) continue;
		*eq = 0;
		char *key = trim(line), *val = trim(eq + 1);
		if (strcmp(key, "start_wallpaper") == 0) {
			snprintf(app.start_wall, sizeof(app.start_wall), "%s", val);
		} else if (strcmp(key, "lock_wallpaper") == 0) {
			snprintf(app.lock_wall, sizeof(app.lock_wall), "%s", val);
		} else if (strcmp(key, "nav_center_icon") == 0) {
			int n = atoi(val); app.nav_icon_idx = n < 0 ? 0 : n > 4 ? 4 : n;
		} else if (strcmp(key, "nav_style") == 0) {
			app.nav_style = strcmp(val, "line") == 0;
		} else if (strcmp(key, "cutout_pill") == 0) {
			app.pill_style = key_index(PILL_KEYS, 4, val, 0);
		} else if (strcmp(key, "nav_line_hide") == 0) {
			app.nav_hide = key_index(NAV_HIDE_KEYS, 4, val, 1);
		} else if (strcmp(key, "nav_line_color") == 0) {
			app.nav_ink = key_index(NAV_INK_KEYS, 4, val, 0);
		} else if (strcmp(key, "dotmatrix_palette") == 0) {
			int n = isdigit((unsigned char)val[0]) ? atoi(val) : dm_palette_index(val);
			app.palette = n < 0 || n >= DM_PALETTES ? 0 : n;
		} else if (strcmp(key, "accent") == 0) {
			for (int i = 0; i < N_ACCENTS; i++) {
				if (strcmp(ACCENTS[i].name, val) == 0) {
					app.accent = i;
					break;
				}
			}
		} else if (strcmp(key, "key_height") == 0) {
            int n = atoi(val);
            app.key_height = n < 42 ? 42 : n > 72 ? 72 : n;
        } else if (strcmp(key, "key_sound") == 0) {
            app.key_sound = strcmp(val, "off") != 0 && strcmp(val, "0") != 0;
        } else if (strcmp(key, "ring_volume") == 0) {
            app.ring_vol = atoi(val) < 0 ? 0 : atoi(val) > 100 ? 100 : atoi(val);
        } else if (strcmp(key, "media_volume") == 0) {
            app.media_vol = atoi(val) < 0 ? 0 : atoi(val) > 100 ? 100 : atoi(val);
        } else if (strcmp(key, "notify_volume") == 0) {
            int n = atoi(val);
            app.notify_vol = n < 0 ? 0 : n > 100 ? 100 : n;
        } else if (strcmp(key, "system_volume") == 0) {
            int n = atoi(val);
            app.system_vol = n < 0 ? 0 : n > 100 ? 100 : n;
        } else if (strcmp(key, "volume_keys_media") == 0) {
            app.vol_keys_media = strcmp(val, "on") == 0 || strcmp(val, "1") == 0;
        } else if (strcmp(key, "notify_duck") == 0) {
            app.notify_duck = strcmp(val, "off") != 0 && strcmp(val, "0") != 0;
        } else if (strcmp(key, "columns") == 0) {
			app.columns = atoi(val);
		} else if (strcmp(key, "style") == 0) {
			app.style = strcmp(val, "dotmatrix") == 0 || strcmp(val, "1") == 0;
		} else if (strcmp(key, "theme") == 0) {
			app.theme = strcmp(val, "light") == 0 || strcmp(val, "1") == 0;
		} else if (strcmp(key, "frost") == 0) {
			app.frost = !(strcmp(val, "0") == 0 || strcmp(val, "off") == 0);
		} else if (strcmp(key, "haptics") == 0) {
			app.haptics = strcmp(val, "off") != 0 && strcmp(val, "0") != 0;
		} else if (strcmp(key, "haptic_strength") == 0) {
			app.haptic_strength = atoi(val) < 10 ? 10 : atoi(val) > 100 ? 100 : atoi(val);
		} else if (strncmp(key, "haptic_", 7) == 0) {
			for (int g = 0; g < N_HAPTIC_GROUPS; g++) {
				if (strcmp(key, HAPTIC_GROUPS[g].key) == 0) {
					int level = strcmp(val, "off") == 0 ? 0 : strcmp(val, "on") == 0 ? 100 : atoi(val);
					app.haptic_group[g] = level < 0 ? 0 : level > 100 ? 100 : level;
				}
			}
		} else if (strcmp(key, "quick") == 0) {
			char *save = NULL;
			int n = 0;
			for (char *word = strtok_r(val, ", ", &save); word && n < 8; word = strtok_r(NULL, ", ", &save)) {
				for (int q = 0; q < N_QUICK; q++) {
					if (strcmp(word, QUICK_IDS[q]) == 0) {
						app.quick[n++] = q;
						break;
					}
				}
			}
		} else if (strcmp(key, "scale") == 0) {
			snprintf(app.scale_text, sizeof(app.scale_text), "%s", val);
		} else if (strcmp(key, "display_size") == 0) {
			app.scale_idx = strcmp(val, "compact") == 0 ? 0 : strcmp(val, "large") == 0 ? 2 : 1;
		} else if (strcmp(key, "brightness") == 0) {
			app.brightness = atoi(val);
		} else if (strcmp(key, "demo_tiles") == 0) {
			app.dev_demo_tiles = strcmp(val, "on") == 0;
		} else if (strcmp(key, "slow_motion") == 0) {
			app.dev_slow = strcmp(val, "on") == 0;
		} else if (strcmp(key, "menu_speed") == 0) {
			app.menu_speed_idx = 3;
			for (int i = 0; i < N_MENU_SPEEDS; i++) {
				if (menu_speeds[i] == atoi(val)) app.menu_speed_idx = i;
			}
		} else if (strcmp(key, "launch_animation") == 0) {
			app.launch_anim = strcmp(val, "off") != 0 && strcmp(val, "0") != 0;
		} else if (strcmp(key, "line_card") == 0) {
			app.line_card = strcmp(val, "on") == 0 || strcmp(val, "1") == 0;
		} else if (strcmp(key, "turn_out") == 0) {
			int ms = atoi(val);
			if (ms >= 10 && ms <= 3000) app.turn_out = ms;
		} else if (strcmp(key, "turn_gap") == 0) {
			int ms = atoi(val);
			if (ms >= 10 && ms <= 3000) app.turn_gap = ms;
		} else if (strcmp(key, "turn_app") == 0) {
			int ms = atoi(val);
			if (ms >= 10 && ms <= 3000) app.turn_app = ms;
		} else if (strcmp(key, "show_touches") == 0) {
			app.dev_touches = strcmp(val, "on") == 0;
		} else if (strcmp(key, "lock") == 0) {
			app.dev_lock = strcmp(val, "off") != 0;
		} else if (strcmp(key, "timeout") == 0) {
			int t = atoi(val);
			/* 0 = never (timeouts[4]); it read back as 30 s and the next save wrote 30 */
			if (t <= 0) app.timeout_idx = 4;
			else if (t <= 30) app.timeout_idx = 0;
			else if (t <= 60) app.timeout_idx = 1;
			else if (t <= 180) app.timeout_idx = 2;
			else if (t <= 300) app.timeout_idx = 3;
			else app.timeout_idx = 4;
		} else if (strcmp(key, "wifi_suspend") == 0) {
			app.wifi_suspend = strcmp(val, "on") == 0 || strcmp(val, "1") == 0;
		}
	}
	if (f) fclose(f);
	zmc.accent = ACCENTS[app.accent].color;
	zmc.theme = app.theme ? ZMC_THEME_LIGHT : ZMC_THEME_DARK;

	char buf[64];
	read_sys_file("/sys/devices/system/cpu/cpufreq/policy0/scaling_governor", buf, sizeof(buf));
	if (buf[0]) snprintf(app.cpu_gov, sizeof(app.cpu_gov), "%s", buf);
	else snprintf(app.cpu_gov, sizeof(app.cpu_gov), "schedutil");

	read_sys_file(hw_file(hw_gpu(), "governor"), buf, sizeof(buf));
	if (buf[0]) snprintf(app.gpu_gov, sizeof(app.gpu_gov), "%s", buf);
	else snprintf(app.gpu_gov, sizeof(app.gpu_gov), "simple_ondemand");

	read_sys_file("/proc/sys/vm/swappiness", buf, sizeof(buf));
	if (buf[0]) app.swappiness = atoi(buf);
	perf_load();
	auto_load();
}

/* What zrnperfd is set to: it keeps its state where anyone can read it. */
static void perf_load(void) {
	char line[64], tickle_mode[32] = "", tickle_cond[32] = "";
	int apps = 0, paused = 0, audio = 0;
	FILE *f = fopen("/run/zrnperfd.status", "r");
	while (f && fgets(line, sizeof(line), f)) {
		char value[32];
		if (sscanf(line, "profile=%31s", value) == 1) {
			app.perf_profile = strcmp(value, "powersave") == 0 ? 0 :
				strcmp(value, "performance") == 0 ? 2 : 1;
		} else if (sscanf(line, "deepsleep=%31s", value) == 1) {
			app.perf_deepsleep = strcmp(value, "on") == 0;
		}
		static const char *const conditions[] = { "battery", "charging", "saver" };
		static const char *const modes[] = { "none", "nominal", "moderate", "high" };
		for (int c = 0; c < 3; c++) {
			char key[32];
			snprintf(key, sizeof(key), "tickle_%s=", conditions[c]);
			if (strncmp(line, key, strlen(key)) == 0) {
				for (int m = 0; m < 4; m++) {
					if (strncmp(line + strlen(key), modes[m], strlen(modes[m])) == 0) {
						app.tickle[c] = m;
					}
				}
			}
		}
		if (sscanf(line, "tickle=%31s", value) == 1) {
			snprintf(tickle_mode, sizeof(tickle_mode), "%s", value);
		} else if (sscanf(line, "condition=%31s", value) == 1) {
			snprintf(tickle_cond, sizeof(tickle_cond), "%s", value);
		} else if (strncmp(line, "tickle_apps=", 12) == 0) {
			apps = atoi(line + 12);
		} else if (strncmp(line, "tickle_paused=", 14) == 0) {
			paused = atoi(line + 14);
		} else if (strncmp(line, "tickle_audio=", 13) == 0) {
			audio = atoi(line + 13);
		}
	}
	if (f) fclose(f);
	if (tickle_mode[0]) {
		static const char *const said[] = { "on battery", "plugged in", "power saver" };
		const char *cond = strcmp(tickle_cond, "charging") == 0 ? said[1] :
			strcmp(tickle_cond, "saver") == 0 ? said[2] : said[0];
		char mode[32];
		snprintf(mode, sizeof(mode), "%c%s", toupper((unsigned char)tickle_mode[0]), tickle_mode + 1);
		snprintf(app.tickle_now, sizeof(app.tickle_now), ZT_("%s (%s): %d app%s paused, %d playing audio"),
			ZT_(mode), ZT_(cond), paused, paused == 1 ? "" : "s", audio);
		(void)apps;
	} else {
		snprintf(app.tickle_now, sizeof(app.tickle_now), "zrnperfd is not running");
	}
}

/* The SoC-sleep helper's live state: whether it is switched on, whether a push
 * wakes Waydroid, and the one-line status zrn-sleepd keeps in /run. The daemon
 * writes /run/zrn-sleepd/status as `state=`, `why=`, `sleeps=`, `wakes=`;
 * /var/lib/zrn-sleep/enabled is present only while it is on; the WoWLAN choice
 * is /var/lib/zrn-sleep/wake_waydroid (1 on, 0 off). */
static void sleep_load(void) {
	app.sleepd_on = access("/var/lib/zrn-sleep/enabled", F_OK) == 0;
	char buf[32];
	read_sys_file("/var/lib/zrn-sleep/wake_waydroid", buf, sizeof(buf));
	app.wowlan_on = buf[0] ? atoi(buf) != 0 : true;	/* default on */

	char state[32] = "", why[64] = "", sleeps[16] = "", wakes[80] = "", line[200];
	FILE *f = fopen("/run/zrn-sleepd/status", "r");
	while (f && fgets(line, sizeof(line), f)) {
		char v[96];
		if (sscanf(line, "state=%31[^\n]", v) == 1) snprintf(state, sizeof(state), "%s", v);
		else if (sscanf(line, "why=%63[^\n]", v) == 1) snprintf(why, sizeof(why), "%s", v);
		else if (sscanf(line, "sleeps=%15[^\n]", v) == 1) snprintf(sleeps, sizeof(sleeps), "%s", v);
		else if (sscanf(line, "wakes=%79[^\n]", v) == 1) snprintf(wakes, sizeof(wakes), "%s", v);
	}
	if (f) fclose(f);

	if (!app.sleepd_on)
		snprintf(app.sleep_status, sizeof(app.sleep_status), "off");
	else if (!state[0])
		snprintf(app.sleep_status, sizeof(app.sleep_status), "on, zrn-sleepd not running");
	else
		snprintf(app.sleep_status, sizeof(app.sleep_status), "%s%s%s, %s sleeps%s%s",
			state, why[0] ? ", " : "", why,
			sleeps[0] ? sleeps : "0",
			wakes[0] ? ", wakes " : "", wakes);
}

/* `text` as one word of a shell command, whatever is in it: in single quotes,
 * a quote inside written as '\''. */
static void shell_quote(char *out, size_t size, const char *text) {
	size_t o = 0;
	if (size < 4) return;
	out[o++] = '\'';
	for (; *text && o + 6 < size; text++) {
		if (*text == '\'') {
			memcpy(out + o, "'\\''", 4);
			o += 4;
		} else {
			out[o++] = *text;
		}
	}
	out[o++] = '\'';
	out[o] = 0;
}

/* Tell a daemon something, through the pipe it listens on. */
static void pipe_tell(const char *pipe, const char *command) {
	int fd = open(pipe, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd >= 0) {
		if (write(fd, command, strlen(command)) < 0) {}
		close(fd);
	}
}

static void perf_tell(const char *command) {
	pipe_tell("/run/zrnperfd.ctl", command);
}

#include "boostpage.h"
#include "passcodepage.h"

/* Auto brightness is sensord's: it has the light sensor. Without its status
 * the phone has no light sensor to go by (the J5), and nothing is offered. */
static bool light_sensor;

static void auto_load(void) {
	char line[64];
	FILE *f = fopen("/run/ztoscsf-sensors/status", "r");
	if (!f) f = fopen("/run/zrn-sensors/status", "r");
	light_sensor = f != NULL;
	app.autobrightness = false;	/* no daemon, no sensor */
	while (f && fgets(line, sizeof(line), f)) {
		if (strncmp(line, "auto=", 5) == 0) {
			app.autobrightness = strncmp(line + 5, "on", 2) == 0;
		} else if (strncmp(line, "opentone=", 9) == 0) {
			app.opentone = strncmp(line + 9, "on", 2) == 0;
		}
	}
	if (f) fclose(f);
}

/* OmonullOS: the language just picked, until it is in the file */
static int language_picked = -1;

static void config_save(void) {
	static const int timeouts[] = { 30, 60, 180, 300, 0 };
	enum { N_KEYS = 39 + N_HAPTIC_GROUPS };
	struct { const char *key; char value[300]; bool written; } keys[N_KEYS] = {
		{ .key = "accent" }, { .key = "columns" }, { .key = "haptics" },
		{ .key = "brightness" }, { .key = "timeout" }, { .key = "demo_tiles" },
		{ .key = "slow_motion" }, { .key = "show_touches" }, { .key = "lock" },
		{ .key = "menu_speed" }, { .key = "haptic_strength" }, { .key = "quick" },
		{ .key = "wifi_suspend" },
		{ .key = "key_height" }, { .key = "key_sound" },
		{ .key = "ring_volume" }, { .key = "media_volume" },
		{ .key = "language" },
	};
	snprintf(keys[13].value, 32, "%d", app.key_height);
    snprintf(keys[14].value, 32, "%s", app.key_sound ? "on" : "off");
    snprintf(keys[15].value, 32, "%d", app.ring_vol);
    snprintf(keys[16].value, 32, "%d", app.media_vol);
    snprintf(keys[10].value, 32, "%d", app.haptic_strength);
	for (int i = 0; i < 8; i++) {
		size_t at = strlen(keys[11].value);
		snprintf(keys[11].value + at, sizeof(keys[11].value) - at, "%s%s", i ? "," : "", QUICK_IDS[app.quick[i]]);
	}
	snprintf(keys[12].value, 32, "%s", app.wifi_suspend ? "on" : "off");
	snprintf(keys[17].value, 32, "%s", zt_lang_code(language_picked >= 0 ? (enum zt_lang)language_picked : zt_lang()));
	for (int g = 0; g < N_HAPTIC_GROUPS; g++) {
		keys[18 + g].key = HAPTIC_GROUPS[g].key;
		snprintf(keys[18 + g].value, 32, "%d", app.haptic_group[g]);
	}
	keys[18 + N_HAPTIC_GROUPS].key = "start_wallpaper";
	snprintf(keys[18 + N_HAPTIC_GROUPS].value, sizeof(keys[0].value), "%s", app.start_wall);
	keys[19 + N_HAPTIC_GROUPS].key = "lock_wallpaper";
	snprintf(keys[19 + N_HAPTIC_GROUPS].value, sizeof(keys[0].value), "%s", app.lock_wall);
	keys[20 + N_HAPTIC_GROUPS].key = "nav_center_icon";
	snprintf(keys[20 + N_HAPTIC_GROUPS].value, 32, "%d", app.nav_icon_idx);
	static const char *const sizes[] = { "compact", "standard", "large" };
	keys[21 + N_HAPTIC_GROUPS].key = "display_size";
	snprintf(keys[21 + N_HAPTIC_GROUPS].value, 32, "%s", sizes[app.scale_idx]);
	keys[22 + N_HAPTIC_GROUPS].key = "style";
	snprintf(keys[22 + N_HAPTIC_GROUPS].value, 32, "%s", app.style ? "dotmatrix" : "metro");
	keys[23 + N_HAPTIC_GROUPS].key = "dotmatrix_palette";
	snprintf(keys[23 + N_HAPTIC_GROUPS].value, 32, "%s", dm_palette_names[app.palette]);
	keys[24 + N_HAPTIC_GROUPS].key = "nav_style";
	snprintf(keys[24 + N_HAPTIC_GROUPS].value, 32, "%s", app.nav_style ? "line" : "buttons");
	keys[25 + N_HAPTIC_GROUPS].key = "nav_line_hide";
	snprintf(keys[25 + N_HAPTIC_GROUPS].value, 32, "%s", NAV_HIDE_KEYS[app.nav_hide & 3]);
	keys[26 + N_HAPTIC_GROUPS].key = "nav_line_color";
	snprintf(keys[26 + N_HAPTIC_GROUPS].value, 32, "%s", NAV_INK_KEYS[app.nav_ink & 3]);
	keys[27 + N_HAPTIC_GROUPS].key = "cutout_pill";
	snprintf(keys[27 + N_HAPTIC_GROUPS].value, 32, "%s", PILL_KEYS[app.pill_style & 3]);
	keys[28 + N_HAPTIC_GROUPS].key = "theme";
	snprintf(keys[28 + N_HAPTIC_GROUPS].value, 32, "%s", app.theme ? "light" : "dark");
	keys[29 + N_HAPTIC_GROUPS].key = "frost";
	snprintf(keys[29 + N_HAPTIC_GROUPS].value, 32, "%d", app.frost ? 1 : 0);
	keys[30 + N_HAPTIC_GROUPS].key = "notify_volume";
	snprintf(keys[30 + N_HAPTIC_GROUPS].value, 32, "%d", app.notify_vol >= 0 ? app.notify_vol : app.ring_vol);
	keys[31 + N_HAPTIC_GROUPS].key = "system_volume";
	snprintf(keys[31 + N_HAPTIC_GROUPS].value, 32, "%d", app.system_vol);
	keys[32 + N_HAPTIC_GROUPS].key = "volume_keys_media";
	snprintf(keys[32 + N_HAPTIC_GROUPS].value, 32, "%s", app.vol_keys_media ? "on" : "off");
	keys[33 + N_HAPTIC_GROUPS].key = "notify_duck";
	snprintf(keys[33 + N_HAPTIC_GROUPS].value, 32, "%s", app.notify_duck ? "on" : "off");
	keys[34 + N_HAPTIC_GROUPS].key = "launch_animation";
	snprintf(keys[34 + N_HAPTIC_GROUPS].value, 32, "%s", app.launch_anim ? "on" : "off");
	keys[35 + N_HAPTIC_GROUPS].key = "line_card";
	snprintf(keys[35 + N_HAPTIC_GROUPS].value, 32, "%s", app.line_card ? "on" : "off");
	keys[36 + N_HAPTIC_GROUPS].key = "turn_out";
	snprintf(keys[36 + N_HAPTIC_GROUPS].value, 32, "%d", app.turn_out);
	keys[37 + N_HAPTIC_GROUPS].key = "turn_gap";
	snprintf(keys[37 + N_HAPTIC_GROUPS].value, 32, "%d", app.turn_gap);
	keys[38 + N_HAPTIC_GROUPS].key = "turn_app";
	snprintf(keys[38 + N_HAPTIC_GROUPS].value, 32, "%d", app.turn_app);
	snprintf(keys[0].value, 32, "%s", ACCENTS[app.accent].name);
	snprintf(keys[1].value, 32, "%d", app.columns);
	snprintf(keys[2].value, 32, "%s", app.haptics ? "on" : "off");
	snprintf(keys[3].value, 32, "%d", app.brightness);
	snprintf(keys[4].value, 32, "%d", timeouts[app.timeout_idx]);
	snprintf(keys[5].value, 32, "%s", app.dev_demo_tiles ? "on" : "off");
	snprintf(keys[6].value, 32, "%s", app.dev_slow ? "on" : "off");
	snprintf(keys[7].value, 32, "%s", app.dev_touches ? "on" : "off");
	snprintf(keys[8].value, 32, "%s", app.dev_lock ? "on" : "off");
	snprintf(keys[9].value, 32, "%d", menu_speeds[app.menu_speed_idx]);
	zmc.accent = ACCENTS[app.accent].color;
	zmc.theme = app.theme ? ZMC_THEME_LIGHT : ZMC_THEME_DARK;

	char path[512], tmp[512], line[256];
	config_path(path, sizeof(path));
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	FILE *in = fopen(path, "r"), *out = fopen(tmp, "w");
	if (!out) {
		if (in) fclose(in);
		return;
	}
	/* lines we do not know are kept as they are */
	while (in && fgets(line, sizeof(line), in)) {
		char copy[256];
		snprintf(copy, sizeof(copy), "%s", line);
		char *eq = strchr(copy, '=');
		bool ours = false;
		if (copy[0] != '#' && eq) {
			*eq = 0;
			char *key = trim(copy);
			for (int i = 0; i < N_KEYS; i++) {
				if (strcmp(key, keys[i].key) == 0) {
					if (!keys[i].written) {
						fprintf(out, "%s = %s\n", keys[i].key, keys[i].value);
					}
					keys[i].written = ours = true;
				}
			}
		}
		if (!ours) fputs(line, out);
	}
	if (in) fclose(in);
	for (int i = 0; i < N_KEYS; i++) {
		if (!keys[i].written) fprintf(out, "%s = %s\n", keys[i].key, keys[i].value);
	}
	fclose(out);
	rename(tmp, path);

	if (system("pkill -HUP -x ztmetro 2>/dev/null") != 0) {}
}

/* Keep it in the config (the shell is told by config_save), then speak it. */
static void language_set(int lang) {
	language_picked = lang == ZT_EN ? ZT_EN : ZT_UZ;
	config_save();
	zt_lang_reload();
	language_picked = -1;
	zmc_redraw();
}

static char *nm_field(char **cursor) {
	char *start = *cursor, *out = start, *in = start;
	if (!start) return "";
	while (*in && *in != ':' && *in != '\n') {
		if (*in == '\\' && in[1]) in++;
		*out++ = *in++;
	}
	*cursor = *in == ':' ? in + 1 : NULL;
	*out = 0;
	return start;
}

/*
 * The Wi-Fi page. NetworkManager takes a second or two to answer, so it is
 * asked in the background: one shell pipeline prints the radio state, the
 * networks in range and the saved connections, and the main loop collects
 * what it prints while the loading dots run. Nothing waits on it.
 */
#define WIFI_QUERY "nmcli radio wifi 2>/dev/null; echo @list; " \
	"nmcli -t -f IN-USE,SSID,SIGNAL,SECURITY device wifi list 2>/dev/null; echo @known; " \
	"nmcli -t -f NAME connection show 2>/dev/null"

static void bt_summary(char *out, size_t size);	/* Bluetooth, below */
static void usb_summary(char *out, size_t size);	/* OmonullOS: USB, below */
static FILE *wifi_pipe;
static char wifi_buf[16384];
static size_t wifi_len;

static void wifi_parse(char *text) {
	int section = 0, n_known = 0;
	static char known[48][64];
	app.n_networks = 0;
	app.wifi_on = false;
	for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n")) {
		if (strcmp(line, "@list") == 0 || strcmp(line, "@known") == 0) {
			section++;
		} else if (section == 0) {
			app.wifi_on = strncmp(line, "enabled", 7) == 0;
		} else if (section == 1 && app.n_networks < MAX_NETWORKS) {
			char *cursor = line;
			char *in_use = nm_field(&cursor), *ssid = nm_field(&cursor);
			char *signal = nm_field(&cursor), *security = nm_field(&cursor);
			bool seen = !ssid[0];
			for (int i = 0; i < app.n_networks; i++) {
				if (strcmp(app.networks[i].ssid, ssid) == 0) seen = true;
			}
			if (seen) continue;
			struct network *n = &app.networks[app.n_networks++];
			snprintf(n->ssid, sizeof(n->ssid), "%s", ssid);
			n->signal = atoi(signal);
			n->secured = security[0] && strcmp(security, "--") != 0;
			snprintf(n->security, sizeof(n->security), "%s", n->secured ? security : "open");
			n->in_use = in_use[0] == '*';
		} else if (section == 2 && n_known < 48) {
			char *cursor = line;
			snprintf(known[n_known++], 64, "%s", nm_field(&cursor));
		}
	}
	for (int i = 0; i < app.n_networks; i++) {
		struct network *n = &app.networks[i];
		n->known = n->in_use;
		for (int k = 0; k < n_known; k++) {
			if (strcmp(known[k], n->ssid) == 0) n->known = true;
		}
	}
	if (!app.wifi_on) app.n_networks = 0;
}

/* The network being joined with a password just typed, and that password. */
static char wifi_joining[64], wifi_join_ssid[64], wifi_password[80];
static bool wifi_show_password, wifi_typing;

static void wifi_ready(int fd, void *data) {
	ssize_t n = read(fd, wifi_buf + wifi_len, sizeof(wifi_buf) - 1 - wifi_len);
	if (n > 0) {
		wifi_len += (size_t)n;
		if (wifi_len < sizeof(wifi_buf) - 1) return;	/* more to come */
	}
	zmc_watch_fd(fd, NULL, NULL);
	pclose(wifi_pipe);
	wifi_pipe = NULL;
	wifi_buf[wifi_len] = 0;
	wifi_parse(wifi_buf);
	app.wifi_loading = false;
	app.wifi_status[0] = 0;
	if (wifi_joining[0]) {
		/* a network was being joined: did it take? */
		bool joined = false;
		for (int i = 0; i < app.n_networks; i++) {
			joined |= app.networks[i].in_use && strcmp(app.networks[i].ssid, wifi_joining) == 0;
		}
		snprintf(app.wifi_status, sizeof(app.wifi_status), joined ? ZT_("connected to %.40s") :
			ZT_("could not connect to %.40s: check the password"), wifi_joining);
		wifi_joining[0] = 0;
	}
	zmc_busy(false);
	zmc_redraw();
}

/* Ask again, after running `first` (a shell command, or NULL). */
static void wifi_refresh(const char *first) {
	if (wifi_pipe) return;	/* an answer is already on its way */
	char command[1024];
	snprintf(command, sizeof(command), "%s%s" WIFI_QUERY, first ? first : "", first ? "; " : "");
	wifi_pipe = popen(command, "r");
	if (!wifi_pipe) return;
	wifi_len = 0;
	app.wifi_loading = true;
	zmc_watch_fd(fileno(wifi_pipe), wifi_ready, NULL);
	zmc_busy(true);
}

/* The same, waiting for the answer: only for drawing a page into a file. */
static void wifi_load(void) {
	FILE *p = popen(WIFI_QUERY, "r");
	if (!p) return;
	wifi_len = fread(wifi_buf, 1, sizeof(wifi_buf) - 1, p);
	pclose(p);
	wifi_buf[wifi_len] = 0;
	wifi_parse(wifi_buf);
}


/* The hub shows the connection under "Wi-Fi". Asking NetworkManager takes a
 * tenth of a second or more, and a page is drawn on the same thread as every
 * frame, so it is asked in the background: the hub shows what it said last,
 * and is drawn again when a different answer arrives. */
static char summary_now[96];
static uint32_t summary_at;
static FILE *summary_pipe;
static char summary_buf[1024];
static size_t summary_len;

static void summary_parse(const char *text, char *out, size_t size) {
	char line[160];
	snprintf(out, size, "off");
	while (*text) {
		size_t n = strcspn(text, "\n");
		snprintf(line, sizeof(line), "%.*s", (int)(n < sizeof(line) - 1 ? n : sizeof(line) - 1), text);
		text += n + (text[n] ? 1 : 0);
		char *cursor = line;
		char *type = nm_field(&cursor), *state = nm_field(&cursor), *name = nm_field(&cursor);
		if (strcmp(type, "wifi") == 0) {
			if (strcmp(state, "connected") == 0) {
				snprintf(out, size, "%s", name);
			} else if (strcmp(state, "unavailable") != 0) {
				snprintf(out, size, "not connected");
			}
			break;
		}
	}
}

static void summary_ready(int fd, void *data) {
	ssize_t n = read(fd, summary_buf + summary_len, sizeof(summary_buf) - 1 - summary_len);
	if (n > 0) {
		summary_len += (size_t)n;
		if (summary_len < sizeof(summary_buf) - 1) return;	/* more to come */
	}
	zmc_watch_fd(fd, NULL, NULL);
	pclose(summary_pipe);
	summary_pipe = NULL;
	summary_buf[summary_len] = 0;
	char fresh[96];
	summary_parse(summary_buf, fresh, sizeof(fresh));
	if (strcmp(fresh, summary_now) != 0) {
		snprintf(summary_now, sizeof(summary_now), "%s", fresh);
		zmc_redraw();	/* only when it says something new */
	}
}

static void wifi_summary(char *out, size_t size) {
	uint32_t now = zmc_now_ms();
	if (!zmc.configured) {
		/* drawing a page into a file: wait for the answer */
		FILE *p = popen("nmcli -t -f TYPE,STATE,CONNECTION device 2>/dev/null", "r");
		size_t len = p ? fread(summary_buf, 1, sizeof(summary_buf) - 1, p) : 0;
		if (p) pclose(p);
		summary_buf[len] = 0;
		summary_parse(summary_buf, summary_now, sizeof(summary_now));
	} else if (!summary_pipe && (!summary_at || now - summary_at > 5000)) {
		summary_at = now;
		summary_pipe = popen("nmcli -t -f TYPE,STATE,CONNECTION device 2>/dev/null", "r");
		if (summary_pipe) {
			summary_len = 0;
			zmc_watch_fd(fileno(summary_pipe), summary_ready, NULL);
		}
	}
	snprintf(out, size, "%s", summary_now[0] ? summary_now : "\u2026");
}

/* ---- the mobile network: what ztoscorenetworkingd reports, and the access point ---- */

#define APN_FILE "/etc/ztoscorenetworking/apn"

static struct {
	char sim[16], operator[48], registered[16], tech[8], net_mode[8];
	bool data, data_on, known;
} cell;
static char apn_field[3][102] = { "dialogbb", "", "" };	/* apn, user, password */
static int apn_auth, apn_focus = -1;
static char apn_note[96];

static void cell_load(void) {
	char line[128];
	FILE *f = fopen("/run/ztoscorenetworking/status", "r");
	if (!f) f = fopen("/run/zrn-modem/status", "r");
	memset(&cell, 0, sizeof(cell));
	cell.known = f != NULL;
	while (f && fgets(line, sizeof(line), f)) {
		char *eq = strchr(line, '=');
		if (!eq) continue;
		*eq = 0;
		char *v = eq + 1;
		v[strcspn(v, "\n")] = 0;
		if (!strcmp(line, "sim")) snprintf(cell.sim, sizeof(cell.sim), "%s", v);
		else if (!strcmp(line, "operator")) snprintf(cell.operator, sizeof(cell.operator), "%s", v);
		else if (!strcmp(line, "registered")) snprintf(cell.registered, sizeof(cell.registered), "%s", v);
		else if (!strcmp(line, "tech")) snprintf(cell.tech, sizeof(cell.tech), "%s", v);
		else if (!strcmp(line, "net_mode")) snprintf(cell.net_mode, sizeof(cell.net_mode), "%s", v);
		else if (!strcmp(line, "data")) cell.data = atoi(v) > 0;
		else if (!strcmp(line, "data_on")) cell.data_on = atoi(v) > 0;
	}
	if (f) fclose(f);
	app.mobile_data = cell.data_on;
}

static bool about_beyondx(void);

/* OmonullOS: what the phone is made of, by phone. The S9's lines are
 * upstream's; on the S10 5G our kernel has no cpufreq or devfreq yet, so its
 * clusters and GPU show how fast they can go instead of a made-up reading.
 * (After the device_fact() idea in Davitekk/ztOS starqltechn-port.) */
struct dev_cluster {
	const char *label;	/* a key of ztlang */
	const char *freq;	/* cpufreq's scaling_cur_freq, kHz */
	double fallback;	/* MHz, when there is none (the S9's way) */
	const char *range;	/* the S9's "(min - max MHz)" */
	int max_mhz;		/* without cpufreq: "up to" this */
};
struct dev_facts {
	const char *soc_entry;	/* "Exynos 98x0 (8 cores), %s" (governor) */
	const char *soc;
	struct dev_cluster cl[3];
	const char *ram;	/* the system page's line */
	const char *ram_kind;
	const char *storage;
	const char *gpu_entry;	/* "... (%s), 60 FPS" (governor) */
	const char *gpu;
	const char *gpu_freqs;	/* the S9's list, or NULL: "up to gpu_max" */
	int gpu_max;
	const char *display;
	const char *battery;
};

static const struct dev_facts DEV_S9 = {
	"Exynos 9810 (8 cores), %s", "Samsung Exynos 9810 (10nm LPP)",
	{ { "LITTLE Cluster (Cores 0-3, Cortex-A55)", "/sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq",
	    1794.0, "350 - 1794 MHz", 0 },
	  { "BIG Cluster (Cores 4-7, M3 Cheetah)", "/sys/devices/system/cpu/cpufreq/policy4/scaling_cur_freq",
	    2704.0, "400 - 2704 MHz", 0 } },
	"3.5 GB RAM", "Physical Memory (LPDDR4X)", "UFS 2.1 Storage",
	"Mali-G72 MP18 (%s), 60 FPS", "ARM Mali-G72 MP18 (Bifrost)", "260, 455, 572 MHz", 572,
	"Super AMOLED 1440x2960 @ 60.00 Hz", "3000 mAh Li-Ion, Health Good",
};

static const struct dev_facts DEV_S10_5G = {
	"Exynos 9820 (8 cores), %s", "Samsung Exynos 9820 (8nm LPP)",
	{ { "LITTLE Cluster (Cores 0-3, Cortex-A55)", "/sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq",
	    0, NULL, 1950 },
	  { "MIDDLE Cluster (Cores 4-5, Cortex-A75)", "/sys/devices/system/cpu/cpufreq/policy4/scaling_cur_freq",
	    0, NULL, 2310 },
	  { "BIG Cluster (Cores 6-7, Exynos M4)", "/sys/devices/system/cpu/cpufreq/policy6/scaling_cur_freq",
	    0, NULL, 2730 } },
	"8 GB RAM", "Physical Memory (LPDDR4X)", "UFS 3.0 Storage",
	"Mali-G76 MP12 (%s), 60 FPS", "ARM Mali-G76 MP12 (Bifrost)", NULL, 702,
	"Dynamic AMOLED 1440x3040 @ 60.00 Hz", "4500 mAh Li-Ion, Health Good",
};

static const struct dev_facts *dev(void) {
	static const struct dev_facts *facts;
	if (!facts) {
		facts = about_beyondx() ? &DEV_S10_5G : &DEV_S9;
	}
	return facts;
}
static int brightness_now(void);

static double draw_main(cairo_t *cr) {
	double y = zmc_pivot_next(cr, "system", "applications", ACT_OPEN_PAGE, PAGE_APPS);
	char detail[128], wifi[96];

	snprintf(detail, sizeof(detail), ZT_("accent: %s, %d columns"),
		ZT_(ACCENTS[app.accent].name), app.columns);
	y = zmc_entry(cr, y, "theme", detail, ACT_OPEN_PAGE, PAGE_THEME);
	y = zmc_entry(cr, y, "navigation bar", "choose the centre icon", ACT_OPEN_PAGE, PAGE_NAVIGATION);

	/* the screen's real level: the config's is only where it last started,
	 * and auto brightness moves on from it */
	int bright_now = brightness_now();
	snprintf(detail, sizeof(detail), ZT_("%d%% brightness, %s timeout"),
		bright_now > 0 ? bright_now : app.brightness, ZT_(app.timeout_idx == 4 ? "Never" : "1 min"));
	y = zmc_entry(cr, y, "display", detail, ACT_OPEN_PAGE, PAGE_DISPLAY);
	if (!app.launch_anim) {
		snprintf(detail, sizeof(detail), "%s", ZT_("off (instant)"));
	} else if (menu_speeds[app.menu_speed_idx] == 125 && app.turn_out == 110 && app.turn_gap == 60 && app.turn_app == 280) {
		snprintf(detail, sizeof(detail), "%s", ZT_("fast (125%)"));
	} else if (menu_speeds[app.menu_speed_idx] == 75 && app.turn_out == 180 && app.turn_gap == 170 && app.turn_app == 520) {
		snprintf(detail, sizeof(detail), "%s", ZT_("classic (75%)"));
	} else if (menu_speeds[app.menu_speed_idx] == 100 && app.turn_out == 180 && app.turn_gap == 110 && app.turn_app == 300) {
		snprintf(detail, sizeof(detail), "%s", ZT_("Lumia (100%)"));
	} else if (menu_speeds[app.menu_speed_idx] == 200 && app.turn_out == 75 && app.turn_gap == 35 && app.turn_app == 180) {
		snprintf(detail, sizeof(detail), "%s", ZT_("very fast (200%)"));
	} else {
		snprintf(detail, sizeof(detail), "%d%%", menu_speeds[app.menu_speed_idx]);
	}
	y = zmc_entry(cr, y, "animation speed", detail, ACT_OPEN_PAGE, PAGE_ANIMATION);
	y = zmc_entry(cr, y, "passcode", pc_summary(), ACT_OPEN_PAGE, PAGE_PASSCODE);

	y = zmc_entry(cr, y, "language", zt_lang() == ZT_EN ? "English" : "\u00d6zbek\u00e7a", ACT_OPEN_PAGE, PAGE_LANGUAGE);

	wifi_summary(wifi, sizeof(wifi));
	y = zmc_entry(cr, y, "Wi-Fi", wifi, ACT_OPEN_PAGE, PAGE_WIFI);

	bt_summary(detail, sizeof(detail));
	y = zmc_entry(cr, y, "Bluetooth", detail, ACT_OPEN_PAGE, PAGE_BLUETOOTH);

	usb_summary(detail, sizeof(detail));
	y = zmc_entry(cr, y, "USB", detail, ACT_OPEN_PAGE, PAGE_USB);

	cell_load();
	snprintf(detail, sizeof(detail), "%s%s%s%s", cell.operator[0] ? cell.operator : ZT_("no service"),
		cell.tech[0] ? ", " : "", cell.tech, ZT_(!cell.data_on ? ", data off" : cell.data ?
		", data connected" : ", data on"));
	y = zmc_entry(cr, y, "cellular + SIM", detail, ACT_OPEN_PAGE, PAGE_MOBILE);

	snprintf(detail, sizeof(detail), ZT_("media %d%%, ring %d%%"), app.media_vol, app.ring_vol);
	y = zmc_entry(cr, y, "ringtones + sounds", detail, ACT_OPEN_PAGE, PAGE_AUDIO);

	if (!app.haptics) {
		snprintf(detail, sizeof(detail), "off");
	} else {
		int on = 0;
		for (int g = 0; g < N_HAPTIC_GROUPS; g++) on += app.haptic_group[g] > 0;
		snprintf(detail, sizeof(detail), ZT_("on, strength %d%%, %d of %d kinds"), app.haptic_strength,
			on, N_HAPTIC_GROUPS);
	}
	y = zmc_entry(cr, y, "haptics", detail, ACT_OPEN_PAGE, PAGE_HAPTICS);

	snprintf(detail, sizeof(detail), "%s, %s, %s, %s\u2026", ZT_(QUICK_NAMES[app.quick[0]]),
		ZT_(QUICK_NAMES[app.quick[1]]), ZT_(QUICK_NAMES[app.quick[2]]), ZT_(QUICK_NAMES[app.quick[3]]));
	y = zmc_entry(cr, y, "notifications + actions", detail, ACT_OPEN_PAGE, PAGE_QUICK);

	char bat_buf[32];
	read_sys_file(hw_file(hw_battery(), "capacity"), bat_buf, sizeof(bat_buf));
	int bat = bat_buf[0] ? atoi(bat_buf) : -1;
	const char *pm = app.battery_saver ? "battery saver on" : (about_beyondx() ? "profiles, boost" : "profiles, boost, sleep");
	if (bat >= 0) snprintf(detail, sizeof(detail), "%d%%, %s", bat, ZT_(pm));
	else snprintf(detail, sizeof(detail), "%s", ZT_(pm));
	y = zmc_entry(cr, y, "power management", detail, ACT_OPEN_PAGE, PAGE_POWER);

	snprintf(detail, sizeof(detail), ZT_(dev()->soc_entry), app.cpu_gov);
	y = zmc_entry(cr, y, "processor", detail, ACT_OPEN_PAGE, PAGE_CPU);

	snprintf(detail, sizeof(detail), "%s, swappiness %d", dev()->ram, app.swappiness);
	y = zmc_entry(cr, y, "virtual memory", detail, ACT_OPEN_PAGE, PAGE_VM);

	snprintf(detail, sizeof(detail), dev()->gpu_entry, app.gpu_gov);
	y = zmc_entry(cr, y, "graphics", detail, ACT_OPEN_PAGE, PAGE_GPU);

	y = zmc_entry(cr, y, "date + region", "date, time zone and regional formats", ACT_OPEN_PAGE, PAGE_DATE);
	y = zmc_entry(cr, y, "password", "the one sudo and other system prompts ask for", ACT_OPEN_PAGE, PAGE_PASSWORD);

	y = zmc_entry(cr, y, "about", about_beyondx() ? "Samsung Galaxy S10 5G, omonullOS Mobile" :
		"Samsung Galaxy S9, omonullOS Mobile", ACT_OPEN_PAGE, PAGE_ABOUT);

	return y + 20;
}

/* Read ztapps' already sorted and deduplicated list and its cached glyphs.
 * Keep each list page below the core's hit and texture limits. */
#define SETTINGS_MAX_APPS 1024
#define SETTINGS_APPS_BATCH 64
static struct settings_app {
	char name[256], id[256], key[128];
	cairo_surface_t *icon;
	bool icon_loaded;
} installed_apps[SETTINGS_MAX_APPS];
static int installed_count, installed_selected, installed_batch;
static char background_error[160];

static void settings_cache_path(char *path, size_t size, const char *below) {
	const char *cache = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
	if (cache && *cache) snprintf(path, size, "%s/ztmetro/%s", cache, below);
	else snprintf(path, size, "%s/.cache/ztmetro/%s", home ? home : "", below);
}

static void installed_load(void) {
	for (int i = 0; i < installed_count; i++)
		if (installed_apps[i].icon) cairo_surface_destroy(installed_apps[i].icon);
	memset(installed_apps, 0, sizeof(installed_apps));
	installed_count = installed_batch = 0;
	bg_reload();
	char path[768], line[2048];
	settings_cache_path(path, sizeof(path), "apps");
	FILE *f = fopen(path, "r");
	if (!f) return;
	while (fgets(line, sizeof(line), f) && installed_count < SETTINGS_MAX_APPS) {
		line[strcspn(line, "\r\n")] = 0;
		char *key = strchr(line, '|'), *command = key ? strchr(key + 1, '|') : NULL;
		if (!command || !line[0]) continue;
		*key++ = 0;
		*command++ = 0;
		char *desktop = strrchr(command, '|');
		if (!desktop || !desktop[1]) continue;
		*desktop++ = 0;
		const char *id = strrchr(desktop, '/');
		id = id ? id + 1 : desktop;
		size_t len = strlen(id);
		if (len <= 8 || strcmp(id + len - 8, ".desktop")) continue;
		struct settings_app *a = &installed_apps[installed_count++];
		snprintf(a->name, sizeof(a->name), "%s", line);
		snprintf(a->key, sizeof(a->key), "%s", key);
		snprintf(a->id, sizeof(a->id), "%.*s", (int)len - 8, id);
	}
	fclose(f);
}

static cairo_surface_t *installed_icon(struct settings_app *a) {
	if (a->icon_loaded) return a->icon;
	a->icon_loaded = true;
	if (!a->key[0] || !strcmp(a->key, "-") || strchr(a->key, '/')) return NULL;
	char path[768], below[160];
	snprintf(below, sizeof(below), "icons/%s.a8", a->key);
	settings_cache_path(path, sizeof(path), below);
	FILE *f = fopen(path, "rb");
	if (!f) return NULL;
	unsigned char head[8];
	if (fread(head, 1, 8, f) == 8 && !memcmp(head, "ZA8", 3)) {
		int w = head[4] | head[5] << 8, h = head[6] | head[7] << 8;
		if (w > 0 && h > 0 && w <= 512 && h <= 512) {
			cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
			unsigned char *data = cairo_image_surface_get_data(surface);
			int stride = cairo_image_surface_get_stride(surface);
			bool ok = cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS;
			for (int y = 0; y < h && ok; y++) {
				unsigned char row[512];
				ok = fread(row, 1, w, f) == (size_t)w;
				for (int x = 0; x < w && ok; x++)
					((uint32_t *)(data + y * stride))[x] = (uint32_t)row[x] * 0x01010101u;
			}
			if (ok) { cairo_surface_mark_dirty(surface); a->icon = surface; }
			else cairo_surface_destroy(surface);
		}
	}
	fclose(f);
	return a->icon;
}

static void installed_draw_icon(cairo_t *cr, struct settings_app *a, double y) {
	cairo_surface_t *icon = installed_icon(a);
	cairo_save(cr);
	cairo_translate(cr, MARGIN, y + 5);
	if (icon) {
		cairo_scale(cr, 40.0 / cairo_image_surface_get_width(icon), 40.0 / cairo_image_surface_get_height(icon));
		cairo_set_source_surface(cr, icon, 0, 0);
		cairo_paint(cr);
	} else {
		zmc_accent(cr);
		cairo_rectangle(cr, 0, 0, 40, 40);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		char letter[2] = { a->name[0], 0 };
		zmc_text(cr, letter, FONT_SEMILIGHT, 26, 10, 1, 0);
	}
	cairo_restore(cr);
}

static double draw_installed_apps(cairo_t *cr) {
	double y = zmc_header(cr, "apps");
	if (!installed_count) {
		cairo_set_source_rgb(cr, .6, .6, .6);
		return y + zmc_text(cr, "No installed apps found. The app list is still being prepared.",
			FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN);
	}
	int end = installed_batch + SETTINGS_APPS_BATCH;
	if (end > installed_count) end = installed_count;
	if (installed_batch) y = zmc_entry(cr, y, "previous apps", "", ACT_APP_BATCH, -1);
	for (int i = installed_batch; i < end; i++) {
		struct settings_app *a = &installed_apps[i];
		installed_draw_icon(cr, a, y);
		zmc_fg(cr);
		zmc_text_line(cr, a->name, FONT_SEMILIGHT, 22, MARGIN + 52, y, zmc.width - 2 * MARGIN - 52);
		cairo_set_source_rgb(cr, .6, .6, .6);
		zmc_text_line(cr, bg_contains(a->id) ? "Background app" :
			!strncmp(a->id, "waydroid.", 9) ? "Waydroid" :
			!strncmp(a->id, "ztos-android-", 13) ? "Android Translation Layer" : "Installed app",
			FONT_REGULAR, 12, MARGIN + 52, y + 30, zmc.width - 2 * MARGIN - 52);
		zmc_add_hit(0, y - 2, zmc.width, 57, ACT_APP_SELECT, i);
		y += 59;
	}
	if (end < installed_count) y = zmc_entry(cr, y, "more apps", "", ACT_APP_BATCH, 1);
	return y + 20;
}

static double draw_app_detail(cairo_t *cr) {
	double y = zmc_header(cr, "app");
	if (installed_selected < 0 || installed_selected >= installed_count) return y;
	struct settings_app *a = &installed_apps[installed_selected];
	installed_draw_icon(cr, a, y);
	zmc_fg(cr);
	y += zmc_text(cr, a->name, FONT_SEMILIGHT, 24, MARGIN + 52, y, zmc.width - 2 * MARGIN - 52) + 28;
	y = zmc_switch(cr, y, "Background app", bg_contains(a->id), ACT_APP_BACKGROUND);
	cairo_set_source_rgb(cr, .6, .6, .6);
	y += zmc_text(cr, "Keeps running for notifications when closed or while the screen is off. Uses more battery.",
		FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN) + 20;
	if (background_error[0]) y += zmc_text(cr, background_error, FONT_REGULAR, 14,
		MARGIN, y, zmc.width - 2 * MARGIN) + 20;
	return y;
}

/* The hub's second tab: what belongs to the system's own programs. */
static double draw_apps(cairo_t *cr) {
	double y = zmc_pivot_next(cr, "applications", "system", ACT_OPEN_PAGE, PAGE_MAIN);
	char detail[128];
	y = zmc_entry(cr, y, "apps", "choose apps that run in the background", ACT_OPEN_PAGE, PAGE_INSTALLED_APPS);
	y = zmc_entry(cr, y, "keyboard", app.haptics ? "vibrate on touch: on" : "vibrate on touch: off",
		ACT_OPEN_PAGE, PAGE_KEYBOARD);

	/* Performance and Dynamic Boost System now live under Power Management
	 * (system tab); the detail here is unused. */
	(void)detail;

	y = zmc_entry(cr, y, "developer tests", "demo tiles, slow motion, ZrnDevTest", ACT_OPEN_PAGE, PAGE_DEV);

	y = zmc_entry(cr, y, "ZrnDevTest", "logs, sensors and system state", ACT_DEV_OPEN_TEST, 0);
	return y + 20;
}

/* ---- wallpapers: the photos to choose from ---------------------------------- */

/* The photos ship in /usr/local/share/backgrounds/ztos, one folder per
 * series (Lumia 1020, Lumia 1520, ..., "Your photos" is ~/Pictures). Each
 * shipped photo has a small cover-cropped copy in .thumbs/<folder>/ made
 * when the set is installed, so the picker never decodes a full photo to
 * draw a tile. */
#define WALL_ROOT	"/usr/local/share/backgrounds/ztos"
/* OmonullOS, November 2026: room for ztOS's media set (ztos-media) on top of ours:
 * 21 folders and ~310 photos then, so 16/400 dropped whole series */
#define MAX_WALLS	1000
#define MAX_CATS	40
static char walls[MAX_WALLS][256];	/* every photo, grouped by category */
static char wall_thumb_path[MAX_WALLS][256];	/* its shipped thumb, or "" */
static int wall_cat[MAX_WALLS];		/* its category index */
static cairo_surface_t *wall_thumbs[MAX_WALLS];
static char cat_name[MAX_CATS][64];
static int cat_first[MAX_CATS], cat_count[MAX_CATS];	/* walls[cat_first..+count) */
static int n_walls = -1;	/* -1: not looked for yet */
static int n_cats;
static int wall_cat_open = -1;	/* the category on the picker's page; -1: the categories */

/* A photo scaled to cover pw x ph pixels, cropped about its middle. */
static cairo_surface_t *thumb_cover(const char *path, int pw, int ph) {
	GdkPixbuf *src = gdk_pixbuf_new_from_file_at_scale(path, pw * 3, ph * 3, TRUE, NULL);
	if (!src) return NULL;
	GdkPixbuf *up = gdk_pixbuf_apply_embedded_orientation(src);
	g_object_unref(src);
	int sw = gdk_pixbuf_get_width(up), sh = gdk_pixbuf_get_height(up);
	double k = fmax((double)pw / sw, (double)ph / sh);
	int cw = (int)ceil(sw * k), ch = (int)ceil(sh * k);
	GdkPixbuf *sc = gdk_pixbuf_scale_simple(up, cw, ch, GDK_INTERP_BILINEAR);
	g_object_unref(up);
	if (!sc) return NULL;
	cairo_surface_t *out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
	cairo_surface_flush(out);
	int ox = (cw - pw) / 2, oy = (ch - ph) / 2, n = gdk_pixbuf_get_n_channels(sc);
	int ss = gdk_pixbuf_get_rowstride(sc), ds = cairo_image_surface_get_stride(out);
	const guchar *sp = gdk_pixbuf_read_pixels(sc);
	unsigned char *dp = cairo_image_surface_get_data(out);
	for (int y = 0; y < ph; y++) {
		const guchar *row = sp + (size_t)(y + oy) * ss + (size_t)ox * n;
		uint32_t *d = (uint32_t *)(dp + (size_t)y * ds);
		for (int x = 0; x < pw; x++, row += n) {
			uint32_t a = n == 4 ? row[3] : 255;
			d[x] = a << 24 | (uint32_t)(row[0] * a / 255) << 16 |
				(uint32_t)(row[1] * a / 255) << 8 | (uint32_t)(row[2] * a / 255);
		}
	}
	cairo_surface_mark_dirty(out);
	g_object_unref(sc);
	return out;
}

static int cmp_name(const void *a, const void *b) {
	return strcasecmp(a, b);
}

/* the image files in dir, sorted, into names; how many */
static int list_photos(const char *dir, char names[][256], int max) {
	DIR *d = opendir(dir);
	struct dirent *e;
	int n = 0;
	while (d && (e = readdir(d)) && n < max) {
		const char *dot = strrchr(e->d_name, '.');
		if (!dot || (strcasecmp(dot, ".jpg") && strcasecmp(dot, ".jpeg") &&
				strcasecmp(dot, ".png") && strcasecmp(dot, ".webp"))) continue;
		snprintf(names[n++], 256, "%s", e->d_name);
	}
	if (d) closedir(d);
	qsort(names, n, 256, cmp_name);
	return n;
}

static void walls_add(int cat, const char *dir, const char *file, const char *thumb_dir) {
	if (n_walls >= MAX_WALLS) return;
	int k = n_walls++;
	snprintf(walls[k], sizeof(walls[k]), "%s/%s", dir, file);
	wall_cat[k] = cat;
	wall_thumb_path[k][0] = 0;
	if (thumb_dir) {
		char thumb[300];
		snprintf(thumb, sizeof(thumb), "%s/%s.jpg", thumb_dir, file);	/* the whole name */
		if (access(thumb, R_OK) == 0) snprintf(wall_thumb_path[k], sizeof(wall_thumb_path[k]), "%s", thumb);
	}
	cat_count[cat]++;
}

static void walls_scan(void) {
	static char folders[MAX_CATS][256], photos[MAX_WALLS][256];
	const char *home = getenv("HOME");
	n_walls = n_cats = 0;
	/* the shipped series: one category per folder, in name order */
	DIR *top = opendir(WALL_ROOT);
	struct dirent *e;
	int nd = 0;
	while (top && (e = readdir(top)) && nd < MAX_CATS) {
		if (e->d_name[0] == '.') continue;
		char path[300];
		snprintf(path, sizeof(path), "%s/%s", WALL_ROOT, e->d_name);
		struct stat st;
		if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) snprintf(folders[nd++], 256, "%s", e->d_name);
	}
	if (top) closedir(top);
	qsort(folders, nd, 256, cmp_name);
	for (int c = 0; c < nd; c++) {
		char dir[300], thumbs[300];
		snprintf(dir, sizeof(dir), "%s/%s", WALL_ROOT, folders[c]);
		snprintf(thumbs, sizeof(thumbs), "%s/.thumbs/%s", WALL_ROOT, folders[c]);
		int np = list_photos(dir, photos, MAX_WALLS);
		if (np == 0) continue;
		int cat = n_cats++;
		snprintf(cat_name[cat], sizeof(cat_name[cat]), "%s", folders[c]);
		cat_first[cat] = n_walls;
		cat_count[cat] = 0;
		for (int j = 0; j < np; j++) walls_add(cat, dir, photos[j], thumbs);
	}
	/* the user's own photos, last */
	if (n_cats < MAX_CATS) {
		char pics[300], wallsdir[300];
		snprintf(pics, sizeof(pics), "%s/Pictures", home ? home : "");
		snprintf(wallsdir, sizeof(wallsdir), "%s/Pictures/Wallpapers", home ? home : "");
		static char mine[MAX_WALLS][256];
		int cat = n_cats, total = 0;
		cat_first[cat] = n_walls;
		cat_count[cat] = 0;
		for (int d = 0; d < 2; d++) {
			const char *dir = d ? wallsdir : pics;
			int np = list_photos(dir, mine, MAX_WALLS - total);
			for (int j = 0; j < np && n_walls < MAX_WALLS; j++) {
				walls_add(cat, dir, mine[j], NULL);
				total++;
			}
		}
		if (cat_count[cat] > 0) {
			snprintf(cat_name[cat], sizeof(cat_name[cat]), "Your photos");
			n_cats++;
		}
	}
}

/* A photo's picker thumbnail: the shipped thumb (a small compressed copy;
 * a photo without one is decoded at a reduced size, never at full size). Made
 * a few a tick on the timer, never while drawing. A grid photo is drawn by
 * wall_overlay on the GPU, swivelling in when it arrives and out when the
 * category goes; the page itself keeps only the grey tile under it. */
#define WALL_PW			216
#define WALL_PH			384
#define WALL_FRAME_MS		16
#define WALL_PER_TICK		2
#define WALL_SWIVEL_IN_MS	((uint32_t)ZB_SWIVEL_IN_MS)	/* see zrnboard.h */
#define WALL_SWIVEL_OUT_MS	((uint32_t)ZB_SWIVEL_OUT_MS)
#define WALL_PHOTO_IN_MS	120.0	/* a photo made late, over its cell */
#define WALL_TURN_MS		480	/* the page's rows turning in, before the photos */
#define WALL_LEAVE_MS		400	/* a category leaving: its cells swivel out, then the page turns */
static unsigned char wall_state[MAX_WALLS];	/* 0 not made, 1 queued, 2 made, 3 failed */
static uint32_t wall_arrive[MAX_WALLS];		/* when a made photo swivels in */
static int wall_queue[MAX_WALLS], wall_q_n, wall_q_head;
static bool wall_ticking;
static uint32_t wall_busy_until;		/* a photo still swivelling in */
static uint32_t wall_leave_at;			/* 0: not leaving */
static double wall_grid_top;			/* the page y of the grid's first row */
static uint32_t wall_open_at;			/* when the category's cells start to swivel in */

static void wall_tick(void);

static void wall_kick(void) {
	if (!wall_ticking) {
		wall_ticking = true;
		zmc_every(WALL_FRAME_MS, wall_tick);
	}
}

/* Only the worker touches compressed images and disk. The UI receives a
 * finished immutable surface through the queue, then uploads it on first draw. */
struct wall_result {
	int k;
	cairo_surface_t *surface;
};
static GAsyncQueue *wall_jobs, *wall_results;
static int wall_pending;
static cairo_surface_t *wall_atlas[MAX_CATS];
static unsigned wall_atlas_revision[MAX_CATS];

static gpointer wall_worker(gpointer unused) {
	(void)unused;
	for (;;) {
		int k = GPOINTER_TO_INT(g_async_queue_pop(wall_jobs)) - 1;
		const char *path = wall_thumb_path[k][0] ? wall_thumb_path[k] : walls[k];
		struct stat st = {0};
		stat(path, &st);
		char *identity = g_strdup_printf("v1:%s:%ld:%ld:%ld:%d:%d", path,
			(long)st.st_mtime, (long)st.st_mtim.tv_nsec, (long)st.st_size, WALL_PW, WALL_PH);
		char *key = g_compute_checksum_for_string(G_CHECKSUM_SHA256, identity, -1);
		char *dir = g_build_filename(g_get_user_cache_dir(), "ztmetro", "wallpaper-thumbs", NULL);
		char *file = g_strdup_printf("%s/%s.png", dir, key);
		cairo_surface_t *surface = cairo_image_surface_create_from_png(file);
		if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS ||
				cairo_image_surface_get_width(surface) != WALL_PW ||
				cairo_image_surface_get_height(surface) != WALL_PH) {
			cairo_surface_destroy(surface);
			surface = thumb_cover(path, WALL_PW, WALL_PH);
			if (surface && g_mkdir_with_parents(dir, 0700) == 0) {
				char *tmp = g_strdup_printf("%s.%ld.tmp", file, (long)getpid());
				if (cairo_surface_write_to_png(surface, tmp) == CAIRO_STATUS_SUCCESS) rename(tmp, file);
				unlink(tmp);
				g_free(tmp);
			}
		}
		struct wall_result *result = g_new(struct wall_result, 1);
		*result = (struct wall_result){ k, surface };
		g_async_queue_push(wall_results, result);
		g_free(identity); g_free(key); g_free(dir); g_free(file);
	}
	return NULL;
}

static void wall_make(int k) {
	if (!wall_jobs) {
		wall_jobs = g_async_queue_new();
		wall_results = g_async_queue_new();
		GThread *thread = g_thread_new("wallpaper-thumbs", wall_worker, NULL);
		g_thread_unref(thread);
	}
	wall_pending++;
	g_async_queue_push(wall_jobs, GINT_TO_POINTER(k + 1));
}

/* the frame timer: a couple of photos made, the category sent away when its
 * time is up, and frames while anything is swivelling */
static void wall_tick(void) {
	uint32_t now = zmc_now_ms();
	int made = 0, submitted = 0;
	while (wall_q_head < wall_q_n && submitted < WALL_PER_TICK) {
		int k = wall_queue[wall_q_head++];
		if (wall_state[k] != 1) continue;
		wall_state[k] = 4; /* decoding on the worker */
		wall_make(k);
		submitted++;
	}
	struct wall_result *result;
	while (wall_results && (result = g_async_queue_try_pop(wall_results))) {
		int k = result->k;
		wall_thumbs[k] = result->surface;
		wall_state[k] = result->surface ? 2 : 3;
		wall_arrive[k] = now;
		uint32_t until = now + WALL_SWIVEL_IN_MS;
		/* A fast cache hit must not end the timer before the category's
		 * delayed, staggered cards have finished coming in. */
		if (!wall_busy_until || (int32_t)(until - wall_busy_until) > 0) wall_busy_until = until;
		if (result->surface) {
			int cat = wall_cat[k], cell = k - cat_first[cat];
			if (!wall_atlas[cat]) wall_atlas[cat] = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
				3 * WALL_PW, ((cat_count[cat] + 2) / 3) * WALL_PH);
			cairo_t *cr = cairo_create(wall_atlas[cat]);
			cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
			cairo_set_source_surface(cr, result->surface, (cell % 3) * WALL_PW, (cell / 3) * WALL_PH);
			cairo_rectangle(cr, (cell % 3) * WALL_PW, (cell / 3) * WALL_PH, WALL_PW, WALL_PH);
			cairo_fill(cr);
			cairo_destroy(cr);
			wall_atlas_revision[cat]++;
		}
		wall_pending--;
		made++;
		g_free(result);
	}
	if (wall_leave_at && (int32_t)(now - wall_leave_at) >= WALL_LEAVE_MS) {
		wall_leave_at = 0;
		zmc_turn(-1);			/* the page turns back to the categories */
		wall_cat_open = -1;
	}
	if (made && wall_cat_open < 0 && !wall_pending && wall_q_head == wall_q_n) zmc_redraw();	/* the categories' photos are in their page */
	bool busy = wall_leave_at || wall_pending || wall_q_head < wall_q_n || (int32_t)(wall_busy_until - now) > 0;
	if (busy) {
		zmc_present();
		return;
	}
	wall_q_n = wall_q_head = 0;
	wall_ticking = false;
	zmc_every(0, NULL);
}

/* the thumbnail if it is made; otherwise it is queued (NULL until then) */
static cairo_surface_t *wall_thumb(int k) {
	if (wall_state[k] == 0) {
		wall_state[k] = 1;
		wall_queue[wall_q_n++] = k;
		wall_kick();
	}
	return wall_state[k] == 2 ? wall_thumbs[k] : NULL;
}

/* made now, for the photos a page is about to show, before it turns in */
static void wall_prefetch(int k) {
	(void)wall_thumb(k);
}

/* the curves of DevTest's animations (Iris's Exp and Log, weights as there) */
static void wall_card(cairo_surface_t *img, unsigned rev, double x, double y, double w, double h,
		double deg, double alpha, int cell) {
	double a = deg * M_PI / 180, c[4][3];
	for (int i = 0; i < 4; i++) {
		double lx = (i & 1) ? w : 0, u = ((i & 2) ? h : 0) - h / 2;
		c[i][0] = x + lx;
		c[i][1] = y + h / 2 + u * cos(a);	/* about its own middle */
		c[i][2] = u * sin(a);
	}
	if (cell < 0) zmc_gpu_quad(img, rev, c, alpha);
	else zmc_gpu_quad_region(img, rev, (cell % 3) * WALL_PW, (cell / 3) * WALL_PH,
		WALL_PW, WALL_PH, c, alpha);
}

/* How many photos across the grid has: three in portrait; in landscape one
 * for every 110 points, or a tile (16:9 standing) is taller than the screen. */
static int wall_cols(void) {
	int cols = zmc_landscape() ? zmc.width / 110 : 3;
	return cols < 3 ? 3 : cols;
}

/* the grid's cells and photos, on the GPU over the page: each swivels in by
 * itself, staggered, when the category opens and out when it leaves, then the
 * page turns back. A cell is a grey quad; its photo fades in over it when made.
 * DotMatrix has no turn: each cell fades, as dots do not take perspective. */
static cairo_surface_t *wall_grey;

static void wall_overlay(int page) {
	if (page != PAGE_WALLS || wall_cat_open < 0 || n_walls < 0) return;
	if (!wall_grey) {
		wall_grey = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
		*(uint32_t *)cairo_image_surface_get_data(wall_grey) = 0xff1e1e1e;
		cairo_surface_mark_dirty(wall_grey);
	}
	uint32_t now = zmc_now_ms();
	int cols = wall_cols();
	double gap = 8, tw = (zmc.width - 2 * MARGIN - (cols - 1) * gap) / cols, th = tw * 16.0 / 9.0;
	int c = wall_cat_open;
	const char *current = app.wall_target == 2 ? app.lock_wall : app.start_wall;
	unsigned col = ACCENTS[app.accent].color;
	double ar = ((col >> 16) & 255) / 255.0, ag = ((col >> 8) & 255) / 255.0, ab = (col & 255) / 255.0;
	bool leaving = wall_leave_at != 0, dots = zmc.style == ZMC_STYLE_DOTMATRIX;
	uint32_t t0 = leaving ? wall_leave_at : wall_open_at;
	if ((int32_t)(now - t0) < 0) return;	/* the page is still turning */
	for (int i = 1; i <= cat_count[c]; i++) {
		int k = cat_first[c] + i - 1;
		double x = MARGIN + (i % cols) * (tw + gap), y = wall_grid_top + (i / cols) * (th + gap) - zmc.scroll;
		if (y + th < zmc_header_h() || y > zmc.height) continue;
		double own = (int32_t)(now - t0) - zb_delay(i), run = leaving ? ZB_SWIVEL_OUT_MS : ZB_SWIVEL_IN_MS;
		if (own < 0 && !leaving) continue;	/* its turn has not come */
		if (own >= run && leaving) continue;	/* gone */
		double e = zb_swivel_ease(own / run, !leaving);
		double deg = leaving ? ZB_SWIVEL_OUT_DEG * e : ZB_SWIVEL_IN_DEG * (1 - e), alpha = 1;
		if (dots) {
			alpha = leaving ? 1 - e : e;
			deg = 0;
		}
		if (alpha > 0) wall_card(wall_grey, 1, x, y, tw, th, deg, alpha, -1);
		/* the photo, over its cell, from when it arrived */
		if (wall_state[k] != 2 || (int32_t)(now - wall_arrive[k]) < 0) continue;
		double photo = leaving ? alpha : alpha * fmin(1, (now - wall_arrive[k]) / WALL_PHOTO_IN_MS);
		if (photo <= 0) continue;
		wall_card(wall_atlas[c], wall_atlas_revision[c], x, y, tw, th, deg, photo, k - cat_first[c]);
		if (!leaving && own >= run && current[0] && strcmp(current, walls[k]) == 0) {
			zmc_gpu_rect(x, y, tw, 4, ar, ag, ab);
			zmc_gpu_rect(x, y + th - 4, tw, 4, ar, ag, ab);
			zmc_gpu_rect(x, y, 4, th, ar, ag, ab);
			zmc_gpu_rect(x + tw - 4, y, 4, th, ar, ag, ab);
		}
	}
}

/* what the GPU draws over the page each frame: the wallpaper grid, the boost network */
static void settings_overlay(int page) {
	wall_overlay(page);
	ib_overlay(page);
}

/* a thumbnail covering a w x h box at (x, y), its image as drawn */
static void draw_wall_tile(cairo_t *cr, cairo_surface_t *img, double x, double y, double w, double h) {
	if (!img) {
		cairo_set_source_rgb(cr, 0.2, 0.2, 0.2);
		cairo_rectangle(cr, x, y, w, h);
		cairo_fill(cr);
		return;
	}
	cairo_save(cr);
	cairo_rectangle(cr, x, y, w, h);
	cairo_clip(cr);
	/* cover the tile, cropped about the middle: a photo keeps its shape */
	double iw = cairo_image_surface_get_width(img), ih = cairo_image_surface_get_height(img);
	double k = fmax(w / iw, h / ih);
	cairo_translate(cr, x + (w - iw * k) / 2, y + (h - ih * k) / 2);
	cairo_scale(cr, k, k);
	cairo_set_source_surface(cr, img, 0, 0);
	cairo_paint(cr);
	cairo_restore(cr);
}

/* the picker's first row: what Start and the lock screen take the photo for */
static double draw_wall_targets(cairo_t *cr, double y) {
	static const char *targets[] = { "start + lock", "start", "lock screen" };
	double gap = 8;
	double btn_w = (zmc.width - 2 * MARGIN - 2 * gap) / 3.0;
	for (int i = 0; i < 3; i++) {
		double bx = MARGIN + i * (btn_w + gap);
		if (app.wall_target == i) zmc_set_rgb(cr, ACCENTS[app.accent].color);
		else cairo_set_source_rgb(cr, 0.18, 0.18, 0.18);
		cairo_rectangle(cr, bx, y, btn_w, 36);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		zmc_text(cr, targets[i], FONT_REGULAR, 13, bx + 10, y + 9, 0);
		zmc_add_hit(bx, y, btn_w, 36, ACT_WALL_TARGET, i);
	}
	return y + 36 + 16;
}

/* the categories, two across, each with its first photo and how many */
static double draw_wall_categories(cairo_t *cr, double y) {
	double gap = 10;
	double tw = (zmc.width - 2 * MARGIN - gap) / 2.0, th = tw * 0.62;
	for (int c = 0; c < n_cats; c++) {
		double x = MARGIN + (c % 2) * (tw + gap), ty = y + (c / 2) * (th + gap);
		int first = cat_first[c];
		draw_wall_tile(cr, wall_thumb(first), x, ty, tw, th);
		cairo_set_source_rgba(cr, 0, 0, 0, 0.45);
		cairo_rectangle(cr, x, ty + th - 46, tw, 46);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		/* OmonullOS: one line, cut with an ellipsis ("Lumia Cyan lock screens"
		 * wrapped onto the count) */
		char label[sizeof(cat_name[0]) + 4];
		snprintf(label, sizeof(label), "%s", cat_name[c]);
		size_t len = strlen(label);
		while (len > 1 && zmc_text_width(label, FONT_SEMILIGHT, 15) > tw - 16) {
			do len--; while (len > 1 && ((unsigned char)label[len] & 0xC0) == 0x80);
			while (len > 1 && label[len - 1] == ' ') len--;
			snprintf(label + len, sizeof(label) - len, "…");
		}
		zmc_text(cr, label, FONT_SEMILIGHT, 15, x + 8, ty + th - 40, 0);
		char n[24];
		snprintf(n, sizeof(n), "%d", cat_count[c]);
		zmc_text(cr, n, FONT_REGULAR, 12, x + 8, ty + th - 20, tw - 16);
		zmc_add_hit(x, ty, tw, th, ACT_WALL_CAT, c);
	}
	return y + ((n_cats + 1) / 2) * (th + gap);
}

/* one category's photos, three across, "none" first */
static double draw_wall_grid(cairo_t *cr, double y) {
	double gap = 8;
	const char *current = app.wall_target == 2 ? app.lock_wall : app.start_wall;
	int cols = wall_cols();
	double tw = (zmc.width - 2 * MARGIN - (cols - 1) * gap) / cols, th = tw * 16.0 / 9.0;
	int c = wall_cat_open;
	int count = cat_count[c];
	wall_grid_top = y;
	for (int i = 0; i <= count; i++) {
		double x = MARGIN + (i % cols) * (tw + gap), ty = y + (i / cols) * (th + gap);
		bool chosen;
		if (i == 0) {
			cairo_set_source_rgb(cr, 0.12, 0.12, 0.12);
			cairo_rectangle(cr, x, ty, tw, th);
			cairo_fill(cr);
			cairo_set_source_rgb(cr, 0.75, 0.75, 0.75);
			zmc_text(cr, "none", FONT_SEMILIGHT, 18, x + 10, ty + th - 32, 0);
			chosen = !current[0];
			zmc_add_hit(x, ty, tw, th, ACT_WALL, 0);
		} else {
			int k = cat_first[c] + i - 1;
			wall_thumb(k);		/* made in the background; the cell and photo are wall_overlay's */
			chosen = strcmp(current, walls[k]) == 0;
			zmc_add_hit(x, ty, tw, th, ACT_WALL, k + 1);
		}
		if (chosen) {
			zmc_set_rgb(cr, ACCENTS[app.accent].color);
			cairo_set_line_width(cr, 4);
			cairo_rectangle(cr, x + 2, ty + 2, tw - 4, th - 4);
			cairo_stroke(cr);
		}
	}
	return y + ((count + 1 + cols - 1) / cols) * (th + gap);
}

/* the whole picker page: targets, then the categories or one of them */
static double draw_wallpapers(cairo_t *cr) {
	if (n_walls < 0) walls_scan();
	double y = zmc_header(cr, wall_cat_open >= 0 ? cat_name[wall_cat_open] : "background");
	y = draw_wall_targets(cr, y);
	if (wall_cat_open < 0) {
		y = draw_wall_categories(cr, y);
		if (n_cats == 0) {
			cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
			zmc_text(cr, "No photos found.", FONT_REGULAR, 13, MARGIN, y, 0);
			y += 24;
		}
	} else {
		y = draw_wall_grid(cr, y);
	}
	return y + 24;
}

/* the theme page's row: the photo it has now, opening the picker */
static double draw_wall_row(cairo_t *cr, double y) {
	if (n_walls < 0) walls_scan();
	const char *current = app.start_wall[0] ? app.start_wall : "none";
	const char *slash = strrchr(current, '/');
	char detail[96];
	snprintf(detail, sizeof(detail), "%s", slash ? slash + 1 : current);
	return zmc_entry(cr, y, "background photo", detail, ACT_OPEN_PAGE, PAGE_WALLS) + 24;
}

/* The accent picker, as the phone's: four swatches a row, each row a strip
 * that the page change turns in on its own, 33 ms after the one above
 * (TurnstileFeatherList in UIXMobile; the core's ROW_STAGGER_MS). */
/* The DotMatrix style's palettes in the accent picker's place: each its two
 * colours as dots, its name under them. */
static double draw_palettes(cairo_t *cr) {
	double y = zmc_header(cr, "palettes");
	double gap = 10, side = (zmc.width - 2 * MARGIN - 2 * gap) / 3;
	for (int i = 0; i < DM_PALETTES; i++) {
		double x = MARGIN + (i % 3) * (side + gap), sy = y + (i / 3) * (side + 34 + gap);
		dm_map_raw++;	/* its own colours, not the palette in use */
		zmc_set_rgb(cr, dm_palettes[i][0]);
		cairo_rectangle(cr, x, sy, side, side * 0.66);
		cairo_fill(cr);
		zmc_set_rgb(cr, dm_palettes[i][1]);
		cairo_rectangle(cr, x, sy + side * 0.72, side, side * 0.28);
		cairo_fill(cr);
		dm_map_raw--;
		cairo_set_source_rgb(cr, i == app.palette ? 1 : 0.6, i == app.palette ? 1 : 0.6, i == app.palette ? 1 : 0.6);
		zmc_text(cr, dm_palette_names[i], FONT_REGULAR, 14, x, sy + side + 6, 0);
		if (i == app.palette) {
			cairo_set_source_rgb(cr, 1, 1, 1);
			cairo_set_line_width(cr, 3);
			cairo_rectangle(cr, x - 4, sy - 4, side + 8, side + 30);
			cairo_stroke(cr);
		}
		zmc_add_hit(x, sy, side, side + 30, ACT_PALETTE, i);
	}
	return y + 2 * (side + 34 + gap) + 20;
}

static double draw_accents(cairo_t *cr) {
	if (zmc.style == ZMC_STYLE_DOTMATRIX) return draw_palettes(cr);
	double y = zmc_header(cr, "accents");
	double gap = 10, side = (zmc.width - 2 * MARGIN - 3 * gap) / 4;
	int rows = (N_ACCENTS + 3) / 4;
	for (int row = 0; row < rows; row++) {
		double sy = y + row * (side + gap);
		for (int i = row * 4; i < N_ACCENTS && i < row * 4 + 4; i++) {
			double x = MARGIN + (i % 4) * (side + gap);
			zmc_set_rgb(cr, ACCENTS[i].color);
			cairo_rectangle(cr, x, sy, side, side);
			cairo_fill(cr);
			if (i == app.accent) {
				cairo_set_source_rgb(cr, 1, 1, 1);
				cairo_set_line_width(cr, 3);
				cairo_rectangle(cr, x + 1.5, sy + 1.5, side - 3, side - 3);
				cairo_stroke(cr);
			}
			zmc_add_hit(x, sy, side, side, ACT_ACCENT, i);
		}
		/* the row itself, after its swatches (the first hit under a finger
		 * wins): it is what makes the row one strip of the turnstile */
		zmc_add_hit(0, sy, zmc.width, side, 0, 0);
	}
	return y + rows * (side + gap) + 20;
}

/* ---- the accent picker: Swivel over the page, not a page ---------------------
 * As the phone's (a Lumia 1020's, on video): the box lights up, the old page
 * goes, the label is there and the colours swivel in, each by itself;
 * chosen, they swivel out and the old page is back with it. */

static double accent_box_y;	/* on the theme page */
static bool board_unsaved;

static void accent_closed(void) {
	if (board_unsaved) {
		board_unsaved = false;
		config_save();
	}
}

static void accent_cell(cairo_t *cr, int i, double w, double h) {
	zmc_set_rgb(cr, ACCENTS[i].color);
	cairo_rectangle(cr, 0, 0, w, h);
	cairo_fill(cr);
	if (i == app.accent) {
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_set_line_width(cr, 3);
		cairo_rectangle(cr, 1.5, 1.5, w - 3, h - 3);
		cairo_stroke(cr);
	}
}

static void palette_cell(cairo_t *cr, int i, double w, double h) {
	dm_map_raw++;	/* its own colours, not the palette in use */
	zmc_set_rgb(cr, dm_palettes[i][0]);
	cairo_rectangle(cr, 4, 4, w - 8, w * 0.62);
	cairo_fill(cr);
	zmc_set_rgb(cr, dm_palettes[i][1]);
	cairo_rectangle(cr, 4, 4 + w * 0.68, w - 8, w * 0.26);
	cairo_fill(cr);
	dm_map_raw--;
	double k = i == app.palette ? 1 : 0.6;
	cairo_set_source_rgb(cr, k, k, k);
	zmc_text(cr, dm_palette_names[i], FONT_REGULAR, 14, 4, w + 4, 0);
}

/* the box, lit: the accent behind what it says */
static void accent_box(cairo_t *cr, double w, double h) {
	bool dots = zmc.style == ZMC_STYLE_DOTMATRIX;
	zmc_accent(cr);
	cairo_rectangle(cr, 0, 0, w, h);
	cairo_fill(cr);
	cairo_set_source_rgb(cr, 1, 1, 1);
	zmc_text(cr, dots ? dm_palette_names[app.palette] : ACCENTS[app.accent].name, FONT_REGULAR, 16, 42, 10, 0);
}

static void accent_board_open(void) {
	bool dots = zmc.style == ZMC_STYLE_DOTMATRIX;
	double gap = dots ? 10 : 9, cols = dots ? 3 : 4;
	double side = (zmc.width - 2 * MARGIN - (cols - 1) * gap) / cols;
	struct zmc_board b = { .count = dots ? DM_PALETTES : N_ACCENTS, .cols = (int)cols,
		.x0 = MARGIN, .top = 46, .cell_w = side, .cell_h = dots ? side + 30 : side, .gap = gap,
		.draw_cell = dots ? palette_cell : accent_cell, .action = dots ? ACT_PALETTE : ACT_ACCENT,
		.label = dots ? "PALETTES" : "ACCENTS", .picker = true, .draw_box = accent_box,
		.box_x = MARGIN, .box_y = accent_box_y - zmc.scroll, .box_w = zmc.width - 2 * MARGIN, .box_h = 42,
		.closed = accent_closed };
	zmc_board_open(&b);
}

static double draw_theme(cairo_t *cr) {
	double y = zmc_header(cr, "theme");
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, zmc.style == ZMC_STYLE_DOTMATRIX ? "Palette" : "Accent colour", FONT_REGULAR, 13.5, MARGIN, y, 0);
	/* Windows Phone's list picker, collapsed: the box shows the choice and
	 * opens the full-screen picker (UIXMobile!ListPicker in full mode) */
	y += 20;
	accent_box_y = y;
	zmc_fg(cr);
	cairo_set_line_width(cr, 2);
	cairo_rectangle(cr, MARGIN + 1, y + 1, zmc.width - 2 * MARGIN - 2, 40);
	cairo_stroke(cr);
	if (zmc.style == ZMC_STYLE_DOTMATRIX) dm_map_raw++;
	zmc_set_rgb(cr, zmc.style == ZMC_STYLE_DOTMATRIX ? dm_palettes[app.palette][0] : ACCENTS[app.accent].color);
	cairo_rectangle(cr, MARGIN + 10, y + 10, 22, 22);
	cairo_fill(cr);
	if (zmc.style == ZMC_STYLE_DOTMATRIX) dm_map_raw--;
	zmc_fg(cr);
	zmc_text(cr, zmc.style == ZMC_STYLE_DOTMATRIX ? dm_palette_names[app.palette] : ACCENTS[app.accent].name, FONT_REGULAR, 16, MARGIN + 42, y + 10, 0);
	zmc_add_hit(0, y - 4, zmc.width, 50, ACT_ACCENT_OPEN, 0);
	y += 62;
	double gap = 8;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Start screen columns", FONT_REGULAR, 13.5, MARGIN, y, 0);
	y += 24;
	for (int c = 2; c <= 4; c++) {
		double btn_w = (zmc.width - 2 * MARGIN - 2 * gap) / 3.0;
		double bx = MARGIN + (c - 2) * (btn_w + gap);
		if (app.columns == c) {
			zmc_set_rgb(cr, ACCENTS[app.accent].color);
			cairo_rectangle(cr, bx, y, btn_w, 36);
			cairo_fill(cr);
		} else {
			cairo_set_source_rgb(cr, 0.18, 0.18, 0.18);
			cairo_rectangle(cr, bx, y, btn_w, 36);
			cairo_fill(cr);
		}
		cairo_set_source_rgb(cr, 1, 1, 1);
		char label[16];
		snprintf(label, sizeof(label), ZT_("%d columns"), c);
		zmc_text(cr, label, FONT_REGULAR, 13, bx + 10, y + 9, 0);
		zmc_add_hit(bx, y, btn_w, 36, ACT_COLUMNS, c);
	}
	y += 60;

	/* Metro's light or dark theme (the SDK's Z_THEME_DARK / Z_THEME_LIGHT):
	 * the background and the text swap, the accent stays. DotMatrix has its own
	 * palette and ignores this, so the row is shown only under Metro. */
	if (zmc.style != ZMC_STYLE_DOTMATRIX) {
		y = zmc_switch(cr, y, "Light mode", app.theme == ZMC_THEME_LIGHT, ACT_THEME);
		/* the blur behind the shell's bars and the apps' (zrn-frosted-diffusion); off saves the GPU work */
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, "bars show what is under them, blurred", FONT_REGULAR, 13.5, MARGIN, y, 0);
		y += 22;
		y = zmc_switch(cr, y, "frosted diffusion", app.frost, ACT_FROST);
	}

	/* ztRetrofit's styles: the same shell, the same apps, another look */
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Shell style", FONT_REGULAR, 13.5, MARGIN, y, 0);
	y += 24;
	static const char *const styles[] = { "Metro", "DotMatrix" };
	for (int k = 0; k < 2; k++) {
		double btn_w = (zmc.width - 2 * MARGIN - gap) / 2.0;
		double bx = MARGIN + k * (btn_w + gap);
		if (app.style == k) {
			zmc_set_rgb(cr, ACCENTS[app.accent].color);
		} else {
			cairo_set_source_rgb(cr, 0.18, 0.18, 0.18);
		}
		cairo_rectangle(cr, bx, y, btn_w, 36);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		zmc_text(cr, styles[k], FONT_REGULAR, 13, bx + 10, y + 9, 0);
		zmc_add_hit(bx, y, btn_w, 36, ACT_STYLE, k);
	}
	/* the two never share a screen: the whole session starts again */
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Changing it restarts the shell and closes open apps", FONT_REGULAR, 12, MARGIN, y + 42, zmc.width - 2 * MARGIN);
	y += 20;
	/* OmonullOS: the app in front, drawn in the camera hole (screenshots only) */
	static const char *const pills[] = { "Outline with icon", "Icon only", "Dot and name", "Off" };
	y = picker(cr, y + 60, "App name at the camera", pills, 4, app.pill_style, ACT_PILL_STYLE);
	y = draw_wall_row(cr, y);

	/* OmonullOS: the rest of the Commons wallpapers, downloaded on request */
	bool commons_busy = commons_available() && dl_read(&commons_dl);
	if (commons_busy) {
		y = dl_draw(cr, &commons_dl, y) + 12;
	} else if (commons_available() && (!commons_installed() || commons_note[0])) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		if (!commons_installed()) {
			y += zmc_text(cr, "More wallpapers: 176 photos from Wikimedia Commons (Uzbekistan, mountains, "
					"lakes, space...). About 180 MB once saved, the download is larger: use Wi-Fi.",
				FONT_REGULAR, 12, MARGIN, y, zmc.width - 2 * MARGIN) + 12;
			double btn_w = (zmc.width - 2 * MARGIN - 12) / 2.0;
			zmc_set_rgb(cr, ACCENTS[app.accent].color);
			cairo_rectangle(cr, MARGIN, y, btn_w, 36);
			cairo_fill(cr);
			cairo_set_source_rgb(cr, 1, 1, 1);
			zmc_text(cr, "download", FONT_REGULAR, 13, MARGIN + 10, y + 9, btn_w - 20);
			if (!commons_job.pipe) zmc_add_hit(MARGIN, y, btn_w, 36, ACT_COMMONS_DOWNLOAD, 0);
			y += 48;
		}
		if (commons_note[0]) {
			cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
			y += zmc_text(cr, commons_note, FONT_REGULAR, 12, MARGIN, y, zmc.width - 2 * MARGIN) + 12;
		}
		y += 12;
	}

	/* OmonullOS: ztOS's own wallpapers and ringtones, downloaded on request */
	bool media_busy = dl_read(&media_dl);
	if (media_busy) {
		y = dl_draw(cr, &media_dl, y) + 12;
	} else if (!media_installed() || media_note[0]) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		if (!media_installed()) {
			y += zmc_text(cr, "ztOS's Nokia and Lumia wallpapers and Windows Phone ringtones are Microsoft's "
					"and Nokia's, so they do not come with the phone: download them from ztOS "
					"(184 MB, use Wi-Fi).",
				FONT_REGULAR, 12, MARGIN, y, zmc.width - 2 * MARGIN) + 12;
			double btn_w = (zmc.width - 2 * MARGIN - 12) / 2.0;
			zmc_set_rgb(cr, ACCENTS[app.accent].color);
			cairo_rectangle(cr, MARGIN, y, btn_w, 36);
			cairo_fill(cr);
			cairo_set_source_rgb(cr, 1, 1, 1);
			zmc_text(cr, "download (184 MB)", FONT_REGULAR, 13, MARGIN + 10, y + 9, btn_w - 20);
			if (!media_job.pipe) zmc_add_hit(MARGIN, y, btn_w, 36, ACT_MEDIA_DOWNLOAD, 0);
			y += 48;
		}
		if (media_note[0]) {
			cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
			y += zmc_text(cr, media_note, FONT_REGULAR, 12, MARGIN, y, zmc.width - 2 * MARGIN) + 12;
		}
		y += 12;
	}

	/* OmonullOS: whose emoji the phone draws */
	static const char *const emoji_names[] = { "Google", "Apple" };
	int apple = emoji_style();
	y = picker(cr, y, "Emoji", emoji_names, 2, apple, ACT_EMOJI);
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	bool apple_missing = apple && !emoji_apple_installed();
	y += zmc_text(cr, apple_missing
			? "Apple Color Emoji is not installed, so Google's emoji are shown. It is Apple's, so it does "
			  "not come with the phone: download it (116 MB, use Wi-Fi)."
			: "Restart the phone to see the new emoji everywhere.",
		FONT_REGULAR, 12, MARGIN, y, zmc.width - 2 * MARGIN) + 12;
	if (apple_missing) {
		double btn_w = (zmc.width - 2 * MARGIN - 12) / 2.0;
		zmc_set_rgb(cr, ACCENTS[app.accent].color);
		cairo_rectangle(cr, MARGIN, y, btn_w, 36);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		zmc_text(cr, "download (116 MB)", FONT_REGULAR, 13, MARGIN + 10, y + 9, btn_w - 20);
		if (!emoji_job.pipe) zmc_add_hit(MARGIN, y, btn_w, 36, ACT_EMOJI_DOWNLOAD, 0);
		y += 48;
	}
	if (emoji_note[0]) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		y += zmc_text(cr, emoji_note, FONT_REGULAR, 12, MARGIN, y, zmc.width - 2 * MARGIN) + 12;
	}
	y += 12;

	/* OmonullOS: the system apps' glyph font, the user's own copy */
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Symbol font", FONT_REGULAR, 13.5, MARGIN, y, 0);
	y += 24;
	bool have = symfont_installed();
	zmc_fg(cr);
	y += zmc_text(cr, have ? "Segoe UI Symbol is installed." : "Segoe UI Symbol is not installed.",
		FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN) + 8;
	if (!have) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		y += zmc_text(cr, "System apps show plain icons without it. It is Microsoft's, so it does not come "
				"with the phone: download it from ztOS, or copy seguisym.ttf from a Windows PC "
				"(C:\\Windows\\Fonts) to Downloads and install it from the file.",
			FONT_REGULAR, 12, MARGIN, y, zmc.width - 2 * MARGIN) + 12;
		const double gap = 12, btn_w = (zmc.width - 2 * MARGIN - gap) / 2.0;
		static const char *const labels[] = { "download from ztOS", "install from file" };
		for (int k = 0; k < 2; k++) {
			double bx = MARGIN + k * (btn_w + gap);
			if (k == 0) zmc_set_rgb(cr, ACCENTS[app.accent].color);
			else cairo_set_source_rgb(cr, 0.18, 0.18, 0.18);
			cairo_rectangle(cr, bx, y, btn_w, 36);
			cairo_fill(cr);
			cairo_set_source_rgb(cr, 1, 1, 1);
			zmc_text(cr, labels[k], FONT_REGULAR, 13, bx + 10, y + 9, btn_w - 20);
			if (!symfont_job.pipe) zmc_add_hit(bx, y, btn_w, 36, ACT_SYMFONT, k == 0 ? 1 : 0);
		}
		y += 48;
	}
	if (symfont_note[0]) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		y += zmc_text(cr, symfont_note, FONT_REGULAR, 12, MARGIN, y, zmc.width - 2 * MARGIN) + 12;
	}
	y += 12;
	return y;
}

/* The brightness as it is now, in percent (the shell or sensord may have
 * changed it); -1 when it cannot be told. The shell publishes its effective
 * brightness to $XDG_RUNTIME_DIR/ztmetro.brightness: on the S9 the panel sits
 * at a band level (20/40/70/100 %) with the rest done in software, so reading
 * /sys would make the slider snap to the band. The file is the real value;
 * /sys is only the fallback when the shell has not written it. */
static int brightness_now(void) {
	const char *runtime = getenv("XDG_RUNTIME_DIR");
	if (runtime) {
		char path[256], v[16] = "";
		snprintf(path, sizeof(path), "%s/ztmetro.brightness", runtime);
		read_sys_file(path, v, sizeof(v));
		if (v[0]) {
			int p = atoi(v);
			if (p > 0) return p;
		}
	}
	char a[16], b[16];
	read_sys_file(hw_file(hw_backlight(), "brightness"), a, sizeof(a));
	read_sys_file(hw_file(hw_backlight(), "max_brightness"), b, sizeof(b));
	int level = atoi(a), max = atoi(b);
	return a[0] && max > 0 ? (level * 100 + max / 2) / max : -1;
}

/* While the display page is open the slider follows the screen, except
 * under the finger. */
static void display_tick(void) {
	int now = brightness_now();
	if (zmc.page == PAGE_DISPLAY && !zmc.sliding && now > 0 && now != app.brightness) {
		app.brightness = now < 1 ? 1 : now;
		zmc_redraw();
	}
}

static double draw_display(cairo_t *cr) {
	auto_load();
	double y = zmc_header(cr, "display");

	zmc_slider(cr, MARGIN, y, zmc.width - 2 * MARGIN, app.brightness, "Screen brightness", ACT_BRIGHTNESS_STEP);
	y += 62;

	if (light_sensor) {
		zmc_fg(cr);
		zmc_text(cr, "Automatically adjust brightness", FONT_SEMILIGHT, 20, MARGIN, y, 0);
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, app.autobrightness ? "On" : "Off", FONT_REGULAR, 13, MARGIN, y + 26, 0);
		zmc_toggle(cr, zmc.width - MARGIN - 54, y + 6, app.autobrightness);
		zmc_add_hit(0, y - 4, zmc.width, 50, ACT_AUTOBRIGHTNESS, 0);
		y += 66;

		zmc_fg(cr);
		zmc_text(cr, "OpenTone", FONT_SEMILIGHT, 20, MARGIN, y, 0);
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, app.opentone ? "On" : "Off", FONT_REGULAR, 13, MARGIN, y + 26, 0);
		zmc_toggle(cr, zmc.width - MARGIN - 54, y + 6, app.opentone);
		zmc_add_hit(0, y - 4, zmc.width, 50, ACT_OPENTONE, 0);
		y += 66;
	}

	static const char *const timeouts[] = { "30 seconds", "1 minute", "3 minutes", "5 minutes", "Never" };
	y = picker(cr, y, "Screen times out after", timeouts, 5, app.timeout_idx, ACT_TIMEOUT_CYCLE);
	/* the shell sizes itself to the panel (360 points across); this is a step either side */
	static const char *const scales[] = { "Compact", "Standard", "Large" };
	y = picker(cr, y, "Display scaling", scales, 3, app.scale_idx, ACT_SCALE_CYCLE);
	static const char *const nav_sizes[] = { "Standard (48 pt)", "Compact (40 pt)", "Expanded (56 pt)" };
	y = picker(cr, y, "Navigation bar widget size", nav_sizes, 3, app.nav_size_idx, ACT_NAV_SIZE_CYCLE);

	return y + 20;
}

/* The network a held row's menu is for (-1: none), and the one the details
 * page shows. */
static int wifi_menu = -1;
static char wifi_net[64], wifi_net_info[400];
static bool wifi_net_auto = true;
static FILE *wifi_net_pipe;
static size_t wifi_net_len;

static int wifi_bars_of(int signal) {
	return signal >= 75 ? 4 : signal >= 55 ? 3 : signal >= 35 ? 2 : signal > 0 ? 1 : 0;
}

/* What a held network offers: by what is known of it. */
static int wifi_menu_items(const struct network *n, const char *items[3]) {
	int count = 0;
	items[count++] = n->in_use ? "disconnect" : "connect";
	if (n->known) {
		items[count++] = "details";
		items[count++] = "delete";
	}
	return count;
}

/* ---- Bluetooth (bluetoothctl; the controller is bluetooth/README.md's) ------ */

#define MAX_BT 24
struct bt_device {
	char mac[18], name[64], icon[32];
	bool paired, connected;
};
static struct {
	bool on, loading;
	struct bt_device dev[MAX_BT];
	int n;
	char status[120];
} bt;

/* "yes|no", then "@devices" and one "MAC|name|paired|connected|icon" each */
#define BT_QUERY "p=$(bluetoothctl show 2>/dev/null | sed -n 's/.*Powered: //p'); echo \"${p:-no}\"; " \
	"echo @devices; bluetoothctl devices 2>/dev/null | while read -r _ mac name; do " \
	"i=$(bluetoothctl info \"$mac\" 2>/dev/null); " \
	"echo \"$mac|$name|$(echo \"$i\" | sed -n 's/.*Paired: //p')|$(echo \"$i\" | sed -n 's/.*Connected: //p')|" \
	"$(echo \"$i\" | sed -n 's/.*Icon: //p')\"; done"
static FILE *bt_pipe;
static char bt_buf[8192];
static size_t bt_len;

static void bt_parse(char *text) {
	bool devices = false;
	bt.n = 0;
	for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n")) {
		if (strcmp(line, "@devices") == 0) {
			devices = true;
		} else if (!devices) {
			bt.on = strncmp(line, "yes", 3) == 0;
		} else if (bt.n < MAX_BT) {
			char *f[5] = { line, "", "", "", "" };
			for (int i = 1; i < 5; i++) {
				char *bar = strchr(f[i - 1], '|');
				if (!bar) break;
				*bar = 0;
				f[i] = bar + 1;
			}
			struct bt_device *d = &bt.dev[bt.n++];
			snprintf(d->mac, sizeof(d->mac), "%s", f[0]);
			snprintf(d->name, sizeof(d->name), "%s", f[1][0] ? f[1] : f[0]);
			d->paired = strncmp(f[2], "yes", 3) == 0;
			d->connected = strncmp(f[3], "yes", 3) == 0;
			snprintf(d->icon, sizeof(d->icon), "%s", f[4]);
		}
	}
	/* connected first, then paired, then the rest */
	for (int i = 1; i < bt.n; i++) {
		struct bt_device d = bt.dev[i];
		int rank = d.connected * 2 + d.paired, j = i;
		while (j > 0 && bt.dev[j - 1].connected * 2 + bt.dev[j - 1].paired < rank) {
			bt.dev[j] = bt.dev[j - 1];
			j--;
		}
		bt.dev[j] = d;
	}
}

static void bt_ready(int fd, void *data) {
	ssize_t n = read(fd, bt_buf + bt_len, sizeof(bt_buf) - 1 - bt_len);
	if (n > 0) {
		bt_len += (size_t)n;
		if (bt_len < sizeof(bt_buf) - 1) return;
	}
	zmc_watch_fd(fd, NULL, NULL);
	pclose(bt_pipe);
	bt_pipe = NULL;
	bt_buf[bt_len] = 0;
	bt_parse(bt_buf);
	bt.loading = false;
	zmc_busy(false);
	zmc_redraw();
}

/* Ask again, after running `first` (a shell command, or NULL). */
static void bt_refresh(const char *first) {
	if (bt_pipe) return;
	char command[2048];
	snprintf(command, sizeof(command), "%s%s" BT_QUERY, first ? first : "", first ? "; " : "");
	bt_pipe = popen(command, "r");
	if (!bt_pipe) return;
	bt_len = 0;
	bt.loading = true;
	zmc_watch_fd(fileno(bt_pipe), bt_ready, NULL);
	if (zmc.page == PAGE_BLUETOOTH) {
		zmc_busy(true);	/* (the hub's line fills in by itself) */
	}
}

/* A MAC address, as bluetoothctl prints it, is safe in a command: checked. */
static bool bt_mac_ok(const char *mac) {
	if (strlen(mac) != 17) return false;
	for (int i = 0; i < 17; i++) {
		if (i % 3 == 2 ? mac[i] != ':' : !isxdigit((unsigned char)mac[i])) return false;
	}
	return true;
}

/* OmonullOS, November 2026: the USB page. Settings only states the wish in
 * /var/lib/zusbc (the folder is the user's); zusbc.service, as root, runs
 * ztether / zmtp and reports in /run/zusbc/state. */
static bool usb_want(const char *what) {
	char path[64], v[4] = "";
	snprintf(path, sizeof(path), "/var/lib/zusbc/%s", what);
	FILE *f = fopen(path, "r");
	if (f) {
		if (!fgets(v, sizeof(v), f)) {
			v[0] = 0;
		}
		fclose(f);
	}
	return v[0] == '1';
}

static void usb_set(const char *what, bool on) {
	char path[64], tmp[72];
	snprintf(path, sizeof(path), "/var/lib/zusbc/%s", what);
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	FILE *f = fopen(tmp, "w");
	if (!f) {
		return;
	}
	fputs(on ? "1\n" : "0\n", f);
	if (fclose(f) == 0) {
		rename(tmp, path);
	} else {
		unlink(tmp);
	}
}

/* "tether 1", "mtp 0", "usb configured" from zusbc; false when it is not running */
static bool usb_state(int *tether, int *mtp, bool *cable) {
	char line[64];
	FILE *f = fopen("/run/zusbc/state", "r");
	*tether = *mtp = -1;
	*cable = false;
	if (!f) {
		return false;
	}
	while (fgets(line, sizeof(line), f)) {
		if (!strncmp(line, "tether ", 7)) {
			*tether = atoi(line + 7);
		} else if (!strncmp(line, "mtp ", 4)) {
			*mtp = atoi(line + 4);
		} else if (!strncmp(line, "usb ", 4)) {
			*cable = !strncmp(line + 4, "configured", 10);
		}
	}
	fclose(f);
	return true;
}

static void usb_summary(char *out, size_t size) {
	bool t = usb_want("tether"), m = usb_want("mtp");
	snprintf(out, size, "%s%s%s", t ? ZT_("internet sharing") : "", t && m ? ", " : "",
		m ? ZT_("file transfer") : "");
	if (!t && !m) {
		snprintf(out, size, "%s", ZT_("off"));
	}
}

/* once a second while the page is open: the cable and zusbc's progress */
static void usb_tick(void) {
	if (zmc.page != PAGE_USB) {
		zmc_every(0, NULL);
		return;
	}
	zmc_redraw();
}

static double draw_usb(cairo_t *cr) {
	int tether, mtp;
	bool cable;
	bool running = usb_state(&tether, &mtp, &cable);
	bool want_t = usb_want("tether"), want_m = usb_want("mtp");
	double y = zmc_header(cr, "usb");
	zmc_every(1000, usb_tick);

	y = zmc_switch(cr, y, "Internet sharing", want_t, ACT_USB_TETHER);
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	y += zmc_text(cr, "The phone's internet goes to the computer or tablet on the USB cable.",
		FONT_REGULAR, 12.5, MARGIN, y - 6, zmc.width - 2 * MARGIN) + 16;

	y = zmc_switch(cr, y, "File transfer (MTP)", want_m, ACT_USB_MTP);
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	y += zmc_text(cr, "The computer or iPad sees Pictures, Downloads, Music and Videos.",
		FONT_REGULAR, 12.5, MARGIN, y - 6, zmc.width - 2 * MARGIN) + 16;

	if (!running) {
		y = zmc_field(cr, y, "USB", ZT_("the USB service (zusbc) is not running"));
	} else {
		y = zmc_field(cr, y, "Cable", ZT_(cable ? "connected" : "not connected"));
		if ((tether >= 0 && tether != want_t) || (mtp >= 0 && mtp != want_m)) {
			y = zmc_field(cr, y, "State", ZT_("changing..."));
		}
	}
	return y + 20;
}

static void bt_summary(char *out, size_t size) {
	if (!bt.on) {
		snprintf(out, size, "off");
		return;
	}
	for (int i = 0; i < bt.n; i++) {
		if (bt.dev[i].connected) {
			snprintf(out, size, "connected to %s", bt.dev[i].name);
			return;
		}
	}
	snprintf(out, size, "on");
}

/* The connected device's battery, as ztos-bt-state has it (-1: not said). */
static int bt_battery(void) {
	char path[256], line[64];
	const char *runtime = getenv("XDG_RUNTIME_DIR");
	snprintf(path, sizeof(path), "%s/ztos-bt", runtime ? runtime : "/tmp");
	FILE *f = fopen(path, "r");
	int battery = -1;
	while (f && fgets(line, sizeof(line), f)) {
		if (strncmp(line, "battery=", 8) == 0 && line[8] >= '0' && line[8] <= '9') battery = atoi(line + 8);
	}
	if (f) fclose(f);
	return battery;
}

static int bt_menu = -1;	/* the device whose menu is open, or -1 */

/* As Windows Phone 8.1 has it: "Status" with its switch, the line that says
 * the phone can be found, then the devices in one flat list, the name large
 * and its state under it. The page looks for devices by itself while it is
 * open. Tap: pair, connect or disconnect; tap and hold: a menu. */
static double draw_bluetooth(cairo_t *cr) {
	double y = zmc_header(cr, "bluetooth");
	y = zmc_switch(cr, y, "Status", bt.on, ACT_BT_POWER);
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	if (!bt.on) {
		return y;
	}
	y += zmc_text(cr, "Now discoverable as \"ztOS Bluetooth Device\". Your phone is searching for "
		"Bluetooth devices.", FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN) + 18;
	if (bt.status[0]) {
		zmc_set_rgb(cr, ACCENTS[app.accent].color);
		y += zmc_text(cr, bt.status, FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN) + 14;
	}
	int battery = bt_battery();
	double menu_at = -1;
	for (int i = 0; i < bt.n; i++) {
		struct bt_device *d = &bt.dev[i];
		zmc_fg(cr);
		zmc_text_line(cr, d->name, FONT_SEMILIGHT, 26, MARGIN, y, zmc.width - 2 * MARGIN);
		char line[64];
		if (d->connected && battery >= 0) {
			snprintf(line, sizeof(line), "Connected, battery %d%%", battery);
		} else {
			snprintf(line, sizeof(line), "%s", d->connected ? "Connected" : d->paired ? "Not connected" :
				"Tap to pair");
		}
		if (d->connected) {
			zmc_set_rgb(cr, ACCENTS[app.accent].color);
		} else {
			cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		}
		zmc_text(cr, line, FONT_REGULAR, 14, MARGIN, y + 34, 0);
		zmc_add_hit(0, y - 4, zmc.width, 64, ACT_BT_DEVICE, i);
		if (i == bt_menu) {
			menu_at = y + 60;
		}
		y += 70;
	}
	if (bt.n == 0) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		y += zmc_text(cr, "No devices.", FONT_REGULAR,
			14, MARGIN, y, zmc.width - 2 * MARGIN) + 20;
	}
	if (bt_menu >= 0 && bt_menu < bt.n && menu_at >= 0) {
		struct bt_device *d = &bt.dev[bt_menu];
		const char *items[2] = { d->connected ? "disconnect" : d->paired ? "connect" : "pair", "delete" };
		zmc_menu(cr, menu_at, items, d->paired ? 2 : 1, ACT_BT_MENU, ACT_BT_MENU_CLOSE);
	}
	return y + 20;
}

/* While the page is open: look again every 15 s (8 s of searching). */
static void bt_tick(void) {
	if (zmc.page == PAGE_BLUETOOTH && bt.on && bt_menu < 0) {
		bt_refresh("bluetoothctl --timeout 8 scan on >/dev/null 2>&1");
	}
}

static double draw_wifi(cairo_t *cr) {
	double y = zmc_header(cr, "Wi-Fi");
	y = zmc_switch(cr, y, "Wi-Fi networking", app.wifi_on, ACT_WIFI_RADIO);
	y = zmc_switch(cr, y, "Suspend Wi-Fi on sleep", app.wifi_suspend, ACT_WIFI_SUSPEND);

	if (app.wifi_status[0]) {
		zmc_set_rgb(cr, ACCENTS[app.accent].color);
		y += zmc_text(cr, app.wifi_status, FONT_REGULAR, 13.5, MARGIN, y - 6, zmc.width - 2 * MARGIN) + 10;
	}
	if (!app.wifi_on) {
		return y;
	}
	if (app.wifi_loading && app.n_networks == 0) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, "looking for networks…", FONT_REGULAR, 13.5, MARGIN, y, 0);
		return y + 40;
	}

	double menu_at = -1;
	for (int i = 0; i < app.n_networks; i++) {
		struct network *n = &app.networks[i];
		char detail[96];
		snprintf(detail, sizeof(detail), "%s", n->in_use ? "connected" :
			n->known ? (n->secured ? "saved, secured" : "saved, open") :
			n->secured ? "secured" : "open");
		/* the fan, as many of its arcs lit as the signal has */
		if (n->in_use) {
			zmc_set_rgb(cr, ACCENTS[app.accent].color);
		} else {
			zmc_fg(cr);
		}
		zmc_wifi_glyph(cr, MARGIN - 2, y + 8, 30, wifi_bars_of(n->signal));
		zmc_text_line(cr, n->ssid, FONT_SEMILIGHT, 22, MARGIN + 42, y, zmc.width - MARGIN - 42 - 12);
		if (n->in_use) {
			zmc_set_rgb(cr, ACCENTS[app.accent].color);
		} else {
			cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		}
		zmc_text(cr, detail, FONT_REGULAR, 12.5, MARGIN + 42, y + 29, 0);
		if (n->secured) {
			/* a small padlock at the fan's foot */
			cairo_set_source_rgb(cr, 0.75, 0.75, 0.75);
			cairo_rectangle(cr, MARGIN + 19, y + 30, 9, 7);
			cairo_fill(cr);
			cairo_set_line_width(cr, 1.5);
			cairo_arc(cr, MARGIN + 23.5, y + 30, 3, M_PI, 2 * M_PI);
			cairo_stroke(cr);
		}
		zmc_add_hit(0, y - 4, zmc.width, 56, ACT_WIFI_CONNECT, i);
		if (i == wifi_menu) {
			menu_at = y + 52;
		}
		y += 60;
	}

	zmc_set_rgb(cr, ACCENTS[app.accent].color);
	zmc_text(cr, "search again", FONT_SEMILIGHT, 19, MARGIN, y + 8, 0);
	zmc_add_hit(0, y, zmc.width, 46, ACT_WIFI_RESCAN, 0);
	y += 72;

	if (wifi_menu >= 0 && wifi_menu < app.n_networks && menu_at >= 0) {
		const char *items[3];
		int count = wifi_menu_items(&app.networks[wifi_menu], items);
		zmc_menu(cr, menu_at, items, count, ACT_WIFI_MENU, ACT_WIFI_MENU_CLOSE);
	}
	return y;
}

/* One network: what the phone knows of it. */
static double draw_wifi_net(cairo_t *cr) {
	double y = zmc_header(cr, "network");
	const struct network *n = NULL;
	for (int i = 0; i < app.n_networks; i++) {
		if (strcmp(app.networks[i].ssid, wifi_net) == 0) n = &app.networks[i];
	}
	zmc_fg(cr);
	if (n) {
		zmc_wifi_glyph(cr, MARGIN - 2, y + 2, 34, wifi_bars_of(n->signal));
	}
	y += zmc_text(cr, wifi_net, FONT_SEMILIGHT, 26, MARGIN + (n ? 46 : 0), y, zmc.width - 2 * MARGIN - 46) + 22;
	char value[64];
	y = zmc_field(cr, y, "Status", !n ? "not in range" : n->in_use ? "Connected" : "Not connected");
	if (n) {
		snprintf(value, sizeof(value), "%d %%", n->signal);
		y = zmc_field(cr, y, "Signal", value);
		y = zmc_field(cr, y, "Security", n->security);
	}
	if (wifi_net_info[0]) {
		/* "IP address|x", one to a line, as the question below returns them */
		char copy[400], *save = NULL;
		snprintf(copy, sizeof(copy), "%s", wifi_net_info);
		for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
			char *bar = strchr(line, '|');
			if (bar && bar[1]) {
				*bar = 0;
				y = zmc_field(cr, y, line, bar + 1);
			}
		}
	}
	y = zmc_switch(cr, y + 6, "Connect automatically", wifi_net_auto, ACT_WIFI_AUTO);
	if (n && n->in_use) {
		y = zmc_entry(cr, y, "disconnect", "", ACT_WIFI_DISCONNECT, 0);
	} else if (n) {
		y = zmc_entry(cr, y, "connect", "", ACT_WIFI_CONNECT, (int)(n - app.networks));
	}
	y = zmc_entry(cr, y, "delete", "", ACT_WIFI_FORGET, 0);
	return y + 20;
}

/* A network met for the first time: its password. */
static double draw_wifi_join(cairo_t *cr) {
	double y = zmc_header(cr, "sign in");
	char shown[80];
	zmc_fg(cr);
	y += zmc_text(cr, wifi_join_ssid, FONT_SEMILIGHT, 24, MARGIN, y, zmc.width - 2 * MARGIN) + 14;
	if (wifi_show_password) {
		snprintf(shown, sizeof(shown), "%s", wifi_password);
	} else {
		size_t n = strlen(wifi_password);
		shown[0] = 0;
		for (size_t i = 0; i < n && i < 25; i++) strcat(shown, "\u2022");
	}
	y = zmc_textbox(cr, y, "Password", shown, wifi_typing, ACT_WIFI_PASSWORD, 0);
	y = zmc_switch(cr, y, "Show password", wifi_show_password, ACT_WIFI_SHOW);
	bool enough = strlen(wifi_password) >= 8;
	y = zmc_entry(cr, y, "done", enough ? "connect to this network" : "at least 8 characters",
		enough ? ACT_WIFI_JOIN : ACT_NONE, 0);
	return y + 20;
}

/* OmonullOS: changing the user's own password. ztos-passwd answers passwd's
 * prompts; what was typed goes to it on a pipe and is wiped here after. */
static char pw_field[3][128];	/* current, new, new again */
static int pw_focus = -1;
static bool pw_show;
static char pw_note[200];
static pid_t pw_pid;
static char pw_out[256];
static size_t pw_len;

static void pw_clear(void) {
	explicit_bzero(pw_field, sizeof(pw_field));
	pw_focus = -1;
	pw_show = false;
}

static void pw_ready(int fd, void *data) {
	(void)data;
	ssize_t n = read(fd, pw_out + pw_len, sizeof(pw_out) - 1 - pw_len);
	if (n > 0) {
		pw_len += (size_t)n;
		if (pw_len < sizeof(pw_out) - 1) return;	/* more to come */
	}
	zmc_watch_fd(fd, NULL, NULL);
	close(fd);
	int status = 0;
	waitpid(pw_pid, &status, 0);
	pw_pid = 0;
	pw_out[pw_len] = 0;
	char *nl = strchr(pw_out, '\n');
	if (nl) *nl = 0;
	if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
		snprintf(pw_note, sizeof(pw_note), "%s", ZT_("password changed"));
	} else {
		snprintf(pw_note, sizeof(pw_note), ZT_("not changed: the current password is wrong, or the new one was refused (%.80s)"),
			pw_out);
	}
	zmc_busy(false);
	zmc_redraw();
}

static void pw_save(void) {
	if (pw_pid) return;
	int in[2], out[2];
	if (pipe2(in, O_CLOEXEC) < 0) return;
	if (pipe2(out, O_CLOEXEC) < 0) { close(in[0]); close(in[1]); return; }
	pid_t pid = fork();
	if (pid < 0) {
		close(in[0]); close(in[1]); close(out[0]); close(out[1]);
		return;
	}
	if (pid == 0) {
		dup2(in[0], 0);
		dup2(out[1], 1);
		dup2(out[1], 2);
		execl("/usr/local/bin/ztos-passwd", "ztos-passwd", (char *)NULL);
		_exit(127);
	}
	close(in[0]);
	close(out[1]);
	FILE *f = fdopen(in[1], "w");
	if (f) {
		fprintf(f, "%s\n%s\n", pw_field[0], pw_field[1]);
		fclose(f);
	} else {
		close(in[1]);
	}
	pw_clear();
	zmc_keyboard(false);
	pw_pid = pid;
	pw_len = 0;
	snprintf(pw_note, sizeof(pw_note), "%s", ZT_("changing..."));
	zmc_watch_fd(out[0], pw_ready, NULL);
	zmc_busy(true);
}

static double draw_password(cairo_t *cr) {
	static const char *const captions[] = { "Current password", "New password", "New password again" };
	double y = zmc_header(cr, "password");
	for (int i = 0; i < 3; i++) {
		char shown[128];
		if (pw_show) {
			snprintf(shown, sizeof(shown), "%s", pw_field[i]);
		} else {
			size_t n = strlen(pw_field[i]);
			shown[0] = 0;
			for (size_t k = 0; k < n && k < 25; k++) strcat(shown, "•");
		}
		y = zmc_textbox(cr, y, captions[i], shown, pw_focus == i, ACT_PW_FIELD, i);
	}
	y = zmc_switch(cr, y, "Show password", pw_show, ACT_PW_SHOW);
	const char *why = NULL;
	if (!pw_field[0][0]) why = "type the current password";
	else if (strlen(pw_field[1]) < 6) why = "at least 6 characters";
	else if (strcmp(pw_field[1], pw_field[2])) why = "the new passwords are not the same";
	bool ok = !why && !pw_pid;
	y = zmc_entry(cr, y, pw_pid ? "please wait" : "change",
		why ? why : pw_note[0] ? pw_note : "change the password", ok ? ACT_PW_SAVE : ACT_NONE, 0);
	if (why && pw_note[0]) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		y += zmc_text(cr, pw_note, FONT_REGULAR, 13, MARGIN, y, zmc.width - 2 * MARGIN) + 10;
	}
	return y + 20;
}

static void apn_load(void) {
	char line[200];
	FILE *f = fopen(APN_FILE, "r");
	while (f && fgets(line, sizeof(line), f)) {
		char *eq = strchr(line, '=');
		if (line[0] == '#' || !eq) continue;
		*eq = 0;
		char *key = trim(line), *val = trim(eq + 1);
		if (!strcmp(key, "apn")) snprintf(apn_field[0], sizeof(apn_field[0]), "%s", val);
		else if (!strcmp(key, "user")) snprintf(apn_field[1], sizeof(apn_field[1]), "%s", val);
		else if (!strcmp(key, "password")) snprintf(apn_field[2], sizeof(apn_field[2]), "%s", val);
		else if (!strcmp(key, "auth")) apn_auth = !strcmp(val, "pap") ? 1 : !strcmp(val, "chap") ? 2 : 0;
	}
	if (f) fclose(f);
}

/* ztoscorenetworkingd reads the file when it next connects, and is told to do that now. */
static void apn_save(void) {
	static const char *const auths[] = { "none", "pap", "chap" };
	FILE *f = fopen(APN_FILE, "w");
	if (!f) {
		snprintf(apn_note, sizeof(apn_note), ZT_("could not be saved (%s)"), strerror(errno));
		return;
	}
	fprintf(f, "# the mobile data access point (Settings > cellular + SIM)\napn = %s\nuser = %s\n"
		"password = %s\nauth = %s\n", apn_field[0], apn_field[1], apn_field[2], auths[apn_auth]);
	fclose(f);
	pipe_tell("/run/ztoscorenetworking.ctl", "apn\n");
	pipe_tell("/run/zrn-modem.ctl", "apn\n");
	snprintf(apn_note, sizeof(apn_note), "%s", ZT_("saved; reconnecting with it"));
}

static double draw_mobile(cairo_t *cr) {
	cell_load();
	double y = zmc_header(cr, "cellular + SIM");
	char value[128];
	if (!cell.known) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		y += zmc_text(cr, "The modem's daemon (ztoscorenetworkingd) is not running.", FONT_REGULAR, 13.5, MARGIN, y,
			zmc.width - 2 * MARGIN) + 20;
		return y;
	}
	y = zmc_switch(cr, y, "Data connection", app.mobile_data, ACT_MOBILE_DATA);
	snprintf(value, sizeof(value), "%s", !app.mobile_data ? "Off" : cell.data ? "Connected" :
		"Connecting, or no connection yet");
	y = zmc_field(cr, y, "Mobile data", value);

	snprintf(value, sizeof(value), "%s%s%s", strcmp(cell.sim, "ready") ? "No SIM" :
		cell.operator[0] ? cell.operator : ZT_("No service"), cell.tech[0] ? ", " : "", cell.tech);
	y = zmc_field(cr, y, "Network", value);
	y = zmc_field(cr, y, "Registration", !strcmp(cell.registered, "home") ? "Registered, home network" :
		!strcmp(cell.registered, "roaming") ? "Registered, roaming" :
		!strcmp(cell.registered, "searching") ? "Searching" :
		!strcmp(cell.registered, "denied") ? "Refused by the network" : "Not registered");

	/* OmonullOS: zcell reports it; no VoLTE yet, so a call on 4G needs the network's fallback to 3G */
	if (cell.net_mode[0]) {
		static const char *const nets[] = { "4G (LTE)", "3G" };
		y = picker(cr, y, "Network type", nets, 2, strcmp(cell.net_mode, "lte") != 0, ACT_NETWORK_MODE);
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		y += zmc_text(cr, "If calls do not reach you on 4G, choose 3G.", FONT_REGULAR, 13.5, MARGIN, y,
			zmc.width - 2 * MARGIN) + 20;
	}

	snprintf(value, sizeof(value), "%s%s", apn_field[0], apn_field[1][0] ? ZT_(", with a user name") : "");
	y = zmc_entry(cr, y, "access point", value, ACT_OPEN_PAGE, PAGE_APN);
	return y + 20;
}

/* The access point mobile data connects through: its name, and a user name
 * and password where the network wants them. */
static double draw_apn(cairo_t *cr) {
	static const char *const captions[] = { "APN", "User name", "Password" };
	static const char *const auths[] = { "None", "PAP", "CHAP" };
	double y = zmc_header(cr, "access point");
	for (int i = 0; i < 3; i++) {
		y = zmc_textbox(cr, y, captions[i], apn_field[i], apn_focus == i, ACT_APN_FIELD, i);
	}
	y = picker(cr, y, "Authentication", auths, 3, apn_auth, ACT_APN_AUTH);
	y = zmc_entry(cr, y, "save", apn_note[0] ? apn_note : "write it and connect again", ACT_APN_SAVE, 0);
	return y + 20;
}

/* A key of the keyboard, for the box that has it. */
static void wifi_join(void);
static void wifi_net_set(const char *ssid);

/* Date and region jobs run off the drawing thread. */
static const char *const DATE_REGIONS[] = { "United States", "United Kingdom",
    "Sri Lanka (Sinhala)", "Sri Lanka (Tamil)", "India (English)", "Germany",
    "France", "Japan", "Australia", "China", "Uzbekistan", "International" };
static const char *const DATE_LOCALES[] = { "en_US.UTF-8", "en_GB.UTF-8",
    "si_LK.UTF-8", "ta_LK.UTF-8", "en_IN.UTF-8", "de_DE.UTF-8",
    "fr_FR.UTF-8", "ja_JP.UTF-8", "en_AU.UTF-8", "zh_CN.UTF-8", "uz_UZ.UTF-8", "C.UTF-8" };
/* the display language: LANG, for the programs that are translated */
static const char *const LANG_NAMES[] = { "English (United States)", "English (United Kingdom)",
    "සිංහල", "தமிழ்", "English (India)", "Deutsch", "Français", "日本語", "English (Australia)", "中文", "Özbekça",
    "English (plain)" };
static int date_lang = 0;
static char date_fields[4][256]; /* date, time, IANA zone, NTP servers */
static bool date_synced;
static char date_region[96] = "C.UTF-8", date_note[384];
static int date_focus = -1, date_selected = 11;
static bool date_auto = true;
static FILE *date_pipe;
static char date_result[4096];
static size_t date_result_len;

static void date_ready(int fd, void *data) {
    ssize_t n = read(fd, date_result + date_result_len, sizeof(date_result)-1-date_result_len);
    if (n > 0) {
        date_result_len += n;
        if (date_result_len < sizeof(date_result)-1) return;
    } else if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    zmc_watch_fd(fd, NULL, NULL);
    int result = pclose(date_pipe); date_pipe = NULL;
    date_result[date_result_len] = 0;
    char *save;
    for (char *line = strtok_r(date_result, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq++ = 0;
        if (!strcmp(line, "Timezone")) snprintf(date_fields[2], sizeof(date_fields[2]), "%s", eq);
        else if (!strcmp(line, "Date")) snprintf(date_fields[0], sizeof(date_fields[0]), "%s", eq);
        else if (!strcmp(line, "Time")) snprintf(date_fields[1], sizeof(date_fields[1]), "%s", eq);
        else if (!strcmp(line, "NTP")) date_auto = !strcmp(eq, "yes");
        else if (!strcmp(line, "NTPSynchronized")) date_synced = !strcmp(eq, "yes");
        else if (!strcmp(line, "Servers")) snprintf(date_fields[3], sizeof(date_fields[3]), "%s", eq);
        else if (!strcmp(line, "Region")) {
            snprintf(date_region, sizeof(date_region), "%s", eq);
            date_selected = -1;
            for (int i=0; i<12; i++) if (!strcmp(eq, DATE_LOCALES[i])) date_selected = i;
        } else if (!strcmp(line, "Language")) {
            for (int i=0; i<12; i++) if (!strcmp(eq, DATE_LOCALES[i])) date_lang = i;
        } else if (!strcmp(line, "Note")) snprintf(date_note, sizeof(date_note), "%s", eq);
    }
    if (result && !date_note[0]) snprintf(date_note, sizeof(date_note), "Could not update date and region. Try again.");
    if (!result) {
        const char *runtime = getenv("XDG_RUNTIME_DIR");
        char path[300];
        if (runtime) {
            snprintf(path, sizeof(path), "%s/ztmetro.ctl", runtime);
            pipe_tell(path, "clock\n");
        }
    }
    zmc_redraw();
}

static void date_job(int operation) {
    if (date_pipe) return;
    char command[8192];
    if (operation) {
        char zone[1600], region[600], date[1600], clock[1600], servers[1600];
        shell_quote(zone, sizeof(zone), date_fields[2]);
        shell_quote(region, sizeof(region), date_region);
        shell_quote(date, sizeof(date), date_fields[0]);
        shell_quote(clock, sizeof(clock), date_fields[1]);
        shell_quote(servers, sizeof(servers), date_fields[3]);
        if (operation == 3)
            snprintf(command, sizeof(command), "ztos-auth /usr/local/libexec/ztos-date-region language %s 2>&1",
                DATE_LOCALES[date_lang]);
        else if (operation == 2)
            snprintf(command, sizeof(command), "ztos-auth /usr/local/libexec/ztos-date-region sync %s 2>&1", servers);
        else
            snprintf(command, sizeof(command), "ztos-auth /usr/local/libexec/ztos-date-region apply %s %s %s %s %s %s 2>&1",
                zone, region, date_auto ? "yes" : "no", date, clock, servers);
        snprintf(date_note, sizeof(date_note), "Saving...");
    } else {
        snprintf(command, sizeof(command), "/usr/local/libexec/ztos-date-region status 2>&1");
        date_note[0] = 0;
    }
    date_result_len = 0;
    date_pipe = popen(command, "r");
    if (!date_pipe) { snprintf(date_note, sizeof(date_note), "Unable to open date settings."); return; }
    int fd = fileno(date_pipe);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    zmc_watch_fd(fd, date_ready, NULL);
}

static double draw_date(cairo_t *cr) {
    double y = zmc_header(cr, "date + region");
    y = zmc_switch(cr, y, "Set time automatically", date_auto, ACT_DATE_AUTO);
    if (!date_auto) {
        y = zmc_textbox(cr, y, "Date (YYYY-MM-DD)", date_fields[0], date_focus == 0, ACT_DATE_FIELD, 0);
        y = zmc_textbox(cr, y, "Time (HH:MM)", date_fields[1], date_focus == 1, ACT_DATE_FIELD, 1);
    }
    y = zmc_textbox(cr, y, "Time zone", date_fields[2], date_focus == 2, ACT_DATE_FIELD, 2);
    cairo_set_source_rgb(cr, .6, .6, .6);
    y += zmc_text(cr, "For example: Asia/Colombo, Europe/London, or America/New_York.", FONT_REGULAR, 13, MARGIN, y, zmc.width-2*MARGIN)+12;
    y = picker(cr, y, "System language", LANG_NAMES, 12, date_lang, ACT_DATE_LANG);
    y = picker(cr, y, "Regional formats", DATE_REGIONS, 12, date_selected, ACT_DATE_REGION);
    y = zmc_textbox(cr, y, "NTP servers", date_fields[3], date_focus == 3, ACT_DATE_FIELD, 3);
    y = zmc_entry(cr, y, "sync now", date_synced ? "Time synchronized" : "Request time from your NTP server",
        ACT_DATE_SYNC, 0);
    y = zmc_entry(cr, y, date_pipe ? "please wait" : "save",
        date_note[0] ? date_note : "Apply date, time zone and regional formats", ACT_DATE_SAVE, 0);
    return y+20;
}

static void typed(const char *text) {
	if (zmc.page == PAGE_PASSCODE_ENTRY && pc.typing) { pc_type(text); return; }
    if (zmc.page == PAGE_DATE && date_focus >= 0 && !date_pipe) {
        char *field = date_fields[date_focus]; size_t len = strlen(field);
        if (text[0] == '\b') { if (len) field[len-1] = 0; }
        else if (text[0] == '\n') { date_focus = -1; zmc_keyboard(false); }
        else if (text[0] >= ' ' && text[0] < 127 && len+1 < sizeof(date_fields[0])) {
            field[len] = text[0]; field[len+1] = 0;
        }
        date_note[0] = 0;
        return;
    }
	if (zmc.page == PAGE_PASSWORD && pw_focus >= 0) {
		char *field = pw_field[pw_focus];
		size_t len = strlen(field);
		if (text[0] == '\b') {
			if (len) field[len - 1] = 0;
		} else if (text[0] == '\n') {
			pw_focus = pw_focus < 2 ? pw_focus + 1 : -1;	/* on to the next box */
			if (pw_focus < 0) zmc_keyboard(false);
		} else if (len + 1 < sizeof(pw_field[0]) && text[0] >= ' ' && text[0] < 127) {
			field[len] = text[0];
			field[len + 1] = 0;
		}
		pw_note[0] = 0;
		return;
	}
	if (zmc.page == PAGE_WIFI_JOIN && wifi_typing) {
		size_t len = strlen(wifi_password);
		if (text[0] == '\b') {
			if (len) wifi_password[len - 1] = 0;
		} else if (text[0] == '\n') {
			if (len >= 8) wifi_join();
		} else if (len < 63 && text[0] >= ' ') {
			wifi_password[len] = text[0];
			wifi_password[len + 1] = 0;
		}
		return;
	}
	if (zmc.page != PAGE_APN || apn_focus < 0) return;
	char *field = apn_field[apn_focus];
	size_t len = strlen(field), max = apn_focus == 0 ? 100 : 32;
	apn_note[0] = 0;
	if (text[0] == '\b') {
		if (len) field[len - 1] = 0;
	} else if (text[0] == '\n') {
		apn_focus = apn_focus < 2 ? apn_focus + 1 : -1;	/* on to the next box */
		if (apn_focus < 0) zmc_keyboard(false);
	} else if (len < max && text[0] > ' ') {
		field[len] = text[0];
		field[len + 1] = 0;
	}
}

/* Ringtones are local sound-pack assets, outside the public repository. */
static char ringtone_files[64][80];
static int n_ringtones;
static pid_t ringtone_preview;

static void ringtone_path(char *out, size_t size) {
	snprintf(out, size, "%s/.config/ztmetro/ringtone", getenv("HOME") ?: "");
}

static pid_t vibe_preview;
static void ringtone_stop(void) {
	vibe_stop(&vibe_preview);
	if (ringtone_preview > 0) {
		if (waitpid(ringtone_preview, NULL, WNOHANG) == 0) {
			kill(ringtone_preview, SIGTERM);
			waitpid(ringtone_preview, NULL, 0);
		}
		ringtone_preview = 0;
	}
}

/* The ring vibration is read by ztphone as it is saved, from the same file */
static char vibe_pattern[40] = VIBE_DEFAULT;

static void ring_preferences(bool save) {
	int ring = app.vibrate_ring, silent = app.vibrate_silent;
	if (save) {
		vibe_config_save(ring, silent, vibe_pattern);
	} else {
		vibe_config_load(&ring, &silent, vibe_pattern, sizeof(vibe_pattern));
		app.vibrate_ring = ring != 0;
		app.vibrate_silent = silent != 0;
	}
}

static const char *ringtone_selected(char *out, size_t size) {
	char path[512];
	snprintf(out, size, "%s", ZT_RING_DEFAULT);
	ringtone_path(path, sizeof(path));
	FILE *f = fopen(path, "r");
	if (f) {
		if (fgets(out, (int)size, f)) out[strcspn(out, "\r\n")] = 0;
		fclose(f);
	}
	/* OmonullOS: a tune that is gone (ztos-media not downloaded) rings as the default */
	char file[512];
	zt_ringtone_file(out, file, sizeof(file));
	if (!file[0]) snprintf(out, size, "%s", ZT_RING_DEFAULT);
	return out;
}

/* the vibration alone, once through (the notes of a ringtone are felt with it) */
static void vibe_preview_play(bool with_sound) {
	char file[80];
	vibe_stop(&vibe_preview);
	ringtone_selected(file, sizeof(file));
	bool match = !strcmp(vibe_pattern, "match");
	if (with_sound && match) ringtone_stop();
	vibe_preview = vibe_start(vibe_pattern, file, true);
	if (with_sound && match) {
		ringtone_preview = fork();
		if (ringtone_preview == 0) {
			char volume[24], path[512];
			snprintf(volume, sizeof(volume), "%.2f", app.ring_vol / 100.0);
			zt_ringtone_file(file, path, sizeof(path));
			execlp("pw-play", "pw-play", "--volume", volume, path, (char *)NULL);
			_exit(127);
		}
	}
}

static void ringtone_choose(int index) {
	if (index < 0 || index >= n_ringtones) return;
	char path[512], tmp[520];
	ringtone_path(path, sizeof(path));
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	FILE *f = fopen(tmp, "w");
	if (f) {
		fprintf(f, "%s\n", ringtone_files[index]);
		fclose(f);
		rename(tmp, path);
	}
	ringtone_stop();
	vibe_stop(&vibe_preview);
	ringtone_preview = fork();
	if (ringtone_preview == 0) {
		char volume[24];
		snprintf(volume, sizeof(volume), "%.2f", app.ring_vol / 100.0);
		zt_ringtone_file(ringtone_files[index], path, sizeof(path));
		execlp("pw-play", "pw-play", "--volume", volume, path, (char *)NULL);
		_exit(127);
	}
	/* a pattern that follows the tune is made from the tune just chosen */
	if (!strcmp(vibe_pattern, "match")) vibe_preview = vibe_start("match", ringtone_files[index], true);
}

static void ringtones_scan(void) {
	n_ringtones = 0;
	struct dirent **files = NULL;
	/* OmonullOS: omonullOS's own tunes first (always there), then ztOS's */
	int own = scandir(ZT_RING_OWN_DIR, &files, NULL, alphasort);
	for (int i = 0; i < own; i++) {
		const char *name = files[i]->d_name;
		size_t len = strlen(name);
		if (n_ringtones < 64 && len > 4 && len < 80 && !strcmp(name + len - 4, ".wav"))
			snprintf(ringtone_files[n_ringtones++], 80, "%s", name);
		free(files[i]);
	}
	free(files);
	files = NULL;
	int count = scandir(ZT_RING_PHONE_DIR, &files, NULL, alphasort);
	for (int i = 0; i < count; i++) {
		const char *name = files[i]->d_name;
		if (n_ringtones < 64 && (!strncmp(name, "Ring", 4) || !strcmp(name, "Nokia-Tune.wav")) &&
			strlen(name) < 80 && strstr(name, ".wav"))
			snprintf(ringtone_files[n_ringtones++], 80, "%s", name);
		free(files[i]);
	}
	free(files);
}

/* a section of the page: its name in the accent colour, small, above its rows */
static double audio_section(cairo_t *cr, double y, const char *title) {
	zmc_accent(cr);
	zmc_text(cr, title, FONT_SEMILIGHT, 19, MARGIN, y, 0);
	return y + 34;
}

#define MAX_AUDIO_SINKS 8
#define MAX_MERGED_APPS 16
struct audio_sink_item { bool current; char name[160], desc[96]; };
static struct audio_sink_item audio_sinks[MAX_AUDIO_SINKS];
static int n_audio_sinks;
struct merged_audio_app {
	char key[64], label[64], sink[160];
	int vol;
	bool active, has_rule;
};
static struct merged_audio_app merged_apps[MAX_MERGED_APPS];
static int n_merged_apps;

static void audio_sinks_load(void) {
	const char *rt = getenv("XDG_RUNTIME_DIR");
	char path[256], line[320];
	snprintf(path, sizeof(path), "%s/ztos-outputs", rt ? rt : "/tmp");
	FILE *f = fopen(path, "r");
	n_audio_sinks = 0;
	while (f && n_audio_sinks < MAX_AUDIO_SINKS && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		char *a = strchr(line, '|'), *b = a ? strchr(a + 1, '|') : NULL;
		if (!a || !b) continue;
		*a = *b = 0;
		audio_sinks[n_audio_sinks].current = line[0] == '*';
		snprintf(audio_sinks[n_audio_sinks].name, sizeof(audio_sinks[0].name), "%s", a + 1);
		snprintf(audio_sinks[n_audio_sinks].desc, sizeof(audio_sinks[0].desc), "%s", b + 1);
		n_audio_sinks++;
	}
	if (f) fclose(f);
}

static void audio_apps_merge(void) {
	audio_sinks_load();
	struct audio_rule r[AUDIO_RULES_MAX];
	int nr = audio_rules_load(r, AUDIO_RULES_MAX);
	struct audio_app_state live[AUDIO_APPS_MAX];
	int nl = audio_apps_read(live, AUDIO_APPS_MAX);
	n_merged_apps = 0;
	/* active apps first, then inactive seen apps, then saved rules not seen this boot */
	for (int pass = 0; pass < 2; pass++) {
		bool want_active = pass == 0;
		for (int i = 0; i < nl && n_merged_apps < MAX_MERGED_APPS; i++) {
			if (live[i].active != want_active) continue;
			struct merged_audio_app *m = &merged_apps[n_merged_apps++];
			memset(m, 0, sizeof(*m));
			snprintf(m->key, sizeof(m->key), "%s", live[i].key);
			snprintf(m->label, sizeof(m->label), "%s", live[i].label[0] ? live[i].label : live[i].key);
			m->vol = live[i].vol;
			snprintf(m->sink, sizeof(m->sink), "%s", live[i].rule_sink[0] ? live[i].rule_sink : "auto");
			m->active = live[i].active;
			for (int j = 0; j < nr; j++) {
				if (!strcmp(r[j].key, m->key)) {
					m->vol = r[j].vol;
					snprintf(m->sink, sizeof(m->sink), "%s", r[j].sink);
					m->has_rule = true;
					break;
				}
			}
		}
	}
	for (int j = 0; j < nr && n_merged_apps < MAX_MERGED_APPS; j++) {
		bool dup = false;
		for (int k = 0; k < n_merged_apps; k++) if (!strcmp(merged_apps[k].key, r[j].key)) { dup = true; break; }
		if (dup) continue;
		struct merged_audio_app *m = &merged_apps[n_merged_apps++];
		memset(m, 0, sizeof(*m));
		snprintf(m->key, sizeof(m->key), "%s", r[j].key);
		snprintf(m->label, sizeof(m->label), "%s", r[j].label);
		m->vol = r[j].vol;
		snprintf(m->sink, sizeof(m->sink), "%s", r[j].sink);
		m->has_rule = true;
	}
}

static const char *audio_sink_desc(const char *sink_name) {
	if (!sink_name || !sink_name[0] || !strcmp(sink_name, "auto")) return "Auto (default)";
	for (int i = 0; i < n_audio_sinks; i++) {
		if (!strcmp(audio_sinks[i].name, sink_name)) return audio_sinks[i].desc;
	}
	return sink_name;
}

static double draw_audio(cairo_t *cr) {
	double y = zmc_header(cr, "ringtones + sounds");
	int notify_v = app.notify_vol >= 0 ? app.notify_vol : app.ring_vol;

	y = audio_section(cr, y, "volume");
	zmc_slider(cr, MARGIN, y, zmc.width - 2 * MARGIN, app.media_vol, "Media + Apps", ACT_MEDIA_VOL_STEP);
	y += 62;
	zmc_slider(cr, MARGIN, y, zmc.width - 2 * MARGIN, app.ring_vol, "Ringtone", ACT_RING_VOL_STEP);
	y += 62;
	zmc_slider(cr, MARGIN, y, zmc.width - 2 * MARGIN, notify_v, "Notifications", ACT_NOTIFY_VOL_STEP);
	y += 62;
	zmc_slider(cr, MARGIN, y, zmc.width - 2 * MARGIN, app.system_vol, "System sounds", ACT_SYSTEM_VOL_STEP);
	y += 74;

	y = audio_section(cr, y, "controls");
	y = zmc_switch(cr, y, "Volume keys always media", app.vol_keys_media, ACT_VOL_KEYS_MEDIA);
	y = zmc_switch(cr, y, "Lower media on notifications", app.notify_duck, ACT_NOTIFY_DUCK);
	y += 10;

	y = audio_section(cr, y, "per-app audio");
	audio_apps_merge();
	if (n_merged_apps == 0) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, "Apps appear here once they play audio.", FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN);
		y += 40;
	} else {
		for (int i = 0; i < n_merged_apps; i++) {
			struct merged_audio_app *m = &merged_apps[i];
			char title[96];
			if (m->active) snprintf(title, sizeof(title), "%s • %s", m->label, ZT_("playing"));
			else snprintf(title, sizeof(title), "%s", m->label);
			zmc_slider(cr, MARGIN, y, zmc.width - 2 * MARGIN, m->vol, title, ACT_APP_AUDIO_VOL + 1000 * i);
			y += 56;
			char out_line[160];
			snprintf(out_line, sizeof(out_line), "%s: %s ›", ZT_("Output"), ZT_(audio_sink_desc(m->sink)));
			zmc_accent(cr);
			zmc_text(cr, out_line, FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN - 76);
			zmc_add_hit(0, y - 6, zmc.width - 84, 34, ACT_APP_AUDIO_SINK, i);
			if (m->has_rule || m->vol != 100 || strcmp(m->sink, "auto") != 0) {
				cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
				zmc_text(cr, "reset", FONT_REGULAR, 14, zmc.width - MARGIN - 60, y, 60);
				zmc_add_hit(zmc.width - MARGIN - 68, y - 6, 76, 34, ACT_APP_AUDIO_RESET, i);
			}
			y += 38;
		}
	}
	y += 10;

	/* the equalizer and effects live in their own app */
	y = zmc_entry(cr, y, "equalizer + effects", "presets, surround, crossfade: the Sound app", ACT_OPEN_SOUND, 0);
	y += 10;

	/* the ringtone: one box that opens into the list, not the list itself */
	y = audio_section(cr, y, "ringtone");
	ringtones_scan();
	static char label[64][80];
	const char *names[64];
	char selected[80];
	ringtone_selected(selected, sizeof(selected));
	int current = 0;
	for (int i = 0; i < n_ringtones; i++) {
		snprintf(label[i], 80, "%s", ringtone_files[i]);
		char *dot = strrchr(label[i], '.');
		if (dot) *dot = 0;
		if (!strcmp(label[i], "omonullos-ring")) snprintf(label[i], 80, "omonullOS");
		names[i] = label[i];
		if (!strcmp(selected, ringtone_files[i])) current = i;
	}
	if (n_ringtones > 0) {
		y = picker(cr, y, "Ringtone", names, n_ringtones, current, ACT_RINGTONE);
	} else {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, "no ringtones installed", FONT_REGULAR, 14, MARGIN, y, 0);
		y += 40;
	}
	y += 14;

	/* the vibration: when, which pattern, and a way to feel it */
	y = audio_section(cr, y, "vibration");
	y = zmc_switch(cr, y, "Vibrate when ringing", app.vibrate_ring, ACT_VIBRATE_RING);
	y = zmc_switch(cr, y, "Vibrate when silent", app.vibrate_silent, ACT_VIBRATE_SILENT);
	const char *kinds[VIBE_N_KINDS];
	char kind_label[VIBE_N_KINDS][64];
	int kind = vibe_kind_index(vibe_pattern);
	if (kind < 0) kind = vibe_kind_index(VIBE_DEFAULT);
	for (int i = 0; i < VIBE_N_KINDS; i++) {
		snprintf(kind_label[i], 64, "%s", VIBE_KINDS[i].title);
		kinds[i] = kind_label[i];
	}
	y = picker(cr, y, "Pattern", kinds, VIBE_N_KINDS, kind, ACT_VIBE_PATTERN);
	if (strcmp(vibe_pattern, "off")) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, VIBE_KINDS[kind].detail, FONT_REGULAR, 13, MARGIN, y - 6, zmc.width - 2 * MARGIN);
		zmc_accent(cr);
		zmc_text(cr, "feel it", FONT_SEMILIGHT, 21, MARGIN, y + 22, 0);
		zmc_add_hit(0, y + 16, zmc.width, 44, ACT_VIBE_PREVIEW, 0);
		y += 58;
	}
	y += 26;

	y = audio_section(cr, y, "system");
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Sound engine", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	zmc_text(cr, "PipeWire 1.6.9 / PulseAudio Server", FONT_REGULAR, 15, MARGIN, y + 20, 0);

	return y + 66;
}

static double draw_battery(cairo_t *cr) {
	double y = zmc_header(cr, "battery saver");

	char cap[32], stat[32], volt[32];
	read_sys_file(hw_file(hw_battery(), "capacity"), cap, sizeof(cap));
	read_sys_file(hw_file(hw_battery(), "status"), stat, sizeof(stat));
	read_sys_file(hw_file(hw_battery(), "voltage_now"), volt, sizeof(volt));
	int pct = cap[0] ? atoi(cap) : -1;	/* (OmonullOS: no made-up 51 % / 3.80 V) */
	double v = volt[0] ? atoi(volt) / 1000000.0 : 0;

	char big_str[16];
	if (pct >= 0) snprintf(big_str, sizeof(big_str), "%d%%", pct);
	else snprintf(big_str, sizeof(big_str), "—");
	zmc_fg(cr);
	zmc_text(cr, big_str, FONT_LIGHT, 56, MARGIN, y, 0);
	y += 64;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	char est[64];
	const char *gauge = about_beyondx() ? "Maxim MAX77705" : "Maxim MAX17055";
	if (v > 0) snprintf(est, sizeof(est), "%s, %.2f V, %s", ZT_(stat[0] ? stat : "Discharging"), v, gauge);
	else snprintf(est, sizeof(est), "%s, %s", ZT_(stat[0] ? stat : "Unknown"), gauge);
	zmc_text(cr, est, FONT_REGULAR, 14, MARGIN, y, 0);
	y += 36;

	zmc_fg(cr);
	zmc_text(cr, "Battery Saver mode", FONT_SEMILIGHT, 21, MARGIN, y, 0);
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, app.battery_saver ? "Conserving power" : "Standard performance", FONT_REGULAR, 13, MARGIN, y + 26, 0);
	zmc_toggle(cr, zmc.width - MARGIN - 54, y + 4, app.battery_saver);
	zmc_add_hit(0, y - 4, zmc.width, 52, ACT_BATTERY_SAVER, 0);
	y += 72;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Battery information", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	zmc_text(cr, dev()->battery, FONT_REGULAR, 15, MARGIN, y + 20, 0);

	return y + 60;
}

static double draw_cpu(cairo_t *cr) {
	double y = zmc_header(cr, "processor");

	char load[64];
	read_sys_file("/proc/loadavg", load, sizeof(load));

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "SoC Architecture", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	zmc_text(cr, dev()->soc, FONT_SEMILIGHT, 20, MARGIN, y + 18, 0);
	y += 56;

	for (int i = 0; i < 3 && dev()->cl[i].label; i++) {
		const struct dev_cluster *c = &dev()->cl[i];
		char f[32], line[64];
		read_sys_file(c->freq, f, sizeof(f));
		if (c->range) {
			/* the S9's line: its reading, or its top speed */
			snprintf(line, sizeof(line), "%.0f MHz (%s)", f[0] ? atoi(f) / 1000.0 : c->fallback, c->range);
		} else if (f[0]) {
			snprintf(line, sizeof(line), ZT_("%.0f MHz (up to %d MHz)"), atoi(f) / 1000.0, c->max_mhz);
		} else {
			snprintf(line, sizeof(line), ZT_("up to %d MHz"), c->max_mhz);
		}
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, c->label, FONT_REGULAR, 13, MARGIN, y, 0);
		zmc_fg(cr);
		zmc_text(cr, line, FONT_REGULAR, 16, MARGIN, y + 20, 0);
		y += 52;
	}

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "CPU Governor (tap to switch)", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_set_rgb(cr, ACCENTS[app.accent].color);
	zmc_text(cr, app.cpu_gov, FONT_SEMILIGHT, 22, MARGIN, y + 20, 0);
	zmc_add_hit(0, y - 4, zmc.width, 54, ACT_CPU_GOVERNOR, 0);
	y += 62;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "System Load Average", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	zmc_text(cr, load[0] ? load : "0.05 0.10 0.08", FONT_REGULAR, 14, MARGIN, y + 20, 0);

	return y + 60;
}

static double draw_vm(cairo_t *cr) {
	double y = zmc_header(cr, "virtual memory");

	struct sysinfo si;
	sysinfo(&si);
	double total_ram = si.totalram * si.mem_unit / 1e9;
	double free_ram = si.freeram * si.mem_unit / 1e9;
	double used_ram = total_ram - free_ram;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, dev()->ram_kind, FONT_REGULAR, 13, MARGIN, y, 0);
	char ram_str[64];
	snprintf(ram_str, sizeof(ram_str), ZT_("%.2f GB used of %.2f GB"), used_ram, total_ram);
	zmc_fg(cr);
	zmc_text(cr, ram_str, FONT_SEMILIGHT, 20, MARGIN, y + 20, 0);
	y += 58;

	zmc_slider(cr, MARGIN, y, zmc.width - 2 * MARGIN, app.swappiness, "Kernel swappiness", ACT_SWAPPINESS_STEP);
	y += 62;

	static const char *const algos[] = { "lzo-rle (Fastest)", "zstd (High Ratio)", "lz4 (Balanced)" };
	y = picker(cr, y, "ZRAM compression algorithm", algos, 3, app.comp_algo_idx, ACT_COMP_ALGO_CYCLE);

	struct statvfs fs;
	if (statvfs("/", &fs) == 0) {
		double total_disk = (double)fs.f_blocks * fs.f_frsize / 1e9;
		double free_disk = (double)fs.f_bavail * fs.f_frsize / 1e9;
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, dev()->storage, FONT_REGULAR, 13, MARGIN, y, 0);
		char disk_str[64];
		snprintf(disk_str, sizeof(disk_str), ZT_("%.1f GB free of %.1f GB"), free_disk, total_disk);
		zmc_fg(cr);
		zmc_text(cr, disk_str, FONT_REGULAR, 16, MARGIN, y + 20, 0);
		y += 52;
	}

	return y + 20;
}

static double draw_gpu(cairo_t *cr) {
	double y = zmc_header(cr, "graphics");

	char cur_f[32];
	read_sys_file(hw_file(hw_gpu(), "cur_freq"), cur_f, sizeof(cur_f));
	double mhz = cur_f[0] ? atoi(cur_f) / 1000000.0 : 260.0;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "GPU Engine", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	zmc_text(cr, dev()->gpu, FONT_SEMILIGHT, 21, MARGIN, y + 18, 0);
	y += 56;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Clock frequency", FONT_REGULAR, 13, MARGIN, y, 0);
	char f_str[64];
	if (dev()->gpu_freqs) {
		snprintf(f_str, sizeof(f_str), "%.0f MHz (%s)", mhz, dev()->gpu_freqs);
	} else if (cur_f[0]) {
		snprintf(f_str, sizeof(f_str), ZT_("%.0f MHz (up to %d MHz)"), mhz, dev()->gpu_max);
	} else {
		snprintf(f_str, sizeof(f_str), ZT_("up to %d MHz"), dev()->gpu_max);
	}
	zmc_fg(cr);
	zmc_text(cr, f_str, FONT_REGULAR, 16, MARGIN, y + 20, 0);
	y += 52;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Devfreq Governor (tap to switch)", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_set_rgb(cr, ACCENTS[app.accent].color);
	zmc_text(cr, app.gpu_gov, FONT_SEMILIGHT, 22, MARGIN, y + 20, 0);
	zmc_add_hit(0, y - 4, zmc.width, 54, ACT_GPU_GOVERNOR, 0);
	y += 62;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Display Hardware", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	zmc_text(cr, dev()->display, FONT_REGULAR, 15, MARGIN, y + 20, 0);
	y += 52;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Display Compositor", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	zmc_text(cr, "Wayland / wlroots 0.20 + OpenGL ES 2.0", FONT_REGULAR, 15, MARGIN, y + 20, 0);

	return y + 60;
}

static double draw_keyboard(cairo_t *cr) {
	double y = zmc_header(cr, "keyboard");
    char height[64];
    snprintf(height, sizeof(height), ZT_("Key height: %d"), app.key_height);
    zmc_slider(cr, MARGIN, y, zmc.width - 2 * MARGIN,
        (app.key_height - 42) * 100 / 30, height, ACT_KEY_HEIGHT);
    y += 76;
    y = zmc_switch(cr, y, "Keyboard sounds", app.key_sound, ACT_KEY_SOUND);
	zmc_fg(cr);
	zmc_text(cr, "Vibrate on touch and typing", FONT_SEMILIGHT, 21, MARGIN, y, 0);
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, app.haptics ? "On" : "Off", FONT_REGULAR, 13.5, MARGIN, y + 28, 0);
	zmc_toggle(cr, zmc.width - MARGIN - 54, y + 4, app.haptics);
	zmc_add_hit(0, y - 4, zmc.width, 56, ACT_HAPTICS, 0);
	y += 68;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Keyboard layout", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	zmc_text(cr, "English (United States)", FONT_REGULAR, 15, MARGIN, y + 20, 0);

	return y + 60;
}

/* What is felt, and how strongly. The shell plays every pulse (it has the
 * motor) and reads these as soon as they are saved. */
static double draw_haptics(cairo_t *cr) {
	double y = zmc_header(cr, "haptics");
	y = zmc_switch(cr, y, "Vibrate on touch", app.haptics, ACT_HAPTICS);
	if (!app.haptics) {
		return y + 20;
	}
	zmc_slider(cr, MARGIN, y, zmc.width - 2 * MARGIN, app.haptic_strength, "Overall strength", ACT_HAPTIC_STRENGTH);
	y += 70;
	/* a bar for each kind of touch: all the way left is off */
	for (int g = 0; g < N_HAPTIC_GROUPS; g++) {
		char caption[64];
		if (app.haptic_group[g] > 0) {
			snprintf(caption, sizeof(caption), "%s: %d%%", ZT_(HAPTIC_GROUPS[g].title), app.haptic_group[g]);
		} else {
			snprintf(caption, sizeof(caption), ZT_("%s: off"), ZT_(HAPTIC_GROUPS[g].title));
		}
		zmc_slider(cr, MARGIN, y, zmc.width - 2 * MARGIN, app.haptic_group[g], caption, ACT_HAPTIC_GROUP + 1000 * g);
		y += 58;
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		y += zmc_text(cr, HAPTIC_GROUPS[g].about, FONT_REGULAR, 12.5, MARGIN, y - 6, zmc.width - 2 * MARGIN) + 10;
	}
	zmc_fg(cr);
	zmc_text(cr, "Try them", FONT_SEMILIGHT, 26, MARGIN, y + 6, 0);
	y += 50;
	static const char *const pulses[] = { "tick", "tap", "click", "heavy" };
	static const char *const what[] = { "a press, a key, a notch", "something opening",
		"a switch thrown, a tile resized", "a long press, a notification" };
	for (int k = 0; k < 4; k++) {
		y = zmc_entry(cr, y, pulses[k], what[k], ACT_HAPTIC_TRY, k);
	}
	return y + 20;
}

/* The action centre's eight quick actions: which one stands in each place. */
static double draw_quick(cairo_t *cr) {
	double y = zmc_header(cr, "notifications + actions");
	for (int i = 0; i < 8; i++) {
		char caption[32];
		snprintf(caption, sizeof(caption), ZT_("Row %d, place %d"), i / 4 + 1, i % 4 + 1);
		y = picker(cr, y, caption, QUICK_NAMES, N_QUICK, app.quick[i], ACT_QUICK_SLOT + i);
	}
	return y + 20;
}

/* The S10 5G build names itself; the S9 keeps upstream's line. */
static bool about_beyondx(void) {
	char compat[256] = "";
	FILE *f = fopen("/proc/device-tree/compatible", "r");
	if (f) {
		size_t n = fread(compat, 1, sizeof(compat) - 1, f);
		fclose(f);
		for (size_t i = 0; i < n; i++) if (!compat[i]) compat[i] = ' ';
		compat[n] = 0;
	}
	return strstr(compat, "beyondx") != NULL;
}

/* PRETTY_HOSTNAME from /etc/machine-info (hostnamectl --pretty). */
static void about_device_name(char *out, size_t size) {
	char line[256];
	out[0] = 0;
	FILE *f = fopen("/etc/machine-info", "r");
	if (!f) return;
	while (fgets(line, sizeof(line), f)) {
		if (strncmp(line, "PRETTY_HOSTNAME=", 16)) continue;
		char *v = line + 16, *e;
		if (*v == '"' || *v == '\'') v++;
		for (e = v + strlen(v); e > v && strchr("\"'\n", e[-1]); e--) ;
		*e = 0;
		snprintf(out, size, "%s", v);
	}
	fclose(f);
}

static double draw_about(cairo_t *cr) {
	char value[256];
	double y = zmc_header(cr, "about");
	bool bx = about_beyondx();

	about_device_name(value, sizeof(value));
	if (value[0]) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, "Device name", FONT_REGULAR, 13, MARGIN, y, 0);
		zmc_fg(cr);
		y += zmc_text(cr, value, FONT_SEMILIGHT, 19, MARGIN, y + 18, zmc.width - 2 * MARGIN) + 30;
	}

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Phone", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	y += zmc_text(cr, bx ? "Samsung S10 5G (SM-G977N)" : "Samsung Galaxy S9 (SM-G960N starlte)", FONT_SEMILIGHT, 19, MARGIN, y + 18, zmc.width - 2 * MARGIN) + 30;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Operating System", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	y += zmc_text(cr, "omonullOS (Arch Linux ARM)", FONT_SEMILIGHT, 19, MARGIN, y + 18, zmc.width - 2 * MARGIN) + 30;

	struct utsname uts;
	if (uname(&uts) == 0) {
		snprintf(value, sizeof(value), "Linux %s", uts.release);
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, "Kernel", FONT_REGULAR, 13, MARGIN, y, 0);
		zmc_fg(cr);
		y += zmc_text(cr, value, FONT_SEMILIGHT, 19, MARGIN, y + 18, zmc.width - 2 * MARGIN) + 30;
	}

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Shell", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	y += zmc_text(cr, "ztMETRO (Wayland / wlroots 0.20)", FONT_SEMILIGHT, 19, MARGIN, y + 18, zmc.width - 2 * MARGIN) + 30;

	struct sysinfo si;
	if (sysinfo(&si) == 0) {
		long up = si.uptime;
		snprintf(value, sizeof(value), ZT_("%ld hours, %ld mins"), up / 3600, (up % 3600) / 60);
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, "Uptime", FONT_REGULAR, 13, MARGIN, y, 0);
		zmc_fg(cr);
		y += zmc_text(cr, value, FONT_SEMILIGHT, 19, MARGIN, y + 18, zmc.width - 2 * MARGIN) + 30;
	}

	double start_y = y;
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "built on ztOS, a project by", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	y += zmc_text(cr, "Zerone Brianstorm AKA Ometh Abeyrathne", FONT_SEMILIGHT, 19, MARGIN, y + 18, zmc.width - 2 * MARGIN) + 26;

	if (app.about_show_repo) {
		zmc_accent(cr);
		y += zmc_text(cr, "https://github.com/Zerone-Laboratories/ztOS", FONT_REGULAR, 13, MARGIN, y, zmc.width - 2 * MARGIN) + 24;
	} else {
		y += 4;
	}
	zmc_add_hit(0, start_y - 4, zmc.width, y - start_y + 4, ACT_ABOUT_REPO, 0);

	return y + 10;
}

/* zrnperfd's settings: it runs as root and does the work; this only asks. */
/* Power Management: the power-related pages gathered under one category, plus
 * the SoC-sleep helper (zrn-sleepd) and the WoWLAN wake toggle. */
static double draw_power(cairo_t *cr) {
	double y = zmc_header(cr, "power");
	char detail[128];

	static const char *const profiles[] = { "Power saver", "Balanced", "Performance" };
	snprintf(detail, sizeof(detail), ZT_("%s, low power when off: %s"), ZT_(profiles[app.perf_profile]),
		ZT_(app.perf_deepsleep ? "on" : "off"));
	y = zmc_entry(cr, y, "performance", detail, ACT_OPEN_PAGE, PAGE_PERF);
	y = zmc_entry(cr, y, "Dynamic Boost System", "RapidBoost and IntelligentBoost: what they do, live",
		ACT_OPEN_PAGE, PAGE_BOOST);

	char bat_buf[32];
	read_sys_file(hw_file(hw_battery(), "capacity"), bat_buf, sizeof(bat_buf));
	int bat = bat_buf[0] ? atoi(bat_buf) : -1;
	char bat_st[32];
	read_sys_file(hw_file(hw_battery(), "status"), bat_st, sizeof(bat_st));
	const char *st = app.battery_saver ? "battery saver on" : !strcmp(bat_st, "Charging") ? "charging" :
		!strcmp(bat_st, "Full") ? "full" : "discharging";
	if (bat >= 0) snprintf(detail, sizeof(detail), "%d%%, %s", bat, ZT_(st));
	else snprintf(detail, sizeof(detail), "%s", ZT_(st));
	y = zmc_entry(cr, y, "battery saver", detail, ACT_OPEN_PAGE, PAGE_BATTERY);

	/* OmonullOS: the S10 5G sleeps with zsleepd (its own SYS_SLEEP), not the
	 * S9's zrn-sleepd, and has no Waydroid: neither switch is shown there */
	if (about_beyondx()) {
		return y + 20;
	}
	/* the SoC-sleep helper: zrn-sleepd (s2idle ~190 mA, 90 s screen-off settle,
	 * 120 s doze poll). On/off runs `sudo zrn-sleepd enable|disable`. */
	zmc_fg(cr);
	zmc_text(cr, "Sleep", FONT_SEMILIGHT, 26, MARGIN, y + 12, 0);
	y += 56;
	y = zmc_switch(cr, y, "Sleep the SoC when idle", app.sleepd_on, ACT_SLEEPD_TOGGLE);
	y = zmc_field(cr, y, "Status", app.sleep_status);

	/* wake Waydroid for notifications (WoWLAN): on a push, thaw the container
	 * to decode the notification, or leave it frozen until the next doze window */
	y = zmc_switch(cr, y, "Wake Waydroid on push", app.wowlan_on, ACT_WOWLAN_TOGGLE);
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	y += zmc_text(cr, app.wowlan_on ?
		"On a push, Android is thawed at once to show the notification." :
		"Android stays frozen; the notification waits for the next sleep window.",
		FONT_REGULAR, 13, MARGIN, y - 2, zmc.width - 2 * MARGIN) + 12;

	return y + 20;
}

static double draw_perf(cairo_t *cr) {
	static const char *const profiles[] = { "Power saver", "Balanced", "Performance" };
	double y = zmc_header(cr, "performance");
	y = picker(cr, y, "Power profile", profiles, 3, app.perf_profile, ACT_PERF_PROFILE);
	y = zmc_switch(cr, y, "Low power, screen off", app.perf_deepsleep, ACT_PERF_DEEPSLEEP);

	static const char *const tickle_modes[] = { "None", "Nominal", "Moderate", "High" };
	zmc_fg(cr);
	zmc_text(cr, "Tickle", FONT_SEMILIGHT, 26, MARGIN, y, 0);
	y += 44;
	y = picker(cr, y, "On battery", tickle_modes, 4, app.tickle[0], ACT_TICKLE_BATTERY);
	y = picker(cr, y, "Plugged in", tickle_modes, 4, app.tickle[1], ACT_TICKLE_CHARGING);
	y = picker(cr, y, "Power saver profile", tickle_modes, 4, app.tickle[2], ACT_TICKLE_SAVER);
	y = zmc_field(cr, y, "Tickle now", app.tickle_now);

	char value[160], a[32], b[32], online[32];
	read_sys_file("/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq", a, sizeof(a));
	read_sys_file("/sys/devices/system/cpu/cpufreq/policy4/scaling_max_freq", b, sizeof(b));
	read_sys_file("/sys/devices/system/cpu/online", online, sizeof(online));
	snprintf(value, sizeof(value), ZT_("little %d MHz, big %d MHz, cores %s online"),
		atoi(a) / 1000, atoi(b) / 1000, online);
	(void)0;
	y = zmc_field(cr, y, "Limits now", value);
	read_sys_file("/run/zrnperfd.status", a, sizeof(a));
	y = zmc_field(cr, y, "Daemon", a[0] ? "zrnperfd running" : "zrnperfd is not running");
	return y + 20;
}

static double draw_dev(cairo_t *cr) {
	double y = zmc_header(cr, "developer tests");
	y = zmc_switch(cr, y, "Demo tiles on Start", app.dev_demo_tiles, ACT_DEV_DEMO_TILES);
	y = zmc_switch(cr, y, "Slow motion (5x)", app.dev_slow, ACT_DEV_SLOW);
	static const char *const speeds[] = { "50 % (slow)", "75 %", "100 % (as on a Lumia)", "125 %",
		"150 %", "200 % (fast)" };
	y = picker(cr, y, "Animation speed", speeds, N_MENU_SPEEDS, app.menu_speed_idx, ACT_DEV_MENU_SPEED);
	y = zmc_switch(cr, y, "Show touches", app.dev_touches, ACT_DEV_TOUCHES);
	y = zmc_switch(cr, y, "Lock screen on wake", app.dev_lock, ACT_DEV_LOCK);
	char demo_flag[256];
	bool demoloop = access(runtime_file(demo_flag, sizeof(demo_flag), "ztos-demoloop.active"), F_OK) == 0;
	y = zmc_entry(cr, y, "DemoLoop", demoloop ? "running: tap to stop" : "start the repeating demo", ACT_DEV_DEMOLOOP, 0);
	y = zmc_entry(cr, y, "Stop DemoLoop", demoloop ? "stop and restore normal policies" : "stop a running demo", ACT_DEV_DEMOLOOP_STOP, 0);
	y = zmc_entry(cr, y, "ZrnDevTest", "logs, sensors and system state", ACT_DEV_OPEN_TEST, 0);
	return y + 20;
}

/* OmonullOS: the language the shell and our apps speak (core/ztlang.h). The
 * names are each in its own language, so they are not translated. */
static double draw_language(cairo_t *cr) {
	static const char *const names[] = { "English", "\u00d6zbek\u00e7a" };
	double y = zmc_header(cr, "language");
	y = picker(cr, y, "Display language", names, 2, zt_lang() == ZT_EN ? 0 : 1, ACT_LANGUAGE);
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	y += zmc_text(cr, "Apps that are open now change language when they are opened again.",
		FONT_REGULAR, 13, MARGIN, y + 6, zmc.width - 2 * MARGIN) + 20;
	return y;
}

static int anim_preset_current(void) {
	if (!app.launch_anim) return 4;
	int s = menu_speeds[app.menu_speed_idx];
	if (s == 125 && app.turn_out == 110 && app.turn_gap == 60 && app.turn_app == 280) return 0;
	if (s == 75 && app.turn_out == 180 && app.turn_gap == 170 && app.turn_app == 520) return 1;
	if (s == 100 && app.turn_out == 180 && app.turn_gap == 110 && app.turn_app == 300) return 2;
	if (s == 200 && app.turn_out == 75 && app.turn_gap == 35 && app.turn_app == 180) return 3;
	return 5;
}

static double draw_animation(cairo_t *cr) {
	static const char *const presets[] = {
		"Fast (OmonullOS)", "Classic (slow)", "Lumia (standard)",
		"Very fast", "Off (instant)", "Custom"
	};
	static const char *const speeds[] = { "50 % (slow)", "75 %", "100 % (as on a Lumia)", "125 %",
		"150 %", "200 % (fast)" };
	int cur = anim_preset_current();
	double y = zmc_header(cr, "animation speed");
	y = picker(cr, y, "Style", presets, cur == 5 ? 6 : 5, cur, ACT_ANIM_PRESET);
	y = picker(cr, y, "Menu speed", speeds, N_MENU_SPEEDS, app.menu_speed_idx, ACT_DEV_MENU_SPEED);
	y = zmc_switch(cr, y, "App launch animations", app.launch_anim, ACT_LAUNCH_ANIM);
	y = zmc_switch(cr, y, "Shrink app on gesture", app.line_card, ACT_LINE_CARD);
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	y += zmc_text(cr, "Changes apply at once.",
		FONT_REGULAR, 13, MARGIN, y + 6, zmc.width - 2 * MARGIN) + 20;
	return y;
}

static double render_page_content(cairo_t *cr, int p) {
	switch (p) {
	case PAGE_DATE: return draw_date(cr);
	case PAGE_PERF: return draw_perf(cr);
	case PAGE_POWER: return draw_power(cr);
	case PAGE_BOOST: return draw_boost(cr);
	case PAGE_DEV: return draw_dev(cr);
	case PAGE_MAIN: return draw_main(cr);
	case PAGE_APPS: return draw_apps(cr);
	case PAGE_INSTALLED_APPS: return draw_installed_apps(cr);
	case PAGE_APP_DETAIL: return draw_app_detail(cr);
	case PAGE_THEME: return draw_theme(cr);
	case PAGE_ACCENTS: return draw_accents(cr);
	case PAGE_WALLS: return draw_wallpapers(cr);
	case PAGE_NAVIGATION: {
		static const char *names[] = { "ztMETRO logo", "ZRN text", "Start square", "Four panes", "Circle" };
		double y = zmc_header(cr, "navigation bar");
		/* OmonullOS: the three buttons, or the line (swipes) */
		static const char *const styles[] = { "Buttons", "Line (like iPhone)" };
		y = picker(cr, y, "Navigation style", styles, 2, app.nav_style, ACT_NAV_STYLE);
		if (app.nav_style) {
			static const char *const hides[] = { "Always shown", "After 3 seconds", "After 5 seconds", "After 10 seconds" };
			static const char *const inks[] = { "Automatic (by the background)", "White", "Black", "Accent colour" };
			y = picker(cr, y, "Hide the line over apps", hides, 4, app.nav_hide, ACT_NAV_HIDE);
			y = picker(cr, y, "Line colour", inks, 4, app.nav_ink, ACT_NAV_INK);
			cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
			y += zmc_text(cr, "Swipe up from the line: Start. Rest on the way: open apps. "
				"Along the line: the next app. From the left edge: back. "
				"Hold at the right edge for 2 seconds: the keyboard.",
				FONT_REGULAR, 13, MARGIN, y, zmc.width - 2 * MARGIN) + 20;
			return y;	/* the centre button's icon is the buttons' */
		}
		double gap = 12, w = (zmc.width - 2 * MARGIN - gap) / 2, h = 88;
		for (int i = 0; i < 5; i++) {
			double x = MARGIN + (i % 2) * (w + gap), ty = y + (i / 2) * (h + gap);
			cairo_set_source_rgb(cr, .08, .08, .08); cairo_rectangle(cr, x, ty, w, h); cairo_fill(cr);
			cairo_set_source_rgb(cr, 1, 1, 1);
			if (i == 1) zmc_text(cr, "ZRN", FONT_SEMILIGHT, 18, x + w / 2 - 20, ty + 24, 40);
			else if (i == 2) { cairo_rectangle(cr, x + w / 2 - 9, ty + 23, 18, 18); cairo_fill(cr); }
			else if (i == 3) { for (int q = 0; q < 4; q++) { cairo_rectangle(cr, x + w / 2 - 10 + (q % 2) * 11, ty + 22 + (q / 2) * 11, 9, 9); cairo_fill(cr); } }
			else if (i == 4) { cairo_arc(cr, x + w / 2, ty + 32, 9, 0, 2 * M_PI); cairo_fill(cr); }
			else {
				cairo_save(cr); cairo_translate(cr, x + w / 2 - 9, ty + 22); cairo_scale(cr, 18.0 / 73.65, 18.0 / 73.65);
				cairo_move_to(cr, 46.47, 10.87); cairo_line_to(cr, 0, 18.23); cairo_line_to(cr, 0, 65.35); cairo_close_path(cr); cairo_fill(cr);
				cairo_move_to(cr, 73.65, 68.49); cairo_line_to(cr, 23.23, 61.63); cairo_line_to(cr, 73.64, 0); cairo_close_path(cr); cairo_fill(cr); cairo_restore(cr);
			}
			cairo_set_source_rgb(cr, .8, .8, .8); zmc_text(cr, names[i], FONT_REGULAR, 13, x + 6, ty + 58, w - 12);
			if (app.nav_icon_idx == i) { zmc_set_rgb(cr, ACCENTS[app.accent].color); cairo_set_line_width(cr, 2); cairo_rectangle(cr, x + 1, ty + 1, w - 2, h - 2); cairo_stroke(cr); }
			zmc_add_hit(x, ty, w, h, ACT_NAV_ICON, i);
		}
		return y + 3 * (h + gap);
	}
	case PAGE_DISPLAY: return draw_display(cr);
	case PAGE_ANIMATION: return draw_animation(cr);
	case PAGE_WIFI: return draw_wifi(cr);
	case PAGE_BLUETOOTH: return draw_bluetooth(cr);
	case PAGE_USB: return draw_usb(cr);
	case PAGE_MOBILE: return draw_mobile(cr);
	case PAGE_AUDIO: return draw_audio(cr);
	case PAGE_BATTERY: return draw_battery(cr);
	case PAGE_CPU: return draw_cpu(cr);
	case PAGE_VM: return draw_vm(cr);
	case PAGE_GPU: return draw_gpu(cr);
	case PAGE_KEYBOARD: return draw_keyboard(cr);
	case PAGE_ABOUT: return draw_about(cr);
	case PAGE_HAPTICS: return draw_haptics(cr);
	case PAGE_QUICK: return draw_quick(cr);
	case PAGE_APN: return draw_apn(cr);
	case PAGE_PASSWORD: return draw_password(cr);
	case PAGE_WIFI_JOIN: return draw_wifi_join(cr);
	case PAGE_WIFI_NET: return draw_wifi_net(cr);
	case PAGE_LANGUAGE: return draw_language(cr);
	case PAGE_PASSCODE: return draw_passcode(cr);
	case PAGE_PASSCODE_ENTRY: return draw_passcode_entry(cr);
	case PAGE_PASSCODE_KEY: return draw_passcode_key(cr);
	}
	return 0;
}

static bool is_picker(int action) {
	switch (action) {
	case ACT_TIMEOUT_CYCLE: case ACT_SCALE_CYCLE: case ACT_NAV_SIZE_CYCLE:
	case ACT_NETWORK_MODE: case ACT_COMP_ALGO_CYCLE: case ACT_PERF_PROFILE: case ACT_IB_MODE: case ACT_IB_ENGINE:
	case ACT_RINGTONE: case ACT_VIBE_PATTERN:
	case ACT_TICKLE_BATTERY: case ACT_TICKLE_CHARGING: case ACT_TICKLE_SAVER:
	case ACT_DEV_MENU_SPEED: case ACT_ANIM_PRESET: case ACT_APN_AUTH: case ACT_LANGUAGE: case ACT_DATE_REGION: case ACT_DATE_LANG:
	case ACT_EMOJI: case ACT_NAV_STYLE: case ACT_NAV_HIDE: case ACT_NAV_INK: case ACT_PILL_STYLE:
		return true;
	}
	return action >= ACT_QUICK_SLOT && action <= ACT_QUICK_LAST;
}

static int board_choice;

/* The page first, with the new one; the shell is told when it is back (.closed),
 * because the shell's own redraw of everything then takes the cores. */
static void accent_apply(void) {
	app.accent = board_choice;
	zmc.accent = ACCENTS[app.accent].color;
	board_unsaved = true;
}

static void palette_apply(void) {
	app.palette = board_choice;
	board_unsaved = true;
	config_save();
	zmc_config_style();
	board_unsaved = false;
}

static void activate(int action, int arg) {
	/* a picker's box opens or closes it; one of its options is the choice */
	if (is_picker(action) && arg < 0) {
		open_picker = open_picker == action ? 0 : action;
		zmc_redraw();
		return;
	}
	open_picker = 0;
	if (pc_activate(action, arg)) return;
	if (action >= ACT_QUICK_SLOT && action <= ACT_QUICK_LAST) {
		if (arg >= 0 && arg < N_QUICK) {
			app.quick[action - ACT_QUICK_SLOT] = arg;
			config_save();
		}
		return;
	}
	switch (action) {
	case ACT_NONE:
		break;
	case ACT_NAV_ICON:
		if (arg >= 0 && arg <= 4) { app.nav_icon_idx = arg; config_save(); }
		break;
	case ACT_APN_FIELD:
		apn_focus = arg;
		zmc_keyboard(true);
		break;
	case ACT_PW_FIELD:
		pw_focus = arg;
		zmc_keyboard(true);
		break;
	case ACT_PW_SHOW:
		pw_show = !pw_show;
		break;
	case ACT_PW_SAVE:
		pw_save();
		break;
	case ACT_APN_AUTH:
		apn_auth = arg;
		apn_note[0] = 0;
		break;
	case ACT_LANGUAGE:
		language_set(arg);
		break;
	case ACT_EMOJI:
		emoji_set(arg == 1);
		zmc_redraw();
		break;
	case ACT_EMOJI_DOWNLOAD:
		font_job_start(&emoji_job);
		zmc_redraw();
		break;
	case ACT_COMMONS_DOWNLOAD:
		commons_note[0] = 0;
		font_job_start(&commons_job);
		media_watch();
		zmc_redraw();
		break;
	case ACT_MEDIA_DOWNLOAD:
		media_note[0] = 0;
		font_job_start(&media_job);
		media_watch();
		zmc_redraw();
		break;
	case ACT_SYMFONT:
		if (arg == 1) font_job_start(&symfont_job);
		else symfont_install();
		zmc_redraw();
		break;
	case ACT_NAV_STYLE:
		if (arg == 0 || arg == 1) {
			app.nav_style = arg;
			config_save();	/* the shell takes it on SIGHUP */
			zmc_redraw();
		}
		break;
	case ACT_NAV_HIDE:
	case ACT_NAV_INK:
	case ACT_PILL_STYLE:
		if (arg >= 0 && arg < 4) {
			if (action == ACT_NAV_HIDE) app.nav_hide = arg;
			else if (action == ACT_PILL_STYLE) app.pill_style = arg;
			else app.nav_ink = arg;
			config_save();	/* the shell takes it on SIGHUP */
			zmc_redraw();
		}
		break;
	case ACT_APN_SAVE:
		apn_focus = -1;
		zmc_keyboard(false);
		apn_save();
		break;
	case ACT_ABOUT_REPO:
		app.about_show_repo = !app.about_show_repo;
		break;
	case ACT_HAPTIC_TRY: {
		static const char *const pulses[] = { "tick system", "tap system", "click system", "heavy system" };
		zmc_haptic(pulses[arg & 3]);
		break;
	}
    case ACT_DATE_AUTO:
        if (!date_pipe) { date_auto = !date_auto; date_focus = -1; zmc_keyboard(false); }
        break;
    case ACT_DATE_FIELD:
        if (!date_pipe && arg >= 0 && arg < 4) { date_focus = arg; zmc_keyboard(true); }
        break;
    case ACT_DATE_REGION:
        if (!date_pipe && arg >= 0 && arg < 12) {
            date_selected = arg;
            snprintf(date_region, sizeof(date_region), "%s", DATE_LOCALES[arg]);
            static const char *const pools[] = { "us", "uk", "lk", "lk", "in", "de", "fr", "jp", "au", "cn", "asia", "" };
            snprintf(date_fields[3], sizeof(date_fields[3]), "%s%spool.ntp.org", pools[arg], pools[arg][0] ? "." : "");
        }
        break;
    case ACT_DATE_LANG:
        if (!date_pipe && arg >= 0 && arg < 12 && arg != date_lang) {
            date_lang = arg;
            date_job(3);	/* applied at once, not with save */
        }
        break;
    case ACT_DATE_SYNC:
        date_focus = -1; zmc_keyboard(false); date_job(2);
        break;
    case ACT_DATE_SAVE:
        date_focus = -1; zmc_keyboard(false); date_job(true);
        break;
	case ACT_APP_SELECT:
		if (arg >= 0 && arg < installed_count) {
			installed_selected = arg;
			background_error[0] = 0;
			bg_reload();
			zmc_go(PAGE_APP_DETAIL, 1);
		}
		break;
	case ACT_APP_BATCH:
		zmc_turn(arg);
		installed_batch += arg * SETTINGS_APPS_BATCH;
		if (installed_batch < 0) installed_batch = 0;
		break;
	case ACT_APP_BACKGROUND:
		if (installed_selected >= 0 && installed_selected < installed_count) {
			const char *id = installed_apps[installed_selected].id;
			bg_reload();
			bool on = !bg_contains(id);
			if (!bg_set(id, on)) {
				int error = errno;
				bg_reload();
				snprintf(background_error, sizeof(background_error), "Could not save background apps: %s", strerror(error));
			} else {
				background_error[0] = 0;
				char ctl[768];
				pipe_tell(runtime_file(ctl, sizeof(ctl), "ztmetro.ctl"), "background\n");
			}
		}
		break;
	case ACT_OPEN_PAGE:
		if (arg == PAGE_INSTALLED_APPS) installed_load();
		if (arg == PAGE_MAIN || arg == PAGE_APPS) {
			hub_tab = arg;	/* where back returns to from a page under it */
		}
		if (arg == PAGE_WALLS) {
			wall_cat_open = -1;	/* opens on the categories */
			wall_leave_at = 0;
			if (n_walls < 0) walls_scan();
			for (int c = 0; c < n_cats; c++) wall_prefetch(cat_first[c]);	/* their first photos */
			wall_kick();
		}
		zmc_go(arg, 1);
		break;
	case ACT_PALETTE:
		if (zmc_board_up()) {
			board_choice = arg;
			zmc_board_choose(palette_apply);
			break;
		}
		app.palette = arg;
		config_save();
		zmc_config_style();	/* this app's dots in it at once */
		if (zmc.page == PAGE_ACCENTS) {
			zmc_go(PAGE_THEME, -1);
		} else {
			zmc_redraw();
		}
		break;
	case ACT_ACCENT_OPEN:
		accent_board_open();
		break;
	case ACT_ACCENT:
		if (zmc_board_up()) {
			board_choice = arg;
			zmc_board_choose(accent_apply);
			break;
		}
		app.accent = arg;
		config_save();
		if (zmc.page == PAGE_ACCENTS) {
			zmc_go(PAGE_THEME, -1);	/* (opened directly, by name) */
		}
		break;
	case ACT_WALL_TARGET:
		app.wall_target = arg;
		break;
	case ACT_WALL_CAT:
		/* the first screen of photos made, then the rows swivel out and the
		 * category's rows swivel in, the photos on them */
		{
			uint32_t now = zmc_now_ms();
			int n = cat_count[arg];
			for (int i = 0; i < n && i < 6; i++) wall_prefetch(cat_first[arg] + i);
			wall_open_at = now + WALL_TURN_MS;	/* the cells, once the rows are in */
			for (int i = 0; i < n && i < 6; i++) {	/* their photos come in with them */
				wall_arrive[cat_first[arg] + i] = wall_open_at - (uint32_t)WALL_PHOTO_IN_MS;
			}
			wall_busy_until = now + WALL_TURN_MS + (uint32_t)(zb_delay(n) + ZB_SWIVEL_IN_MS) + 50;	/* the last cell's swivel */
			wall_kick();
			zmc_turn(1);
			wall_cat_open = arg;
		}
		break;
	case ACT_WALL: {
		const char *path = arg > 0 && arg <= n_walls ? walls[arg - 1] : "";
		if (app.wall_target != 2) snprintf(app.start_wall, sizeof(app.start_wall), "%s", path);
		if (app.wall_target != 1) snprintf(app.lock_wall, sizeof(app.lock_wall), "%s", path);
		config_save();
		break;
	}
	case ACT_COLUMNS:
		app.columns = arg;
		config_save();
		break;
	case ACT_STYLE:
		app.style = arg;
		config_save();	/* the shell reads it on SIGHUP and starts the session again in it */
		break;
	case ACT_THEME:
		app.theme = !app.theme;	/* toggle dark <-> light */
		config_save();	/* sets zmc.theme and SIGHUPs the shell, which re-reads the theme */
		break;
	case ACT_FROST:
		app.frost = !app.frost;
		config_save();	/* SIGHUPs the shell; apps follow the file by inotify */
		break;
	case ACT_HAPTICS:
		app.haptics = !app.haptics;
		config_save();
		break;
	case ACT_BT_POWER:
		bt.on = !bt.on;
		bt.status[0] = 0;
		bt_refresh(bt.on ? "bluetoothctl power on >/dev/null 2>&1; bluetoothctl discoverable on >/dev/null 2>&1; "
			"bluetoothctl --timeout 8 scan on >/dev/null 2>&1" :
			"bluetoothctl power off >/dev/null 2>&1");
		break;
	case ACT_BT_MENU_CLOSE:
		bt_menu = -1;
		break;
	case ACT_BT_MENU: {
		int which = bt_menu;
		bt_menu = -1;
		if (which < 0 || which >= bt.n) break;
		activate(arg == 1 ? ACT_BT_FORGET : ACT_BT_DEVICE, which);
		return;
	}
	case ACT_BT_SCAN:
		snprintf(bt.status, sizeof(bt.status), "searching for 10 seconds…");
		bt_refresh("bluetoothctl --timeout 10 scan on >/dev/null 2>&1");
		zmc_redraw();
		break;
	case ACT_BT_DEVICE:
	case ACT_BT_FORGET: {
		if (arg < 0 || arg >= bt.n || !bt_mac_ok(bt.dev[arg].mac)) break;
		struct bt_device *d = &bt.dev[arg];
		char cmd[400];
		if (action == ACT_BT_FORGET) {
			snprintf(cmd, sizeof(cmd), "bluetoothctl remove %s >/dev/null 2>&1", d->mac);
			snprintf(bt.status, sizeof(bt.status), "forgot %.60s", d->name);
		} else if (d->connected) {
			snprintf(cmd, sizeof(cmd), "bluetoothctl disconnect %s >/dev/null 2>&1", d->mac);
			snprintf(bt.status, sizeof(bt.status), "disconnecting %.60s…", d->name);
		} else if (d->paired) {
			snprintf(cmd, sizeof(cmd), "bluetoothctl connect %s >/dev/null 2>&1", d->mac);
			snprintf(bt.status, sizeof(bt.status), "connecting to %.60s…", d->name);
		} else {
			/* headsets pair with "just works": no code to compare */
			snprintf(cmd, sizeof(cmd), "bluetoothctl --agent NoInputNoOutput pair %s >/dev/null 2>&1 && "
				"bluetoothctl trust %s >/dev/null 2>&1 && bluetoothctl connect %s >/dev/null 2>&1",
				d->mac, d->mac, d->mac);
			snprintf(bt.status, sizeof(bt.status), "pairing with %.60s…", d->name);
		}
		bt_refresh(cmd);
		zmc_redraw();
		break;
	}
	case ACT_WIFI_RADIO:
		if (app.wifi_on) {
			if (system("nmcli radio wifi off 2>/dev/null &") != 0) {}
		} else {
			if (system("nmcli radio wifi on 2>/dev/null &") != 0) {}
		}
		app.wifi_on = !app.wifi_on;
		wifi_refresh(app.wifi_on ? "sleep 3" : NULL);
		break;
	case ACT_WIFI_SUSPEND:
		app.wifi_suspend = !app.wifi_suspend;
		config_save();
		{
			const char *runtime = getenv("XDG_RUNTIME_DIR");
			char ctl_path[256];
			snprintf(ctl_path, sizeof(ctl_path), "%s/ztmetro.ctl", runtime ? runtime : "/tmp");
			pipe_tell(ctl_path, app.wifi_suspend ? "wifi_suspend on\n" : "wifi_suspend off\n");
		}
		break;
	case ACT_WIFI_MENU_CLOSE:
		wifi_menu = -1;
		break;
	case ACT_WIFI_MENU: {
		/* an item of the held network's menu: connect or disconnect, details, delete */
		int which = wifi_menu;
		wifi_menu = -1;
		if (which < 0 || which >= app.n_networks) {
			break;
		}
		struct network *n = &app.networks[which];
		if (arg == 0 && n->in_use) {
			wifi_net_set(n->ssid);
			activate(ACT_WIFI_DISCONNECT, 0);
		} else if (arg == 0) {
			activate(ACT_WIFI_CONNECT, which);
		} else if (arg == 1) {
			activate(ACT_WIFI_DETAILS, which);
		} else if (arg == 2) {
			wifi_net_set(n->ssid);
			activate(ACT_WIFI_FORGET, 0);
		}
		return;
	}
	case ACT_WIFI_DETAILS:
		if (arg >= 0 && arg < app.n_networks) {
			wifi_net_set(app.networks[arg].ssid);
			zmc_go(PAGE_WIFI_NET, 1);
		}
		break;
	case ACT_WIFI_FORGET: {
		char first[300], quoted[200];
		shell_quote(quoted, sizeof(quoted), wifi_net);
		snprintf(first, sizeof(first), "nmcli connection delete id %s >/dev/null 2>&1", quoted);
		snprintf(app.wifi_status, sizeof(app.wifi_status), ZT_("deleting %.40s..."), wifi_net);
		if (zmc.page == PAGE_WIFI_NET) {
			zmc_go(PAGE_WIFI, -1);
		}
		wifi_refresh(first);
		break;
	}
	case ACT_WIFI_DISCONNECT: {
		char first[300], quoted[200];
		shell_quote(quoted, sizeof(quoted), wifi_net);
		snprintf(first, sizeof(first), "nmcli connection down id %s >/dev/null 2>&1", quoted);
		snprintf(app.wifi_status, sizeof(app.wifi_status), ZT_("disconnecting from %.40s..."), wifi_net);
		if (zmc.page == PAGE_WIFI_NET) {
			zmc_go(PAGE_WIFI, -1);
		}
		wifi_refresh(first);
		break;
	}
	case ACT_WIFI_AUTO: {
		char command[320], quoted[200];
		wifi_net_auto = !wifi_net_auto;
		shell_quote(quoted, sizeof(quoted), wifi_net);
		snprintf(command, sizeof(command), "nmcli connection modify id %s connection.autoconnect %s "
			">/dev/null 2>&1 &", quoted, wifi_net_auto ? "yes" : "no");
		if (system(command) != 0) {}
		break;
	}
	case ACT_WIFI_CONNECT: {
		if (arg < 0 || arg >= app.n_networks) {
			break;
		}
		struct network *n = &app.networks[arg];
		if (n->in_use) {
			/* the one it is on: its details */
			wifi_net_set(n->ssid);
			zmc_go(PAGE_WIFI_NET, 1);
			break;
		}
		if (zmc.page == PAGE_WIFI_NET) {
			zmc_go(PAGE_WIFI, -1);
		}
		if (strlen(n->ssid) >= 64) {
			break;
		}
		if (n->known || !n->secured) {
			/* one it has been on before, or an open one: straight on */
			char first[400], quoted[200];
			shell_quote(quoted, sizeof(quoted), n->ssid);
			snprintf(first, sizeof(first), n->known ? "nmcli -w 15 connection up id %s >/dev/null 2>&1" :
				"nmcli -w 20 device wifi connect %s >/dev/null 2>&1", quoted);
			snprintf(app.wifi_status, sizeof(app.wifi_status), ZT_("connecting to %.40s..."), n->ssid);
			snprintf(wifi_joining, sizeof(wifi_joining), "%s", n->ssid);
			wifi_refresh(first);
		} else {
			/* a new one with a password: asked for on a page of its own */
			snprintf(wifi_join_ssid, sizeof(wifi_join_ssid), "%s", n->ssid);
			wifi_password[0] = 0;
			wifi_show_password = false;
			wifi_typing = true;
			zmc_go(PAGE_WIFI_JOIN, 1);
			zmc_keyboard(true);
		}
		break;
	}
	case ACT_WIFI_PASSWORD:
		wifi_typing = true;
		zmc_keyboard(true);
		break;
	case ACT_WIFI_SHOW:
		wifi_show_password = !wifi_show_password;
		break;
	case ACT_WIFI_JOIN:
		wifi_join();
		break;
	case ACT_WIFI_RESCAN:
		wifi_refresh("nmcli device wifi rescan 2>/dev/null; sleep 2");
		break;
	case ACT_PERF_PROFILE: {
		static const char *names[] = { "powersave", "balanced", "performance" };
		char command[48];
		app.perf_profile = arg;
		snprintf(command, sizeof(command), "profile %s\n", names[app.perf_profile]);
		perf_tell(command);
		break;
	}
	case ACT_IB_MODE: {
		static const char *names[] = { "off", "shadow", "on" };
		char command[32];
		snprintf(command, sizeof(command), "ib %s\n", names[arg < 0 || arg > 2 ? 1 : arg]);
		perf_tell(command);
		snprintf(ib.mode, sizeof(ib.mode), "%s", names[arg < 0 || arg > 2 ? 1 : arg]);
		break;
	}
	case ACT_IB_ENGINE:
		perf_tell(arg == 1 ? "ib engine score\n" : "ib engine cpu\n");
		snprintf(ib.prefer, sizeof(ib.prefer), "%s", arg == 1 ? "score" : "cpu");
		break;
	case ACT_PERF_DEEPSLEEP:
		app.perf_deepsleep = !app.perf_deepsleep;
		perf_tell(app.perf_deepsleep ? "deepsleep on\n" : "deepsleep off\n");
		break;
	case ACT_SLEEPD_TOGGLE:
		/* needs root: the same passwordless sudo path the Power app uses */
		if (system(app.sleepd_on ? "sudo -n /usr/local/sbin/zrn-sleepd disable >/dev/null 2>&1" :
				"sudo -n /usr/local/sbin/zrn-sleepd enable >/dev/null 2>&1") != 0) {}
		sleep_load();	/* reflect the new state at once */
		break;
	case ACT_WOWLAN_TOGGLE:
		/* writes /var/lib/zrn-sleep/wake_waydroid (1 on, 0 off); zrn-pushd reads
		 * it to decide whether a push thaws Waydroid or waits for the doze window */
		app.wowlan_on = !app.wowlan_on;
		if (system(app.wowlan_on ? "sudo -n /usr/local/sbin/zrn-sleepd wowlan on >/dev/null 2>&1" :
				"sudo -n /usr/local/sbin/zrn-sleepd wowlan off >/dev/null 2>&1") != 0) {}
		break;
	case ACT_TICKLE_BATTERY:
	case ACT_TICKLE_CHARGING:
	case ACT_TICKLE_SAVER: {
		static const char *const conditions[] = { "battery", "charging", "saver" };
		static const char *const modes[] = { "none", "nominal", "moderate", "high" };
		int c = action - ACT_TICKLE_BATTERY;
		char command[48];
		app.tickle[c] = arg;
		snprintf(command, sizeof(command), "tickle %s %s\n", conditions[c], modes[app.tickle[c]]);
		perf_tell(command);
		break;
	}
	case ACT_DEV_DEMO_TILES:
		app.dev_demo_tiles = !app.dev_demo_tiles;
		config_save();
		break;
	case ACT_DEV_MENU_SPEED:
		app.menu_speed_idx = arg;
		config_save();
		break;
	case ACT_ANIM_PRESET:
		if (arg == 0) {
			app.launch_anim = true; app.menu_speed_idx = 3;
			app.turn_out = 110; app.turn_gap = 60; app.turn_app = 280;
		} else if (arg == 1) {
			app.launch_anim = true; app.menu_speed_idx = 1;
			app.turn_out = 180; app.turn_gap = 170; app.turn_app = 520;
		} else if (arg == 2) {
			app.launch_anim = true; app.menu_speed_idx = 2;
			app.turn_out = 180; app.turn_gap = 110; app.turn_app = 300;
		} else if (arg == 3) {
			app.launch_anim = true; app.menu_speed_idx = 5;
			app.turn_out = 75; app.turn_gap = 35; app.turn_app = 180;
		} else if (arg == 4) {
			app.launch_anim = false;
		}
		config_save();
		break;
	case ACT_LAUNCH_ANIM:
		app.launch_anim = !app.launch_anim;
		config_save();
		break;
	case ACT_LINE_CARD:
		app.line_card = !app.line_card;
		config_save();
		break;
	case ACT_DEV_SLOW:
		app.dev_slow = !app.dev_slow;
		config_save();
		break;
	case ACT_DEV_TOUCHES:
		app.dev_touches = !app.dev_touches;
		config_save();
		break;
	case ACT_DEV_LOCK:
		app.dev_lock = !app.dev_lock;
		config_save();
		break;
	case ACT_DEV_DEMOLOOP: {
		char demo_flag[256];
		if (access(runtime_file(demo_flag, sizeof(demo_flag), "ztos-demoloop.active"), F_OK) == 0)
			system("systemctl --user stop ztos-demoloop.service >/dev/null 2>&1");
		else
			system("systemctl --user start ztos-demoloop.service >/dev/null 2>&1");
		break;
	}
	case ACT_DEV_DEMOLOOP_STOP:
		system("systemctl --user stop ztos-demoloop.service >/dev/null 2>&1");
		break;
	case ACT_DEV_OPEN_TEST:
		if (system("zrndevtest >/dev/null 2>&1 &") != 0) {}
		break;
	case ACT_BRIGHTNESS_STEP:
		app.brightness = (app.brightness >= 100) ? 25 : app.brightness + 25;
		config_save();
		break;
	case ACT_OPENTONE:
		app.opentone = !app.opentone;
		pipe_tell("/run/ztoscsf-sensord.ctl", app.opentone ? "opentone on\n" : "opentone off\n");
		break;
	case ACT_AUTOBRIGHTNESS:
		app.autobrightness = !app.autobrightness;
		pipe_tell("/run/ztoscsf-sensord.ctl", app.autobrightness ? "auto on\n" : "auto off\n");
		pipe_tell("/run/zrn-sensord.ctl", app.autobrightness ? "auto on\n" : "auto off\n");
		if (!app.autobrightness) {
			config_save();	/* back to the level the slider shows */
		}
		break;
	case ACT_TIMEOUT_CYCLE:
		app.timeout_idx = arg;
		config_save();
		break;
	case ACT_SCALE_CYCLE:
		if (app.scale_idx != arg) {
			app.scale_idx = arg;
			config_save();
			/* the shell takes a new scale only as it starts: it restarts
			 * (greetd starts it again), and the apps with it */
			char ctl[512];
			pipe_tell(runtime_file(ctl, sizeof(ctl), "ztmetro.ctl"), "restart\n");
		}
		break;
	case ACT_KEY_SOUND:
		app.key_sound = !app.key_sound;
		config_save();
		break;
	case ACT_NAV_SIZE_CYCLE:
		app.nav_size_idx = arg;
		break;
	case ACT_USB_TETHER:
		usb_set("tether", !usb_want("tether"));	/* zusbc applies it within ~2 s */
		break;
	case ACT_USB_MTP:
		usb_set("mtp", !usb_want("mtp"));
		break;
	case ACT_MOBILE_DATA:
		/* ztoscorenetworkingd's: the same thing the action centre's tile asks */
		app.mobile_data = !app.mobile_data;
		cell.data_on = app.mobile_data;
		pipe_tell("/run/ztoscorenetworking.ctl", app.mobile_data ? "data on\n" : "data off\n");
		pipe_tell("/run/zrn-modem.ctl", app.mobile_data ? "data on\n" : "data off\n");
		break;
	case ACT_ROAMING:
		app.roaming = !app.roaming;
		break;
	case ACT_NETWORK_MODE:
		app.network_mode = arg;
		snprintf(cell.net_mode, sizeof(cell.net_mode), "%s", arg ? "3g" : "lte");
		pipe_tell("/run/ztoscorenetworking.ctl", arg ? "net 3g\n" : "net lte\n");
		break;
	case ACT_MEDIA_VOL_STEP:
		app.media_vol = (app.media_vol >= 100) ? 0 : app.media_vol + 20;
		config_save();	/* ztos-sounds sets media's streams from it; the sink stays at 100 % */
		break;
	case ACT_RING_VOL_STEP:
		app.ring_vol = (app.ring_vol >= 100) ? 0 : app.ring_vol + 20;
		config_save();
		break;
	case ACT_NOTIFY_VOL_STEP: {
		int cur = app.notify_vol >= 0 ? app.notify_vol : app.ring_vol;
		app.notify_vol = (cur >= 100) ? 0 : cur + 20;
		config_save();
		break;
	}
	case ACT_SYSTEM_VOL_STEP:
		app.system_vol = (app.system_vol >= 100) ? 0 : app.system_vol + 20;
		config_save();
		break;
	case ACT_VOL_KEYS_MEDIA:
		app.vol_keys_media = !app.vol_keys_media;
		config_save();
		break;
	case ACT_NOTIFY_DUCK:
		app.notify_duck = !app.notify_duck;
		config_save();
		break;
	case ACT_APP_AUDIO_SINK:
		if (arg >= 0 && arg < n_merged_apps) {
			struct merged_audio_app *m = &merged_apps[arg];
			const char *next = "auto";
			if (n_audio_sinks > 0) {
				if (!strcmp(m->sink, "auto")) {
					next = audio_sinks[0].name;
				} else {
					int cur = -1;
					for (int i = 0; i < n_audio_sinks; i++)
						if (!strcmp(audio_sinks[i].name, m->sink)) { cur = i; break; }
					next = (cur >= 0 && cur + 1 < n_audio_sinks) ? audio_sinks[cur + 1].name : "auto";
				}
			}
			snprintf(m->sink, sizeof(m->sink), "%s", next);
			audio_rules_set(m->key, m->label, m->vol, m->sink);
		}
		break;
	case ACT_APP_AUDIO_RESET:
		if (arg >= 0 && arg < n_merged_apps) {
			audio_rules_remove(merged_apps[arg].key);
		}
		break;
	case ACT_RINGTONE:
		ringtone_choose(arg);
		break;
	case ACT_VIBE_PATTERN:
		if (arg >= 0 && arg < VIBE_N_KINDS) {
			snprintf(vibe_pattern, sizeof(vibe_pattern), "%s", VIBE_KINDS[arg].id);
			ring_preferences(true);
			ringtone_stop();
			vibe_preview_play(true);
		}
		break;
	case ACT_OPEN_SOUND:
		if (system("ztsound >/dev/null 2>&1 &") != 0) {}
		break;
	case ACT_VIBE_PREVIEW:
		ringtone_stop();
		vibe_preview_play(true);
		break;
	case ACT_VIBRATE_RING:
		app.vibrate_ring = !app.vibrate_ring;
		ring_preferences(true);
		break;
	case ACT_VIBRATE_SILENT:
		app.vibrate_silent = !app.vibrate_silent;
		ring_preferences(true);
		break;
	case ACT_BATTERY_SAVER:
		app.battery_saver = !app.battery_saver;
		break;
	case ACT_CPU_GOVERNOR:
		if (strcmp(app.cpu_gov, "schedutil") == 0) {
			snprintf(app.cpu_gov, sizeof(app.cpu_gov), "performance");
		} else {
			snprintf(app.cpu_gov, sizeof(app.cpu_gov), "schedutil");
		}
		{
			char cmd[256];
			snprintf(cmd, sizeof(cmd),
				"ztos-auth sh -c 'echo %s > /sys/devices/system/cpu/cpufreq/policy0/scaling_governor && echo %s > /sys/devices/system/cpu/cpufreq/policy4/scaling_governor' 2>/dev/null &",
				app.cpu_gov, app.cpu_gov);
			if (system(cmd) != 0) {}
		}
		break;
	case ACT_ZRAM_TOGGLE:
		app.zram_enabled = !app.zram_enabled;
		break;
	case ACT_SWAPPINESS_STEP:
		app.swappiness = (app.swappiness >= 100) ? 10 : app.swappiness + 20;
		{
			char cmd[128];
			snprintf(cmd, sizeof(cmd), "ztos-auth sh -c 'echo %d > /proc/sys/vm/swappiness' 2>/dev/null &", app.swappiness);
			if (system(cmd) != 0) {}
		}
		break;
	case ACT_COMP_ALGO_CYCLE:
		app.comp_algo_idx = arg;
		break;
	case ACT_GPU_GOVERNOR:
		if (strcmp(app.gpu_gov, "simple_ondemand") == 0) {
			snprintf(app.gpu_gov, sizeof(app.gpu_gov), "userspace");
		} else {
			snprintf(app.gpu_gov, sizeof(app.gpu_gov), "simple_ondemand");
		}
		{
			char cmd[128];
			snprintf(cmd, sizeof(cmd), "ztos-auth sh -c 'echo %s > %s/governor' 2>/dev/null &", app.gpu_gov, hw_gpu());
			if (system(cmd) != 0) {}
		}
		break;
	}
}

/* Where a point on the screen is on the page: the title does not scroll. */

/* A slider is being dragged, or has just been let go. */
/* The shell's control pipe stays open for a drag's sixty lines a second, and
 * is opened again if the shell has gone. */
static void brightness_tell(int permille) {
	static int fd = -1;
	char line[40];
	int n = snprintf(line, sizeof(line), "brightness-fine %d\n", permille);
	signal(SIGPIPE, SIG_IGN);
	for (int attempt = 0; attempt < 2; attempt++) {
		if (fd < 0) {
			const char *runtime = getenv("XDG_RUNTIME_DIR");
			char path[256];
			snprintf(path, sizeof(path), "%s/ztmetro.ctl", runtime ? runtime : "/tmp");
			fd = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
			if (fd < 0) return;
		}
		if (write(fd, line, n) == n || errno != EPIPE) return;
		close(fd);
		fd = -1;
	}
}

static void slide(int action, int value, bool done) {
	static uint32_t saved;
	char cmd[160];
	if (action >= ACT_APP_AUDIO_VOL && action % 1000 == ACT_APP_AUDIO_VOL && action / 1000 < n_merged_apps) {
		int i = action / 1000;
		merged_apps[i].vol = value;
		if (done) {
			audio_rules_set(merged_apps[i].key, merged_apps[i].label, merged_apps[i].vol, merged_apps[i].sink);
		}
		return;
	}
	if (action >= ACT_HAPTIC_GROUP && action % 1000 == ACT_HAPTIC_GROUP && action / 1000 < N_HAPTIC_GROUPS) {
		/* one kind of touch's own strength; under 5 % is off */
		int g = action / 1000;
		app.haptic_group[g] = value < 5 ? 0 : value;
		if (done) {
			static const char *const sample[] = { "tap system", "tap nav", "tap tiles", "tick slide",
				"tap apps", "key keys" };
			config_save();
			zmc_haptic(sample[g]);	/* how it feels now */
		}
		return;
	}
	switch (action) {
	case ACT_BRIGHTNESS_STEP:
		app.brightness = value < 2 ? 2 : value;
		if (app.autobrightness) {
			/* a hand on the slider takes over from the light sensor */
			app.autobrightness = false;
			pipe_tell("/run/ztoscsf-sensord.ctl", "auto off\n");
		}
		/* live to the shell, which eases between these: a step every frame,
		 * finer than a percent. The lifted position always goes */
		if (done || zmc_now_ms() - saved >= 16) {
			saved = zmc_now_ms();
			brightness_tell(zmc.slider_permille < 20 ? 20 : zmc.slider_permille);
		}
		if (done) {
			config_save();
		}
		break;
	case ACT_HAPTIC_STRENGTH:
		app.haptic_strength = value < 10 ? 10 : value;
		if (done) {
			config_save();	/* the shell plays a click at the new strength */
		}
		break;
	case ACT_KEY_HEIGHT:
        app.key_height = 42 + value * 30 / 100;
        if (done) config_save();
        break;
    case ACT_MEDIA_VOL_STEP:
        app.media_vol = value;
		if (done) {
			config_save();	/* ztos-sounds sets media's streams from it */
		}
		break;
	case ACT_RING_VOL_STEP:
		app.ring_vol = value;
		if (done) config_save();
		break;
	case ACT_NOTIFY_VOL_STEP:
		app.notify_vol = value;
		if (done) config_save();
		break;
	case ACT_SYSTEM_VOL_STEP:
		app.system_vol = value;
		if (done) config_save();
		break;
	case ACT_SWAPPINESS_STEP:
		app.swappiness = value;
		if (done) {
			snprintf(cmd, sizeof(cmd), "ztos-auth sh -c 'echo %d > /proc/sys/vm/swappiness' 2>/dev/null &", value);
			if (system(cmd) != 0) {}
		}
		break;
	}
}

static void cell_tick(void) {
	cell_load();
	zmc_redraw();
}

/* What NetworkManager knows of the network on the details page: its address
 * and the rest while it is connected, and whether it joins by itself. Asked in
 * the background, drawn when the answer is here. */
static void wifi_net_ready(int fd, void *data) {
	static char buf[1200];
	ssize_t n = read(fd, buf + wifi_net_len, sizeof(buf) - 1 - wifi_net_len);
	if (n > 0) {
		wifi_net_len += (size_t)n;
		if (wifi_net_len < sizeof(buf) - 1) return;
	}
	zmc_watch_fd(fd, NULL, NULL);
	pclose(wifi_net_pipe);
	wifi_net_pipe = NULL;
	buf[wifi_net_len] = 0;
	wifi_net_info[0] = 0;
	char *save = NULL;
	for (char *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		char *colon = strchr(line, ':');
		if (!colon || !colon[1]) continue;
		*colon = 0;
		const char *name = !strncmp(line, "IP4.ADDRESS", 11) ? "IP address" :
			!strncmp(line, "IP4.GATEWAY", 11) ? "Gateway" : !strncmp(line, "IP4.DNS", 7) ? "DNS server" :
			!strcmp(line, "GENERAL.HWADDR") ? "MAC address" : NULL;
		if (!strcmp(line, "connection.autoconnect")) {
			wifi_net_auto = strcmp(colon + 1, "no") != 0;
		} else if (name && !strstr(wifi_net_info, name)) {
			size_t at = strlen(wifi_net_info);
			char value[80];
			/* (nmcli writes a colon inside a value as "\:") */
			size_t o = 0;
			for (const char *c = colon + 1; *c && o + 1 < sizeof(value); c++) {
				if (*c != '\\') value[o++] = *c;
			}
			value[o] = 0;
			snprintf(wifi_net_info + at, sizeof(wifi_net_info) - at, "%s|%s\n", name, value);
		}
	}
	zmc_redraw();
}

static void wifi_net_set(const char *ssid) {
	char command[700], quoted[200];
	snprintf(wifi_net, sizeof(wifi_net), "%s", ssid);
	wifi_net_info[0] = 0;
	wifi_net_auto = true;
	if (wifi_net_pipe) return;
	shell_quote(quoted, sizeof(quoted), ssid);
	/* the profile's own setting; and the device's addresses if it is the one in use */
	snprintf(command, sizeof(command), "nmcli -t -f connection.autoconnect connection show id %s 2>/dev/null; "
		"D=$(nmcli -t -f DEVICE,TYPE device | sed -n 's/:wifi$//p' | head -1); "
		"[ \"$(nmcli -t -f GENERAL.CONNECTION device show \"$D\" 2>/dev/null | cut -d: -f2-)\" = %s ] && "
		"nmcli -t -f GENERAL.HWADDR,IP4.ADDRESS,IP4.GATEWAY,IP4.DNS device show \"$D\" 2>/dev/null",
		quoted, quoted);
	wifi_net_pipe = popen(command, "r");
	if (!wifi_net_pipe) return;
	wifi_net_len = 0;
	zmc_watch_fd(fileno(wifi_net_pipe), wifi_net_ready, NULL);
}

/* Join the network on the sign-in page with what was typed, and go back to
 * the list to see what comes of it. */
static void wifi_join(void) {
	char first[600], ssid[200], password[260];
	shell_quote(ssid, sizeof(ssid), wifi_join_ssid);
	shell_quote(password, sizeof(password), wifi_password);
	/* a failed try leaves a profile with the wrong password behind: removed,
	 * so that the next tap asks again */
	snprintf(first, sizeof(first), "nmcli -w 25 device wifi connect %s password %s >/dev/null 2>&1 || "
		"nmcli connection delete id %s >/dev/null 2>&1", ssid, password, ssid);
	snprintf(app.wifi_status, sizeof(app.wifi_status), ZT_("connecting to %.40s..."), wifi_join_ssid);
	snprintf(wifi_joining, sizeof(wifi_joining), "%s", wifi_join_ssid);
	wifi_typing = false;
	wifi_password[0] = 0;
	zmc_keyboard(false);
	zmc_go(PAGE_WIFI, -1);
	wifi_refresh(first);
}

static void perf_tick(void) {
	perf_load();
	zmc_redraw();
}

static void sleep_tick(void) {
	sleep_load();
	zmc_redraw();	/* the sleep status line is live while the page is open */
}

static bool back(void) {
	if (open_picker) {	/* back closes an open picker first, as on the phone */
		open_picker = 0;
		zmc_redraw();
		return true;
	}
	if (zmc.page == PAGE_MAIN || zmc.page == PAGE_APPS) {
		return false;	/* either tab of the hub: back leaves the app */
	}
	if (pc_back()) return true;
	if (zmc.page == PAGE_APP_DETAIL) { zmc_go(PAGE_INSTALLED_APPS, -1); return true; }
	if (zmc.page == PAGE_INSTALLED_APPS) { zmc_go(PAGE_APPS, -1); return true; }
	zmc_every(0, NULL);	/* the performance page's refresh, if it was running */
	if (zmc.page == PAGE_WIFI && wifi_menu >= 0) {
		wifi_menu = -1;	/* back puts the menu away first */
		zmc_redraw();
		return true;
	}
	if (zmc.page == PAGE_WIFI_NET) {
		zmc_go(PAGE_WIFI, -1);
		return true;
	}
	if (zmc.page == PAGE_WIFI_JOIN) {
		wifi_typing = false;
		wifi_password[0] = 0;
		zmc_keyboard(false);
		zmc_go(PAGE_WIFI, -1);
		return true;
	}
	if (zmc.page == PAGE_ACCENTS) {
		zmc_go(PAGE_THEME, -1);	/* the picker is under the theme page */
		return true;
	}
	if (zmc.page == PAGE_WALLS) {
		if (wall_cat_open >= 0) {	/* a category: its photos swivel out, then back to the categories */
			if (!wall_leave_at) {
				wall_leave_at = zmc_now_ms();
				wall_kick();
			}
			return true;
		}
		zmc_go(PAGE_THEME, -1);
		return true;
	}
	if (zmc.page == PAGE_DATE) { date_focus = -1; zmc_keyboard(false); }
	if (zmc.page == PAGE_PASSWORD) { pw_clear(); pw_note[0] = 0; zmc_keyboard(false); }
	if (zmc.page == PAGE_APN) {
		apn_focus = -1;
		zmc_keyboard(false);
		zmc_go(PAGE_MOBILE, -1);	/* it is under the cellular page */
		return true;
	}
	if (zmc.page == PAGE_PERF || zmc.page == PAGE_BOOST || zmc.page == PAGE_BATTERY) {
		zmc_go(PAGE_POWER, -1);	/* these three live under Power Management now */
		return true;
	}
	zmc_go(hub_tab, -1);
	return true;
}

static void arrived(int page) {
	if (page != PAGE_AUDIO) ringtone_stop();
	if (page == PAGE_MAIN || page == PAGE_PASSCODE) pc_refresh();	/* the hub's line and the page */
	if (page == PAGE_PASSCODE || page == PAGE_PASSCODE_ENTRY) zmc_every(1000, pc_tick);	/* a wait counts down */
    if (page == PAGE_DATE) { date_focus = -1; date_job(false); }
	if (page == PAGE_MAIN || page == PAGE_APPS) {
		hub_tab = page;	/* swiped to: where back returns to from under it */
	}
	if (page == PAGE_MOBILE) {
		cell_load();
		zmc_every(3000, cell_tick);	/* "connecting" becomes "connected" by itself */
	} else if (page == PAGE_APN) {
		zmc_every(0, NULL);
		apn_load();
	}
	if (page == PAGE_BLUETOOTH) {
		/* found by others while it is open, and looking for them */
		bt.status[0] = 0;
		bt_menu = -1;
		bt_refresh("bluetoothctl discoverable on >/dev/null 2>&1; bluetoothctl --timeout 8 scan on >/dev/null 2>&1");
		zmc_every(15000, bt_tick);
	} else if (page == PAGE_MAIN) {
		bt_refresh(NULL);	/* the hub's line says whether it is on */
	}
	if (page == PAGE_WIFI) {
		wifi_refresh(NULL);
	} else if (page == PAGE_PERF) {
		perf_load();
		zmc_every(2000, perf_tick);	/* "Tickle now", while this page is open */
	} else if (page == PAGE_POWER) {
		sleep_load();
		zmc_every(2000, sleep_tick);	/* the sleep status line is live here */
	} else if (page == PAGE_BOOST) {
		ib.text_at = 0;
		ib_tick();
		zmc_every(IB_FRAME_MS, ib_tick);	/* the network moves while this page is open */
	} else if (page == PAGE_DISPLAY) {
		display_tick();
		zmc_every(700, display_tick);
	} else if (page == PAGE_THEME) {
		media_watch();	/* a download under way, started now or before */
	}
}

/* A finger held on something: a network's menu. */
static bool held(int action, int arg) {
	if (zmc.page == PAGE_BLUETOOTH && action == ACT_BT_DEVICE && arg >= 0 && arg < bt.n && bt_menu < 0) {
		bt_menu = arg;
		return true;
	}
	if (zmc.page == PAGE_WIFI && action == ACT_WIFI_CONNECT && arg >= 0 && arg < app.n_networks &&
			wifi_menu < 0) {
		wifi_menu = arg;
		return true;
	}
	return false;
}

static const struct zmc_app settings = {
	.app_id = "ztsettings", .title = "Settings", .caps = "SETTINGS",
	.render = render_page_content, .activate = activate, .slide = slide,
	.back = back, .arrived = arrived, .text = typed, .hold = held, .overlay = settings_overlay,
	.safe_area = true,
};

/* --render PAGE FILE: draw one page into a PNG and leave, touching no display.
 * That is how the look is checked without opening the app on the phone. */
/* Pages by name: --render PAGE, and `ztsettings PAGE` (Hyperscan opens one). */
static const struct { const char *name; enum page page; } pages[] = {
	{ "date", PAGE_DATE }, { "main", PAGE_MAIN }, { "apps", PAGE_APPS }, { "installed-apps", PAGE_INSTALLED_APPS }, { "theme", PAGE_THEME }, { "accents", PAGE_ACCENTS }, { "wallpapers", PAGE_WALLS }, { "display", PAGE_DISPLAY },
	{ "wifi", PAGE_WIFI }, { "bluetooth", PAGE_BLUETOOTH }, { "usb", PAGE_USB }, { "mobile", PAGE_MOBILE }, { "audio", PAGE_AUDIO },
	{ "battery", PAGE_BATTERY }, { "cpu", PAGE_CPU }, { "vm", PAGE_VM },
	{ "gpu", PAGE_GPU }, { "keyboard", PAGE_KEYBOARD }, { "about", PAGE_ABOUT },
	{ "perf", PAGE_PERF }, { "power", PAGE_POWER }, { "boost", PAGE_BOOST }, { "dev", PAGE_DEV }, { "haptics", PAGE_HAPTICS }, { "quick", PAGE_QUICK }, { "apn", PAGE_APN }, { "wifijoin", PAGE_WIFI_JOIN }, { "wifinet", PAGE_WIFI_NET }, { "password", PAGE_PASSWORD }, { "navigation", PAGE_NAVIGATION },
	{ "passcode", PAGE_PASSCODE }, { "passcode-entry", PAGE_PASSCODE_ENTRY }, { "passcode-key", PAGE_PASSCODE_KEY },
	{ "animation", PAGE_ANIMATION },
};

static int page_named(const char *name) {
	for (size_t i = 0; i < sizeof(pages) / sizeof(pages[0]); i++) {
		if (strcmp(pages[i].name, name) == 0) return pages[i].page;
	}
	return -1;
}

static int render_to_file(const char *name, const char *path) {
	for (size_t i = 0; i < sizeof(pages) / sizeof(pages[0]); i++) {
		if (strcmp(pages[i].name, name) == 0) {
			if (pages[i].page == PAGE_WIFI) {
				wifi_load();
			}
			if (pages[i].page == PAGE_INSTALLED_APPS) installed_load();
			if (pages[i].page == PAGE_BOOST) ib_render_prepare();
			if (pages[i].page == PAGE_POWER) sleep_load();
			if (pages[i].page >= PAGE_PASSCODE && pages[i].page <= PAGE_PASSCODE_KEY) pc_render_prepare(pages[i].page);
			/* 664 points: the app area on the phone; ZT_RENDER_HEIGHT for a whole long page */
			int height = getenv("ZT_RENDER_HEIGHT") ? atoi(getenv("ZT_RENDER_HEIGHT")) : 664;
			return zmc_render_png(&settings, pages[i].page, height > 0 ? height : 664, path);
		}
	}
	fprintf(stderr, "ztsettings: no page called %s\n", name);
	return 2;
}

int main(int argc, char **argv) {
	signal(SIGCHLD, SIG_DFL);
	config_load();
	ring_preferences(false);
	atexit(ringtone_stop);
	if (argc == 4 && strcmp(argv[1], "--render") == 0) {
		/* ZT_OPEN_PICKER=ACTION draws that list picker open, for reviews */
		if (getenv("ZT_OPEN_PICKER")) {
			open_picker = atoi(getenv("ZT_OPEN_PICKER"));
		}
		if (getenv("ZT_ABOUT_REPO")) {
			app.about_show_repo = true;
		}
		return render_to_file(argv[2], argv[3]);
	}
	if (argc == 2 && page_named(argv[1]) >= 0) {
		int page = page_named(argv[1]);
		if (page == PAGE_WIFI) wifi_load();
		if (page == PAGE_INSTALLED_APPS) installed_load();
		return zmc_run(&settings, page);
	}
	if (argc > 1) {
		fprintf(stderr, "usage: ztsettings [PAGE] [--render PAGE FILE]\n");
		return 2;
	}
	return zmc_run(&settings, PAGE_MAIN);
}
