/* A voice pack's own scenes (OPTIONS > VOICES > MOD SCENES): the mod's field scripts and field text in place of the
 * PS1's, so the lines it adds or rewrites show while their recordings play. The builder puts them in the pack
 * (builder/ff9builder/voice_scripts.py: the scripts that differ from the PS1's, as the PC release's .eb files are
 * the PS1's own format; the areas' text converted to the PS1's encoding, numbered as the PS1's).
 * - A field's script: fld_main's field load hands its script to evt_loadScripts and then evt_init (main/event.c,
 *   both wrapped: config/renames.txt); for a field the pack has a script for, both get a copy of the mod's (copied
 *   each time: evt_loadScripts packs the script's character entries in place).
 * - An area's text: msg_init (wrapped) points g_msgTable at the field area's text; for an area the pack has text
 *   for, at the mod's.
 * The section, "FF9SCENE", u32 1, u32 scripts, u32 areas, then {u32 id, u32 offset, u32 size} for each (scripts by
 * field, areas by area) and the data. The PC build has no packs; FF9_VOICE_SCENES=FILE loads a section from a file
 * (a test's). */
#include "psyq_port.h"
#define printf port_psx_printf_declaration
#include "ff9.h"
#undef printf
#include "port_settings.h"
#include <stdio.h>
#include <stdlib.h>

u8 *evt_loadScripts_game(u8 *data);
void evt_init_game(u8 *data);
void msg_init_game(void);
void port_log(const char *fmt, ...);

/* (the 3DS's voice.c: the pack in use's section; a weak reference, the PC has none) */
__attribute__((weak)) void *ctr_voice_section(int pack, int which, unsigned *size);
__attribute__((weak)) unsigned ctr_voice_section_size(int pack, int which);

/* a pack's scenes' section (pack: VOICE PACK's choice, 1 ...): FF9_VOICE_SCENES=FILE's for pack 1 (a test's, on the
 * PC), else the pack's own */
static void *read_section(int pack, unsigned *size) {
    const char *path = getenv("FF9_VOICE_SCENES");
    if (!path) return ctr_voice_section ? ctr_voice_section(pack, 2, size) : NULL;
    if (pack != 1) return NULL;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    void *b = n > 0 ? malloc((size_t)n) : NULL;
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) free(b), b = NULL;
    fclose(f);
    *size = (unsigned)n;
    return b;
}

/* A pack's section, read the first time a field shows its scenes and kept for the session: the game's text table
 * points into it (msg_init) for as long as the area's text is shown, which outlasts a change of the options. */
static u8 *sects[VOICE_PACKS + 1];
static unsigned sect_sizes[VOICE_PACKS + 1];
static u8 sect_read[VOICE_PACKS + 1];

static const u8 *pack_section(int pack, unsigned *size) {
    if (pack < 1 || pack > VOICE_PACKS) return NULL;
    if (!sect_read[pack]) {
        sect_read[pack] = 1;
        u8 *b = read_section(pack, &sect_sizes[pack]);
        if (b && (sect_sizes[pack] < 20 || __builtin_memcmp(b, "FF9SCENE", 8))) free(b), b = NULL;
        sects[pack] = b;
        port_log("scenes: pack %d, %s\n", pack, b ? "its own scenes" : "none");
    }
    *size = sect_sizes[pack];
    return sects[pack];
}

/* The scenes a field shows (the pack whose scenes, 0 the PS1's), chosen as the field is loaded with the options then
 * and kept until another field is: a field resumed after a battle or the menu (evt_init: its saved objects, their
 * places in the script it was saved with) gets its script back unchanged however the options changed meanwhile, and
 * its text stays the script's. A change of the options shows from the next field on. */
static int field_id = -1, field_pack;

static int scenes_pack(void) {
    int id = g_gameState->gameData->fieldId;
    if (id != field_id) {
        unsigned n;
        field_id = id;
        field_pack = port_setting_get(SET_VOICES) && port_setting_get(SET_VOICESCENES) ? port_setting_get(SET_VOICEPACK) : 0;
        if (!pack_section(field_pack, &n)) field_pack = 0;
    }
    return field_pack;
}

static const u8 *sect; /* the section find() looks in */
static unsigned sect_size;

/* the field's pack's script (kind 0) of a field or text (kind 1) of an area: NULL if none, or the scenes are off */
static const u8 *find(int kind, unsigned id, unsigned *size) {
    sect = pack_section(scenes_pack(), &sect_size);
    if (!sect) return NULL;
    const u32 *w = (const u32 *)(sect + 8);
    unsigned scripts = w[1], areas = w[2], from = kind ? scripts : 0, to = kind ? scripts + areas : scripts;
    for (unsigned i = from; i < to; i++) {
        const u32 *e = (const u32 *)(sect + 20 + 12 * i);
        if (e[0] == id && e[1] + e[2] <= sect_size) {
            *size = e[2];
            return sect + e[1];
        }
    }
    return NULL;
}

