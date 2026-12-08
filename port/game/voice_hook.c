/* Voice acting: which dialogue line is on screen, for a voice pack (port/3ds/voice.c plays it).
 * msg_open is wrapped (config/renames.txt): every line the game shows (the event script's message opcodes, Mognet,
 * battle text) opens through it. A line is named by its text bank and its number in it (MsgWindow.msgId): the bank
 * is the field's area in a field (GameData.fieldAreaId: a field's text is its area's, fld_findAreaItem; the areas are
 * the PC release's text zones, which its voice mods name their recordings by), 10000 + the battle's id in a battle,
 * 20000 on the world map, 30000 + the mode otherwise. The port watches the window each frame (port_voice_poll); how
 * its voice ends when it shuts is Memoria's (Dialog.cs, VoicePlayer.cs, with the mods' StopVoiceWhenDialogDismissed = 1):
 * - the player dismissing it (Cross at its end; a close-all for the menu): the voice stops;
 * - the script closing it (msg_close, msg_resetWindows: wrapped, config/renames.txt) or opening another line in it:
 *   the voice plays on to its end (Memoria's IsClosedByScript), unless the window asked a question;
 * - its text closing it or turning its page after a pause (TEXT_WAIT_CLOSE / TEXT_WAIT_PAGE): the pause lasts until the
 *   voice has ended (Memoria's AutoHide waits for HasDialogVoice);
 * - in the scenes Memoria's HoldDialogUntilSoundEnds names, the script's close waits for the voice, the script with it
 *   (port_voice_hold_close).
 * Stopping at every close cut lines short in the cutscenes that close their windows on a timer (the cargo ship's
 * cockpit, the user's report 2026-12-06). Without a pack (and on the PC) nothing happens. Each line also goes to the
 * dialogue log (log_line). */
#define M2CTX
#include "ff9.h"
#include "port_textcode.h"
#include "port_settings.h"

void msg_open_game(s32 msg, s32 id, WinLayout *l, s32 flags);
void msg_close_game(s32 i);
void msg_resetWindows_game(void);
/* (the 3DS's voice.c; the PC build has no packs) */
__attribute__((weak)) unsigned ctr_voice_find(unsigned bank, unsigned message, const char *suffix) {
    (void)bank, (void)message, (void)suffix;
    return 0;
}
__attribute__((weak)) void ctr_voice_play_on(int slot, unsigned h) { (void)slot, (void)h; }
__attribute__((weak)) int ctr_voice_busy_on(int slot) { (void)slot; return 0; }
__attribute__((weak)) int ctr_voice_convention(void) { return 0; }
__attribute__((weak)) void ctr_voice_stop_on(int slot) { (void)slot; }
void port_log(const char *fmt, ...);
s32 msg_getChoiceIndex(void);

/* the line to the bottom screen's dialogue log (field_hud.c), as the window shows it. Each message of the table has its
 * layout header (msg_getEntry) and then its text (msg_drawText_msg), so a message's text ends where the next one's
 * header starts: one the script closes needn't end in TEXT_END (a question it reads the answer of, after TEXT_HOLD),
 * and read on, the Moogle's "Save / Tent / Cancel" ran into the rest of the bank (the save, tent and goodbye lines,
 * test text) and the headers' numbers showed as letters. A question's answers (its lines from the one holding
 * TEXT_CHOICE_START) are left out, the question kept: the log is what was said (the user: a Moogle's "Save / Tent /
 * Mognet" don't belong in it; its text also holds choices the game hides, "Mogshop", "Debug"). */
