/* Auto-save (the options' AUTO SAVE: port_settings.h): the game as it is on entering a field, or on reaching the world
 * map from one, kept in <save dir>/autosave.bin beside the memory cards (which it never touches); the title's
 * CONTINUE starts from it (title_ui.c), and a small SAVING is shown in a corner of the top screen as one is taken.
 *
 * What is kept is what the game's own save keeps (ovl_39's menuSave_packData: the mode and where, the script's
 * global variables, the characters and party, items, config and cards), taken by the same copies. A field's save
 * holds no position: the field's own start places the player from the global variables, as it does on walking in,
 * so a game started from an auto-save begins at the way in to the field it was taken in. Taken before the field's
 * scripts first run, the variables are the ones the walk in itself began with. The world map's scripts keep the
 * player's and the vehicles' places in the global variables every frame, as for a Moogle's save there.
 * The game's save keeps no music either (a Moogle's field starts its own): a field that only goes on with the song
 * it was walked into with would start silent, so the song playing at the walk in is kept too and started again
 * before the field's scripts first run, which then find what they found the first time.
 * A field returned to from a battle or the card game is no entry (the game resumes it where it was): no save then.
 * A field's save is written only once the player has control there (CONTROL_STEPS game frames of it, the field still the
 * one walked into): a walk in that goes straight into a scene, and from it to a battle, another field, the world map or a
 * movie, is no place to continue from (the user's report: a save taken on the way into a scene before a boss). Until
 * then it is held (pend); leaving the field first drops it. */
#define M2CTX
#include "ovl_39.h"
#include "port_settings.h"

void *fopen(const char *path, const char *mode);
unsigned long fread(void *p, unsigned long size, unsigned long n, void *f);
unsigned long fwrite(const void *p, unsigned long size, unsigned long n, void *f);
int fclose(void *f);
int snprintf(char *s, unsigned long n, const char *fmt, ...);
const char *plat_save_dir(void);
void plat_mkdir(const char *path);
void port_log(const char *fmt, ...);

#define AUTOSAVE_MAGIC 0x32413946u /* "F9A2" */
typedef struct {
    u32 magic, version; /* (SAVE_VERSION: the game's own save layout) */
    u32 sum;            /* of every byte after it */
    u32 playTime;
    u8 disc;            /* GameState.disc as it was */
    u8 musicVolume;     /* GameData.musicVolume[0] */
    u16 music;          /* the song the field was walked into with, + 1 (0: none) */
    u16 musicBank;      /* and where it is: GameData.musicBank[0], musicFileSectors, musicFileSector */
    u16 musicSectors;
    s32 musicSector;
    SaveLocation location; /* the place's name as it was, as a save's header has it (nothing shows it yet) */
    SaveData data;
} AutoSave;
static AutoSave file, pend; /* (pend: a field's, taken at its walk in, until the player has control there) */
static int pending, control_steps;
#define CONTROL_STEPS 15
static int have = -1; /* a usable auto-save is on the card (-1: not looked for yet) */

/* (a test's own file: the agent build, or a scenario run, wrote over the player's auto-save, the same card folder (a
 * freeze's investigation took the game the player had reached)) */
int port_scenario_running(void);
static void path(char *p, unsigned n) {
#ifdef PORT_AGENT
    const int test = 1;
#else
    const int test = port_scenario_running();
#endif
    snprintf(p, n, "%s/%s", plat_save_dir(), test ? "autosave-test.bin" : "autosave.bin");
}
static u32 sum_of(const AutoSave *a) {
    u32 s = 0;
    for (const u8 *b = (const u8 *)&a->playTime; b < (const u8 *)(a + 1); b++) s = s * 31 + *b;
    return s;
}

/* the place's name as the game has it now (GameData.locationName, as menuSave_getLocation cuts it; none: empty) */
static void location_now(SaveLocation *l) {
    const u8 *name = g_gameState->gameData->locationName;
    memset(l, 0xFF, sizeof *l);
    if (name) {
        int n = text_getLength((u8 *)name);
        memcpy(l, name, n < (int)sizeof *l - 1 ? n : (int)sizeof *l - 1);
    }
}

