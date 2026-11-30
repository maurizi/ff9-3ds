/* The title screen's choices on the bottom screen (docs/ui-design.md): the top keeps the title picture and logo only
 * (the PS1's NEW GAME / CONTINUE and its hand are not drawn there), the bottom has CONTINUE, NEW GAME, LOAD GAME and
 * OPTIONS as large buttons (port/game/field_hud.c draws them, the one the D-pad is on marked), as the PC release's
 * title has them: CONTINUE starts from the auto-save (autosave.c; dim, and a buzzer, with none), LOAD GAME is the
 * PS1's CONTINUE (the memory card's file list). A tap on NEW GAME or LOAD GAME puts the game's cursor there and runs
 * its own decide (LOAD GAME with no card: its buzzer, as on the PS1); OPTIONS shows the port's settings in their place. opening_titleUpdate is wrapped (config/renames.txt): its own steps, with
 * the background in place of the whole draw. */
#define M2CTX
#include "ovl_14.h"

void o14_opening_titleInput(void);
void o14_opening_titleOnDraw(void);
void o14_opening_titleDrawBackground(void);
void o14_opening_titleTick(void);
void o14_opening_titleDecide(void);
void o14_opening_titleConfirm(void);
u8 o14_opening_titleHasCard(void);
long VSync(long);

#include "port_settings.h"

#define TITLE_AUTO 2 /* the port's CONTINUE as the title's cursor: neither of the game's two, so its leave steps do nothing */
int port_autosave_present(void), port_autosave_apply(void);
void o14_opening_resetGameData(void);
s32 o14_scene_checkDisc(void);
void o14_scene_set(s32 scene);

static long live_frame = -100;
static int tap = -1; /* the choice a tap asked for, applied at the title's next input step */

void o14_opening_titleUpdate(void) {
    pad_updateRepeat(0);
    port_setting_set(SET_FAST, 0); /* (fast forward is a game's: off again for the next one started) */
    if (g_titleMenu.decided) {
#ifdef PORT_AGENT
        { void port_log(const char *, ...); static int said; if (!said++) port_log("title: decided, cursor %d\n", g_titleMenu.cursor); }
#endif
        /* CONTINUE: the auto-save into the game, then on as the title goes after a card's load (opening_loadDone) */
        if (g_titleMenu.cursor == TITLE_AUTO && port_autosave_apply()) {
            o14_opening_resetGameData();
            s32 disc = o14_scene_checkDisc();
            if (disc != DISC_NONE) {
                menu_open(MENU_DISC, MENU_DISC_ARG(disc, DISC_NO_LOCATION));
                o14_scene_set(SCENE_DISC);
            } else {
                o14_scene_set(SCENE_START);
            }
            return;
        }
        if (g_titleMenu.cursor == TITLE_AUTO) g_titleMenu.cursor = TITLE_NEW_GAME; /* (it went away: not reached) */
        o14_opening_titleConfirm();
        return;
    }
    int ready = !fade_isBusy() && g_titleMenu.shown && !g_titleMenu.fadingIn;
    /* (the title as it comes up: the hand on CONTINUE when there is an auto-save to continue) */
    if (VSync(-1) - live_frame > 2 && port_autosave_present()) g_titleMenu.cursor = TITLE_AUTO;
    if (tap == TITLE_AUTO && !port_autosave_present()) {
        if (ready) snd_playSe(SE_BUZZER);
        tap = -1;
    }
    if (tap >= 0 && ready) {
#ifdef PORT_AGENT
        { void port_log(const char *, ...); port_log("title: tap %d taken\n", tap); }
#endif
        g_titleMenu.cursor = (u8)tap;
        o14_opening_titleDecide();
    }
    tap = -1;
    if (ready) {
        /* the D-pad over the three, in the order they are shown (CONTINUE, NEW GAME, LOAD GAME), and the buzzer for
         * CONTINUE with nothing to continue: the game's own input knows its two only */
        static const u8 order[3] = {TITLE_AUTO, TITLE_NEW_GAME, TITLE_CONTINUE};
        int at = g_titleMenu.cursor == TITLE_AUTO ? 0 : g_titleMenu.cursor == TITLE_NEW_GAME ? 1 : 2;
        if (g_padRepeat & (PAD_UP | PAD_DOWN)) {
            g_titleMenu.cursor = order[(at + ((g_padRepeat & PAD_UP) ? 2 : 1)) % 3];
            g_padRepeat &= ~(PAD_UP | PAD_DOWN);
            snd_playSe(SE_CURSOR);
        } else if (g_titleMenu.cursor == TITLE_AUTO && (g_padRepeat & (PAD_START | BTN_CONFIRM)) && !port_autosave_present()) {
            g_padRepeat &= ~(PAD_START | BTN_CONFIRM);
            snd_playSe(SE_BUZZER);
        }
    }
    o14_opening_titleInput();
    o14_opening_titleOnDraw();
    o14_opening_titleDrawBackground();
    o14_opening_titleTick();
    live_frame = VSync(-1);
}

/* for field_hud.c: whether the title's choices are up (drawn this frame or the last), which one the cursor is on, and
 * whether there is a save to continue */
int port_title_live(void) { return VSync(-1) - live_frame <= 2 && g_titleMenu.shown && !g_titleMenu.decided; }
int port_title_cursor(void) { return g_titleMenu.cursor; }
int port_title_has_save(void) { return o14_opening_titleHasCard() != 0; }
void port_title_choose(int choice) {
#ifdef PORT_AGENT
    { void port_log(const char *, ...); port_log("title: tap %d at %ld (live %d)\n", choice, VSync(-1), port_title_live()); }
#endif
    tap = choice;
}
/* whether Start does something now: the opening movies (once playing, until they skip or end) and the attract images
 * take it; the boot screens and logos before and the pauses between them don't (field_hud.c shows its PRESS START
 * card only then) */
extern u16 o14_g_movieFlags; /* (the opening overlay's: the native g_movieFlags is another, unused here) */
int port_opening_takes_start(void) {
    switch (g_openingState) {
    case OPENING_MOVIE:
    case OPENING_MOVIE2:
        return (o14_g_movieFlags & (MOVIE_PLAYING | MOVIE_SKIPPING | MOVIE_ENDED)) == MOVIE_PLAYING; /* (the movie's own skip
                                                                                                * check: before, the logos) */
    case OPENING_ATTRACT1:
    case OPENING_ATTRACT2:
        return 1;
    default:
        return 0;
    }
}

/* The title counts down to the attract images while nothing is chosen (scene_isTitleIdle: TITLE_IDLE_FRAMES, 21 s).
 * With the port's options up in place of the choices the player is choosing: the count waits. */
s32 o14_scene_isTitleIdle_game(void);
int port_title_options_open(void);
s32 o14_scene_isTitleIdle(void) { return port_title_options_open() ? 0 : o14_scene_isTitleIdle_game(); }
