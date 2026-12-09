/* The port's options (port_settings.h; the OPTIONS pages are port/game/field_hud.c's), kept in the data directory's
 * settings.cfg (sdmc:/3ds/ff9/ on the 3DS) as "name=value" lines: read at start, written once the options panel
 * that changed them is closed (a write to the SD card stalls an Old 3DS for a visible moment: not per change). The PC build
 * takes FF9_SET="name=value,..." over the file's (a test's settings), and then writes nothing. */
#include <stdio.h>
#include <string.h>

#include <stdlib.h>

#include "platform.h"
#include "port_settings.h"

static const char *const names[SET_COUNT] = {"depth", "sharp", "voice", "fast", "autosave", "bubbles", "music",
                                             "sound", "movie", "no_encounters", "damage_9999", "assist",
                                             "turbo_dialogue", "show_fast", "voice_pack", "voice_scenes", "voice_auto",
                                             "battle_turns"};
static const int defaults[SET_COUNT] = {1, 0, 100, 0, 0, 1, 100, 100, 100, 0, 0, 0, 0, 0, 1, 1, 1, 0};
static int values[SET_COUNT], loaded, fixed, dirty;
__attribute__((weak)) int ctr_is_new3ds(void); /* (the 3DS's platform.c; the PC build has every option) */
/* (the 3DS's voice.c; the PC build's: pack 1 with a test's FF9_VOICE_SCENES, voice_scenes.c) */
__attribute__((weak)) int port_voice_packs(void) { return getenv("FF9_VOICE_SCENES") ? 1 : 0; }
__attribute__((weak)) int port_voice_scenes_present(void) { return 0; } /* (port/game/voice_scenes.c) */

static void take(const char *line) {
    for (int k = 0; k < SET_COUNT; k++) {
        size_t n = strlen(names[k]);
        if (!strncmp(line, names[k], n) && line[n] == '=') values[k] = atoi(line + n + 1);
    }
    if (!strncmp(line, "voices=0", 8)) values[SET_VOICES] = 0; /* (the on / off it was before it had a volume) */
    /* (the volumes as five steps, 0-4, before they were sliders) */
    static const struct { const char *name; int k; } old[] = {{"voice_volume=", SET_VOICES}, {"music_volume=", SET_MUSIC}, {"sound_volume=", SET_SOUND}, {"movie_volume=", SET_MOVIE}};
    for (unsigned i = 0; i < sizeof old / sizeof old[0]; i++)
        if (!strncmp(line, old[i].name, strlen(old[i].name))) values[old[i].k] = atoi(line + strlen(old[i].name)) * 25;
}

static void path(char *p, unsigned n) { snprintf(p, n, "%s/settings.cfg", plat_data_dir()); }

static void load(void) {
    loaded = 1;
    memcpy(values, defaults, sizeof values);
    char p[256], line[64];
    path(p, sizeof p);
    FILE *f = fopen(p, "r");
    if (f) {
        while (fgets(line, sizeof line, f)) take(line);
        fclose(f);
    }
    values[SET_FAST] = 0; /* (fast forward is the session's, not the file's) */
    const char *e = getenv("FF9_SET");
    for (fixed = e != NULL; e && *e;) {
        take(e);
        e = strchr(e, ',');
        if (e) e++;
    }
}

/* a test scenario's setting_at.NAME=V@FRAME: the setting changed at that frame (VSync's count) wherever the game is,
 * as the options would change it (not written to the file) */
static int test_k = -1, test_v;
static long test_frame;
long VSync(long);
void port_setting_at(int k, int v, long frame) { test_k = k, test_v = v, test_frame = frame; }

int port_setting_get(int k) {
    if (!loaded) load();
    if (test_k >= 0 && VSync(-1) >= test_frame) values[test_k] = test_v, test_k = -1;
    if (k == SET_VOICEPACK && values[k] && !port_setting_choice_ok(k, values[k])) { /* (one the program has) */
        for (int c = 1; c <= VOICE_PACKS; c++)
            if (port_setting_choice_ok(k, c)) return c;
        return 0;
    }
    return k >= 0 && k < SET_COUNT ? values[k] : 0;
}

/* (an Old 3DS draws no 3D: render.c ctr_present; its depth has nothing to set there. The voices' options need a
 * pack in the program) */
int port_setting_available(int k) {
    if (k == SET_VOICEPACK) return (port_voice_packs() & ((1 << VOICE_PACKS) - 1)) != 0;
    if (k == SET_VOICES || k == SET_VOICEAUTO) return port_voice_packs() != 0;
    /* (MOD SCENES: the pack picked has scenes; with VOICE PACK off it keeps its choice for when one is picked) */
    if (k == SET_VOICESCENES)
        return (port_voice_packs() & ((1 << VOICE_PACKS) - 1)) && (!port_setting_get(SET_VOICEPACK) || port_voice_scenes_present());
    return k != SET_DEPTH || !ctr_is_new3ds || ctr_is_new3ds();
}

int port_setting_choice_ok(int k, int c) { return k != SET_VOICEPACK || c == 0 || (port_voice_packs() >> (c - 1) & 1); }

void port_setting_put(int k, int v) {
    if (!loaded) load();
    if (k >= 0 && k < SET_COUNT) values[k] = v;
}

/* a setting by its name in settings.cfg (a scenario's setting.NAME=V), or -1 */
int port_setting_index(const char *name) {
    for (int k = 0; k < SET_COUNT; k++)
        if (!strcmp(name, names[k])) return k;
    return -1;
}

void port_setting_set(int k, int v) {
    if (!loaded) load();
    if (k < 0 || k >= SET_COUNT || values[k] == v) return;
    values[k] = v;
    if (k != SET_FAST) dirty = 1;
}

void port_settings_save(void) { dirty = 1; }

/* the file written, when something has changed since it last was (field_hud.c, with no options panel up) */
void port_settings_flush(void) {
    if (!dirty) return;
    dirty = 0;
    if (fixed) return;
    char p[256];
    path(p, sizeof p);
    FILE *f = fopen(p, "w");
    if (!f) return;
    for (int i = 0; i < SET_COUNT; i++)
        if (i != SET_FAST) fprintf(f, "%s=%d\n", names[i], values[i]);
    fclose(f);
}
