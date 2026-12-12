// SPDX-License-Identifier: GPL-2.0-or-later
// Shared per-app audio rule and live-stream state helpers for ztos-sounds,
// ztmetro and ztsettings. Added for OmonullOS, December 2026.
#ifndef ZT_AUDIO_RULES_H
#define ZT_AUDIO_RULES_H

#include <ctype.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define AUDIO_RULES_MAX 32
#define AUDIO_APPS_MAX  24

struct audio_rule {
	char key[64];
	char label[64];
	int vol;        /* 0..100, relative to media_volume */
	char sink[160]; /* "auto" or PipeWire sink name */
};

struct audio_app_state {
	bool active;
	char key[64];
	char label[64];
	int vol;              /* effective rule vol 0..100 */
	char rule_sink[160];  /* "auto" or configured sink */
	char cur_sink[160];   /* actual PipeWire sink name */
	char cur_desc[96];    /* actual PipeWire sink description */
};

static inline void audio_sanitize_field(char *dst, size_t cap, const char *src, bool lower_key) {
	if (!dst || !cap) return;
	size_t j = 0;
	for (size_t i = 0; src && src[i] && j + 1 < cap; i++) {
		unsigned char c = (unsigned char)src[i];
		if (c == '|' || c == '\n' || c == '\r' || c < 0x20) continue;
		if (lower_key) {
			if (isalnum(c) || c == '.' || c == '_' || c == '-')
				dst[j++] = (char)tolower(c);
			else if (c == ' ' || c == '/')
				dst[j++] = '-';
		} else {
			dst[j++] = (char)c;
		}
	}
	dst[j] = 0;
}

static inline void audio_rules_path(char *out, size_t cap) {
	const char *home = getenv("HOME");
	snprintf(out, cap, "%s/.config/ztmetro/audio-rules.conf", home ? home : "");
}

static inline void audio_apps_path(char *out, size_t cap) {
	const char *rt = getenv("XDG_RUNTIME_DIR");
	snprintf(out, cap, "%s/ztos-audio-apps", rt ? rt : "/tmp");
}

static inline int audio_rules_load(struct audio_rule *out, int max) {
	char path[300], line[400];
	audio_rules_path(path, sizeof(path));
	FILE *f = fopen(path, "r");
	int n = 0;
	while (f && n < max && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (!line[0] || line[0] == '#') continue;
		char *p1 = strchr(line, '|');
		char *p2 = p1 ? strchr(p1 + 1, '|') : NULL;
		char *p3 = p2 ? strchr(p2 + 1, '|') : NULL;
		if (!p1 || !p2 || !p3) continue;
		*p1 = *p2 = *p3 = 0;
		audio_sanitize_field(out[n].key, sizeof(out[n].key), line, true);
		if (!out[n].key[0]) continue;
		audio_sanitize_field(out[n].label, sizeof(out[n].label), p1 + 1, false);
		if (!out[n].label[0]) snprintf(out[n].label, sizeof(out[n].label), "%s", out[n].key);
		int v = atoi(p2 + 1);
		out[n].vol = v < 0 ? 0 : v > 100 ? 100 : v;
		audio_sanitize_field(out[n].sink, sizeof(out[n].sink), p3 + 1, false);
		if (!out[n].sink[0]) snprintf(out[n].sink, sizeof(out[n].sink), "auto");
		n++;
	}
	if (f) fclose(f);
	return n;
}

static inline bool audio_rules_save(const struct audio_rule *in, int n) {
	const char *home = getenv("HOME");
	char dir[280], path[300], tmp[320];
	snprintf(dir, sizeof(dir), "%s/.config", home ? home : "");
	mkdir(dir, 0755);
	snprintf(dir, sizeof(dir), "%s/.config/ztmetro", home ? home : "");
	mkdir(dir, 0755);
	audio_rules_path(path, sizeof(path));
	snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
	FILE *f = fopen(tmp, "w");
	if (!f) return false;
	fprintf(f, "# OmonullOS per-app audio rules: key|label|volume_pct|sink\n");
	for (int i = 0; i < n && i < AUDIO_RULES_MAX; i++) {
		char k[64], lbl[64], snk[160];
		audio_sanitize_field(k, sizeof(k), in[i].key, true);
		if (!k[0]) continue;
		audio_sanitize_field(lbl, sizeof(lbl), in[i].label[0] ? in[i].label : k, false);
		audio_sanitize_field(snk, sizeof(snk), in[i].sink[0] ? in[i].sink : "auto", false);
		int v = in[i].vol < 0 ? 0 : in[i].vol > 100 ? 100 : in[i].vol;
		fprintf(f, "%s|%s|%d|%s\n", k, lbl, v, snk);
	}
	if (fflush(f) != 0 || fclose(f) != 0) {
		unlink(tmp);
		return false;
	}
	if (rename(tmp, path) != 0) {
		unlink(tmp);
		return false;
	}
	return true;
}