/* The file written by the platform's I/O thread where there is one (plat_io_async: the 3DS's), from a copy: its open,
 * write and close waited for the card on the game's thread, the frame a field gives control some 140 ms long on an Old
 * 3DS (the sound's queue ran dry: a stutter after each field's walk in). One the thread is busy for (a disc read ahead)
 * is written at a later frame (write_due, port_autosave_step). */
int plat_io_async(void (*fn)(void *), void *arg);
int plat_io_busy(void);
static AutoSave wfile;
static int write_due;
static void write_job(void *unused) {
    (void)unused;
    char p[256];
    plat_mkdir(plat_save_dir());
    path(p, sizeof p);
    void *f = fopen(p, "wb");
    if (!f) { port_log("autosave: can't write %s\n", p); have = 0; return; }
    int ok = fwrite(&wfile, 1, sizeof wfile, f) == sizeof wfile;
    if (fclose(f) != 0) ok = 0;
    have = ok;
    if (!ok) port_log("autosave: short write to %s\n", p);
}
static void write_now(void) {
    if (plat_io_busy()) { write_due = 1; return; }
    write_due = 0;
    wfile = file;
    if (!plat_io_async(write_job, NULL)) write_job(NULL); /* (no such thread: here) */
}
static void write_file(void) {
    file.sum = sum_of(&file);
    have = 1; /* (as good as written: the title's CONTINUE is offered from the copy in memory meanwhile) */
    write_now();
}

#define SAVING_DRAWS 60 /* how many times the top screen's SAVING is drawn after an auto-save: two or three seconds of it,
                          * counted from when the screens are first drawn again (a field loads for a while first) */
static int saving_left;
static void snapshot(void) {
    AutoSave file; /* (into pend: written by commit) */
    GameData *gd = g_gameState->gameData;
    SaveData *d = &file.data;
    memset(&file, 0, sizeof file);
    file.magic = AUTOSAVE_MAGIC;
    file.version = SAVE_VERSION;
    file.playTime = g_gameState->playTime;
    file.disc = g_gameState->disc;
    /* (a song the mode left has left playing is one the field stops as it starts: fld_startAudio) */
    if (g_gameState->mode == GS_MODE_FIELD && (gd->flags & GD_MUSIC_PLAYING) && !(gd->flags & GD_MUSIC_LEFT_PLAYING) &&
        gd->musicId[0] != MUSIC_NONE) {
        file.music = gd->musicId[0] + 1;
        file.musicVolume = gd->musicVolume[0];
        file.musicBank = gd->musicBank[0];
        file.musicSectors = gd->musicFileSectors;
        file.musicSector = gd->musicFileSector;
    }
    /* (menuSave_packState, Events, Party, Misc, Items, Cards) */
    d->state.mode = g_gameState->mode;
    d->state.prevMode = g_gameState->prevMode;
    d->state.fieldId = gd->fieldId;
    d->state.areaId = gd->fieldAreaId;
    d->state.battleId = gd->battleId;
    d->state.enemyGroup = (s8)gd->enemyGroup;
    d->state.worldId = gd->worldId;
    d->state.worldAreaId = gd->worldAreaId;
    d->events.vars = g_evtGlobalVars;
    d->events.evtStepCount = g_evtStepCount;
    for (int i = 0; i < SAVE_CHARACTERS; i++) d->party.characters[i] = gd->characters[i];
    for (int i = 0; i < PARTY_SIZE; i++) d->party.party[i] = gd->party[i] ? gd->party[i]->info.b.id : SAVE_CHARACTERS;
    d->party.escapeCount = gd->escapeCount;
    d->party.firstUseFxSeen = gd->firstUseFxSeen;
    d->party.gil = gd->gil;
    d->party.frogCount = gd->frogCount;
    d->party.stealCount = gd->stealCount;
    d->party.dragonKills = gd->dragonKills;
    d->misc.chocograph = gd->chocograph;
    d->misc.worldCamera = gd->worldCamera;
    /* (a save on the world map is written inside one of its frames, so the game's own always has 1 there) */
    d->misc.inWorldFrame = g_gameState->mode == GS_MODE_WORLD ? 1 : gd->inWorldFrame;
    d->items.items = gd->items;
    d->items.flags = gd->keyItems;
    d->items.config = *(GameConfig *)&g_gameState->config;
    memcpy(d->cards, card_getInventory(), sizeof(CardData));
    location_now(&file.location);
    pend = file;
    pending = 1, control_steps = 0;
}
static void commit(void) {
    pending = 0;
    port_log("autosave: %s %d\n", pend.data.state.mode == GS_MODE_WORLD ? "world" : "field",
             pend.data.state.mode == GS_MODE_WORLD ? pend.data.state.worldId : pend.data.state.fieldId);
    file = pend;
    write_file();
    if (have > 0) saving_left = SAVING_DRAWS;
}

