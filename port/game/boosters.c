/* Fast mode and the boosters (the options pages' GAME and BOOSTERS rows: port_settings.h), as the PC releases' speed
 * and cheat switches (the battle's two are boosters_battle.c's): nothing here changes what the game is when its options are off.
 *
 * Fast mode, as Memoria's speed mode (FPSManager.cs: its factor 3 too): the game's frame is run three times for each
 * one drawn. Two of every three are steps only: their waits for the VBlank take no time and what they send to the GPU
 * is left out (port_frame_skipped: irq.c's VSync, gpu.c), so the picture keeps the game's own pace and the game goes
 * three times as fast, where the machine can run three steps in the time. The sound, the play time and the disc run
 * from the VBlanks and stay in real time. Menus, pauses, movies and the battle swirl's own frames are not stepped
 * (the swirl is cut short below). */
#define M2CTX
#include "ff9.h"
#include "port_settings.h"

#define FAST_STEPS 3 /* (odd: the game draws to its two buffers in turn, a frame each, and the drawn ones must alternate) */
extern int port_frame_skipped;
void psx_gpu_sync(void);

/* A field's, battle's or world map's frame is ending (their end-of-frame functions, wrapped: fast_field.c,
 * boosters_battle.c, fast_world.c). ok: the frame is an ordinary one of the scene. Says whether it is an undrawn step;
 * port_fast_end after the game's function. */
/* Whether a step is drawn is settled as the step before it ends (port_fast_end), so that it holds for the whole of
 * the step: what the game's frame tells the renderer about its packets as it makes them (port_step_undrawn, gpu.c)
 * must be dropped for a frame that is never walked. A step settled as undrawn stays so even if fast forward's
 * conditions end during it (a menu opening, a pause): its picture is one frame late, and nothing of it was noted. */
static int fast_phase, fast_active;
extern int port_step_undrawn;
int port_hud_panel_up(void); /* (field_hud.c: the log or the options) */
int port_fast_on(void) { return port_setting_get(SET_FAST) && port_setting_get(SET_FASTBTN); }
void port_fast_begin(int ok) {
    GameData *gd = g_gameState->gameData;
    fast_active = port_fast_on() && ok && !port_hud_panel_up() && !(gd->flags & (GD_PAUSED | GD_MENU_OPEN | GD_NO_FLIP)) &&
                  (gd->flags & GD_HIDE_ALL) != GD_HIDE_ALL && !(mbg_getStatus() & MBG_STATUS_PLAYING);
    port_frame_skipped = port_step_undrawn;
    /* (the frame before last drew from the buffers the next one fills: its drawing done first, as the game's own
     * PutDispEnv sees to when it is not left out) */
    if (port_frame_skipped) psx_gpu_sync();
}
/* (render.c: a drawn frame is being held while undrawn ones are made) */
int port_fast_stepping(void) { return fast_active || port_step_undrawn; }
void port_fast_end(void) {
    port_frame_skipped = 0;
    fast_phase = fast_active ? (fast_phase + 1) % FAST_STEPS : 0;
    port_step_undrawn = fast_phase != 0;
}

/* The swirl before a battle: three more of its frames' steps after each one drawn (what swirl_update does to its
 * state a frame: tu_80053924.c), so it turns, zooms, fades and flashes as it does, in a quarter of the frames. Its
 * last frames are left as they are: the picture is drawn over itself each frame, and what is left of it only fades
 * out to black over that many draws (cut short too, a bright speck stayed up while the battle loaded). */
#define SWIRL_FAST_END 0x58
s32 swirl_update_game(s16 startX, s16 startY);
/* Drawn wide, its margins are black while it runs: it copies the frame on screen into the next and turns it over the
 * PS1's 320 columns, the copy carrying the margins along unturned (the world or field frozen beside it; it ends in
 * black). */
void psx_wide_margins_black(void);
void psx_gpu_sync(void);
extern int psx_wide_on;
s32 swirl_update(s16 startX, s16 startY) {
    if (psx_wide_on) psx_gpu_sync(), psx_wide_margins_black();
    s32 done = swirl_update_game(startX, startY);
    for (int i = 0; i < 3 && port_fast_on() && g_swirlFrame > 1 && g_swirlFrame < SWIRL_FAST_END; i++) {
        if (g_swirlFrame >= g_swirlParams->fadeStart) {
            g_swirlFade -= g_swirlParams->fadeStep;
            if ((s16)g_swirlFade < 0) g_swirlFade = 0;
        }
        if (g_swirlFrame >= g_swirlParams->flashStart) {
            g_swirlFlash += g_swirlParams->flashStep;
            if ((s16)g_swirlFlash >= ONE) g_swirlFlash = 0xFFF;
        }
        g_swirlAngle += g_swirlAngleStep;
        g_swirlZoom += g_swirlParams->zoomStep;
        if (g_swirlZoom > 0x1400) g_swirlZoom = 0x1400;
        g_swirlFrame++;
    }
    return done;
}

/* ---- the boosters ---- */

/* No random encounters: the distance walked towards the next roll (evt_rollEncounter, the field's and the world
 * map's) never gets there. Before the game's objects run, each game frame (field_hud.c's evt_updateObjects). */
void port_boosters_step(void) {
    if (port_setting_get(SET_NOENC) && g_evtEncounterDist > 0) g_evtEncounterDist = 0;
    /* Turbo dialogue, as Memoria's (UIKeyTrigger.cs ShouldTurboDialog): a window that waits for the button is given
     * it, as msg_input does on Cross. Not a question's (the choice is the player's), nor one a script answers itself. */
    if (port_setting_get(SET_TURBO) && g_msgChoiceLine < 0)
        for (int i = 0; i < 10; i++) {
            MsgWindow *w = &g_msgWindows[i];
            if (w->open && w->onInput == msg_input && w->waitFrames == MSGW_WAIT_INPUT && !(w->flags & MSGW_NO_INPUT))
                w->waitFrames = 1;
        }
}

/* The ! and ? over the player near something to look at or talk to (the field script asks for one each frame it
 * applies: msg.c msg_showPlayerBubble, in the game's place): not asked for when the option hides them. A bubble that
 * is up when the option changes closes as it does on walking away. */
void msg_showPlayerBubble(s32 variant) {
    if (!port_setting_get(SET_BUBBLES) && (u32)variant <= 1) return;
    g_bubbleRequest = 1;
    g_bubbleVariant = variant;
}