static inline bool audio_rules_set(const char *key, const char *label, int vol, const char *sink) {
	struct audio_rule rules[AUDIO_RULES_MAX];
	char k[64], lbl[64], snk[160];
	audio_sanitize_field(k, sizeof(k), key, true);
	if (!k[0]) return false;
	audio_sanitize_field(lbl, sizeof(lbl), (label && label[0]) ? label : k, false);
	audio_sanitize_field(snk, sizeof(snk), (sink && sink[0]) ? sink : "auto", false);
	vol = vol < 0 ? 0 : vol > 100 ? 100 : vol;
	int n = audio_rules_load(rules, AUDIO_RULES_MAX);
	int idx = -1;
	for (int i = 0; i < n; i++) {
		if (!strcmp(rules[i].key, k)) { idx = i; break; }
	}
	if (idx < 0) {
		if (n >= AUDIO_RULES_MAX) return false;
		idx = n++;
	}
	snprintf(rules[idx].key, sizeof(rules[idx].key), "%s", k);
	snprintf(rules[idx].label, sizeof(rules[idx].label), "%s", lbl);
	rules[idx].vol = vol;
	snprintf(rules[idx].sink, sizeof(rules[idx].sink), "%s", snk);
	return audio_rules_save(rules, n);
}

static inline bool audio_rules_remove(const char *key) {
	struct audio_rule rules[AUDIO_RULES_MAX];
	char k[64];
	audio_sanitize_field(k, sizeof(k), key, true);
	if (!k[0]) return false;
	int n = audio_rules_load(rules, AUDIO_RULES_MAX);
	int out_n = 0;
	bool found = false;
	for (int i = 0; i < n; i++) {
		if (!strcmp(rules[i].key, k)) { found = true; continue; }
		if (out_n != i) rules[out_n] = rules[i];
		out_n++;
	}
	return found ? audio_rules_save(rules, out_n) : true;
}

static inline int audio_apps_read(struct audio_app_state *out, int max) {
	char path[300], line[560];
	audio_apps_path(path, sizeof(path));
	FILE *f = fopen(path, "r");
	int n = 0;
	while (f && n < max && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (!line[0]) continue;
		char *flds[7] = { line, NULL, NULL, NULL, NULL, NULL, NULL };
		bool ok = true;
		for (int i = 1; i < 7; i++) {
			char *bar = strchr(flds[i - 1], '|');
			if (!bar) { ok = false; break; }
			*bar = 0;
			flds[i] = bar + 1;
		}
		if (!ok) continue;
		out[n].active = flds[0][0] == '1';
		audio_sanitize_field(out[n].key, sizeof(out[n].key), flds[1], true);
		if (!out[n].key[0]) continue;
		audio_sanitize_field(out[n].label, sizeof(out[n].label), flds[2], false);
		int v = atoi(flds[3]);
		out[n].vol = v < 0 ? 0 : v > 100 ? 100 : v;
		audio_sanitize_field(out[n].rule_sink, sizeof(out[n].rule_sink), flds[4], false);
		if (!out[n].rule_sink[0]) snprintf(out[n].rule_sink, sizeof(out[n].rule_sink), "auto");
		audio_sanitize_field(out[n].cur_sink, sizeof(out[n].cur_sink), flds[5], false);
		audio_sanitize_field(out[n].cur_desc, sizeof(out[n].cur_desc), flds[6], false);
		n++;
	}
	if (f) fclose(f);
	return n;
}

static inline bool audio_apps_write(const struct audio_app_state *in, int n) {
	char path[300], tmp[320];
	audio_apps_path(path, sizeof(path));
	snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
	FILE *f = fopen(tmp, "w");
	if (!f) return false;
	for (int i = 0; i < n && i < AUDIO_APPS_MAX; i++) {
		fprintf(f, "%d|%s|%s|%d|%s|%s|%s\n",
			in[i].active ? 1 : 0, in[i].key, in[i].label,
			in[i].vol, in[i].rule_sink, in[i].cur_sink, in[i].cur_desc);
	}
	if (fflush(f) != 0 || fclose(f) != 0) {
		unlink(tmp);
		return false;
	}
	if (rename(tmp, path) != 0) {
		unlink(tmp);
		return false;
	}
	return true;
}

#endif