u8 *msg_getEntry(s32 i, WinLayout *out);
static void log_line(s32 msg) {
    void port_dialogue_log(const u8 *text);
    static u8 raw[1024], line[1024 + 1];
    const u8 *t = msg_drawText_msg(msg), *next = msg_getEntry(msg + 1, NULL);
    unsigned n = 0, o = 0, lines = 0;
    if (!t) return;
    unsigned max = next > t && (unsigned)(next - t) < sizeof raw ? (unsigned)(next - t) : sizeof raw;
    while (n < max && t[n] != TEXT_END) raw[n] = t[n], n++;
    int choices = 0; /* from the line holding TEXT_CHOICE_START on: the answers, not logged */
    for (unsigned i = 0; i < n;) { /* line by line */
        unsigned e = i;
        int starts = 0;
        while (e < n && raw[e] != TEXT_NEWLINE) {
            if (raw[e] == TEXT_ESC && e + 1 < n) starts |= raw[e + 1] == TEXT_CHOICE_START, e += 2;
            else e += port_text_lead(raw[e]) && e + 1 < n ? 2 : 1;
        }
        if (e > n) e = n;
        choices |= starts;
        if ((e > i || lines) && !choices) { /* (not a blank first line) */
            if (lines++) line[o++] = TEXT_NEWLINE;
            __builtin_memcpy(line + o, raw + i, e - i);
            o += e - i;
        }
        i = e + 1;
    }
    line[o] = TEXT_END;
    port_dialogue_log(line);
}

static unsigned text_bank(void) {
    GameData *g = g_gameState ? g_gameState->gameData : NULL;
    if (!g) return 39999;
    switch (g_gameState->mode) {
    case 1: return g->fieldAreaId; /* (the area's text: fld_findAreaItem) */
    case 2: return 10000u + g->battleId;
    case 3: return 20000u;
    default: return 30000u + g_gameState->mode;
    }
}

/* ---- the voiced window: which recording names Memoria would try for it, as a mod expects them ----
 * VoicePlayer.PlayFieldZoneDialogAudio: a line's recording is va_<message>, or a variant of it:
 * - spoken by one object of several saying the same line: "_ID<uid>" (Memoria since 2024; in 2023 "_<uid>"),
 *   the speaker being the actor the balloon is on (EvtObject.balloonWindow), else the actor running the script;
 * - a line in pages (TEXT_PAGE or TEXT_WAIT_PAGE): "_P<page>" for each page as it shows (in 2023 "_<page>");
 * - a question's answers: the line's name and "_<answer>" (the answer's number among all of them, hidden ones too:
 *   msg_getChoiceIndex), played as the cursor comes onto it, once the line itself is over (Memoria since 2024 lets the
 *   line finish; in 2023 an answer cut it short);
 * - the Festival of the Hunt's scores (area 276, story 3171-3179, messages 540-547: one per contestant):
 *   "_taken_<n>" when the contestant takes the lead, "_held_<n>" when the same one scores again, n counting each.
 * The pack's names are lower case (voice.py).
 * Each window has its own (vws[window]) and its voice its own channel (slot): two windows up at once, two characters
 * speaking together (Zidane and Dagger boarding the cargo ship at Dali, the user's report), both are heard, as in
 * Memoria. A voice the script's close left playing keeps its channel to its end: the window's next line takes another. */
#define VARIANTS 4
typedef struct {
    int id, msg, bank, uid, multi, page, conv;
    int opt, opt_done, main_on; /* the answer the cursor is on, whether its recording was tried, the line playing */
    int auto_wait;              /* the line's recording ended before its text was out (auto advance waits for it) */
    char names[VARIANTS][24];   /* the names tried for the line, in order (the answers' are these + "_<n>") */
    int n;
    int slot, choice; /* the voice's channel (ctr_voice_*_on); whether the window asked a question */
    int close_held;   /* the script's close waiting for the voice (port_voice_hold_close) */
} VoicedWindow;
static unsigned char script_closed[VOICE_WINDOWS]; /* the window's close was the script's (msg_close, msg_resetWindows) */
static VoicedWindow vws[VOICE_WINDOWS] = {[0 ... VOICE_WINDOWS - 1] = {.id = -1}};
static int hunt_last = -1;
static unsigned char hunt_taken[8], hunt_held[8];

static const u8 *msg_text_end(s32 msg, const u8 *t) {
    const u8 *next = msg_getEntry(msg + 1, NULL);
    return next > t && next - t < 4096 ? next : t + 4096;
}