/* for the top screen's label (field_hud.c port_saving_label), asked once each frame it could be drawn: an auto-save was just taken,
 * its SAVING still to show */
int port_autosave_recent(void) { return saving_left > 0 && saving_left--; }

static int saw_battle, last_mode = -1;
static int music_due; /* a game was started from the auto-save: its song is still to start */

/* The auto-save's song, from the first frame of the field it starts in. The field may not know the song at all (its
 * file table lists what the field itself loads, not what is carried in), so it is given back as the game's own
 * suspended song is (SND_MUSIC_SUSPEND / RESUME: the song, its bank and its place on the disc), and the load is stepped
 * once a frame until it plays (a script waiting on a sound steps it the same way). */
static void start_music(void) {
    GameData *gd = g_gameState->gameData;
    if (!file.music || !gd->soundHook) { music_due = 0; return; }
    if (music_due == 1) {
        if (gd->soundHook(SND_GET_STATE, -1, 0, 0, 0) != 0) return; /* (the fade of what the title left: wait) */
        /* (a song already playing is the field's own choice) */
        if (gd->flags & GD_MUSIC_PLAYING) { music_due = 0; return; }
        gd->savedMusicId = file.music - 1;
        gd->savedMusicBank = file.musicBank;
        gd->savedMusicVolume = file.musicVolume;
        gd->savedMusicField = gd->fieldId;
        gd->savedMusicFileSector = file.musicSector;
        gd->savedMusicFileSectors = file.musicSectors;
        music_due = gd->soundHook(SND_MUSIC_RESUME, 0, 0, 0, 0) > 0 ? 2 : 0;
    } else if (gd->soundHook(SND_GET_STATE, -1, 0, 0, 0) == 0) {
        music_due = 0;
    }
    if (!music_due) port_log("autosave: song %d %s\n", file.music - 1, gd->flags & GD_MUSIC_PLAYING ? "started" : "not started");
}

/* a field is about to load (field_hud.c port_field_entering: before its scripts' first run) */
void port_autosave_field(int field) {
    int resumed = saw_battle || g_gameState->prevMode == GS_MODE_TETRA_MASTER;
    saw_battle = 0;
    last_mode = GS_MODE_FIELD;
    /* (nor the field a game started from the auto-save starts in: it is that save) */
    if (pending) port_log("autosave: field %d left before control, not saved\n", pend.data.state.fieldId);
    pending = 0; /* (a field held since its walk in that never gave control: left without a save) */
    if (!resumed && !music_due && port_setting_get(SET_AUTOSAVE) && g_gameState->mode == GS_MODE_FIELD) snapshot();
}

