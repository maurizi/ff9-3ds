/* The port's options (port/psx/settings.c): kept in <data dir>/settings.cfg as "name=value" lines, read at start and
 * written on each change. The options pages are port/game/field_hud.c's; who reads each one is named beside it. */
#ifndef PORT_SETTINGS_H
#define PORT_SETTINGS_H

enum {
    SET_DEPTH,      /* 3D depth: 0 50%, 1 100%, 2 150% (render.c; a New 3DS's) */
    SET_SHARP,      /* top screen: 0 fit to its height, 1 the PS1's pixels 1:1 (render.c) */
    SET_VOICES,     /* voice packs' volume, 0-100 (0 off) (voice.c) */
    SET_FAST,       /* fast forward on (boosters.c: three of the game's frames for each one drawn, the battle swirl cut
                     * short). The bottom screen's button turns it on and off; never kept in the file, and off again
                     * at the title */
    SET_AUTOSAVE,   /* auto-save on entering a field or the world map (autosave.c) */
    SET_BUBBLES,    /* the field's ! and ? bubbles: 1 shown */
    SET_MUSIC,      /* music volume, 0-100 (spu_regs.c, as the other two) */
    SET_SOUND,      /* sound effects' volume, 0-100 */
    SET_MOVIE,      /* movie sound's volume, 0-100 */
    SET_NOENC,      /* booster: no random encounters */
    SET_9999,       /* booster: the party's attacks deal 9999 */
    SET_ASSIST,     /* booster: battle assistance (HP, MP, ATB and Trance kept full) */
    SET_TURBO,      /* turbo dialogue: a window waiting for the button is answered at once (boosters.c) */
    SET_FASTBTN,    /* the fast forward button shown (field_hud.c, battle_ui.c, world_navi.c); hidden, no fast forward */
    SET_COUNT
};

int port_setting_get(int k);
void port_setting_set(int k, int v); /* (the file is written later: port_settings_flush) */
/* (a value that is still changing, a slider under the stylus: set without marking the file for writing, which
 * port_settings_save does once it is let go) */
void port_setting_put(int k, int v);
void port_settings_save(void);
/* writes the file if a setting has changed: called each frame the options panel is not up, so closing it saves */
void port_settings_flush(void);
/* (a setting this machine has no use for: its row is shown dim with the reason, and nothing changes it) */
int port_setting_available(int k);

#endif