/* the page breaks in a message's text up to `upto` bytes in (all of it: -1) */
static int page_breaks(s32 msg, int upto) {
    static const unsigned char args[0x60] = {[0x00] = 1, [0x01] = 1, [0x02] = 1, [0x03] = 4, [0x06] = 2, [0x07] = 2,
        [0x0E] = 1, [0x0F] = 1, [0x40] = 1, [0x41] = 1, [0x43] = 1, [0x44] = 1, [0x49] = 1, [0x4A] = 1, [0x4B] = 1,
        [0x4C] = 1, [0x4D] = 1, [0x4E] = 1, [0x4F] = 2, [0x5F] = 6};
    const u8 *t = msg_drawText_msg(msg);
    if (!t) return 0;
    const u8 *end = msg_text_end(msg, t), *stop = upto < 0 ? end : t + upto;
    int n = 0;
    for (const u8 *c = t; c < end && c < stop && *c != TEXT_END;) {
        if (*c == 0xFE) n++, c++; /* (TEXT_PAGE) */
        else if (*c == TEXT_ESC && c + 1 < end) {
            if (c[1] == 0x00) n++; /* (TEXT_WAIT_PAGE) */
            c += 2 + (c[1] < 0x60 ? args[c[1]] : (c[1] >= 0x68 && c[1] < 0x70) || c[1] == 0x70);
        } else c += port_text_lead(*c) ? 2 : 1;
    }
    return n;
}

/* the speaker's object id: the actor the window's balloon is on, else the one whose script opened it; -1 */
static int speaker(int id) {
    if (g_gameState->mode != 1 || !g_evtState) return -1;
    for (EvtListNode *n = g_evtState->objects; n != NULL; n = n->next)
        if (n->obj->kind == EVT_KIND_ACTOR && n->obj->balloonWindow == id) return n->obj->uid;
    return g_evtActor ? g_evtActor->uid : -1;
}

/* the names of the line's recording for the page showing, best first, and the first the pack has played */
static void voice_page(VoicedWindow *vw) {
    char pg[8] = "";
    vw->n = 0;
    vw->main_on = 0;
    vw->auto_wait = 0;
    vw->opt = -1;
    if (vw->multi) __builtin_snprintf(pg, sizeof pg, vw->conv == 1 ? "_%d" : "_p%d", vw->page);
    if (vw->conv == 1) { /* (2023: the object's variant if the pack has it, with the page after it) */
        char alt[12];
        __builtin_snprintf(alt, sizeof alt, "_%d", vw->uid);
        int has = vw->uid >= 0 && ctr_voice_find(vw->bank, vw->msg, alt);
        __builtin_snprintf(vw->names[vw->n++], sizeof vw->names[0], "%s%s", has ? alt : "", pg);
    } else {
        if (vw->bank == 276 && vw->msg >= 540 && vw->msg <= 547 && g_evtGlobalVars.h[0] > 3170 && g_evtGlobalVars.h[0] < 3180) {
            int k = vw->msg - 540, held = vw->msg == hunt_last;
            unsigned char *count = held ? &hunt_held[k] : &hunt_taken[k];
            __builtin_snprintf(vw->names[vw->n++], sizeof vw->names[0], held ? "_held_%d" : "_taken_%d", *count);
            if (*count < 255) (*count)++;
            hunt_last = vw->msg;
        }
        if (vw->uid >= 0) __builtin_snprintf(vw->names[vw->n++], sizeof vw->names[0], "_id%d%s", vw->uid, pg);
        __builtin_snprintf(vw->names[vw->n++], sizeof vw->names[0], "%s", pg);
    }
    for (int i = 0; i < vw->n; i++) {
        unsigned h = ctr_voice_find(vw->bank, (unsigned)vw->msg, vw->names[i]);
        if (h) {
#ifdef PORT_VOICE_LOG
            port_log("voice: va_%d%s\n", vw->msg, vw->names[i]);
#endif
            ctr_voice_play_on(vw->slot, h);
            vw->main_on = 1;
            return;
        }
    }
    ctr_voice_stop_on(vw->slot);
}