/* each game frame, before the scripts' objects run (field_hud.c evt_updateObjects): the world map reached */
void port_autosave_step(void) {
    int mode = g_gameState->mode;
    if (write_due) write_now();
    if (music_due && mode == GS_MODE_FIELD) start_music();
    if (pending) { /* (the field's save: once the player has had control there a moment; gone on leaving it first) */
        if (mode != GS_MODE_FIELD || g_gameState->gameData->fieldId != pend.data.state.fieldId)
            pending = 0, port_log("autosave: field %d left before control, not saved\n", pend.data.state.fieldId);
        else if (!g_evtState || !g_evtState->controlEnabled)
            control_steps = 0;
        else if (++control_steps >= CONTROL_STEPS)
            commit();
    }
    if (mode == GS_MODE_BATTLE) saw_battle = 1;
    if (mode == GS_MODE_GAME_OVER) saw_battle = 0;
    if (mode == GS_MODE_WORLD && last_mode != GS_MODE_WORLD) {
        if (!saw_battle && port_setting_get(SET_AUTOSAVE)) snapshot(), commit();
        saw_battle = 0;
    }
    if (mode == GS_MODE_FIELD || mode == GS_MODE_WORLD) last_mode = mode;
}

/* whether there is an auto-save to start from (the title's choice: read once, then as written) */
int port_autosave_present(void) {
    if (have < 0) {
        char p[256];
        path(p, sizeof p);
        void *f = fopen(p, "rb");
        have = 0;
        if (f) {
            have = fread(&file, 1, sizeof file, f) == sizeof file && file.magic == AUTOSAVE_MAGIC &&
                   file.version == SAVE_VERSION && file.sum == sum_of(&file);
            fclose(f);
        }
    }
    return have;
}

/* The auto-save into the game, as menuSave_applyLoaded puts a card's save there; 0 with none. The caller goes on as
 * the title does after a load (title_ui.c). */
int port_autosave_apply(void) {
    if (!port_autosave_present()) return 0;
    GameData *gd = g_gameState->gameData;
    const SaveData *d = &file.data;
    g_gameState->disc = file.disc;
    game_setPlayTime(file.playTime);
    g_gameState->mode = d->state.mode;
    g_gameState->prevMode = d->state.prevMode;
    gd->fieldId = d->state.fieldId;
    gd->fieldAreaId = d->state.areaId;
    gd->battleId = d->state.battleId;
    gd->enemyGroup = d->state.enemyGroup;
    gd->worldId = d->state.worldId;
    gd->worldAreaId = d->state.worldAreaId;
    g_evtGlobalVars = d->events.vars;
    g_evtStepCount = d->events.evtStepCount;
    for (int i = 0; i < SAVE_CHARACTERS; i++) gd->characters[i] = d->party.characters[i];
    for (int i = 0; i < PARTY_SIZE; i++)
        gd->party[i] = d->party.party[i] < SAVE_CHARACTERS ? &gd->characters[d->party.party[i]] : NULL;
    gd->escapeCount = d->party.escapeCount;
    gd->firstUseFxSeen = d->party.firstUseFxSeen;
    gd->gil = d->party.gil;
    gd->frogCount = d->party.frogCount;
    gd->stealCount = d->party.stealCount;
    gd->dragonKills = d->party.dragonKills;
    gd->chocograph = d->misc.chocograph;
    gd->worldCamera = d->misc.worldCamera;
    gd->inWorldFrame = d->misc.inWorldFrame;
    gd->items = d->items.items;
    gd->keyItems = d->items.flags;
    *(GameConfig *)&g_gameState->config = d->items.config;
    config_apply();
    memcpy(card_getInventory(), d->cards, sizeof(CardData));
    g_evtSavedState.mode = 0; /* (no field's state to resume: the one loaded starts) */
    saw_battle = 0;
    last_mode = -1;
    music_due = g_gameState->mode == GS_MODE_FIELD;
    port_log("autosave: starting in %s %d\n", g_gameState->mode == GS_MODE_WORLD ? "world" : "field",
             g_gameState->mode == GS_MODE_WORLD ? gd->worldId : gd->fieldId);
    return 1;
}