/* whether the pack VOICE PACK picks has scenes of its own (settings.c: the option's row; field_hud.c) */
int port_voice_scenes_present(void) {
    int pack = port_setting_get(SET_VOICEPACK);
    if (getenv("FF9_VOICE_SCENES")) return pack == 1;
    return pack && ctr_voice_section_size && ctr_voice_section_size(pack, 2) >= 20; /* (its header: nothing read) */
}

static u8 *orig, *copy, text_mod; /* the field's PS1 script, and the copy of the mod's given in its place */
static unsigned copy_size, copy_cap;

/* whether [p, p + size) is inside the mod's script given in the PS1's place (field_map.c reads the field's script, and
 * checked it was in psx_ram: in a field a pack rewrites, its exits and its scripted moments went unread) */
int port_voice_scenes_holds(const void *p, unsigned size) {
    const u8 *b = p;
    return copy && b >= copy && b <= copy + copy_size && size <= (unsigned)(copy + copy_size - b);
}

/* the size of the pack's largest script */
static unsigned largest_script(void) {
    unsigned top = 0;
    if (!sect) return 0;
    const u32 *w = (const u32 *)(sect + 8);
    for (unsigned i = 0; i < w[1]; i++) {
        const u32 *e = (const u32 *)(sect + 20 + 12 * i);
        if (e[2] > top) top = e[2];
    }
    return top;
}

/* the pack whose scenes the field shows now (its script or its area's text), 0 the PS1's: voice_hook.c plays no
 * other pack's recordings over them */
int port_voice_scenes_shown(void) {
    if (!g_gameState || g_gameState->mode != GS_MODE_FIELD || g_gameState->gameData->fieldId != field_id) return 0;
    return orig || text_mod ? field_pack : 0;
}

u8 *evt_loadScripts(u8 *data) {
    unsigned size;
    const u8 *mod;
    if (g_gameState->mode == GS_MODE_FIELD && (mod = find(0, g_gameState->gameData->fieldId, &size)) != NULL) {
        /* (one buffer for the session, as big as the pack's largest script: a field returned to from a battle resumes
         * its objects relocated by the move of the script's base (evt_init's ipDelta), but a call frame pushed by an
         * object with no ip keeps -base and returns to it as base' - base: on the PS1 the field's script is always
         * loaded at the same address and that is 0 again; a copy at a new address made it a wild ip, which crashed
         * an Old 3DS on leaving the Masked Man's battle. It grows (moves) only for a bigger script, so only on a
         * field loaded anew: a resumed field gets the script it left, the same size (scenes_pack)) */
        if (!copy || copy_cap < size + 4) {
            free(copy);
            copy_cap = largest_script() + 4;
            if (copy_cap < size + 4) copy_cap = size + 4;
            copy = malloc(copy_cap);
        }
        if (copy) {
            __builtin_memcpy(copy, mod, size);
            copy_size = size;
            orig = data;
            port_log("scenes: field %d's script is pack %d's\n", g_gameState->gameData->fieldId, field_pack);
            return evt_loadScripts_game(copy);
        }
    }
    orig = NULL;
    return evt_loadScripts_game(data);
}

void evt_init(u8 *data) {
    u8 *use = orig && data == orig && copy ? copy : data;
    u8 *saved = g_evtSavedState.scriptBase;
    evt_init_game(use);
#ifdef PORT_VOICE_LOG
    if (g_gameState->mode != GS_MODE_FIELD || use != copy) return;
    /* (a field resumed with the mod's script: every object's place in it checked, the relocation logged) */
    port_log("scenes: evt_init %p (saved base %p, %s)\n", (void *)use, (void *)saved,
             g_evtState->scriptBase == use ? "base set" : "base not set");
    for (EvtListNode *n = g_evtState->objects; n; n = n->next) {
        EvtObject *o = n->obj;
        if (o->ip && (o->ip < copy || o->ip >= copy + copy_size))
            port_log("scenes: object uid %d kind %d ip %p outside the script (%p + %u)\n", o->uid, o->kind, (void *)o->ip,
                     (void *)copy, copy_size);
    }
#else
    (void)saved;
#endif
}

void msg_init(void) {
    unsigned size;
    const u8 *mod;
    msg_init_game();
    text_mod = 0;
    if (g_gameState->mode == GS_MODE_FIELD && (mod = find(1, g_gameState->gameData->fieldAreaId, &size)) != NULL) {
        g_msgTable = (Unk8007B954 *)mod;
        text_mod = 1;
        port_log("scenes: area %d's text is pack %d's\n", g_gameState->gameData->fieldAreaId, field_pack);
    }
}