/* the line's voice let go of when its window shuts: stopped (the player dismissed it, or it asked a question: Memoria's
 * FieldZoneDialogClosed and Hide), or left to play to its end (the script's close; the Festival of the Hunt's, all) */
static void window_shut(VoicedWindow *vw, int by_script, const char *how) {
    int stop = (!by_script || vw->choice) && g_evtGlobalVars.h[0] != 3175;
#ifdef PORT_VOICE_LOG
    if (ctr_voice_busy_on(vw->slot))
        port_log("voice %d: line %d's window %s at frame %ld: %s\n", vw->id, vw->msg, how, VSync(-1),
                 stop ? "voice stopped" : "voice plays on");
#endif
    (void)how;
    if (stop) ctr_voice_stop_on(vw->slot);
    vw->id = -1;
}

/* a channel for a window's line: its own, unless a voice its last line's close left playing is still on it */
static int free_slot(int id) {
    for (int k = -1; k < VOICE_WINDOWS; k++) {
        int s = k < 0 ? id : k, owned = 0;
        for (int j = 0; j < VOICE_WINDOWS; j++) owned |= vws[j].id >= 0 && vws[j].slot == s;
        if (!owned && !ctr_voice_busy_on(s)) return s;
    }
    for (int s = 0; s < VOICE_WINDOWS; s++) { /* (all busy: one no window holds, its voice cut) */
        int owned = 0;
        for (int j = 0; j < VOICE_WINDOWS; j++) owned |= vws[j].id >= 0 && vws[j].slot == s;
        if (!owned) return s;
    }
    return id;
}

void msg_close(s32 i) {
    if (i >= 0 && i < VOICE_WINDOWS) script_closed[i] = 1;
    msg_close_game(i);
}
void msg_resetWindows(void) {
    __builtin_memset(script_closed, 1, sizeof script_closed);
    msg_resetWindows_game();
}

void msg_open(s32 msg, s32 id, WinLayout *l, s32 flags) {
    if (id >= 0 && id < VOICE_WINDOWS && vws[id].id >= 0) /* (another line into a window still showing one: the script's) */
        window_shut(&vws[id], script_closed[id] || g_msgWindows[id].open, "given another line");
    msg_open_game(msg, id, l, flags);
    if (id < 0 || id >= 10 || !g_msgWindows[id].open || g_msgWindows[id].msgId != msg) return; /* (not shown) */
    script_closed[id] = 0;
    unsigned bank = text_bank();
    VoicedWindow *vw = &vws[id];
#ifdef PORT_VOICE_LOG
    port_log("voice: line %u/%d (window %d, flags %02x)\n", bank, msg, id, (unsigned)flags);
#endif
    log_line(msg);
    vw->conv = ctr_voice_convention();
    int port_voice_scenes_shown(void);
    int shown = port_voice_scenes_shown(); /* (the field's scenes a pack's: another pack's lines don't fit them) */
    if (!vw->conv || (shown && shown != port_setting_get(SET_VOICEPACK))) { vw->id = -1; return; }
    if (bank != 276) hunt_last = -1, __builtin_memset(hunt_taken, 0, 8), __builtin_memset(hunt_held, 0, 8);
    vw->slot = free_slot(id);
    vw->id = id, vw->msg = msg, vw->bank = (int)bank, vw->uid = speaker(id), vw->page = 0, vw->choice = 0;
    vw->close_held = 0;
    vw->multi = page_breaks(msg, -1) > 0;
    voice_page(vw);
}

/* Memoria's VoicePlayer.HoldDialogUntilSoundEnds: the lines whose window the script closes after a wait made for the
 * text, where the scene must wait for the voice instead (by text zone, its message: the universal number, here the
 * release's, voice_lang.py; and the field) */
static int hold_rule(int zone, int msg) {
    const int field = g_gameState && g_gameState->gameData ? g_gameState->gameData->fieldId : -1;
#if VERSION_ES || VERSION_IT || VERSION_FR
    const int kuja = 160;
#elif VERSION_DE || VERSION_JP
    const int kuja = 165;
#else
    const int kuja = 154; /* (universal 165) */
#endif
    return (zone == 2 && field >= 59 && field <= 67) || /* "I Want to Be Your Canary" on the stage (early game) */
           zone == 187 ||                               /* the ending: Vivi's monologue and the stage after it */
           (zone == 189 && (msg == 137 || msg == 138)) || /* Cid and Baku against the Silver Dragons */
           (zone == 89 && msg >= 132 && msg <= 135) ||  /* the chant summoning Alexander */
           (zone == 484 && msg == kuja);                /* Mount Gulug: Kuja after Zorn & Thorn ("How can that-") */
}

/* event.c's EVT_OP_MSG_CLOSE (config/patches.txt): 1 if the window's close waits for its voice (Memoria's CLOSE: a
 * line without answers whose voice still plays, of a scene above); the script then waits on the window as
 * EVT_OP_MSG_WAIT_WIN does, and window_poll closes it (as the script's) when the voice ends */
int port_voice_hold_close(int i) {
    if (i < 0 || i >= VOICE_WINDOWS) return 0;
    VoicedWindow *vw = &vws[i];
    if (vw->id != i || vw->choice || !g_msgWindows[i].open || !ctr_voice_busy_on(vw->slot) || !hold_rule(vw->bank, vw->msg))
        return 0;
#ifdef PORT_VOICE_LOG
    if (!vw->close_held) port_log("voice %d: line %d's close waits for its voice, frame %ld\n", i, vw->msg, VSync(-1));
#endif
    vw->close_held = 1;
    return 1;
}

/* A line whose window ignores Cross (TEXT_HOLD: MSGW_NO_INPUT) that the script closes on a press it reads itself (field
 * 150, Blank's and Zidane's lines together, 98 and 99: the user's report 2026-12-06). Memoria's auto advance
 * (VoicePlayer.WaitAndDismiss) gives the scripts a Confirm when such a line's voice has ended and a script reads the
 * pad (EBin's B_KEYON: scriptRequestedButtonPress); so here, through field_hud.c's evt_updateObjects, after the
 * windows' input and before the scripts run. Only while the player hasn't control, where it would act for them. */
static long script_pad_frame = -100;
static int script_cross;
unsigned port_script_pad_pressed(void) {
    script_pad_frame = VSync(-1);
    return msg_getPadPressed();
}
int port_voice_take_cross(void) {
    int c = script_cross;
    script_cross = 0;
    return c;
}

/* auto advance (the options' AUTO ADVANCE, Memoria's AutoDismissDialogAfterCompletion), the line's voice over and its
 * text out: what Cross does (msg_input), or for a window ignoring it, the press its script waits for; 1 if done */
static int auto_advance(MsgWindow *w) {
    if (!port_setting_get(SET_VOICEAUTO) || w->waitFrames != MSGW_WAIT_INPUT || (w->flags & MSGW_CHOICE)) return 0;
    if (!(w->flags & MSGW_NO_INPUT)) {
        w->waitFrames = 1;
        return 1;
    }
    if (VSync(-1) - script_pad_frame > 4 || (g_evtState && g_evtState->controlEnabled)) return 0;
    script_cross = 1;
#ifdef PORT_VOICE_LOG
    port_log("voice: a Confirm for the script reading the pad, frame %ld\n", VSync(-1));
#endif
    return 1;
}

/* each frame: the voiced line's window shut → its voice let go of (window_shut); a pause before its text closes it or
 * turns its page → held while the voice plays; a new page → its recording; the cursor on a question's answer → the
 * answer's */
static void window_poll(VoicedWindow *vw);
void port_voice_poll(void) {
    void port_battle_voice_poll(void);
    port_battle_voice_poll();
#ifdef PORT_VOICE_LOG
    static unsigned char was_open[VOICE_WINDOWS]; /* (every window's close, voiced or not, and whose) */
    for (int i = 0; i < VOICE_WINDOWS; i++) {
        int o = g_msgWindows[i].open != 0;
        if (o != was_open[i])
            port_log("voice: window %d (line %d) %s at frame %ld%s\n", i, (int)g_msgWindows[i].msgId, o ? "open" : "shut",
                     VSync(-1), o ? "" : script_closed[i] ? ", by the script" : ", by its text");
        was_open[i] = (unsigned char)o;
    }
    static unsigned char was_state[10], was_vis[10];
    for (int i = 0; i < 10; i++) { /* (the window system's: the boxes it draws) */
        const Window *w = &g_windows[i];
        if (w->state != was_state[i] || w->visible != was_vis[i])
            port_log("voice: box %d state %d visible %d at %d,%d %dx%d, frame %ld\n", i, w->state, w->visible, w->x, w->y,
                     w->w, w->h, VSync(-1));
        was_state[i] = w->state, was_vis[i] = w->visible;
    }
#endif
    for (int i = 0; i < VOICE_WINDOWS; i++)
        if (vws[i].id >= 0) window_poll(&vws[i]);
}
static void window_poll(VoicedWindow *vw) {
    MsgWindow *w = &g_msgWindows[vw->id];
    if (!w->open || w->msgId != vw->msg) {
        window_shut(vw, script_closed[vw->id] || w->open, script_closed[vw->id] ? "closed by the script" : "closed");
        return;
    }
    vw->choice |= (w->flags & MSGW_CHOICE) != 0;
    if (vw->close_held && !ctr_voice_busy_on(vw->slot)) { /* (the voice over: the close the script asked for) */
        msg_close(vw->id);
        window_shut(vw, 1, "closed by the script once its voice ended");
        return;
    }
    if (w->waitFrames && w->waitFrames != MSGW_WAIT_INPUT && ctr_voice_busy_on(vw->slot)) {
        const u8 *t = msg_drawText_msg(vw->msg); /* (in a pause, textPos is on its code) */
        if (t && t[w->textPos] == TEXT_ESC && (t[w->textPos + 1] == TEXT_WAIT_CLOSE || t[w->textPos + 1] == TEXT_WAIT_PAGE))
            w->waitFrames = 2; /* (msg_drawText takes one off: never 0 while the voice plays) */
    }
    if (vw->main_on && !ctr_voice_busy_on(vw->slot)) { /* (played to its end: auto advance, as Memoria's AutoDismiss) */
        vw->main_on = 0;
        vw->auto_wait = !auto_advance(w);
    } else if (vw->auto_wait && auto_advance(w)) /* (the text still typing when it ended, or no script reading the pad
                                                  * yet: once they are) */
        vw->auto_wait = 0;
    if (vw->multi) {
        int page = page_breaks(vw->msg, w->pageStart);
        if (page != vw->page) {
#ifdef PORT_VOICE_LOG
            if (ctr_voice_busy_on(vw->slot))
                port_log("voice %d: line %d page %d cut by page %d at frame %ld\n", vw->id, vw->msg, vw->page, page, VSync(-1));
#endif
            vw->page = page;
            voice_page(vw);
            return;
        }
    }
    if (!(w->flags & MSGW_CHOICE) || g_msgChoiceWindow != vw->id || w->waitFrames != MSGW_WAIT_INPUT) return;
    int opt = msg_getChoiceIndex();
    if (opt != vw->opt) vw->opt = opt, vw->opt_done = 0;
    if (vw->opt_done || (vw->main_on && vw->conv != 1)) return; /* (the line itself plays to its end first) */
    vw->opt_done = 1;
    for (int i = 0; i < vw->n; i++) {
        char name[32];
        __builtin_snprintf(name, sizeof name, "%s_%d", vw->names[i], opt);
        unsigned h = ctr_voice_find(vw->bank, (unsigned)vw->msg, name);
        if (h) {
#ifdef PORT_VOICE_LOG
            port_log("voice: va_%d%s\n", vw->msg, name);
#endif
            vw->main_on = 0;
            ctr_voice_play_on(vw->slot, h); /* (an answer's recording playing gives way) */
            return;
        }
    }
}
