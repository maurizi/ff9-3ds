/* Turn-based battles' Act List (docs/ctb.md §7): a strip of the coming turns down the top screen's right edge, over the
 * battle's picture. The unit whose turn it is at the top, then the next ones from ctb.c's counters. Party members
 * are their portraits (the cards' own images), enemies plain tiles with their name's first letters and, when several
 * share a name, a letter (A, B...: the same as on the bottom screen's target buttons, battle_ui.c). While a party
 * member chooses, the slot of their own next turn is framed and moves with the command, spell, item or target
 * highlighted: its rank, and Haste, Slow or Stop on the targets' turns. Drawn into the top screen's UI list
 * (field_hud.c top_draw), at the screen plane. */
#define M2CTX
#include "ovl_0b.h"
#include "port_settings.h"
#include "ctb_core.h"

extern int port_ctb_on;
int port_ctb_forecast(BtlUnit **out, int n, const CtbPreview *pv, int *self);
BtlUnit *port_ctb_current(void);
void ctr_hud_image(int slot, u32 key, const u16 *clut, const u8 *pix, int w, int h);
void ctr_hud_draw_top(int slot, int x, int y, int w, int h, int dw, int dh);
const u8 *port_portrait(int index);
const u8 *port_portrait_face(int index);
int port_battle_card_of(BtlUnit *u); /* battle_ui.c: the card (0-3) showing it, -1 */
void *o0b_btl_getUnitName(BtlUnit *);
s32 o0b_btlui_getAbilityState(s32);

#define FRAME_RGB 0x40E0F8 /* (the cards' mark for the member choosing, battle_ui.c) */

/* ---- an enemy's letter: 'A' + its place among the enemies of its name, 0 if it is the only one ---- */
static int same_name(const u8 *a, const u8 *b) {
    for (int i = 0; i < 32; i++) {
        if (a[i] != b[i]) return 0;
        if (a[i] == TEXT_END) return 1;
    }
    return 1;
}
int port_ctb_enemy_letter(BtlUnit *u) {
    if (!port_ctb_on || (u->flags & BTL_UNIT_PARTY)) return 0;
    const u8 *n = o0b_btl_getUnitName(u);
    int before = 0, all = 0;
    for (BtlUnit *v = g_gameState->gameData->ctx.battle->unitList; v; v = v->next) {
        if ((v->flags & BTL_UNIT_PARTY) || !(v->flags & BTL_UNIT_TARGETABLE) || !same_name(n, o0b_btl_getUnitName(v))) continue;
        all++;
        if (v->unitBit < u->unitBit) before++;
    }
    return all > 1 ? 'A' + before : 0;
}

/* ---- what the member's menu points at (its rank and its effect on its targets' turns) ---- */
static int effect_of(int sub) {
    return sub == 0x0D ? CTB_PV_HASTE : sub == 0x20 ? CTB_PV_SLOW : sub == 0x24 ? CTB_PV_STOP : CTB_PV_NONE; /* (Haste, Slow, Stop) */
}
static int preview(BtlUnit *cur, CtbPreview *pv) {
    pv->rank = 0, pv->targets = 0, pv->effect = CTB_PV_NONE;
    if (!cur || !(cur->flags & BTL_UNIT_PARTY) || g_btlUi->cmdUnit != cur) return 0;
    int cmd = -1, sub = -1;
    switch (g_btlUi->menuState) {
    case BTLUI_MENU_CMD:
        if (g_btlSideCmd.side && g_btlSideCmd.slide == 1) cmd = g_btluiSideCmdIds[g_btlSideCmd.side]; /* (Defend / Change) */
        else if (g_btlCmdMenu.cursor < 4) cmd = g_btlCmdMenu.cmdIds[g_btlCmdMenu.cursor];
        if (cmd >= 0 && cmd < BTL_CMD_TABLE_COUNT && g_btlCmdTable[cmd].count == 1) sub = g_btlCmdAbilities[g_btlCmdTable[cmd].first];
        break;
    case BTLUI_MENU_LIST: {
        Window *w = g_btlUi->windows[2];
        if (!w || !g_btluiList.cmd) return 0;
        cmd = g_btluiList.cmdNo;
        int i = w->list.top + w->list.cursor;
        if (g_btluiList.cmd->kind == 1 && i >= 0 && i < g_btluiList.cmd->count) sub = g_btlCmdAbilities[g_btluiList.cmd->first + i];
        break;
    }
    case BTLUI_MENU_TARGET:
        cmd = g_btlTarget.cmdNo, sub = g_btlTarget.subNo;
        for (BtlUnit *u = g_gameState->gameData->ctx.battle->unitList; u; u = u->next)
            if (u->flags & BTL_UNIT_TARGETED) pv->targets |= u->unitBit;
        break;
    default:
        return 0;
    }
    if (cmd < 0) return 0;
    pv->rank = ctb_rank(cmd, cmd == BTL_CMD_ITEM || cmd == BTL_CMD_THROW ? -1 : sub);
    if (cmd != BTL_CMD_ITEM && cmd != BTL_CMD_THROW) pv->effect = effect_of(sub);
    return 1;
}

/* ---- drawing ---- */
static void rect(int x, int y, int w, int h, u32 bgr) { /* (a solid TILE into the top list) */
    if (w <= 0 || h <= 0) return;
    u32 *p = (u32 *)g_primPtr;
    p[0] = 3u << 24;
    p[1] = 0x60000000u | bgr;
    p[2] = (u32)(x & 0xFFFF) | (u32)y << 16;
    p[3] = (u32)w | (u32)h << 16;
    addPrim(&g_ot[1], p);
    g_primPtr = (u8 *)(p + 4);
}
static void frame(int x, int y, int w, int h, u32 bgr) {
    rect(x - 2, y - 2, w + 4, 2, bgr), rect(x - 2, y + h, w + 4, 2, bgr);
    rect(x - 2, y, 2, h, bgr), rect(x + w, y, 2, h, bgr);
}

/* as much of the enemy's name as fits in maxw pixels, measured as the game draws it (text_measure), whole characters
 * only: a code at or past the font's extCode (or, in JP, the kanji font's codeBase) takes two bytes. Returns its width */
static int fit_name(BtlUnit *u, u8 *out, int size, int maxw) {
    const u8 *s = o0b_btl_getUnitName(u);
    /* (a character's name code in it, as the game draws it (text_buildCode): that character's name. Steiner's, as an
     * enemy, is just that, "<ESC><name of character 3>") */
    u8 full[48];
    int o = 0;
    for (int i = 0; s[i] != TEXT_END && i < 32 && o < (int)sizeof full - 1; i++) {
        const u8 *nm = NULL;
        if (s[i] == TEXT_ESC && s[i + 1] >= TEXT_CHAR_NAME && s[i + 1] < TEXT_CHAR_NAME + 8)
            nm = g_gameState->gameData->characters[s[i + 1] - TEXT_CHAR_NAME].name;
        else if (s[i] == TEXT_ESC && s[i + 1] >= TEXT_PARTY_NAME && s[i + 1] < TEXT_PARTY_NAME + 4) {
            Character *c = g_gameState->gameData->party[s[i + 1] - TEXT_PARTY_NAME];
            nm = c ? c->name : (const u8 *)"\xFF";
        }
        if (nm) {
            for (int j = 0; j < CHR_NAME_SIZE && nm[j] != TEXT_END && o < (int)sizeof full - 1; j++) full[o++] = nm[j];
            i++;
        } else full[o++] = s[i];
    }
    full[o] = TEXT_END;
    s = full;
    Font *font = g_gameState->gameData->font, *kanji = g_gameState->gameData->kanjiFont;
    int two = font ? font->extCode >> 8 : 0, two2 = kanji ? kanji->codeBase >> 8 : 0, k = 0, w = 0;
    out[0] = TEXT_END;
    while (s[k] < 0xF7) { /* (0xF7 up: control codes, TEXT_END among them) */
        int len = (two && s[k] >= two) || (two2 && s[k] >= two2) ? 2 : 1;
        if (k + len + 1 > size || (len == 2 && s[k + 1] == TEXT_END)) break;
        __builtin_memcpy(out, s, (unsigned)(k + len));
        out[k + len] = TEXT_END;
        int nw = text_measure(out).w;
        if (nw > maxw) { out[k] = TEXT_END; break; }
        w = nw, k += len;
    }
    return w;
}

/* ---- the panel: FFX's Act List, a few turns in a framed column in the top screen's top-right corner, short wide rows
 * (a band of the party member's face; an enemy's name and letter on red); L / R scroll it (in the command menu or
 * between turns: the target window has them as ONE / ALL) ---- */
enum { ROW_W = 26, ROW_H = 26, FACE = 24, ROW_GAP = 2, ROWS = 5, PAD = 8, INSET = 4, AHEAD = 16 }; /* (75% of the
 * portraits' 32: the play-tester's size) */
static int scroll;          /* rows scrolled down from the turn now */
static BtlUnit *scroll_cur; /* (the turn it was scrolled in: a new turn shows the list from its top) */

/* a party member's row: the portrait's whole 32x32 face at FACE pixels (smoothed: render.c), the card's own image (its HUD slot and key, battle_ui.c
 * draw_cards) */
static int face_row(BtlUnit *u, int x, int y) {
    int card = port_battle_card_of(u);
    Character *c = u->menu ? u->menu->chr : NULL;
    if (card < 0 || !c) return 0;
    int p = g_portraitByKind[c->info.b.kind];
    const u8 *e = port_portrait(p), *f = port_portrait_face(p);
    if (!e || !f) return 0;
    ctr_hud_image(4 + card, 0x200u | (u32)p, (const u16 *)e, f, 32, 32);
    ctr_hud_draw_top(4 + card, x + (ROW_W - FACE) / 2, y + (ROW_H - FACE) / 2, 32, 32, FACE, FACE);
    rect(x, y, ROW_W, ROW_H, 0x502818); /* (behind it: the row's dark blue) */
    return 1;
}

static void row(BtlUnit *u, int x, int y) {
    if ((u->flags & BTL_UNIT_PARTY) && face_row(u, x, y)) return;
    /* (an enemy: as much of its name as fits, in the game's own font and text (any release's: kana and kanji too),
     * on FFX's red; the letter under it) */
    u8 t[24];
    int w = fit_name(u, t, sizeof t, ROW_W - 4);
    int letter = port_ctb_enemy_letter(u), ty = letter ? y + 1 : y + (ROW_H - 14) / 2;
    text_drawBlock(x + (ROW_W - w) / 2, ty, 1, t, 0);
    if (letter) {
        u8 l[2] = {(u8)letter, 0};
        ui_drawSmallDigits(x + (ROW_W - 7) / 2 + 1, y + ROW_H - 10, 1, l, TEXT_PAL_YELLOW);
    }
    rect(x, y, ROW_W, ROW_H, 0x1818A0);
}

/* L / R alone, pressed (or repeated): scroll; from ctb.c's update */
void port_ctb_scroll_input(void) {
    BtlUnit *cur = port_ctb_current();
    if (cur != scroll_cur) scroll = 0, scroll_cur = cur;
    int st = g_btlUi->menuState;
    if (st != BTLUI_MENU_NONE && st != BTLUI_MENU_CMD) return;
    u32 lr = g_padHeld & (BTN_L1 | BTN_R1);
    if (lr == (BTN_L1 | BTN_R1)) return; /* (both: Run) */
    if ((g_padRepeat & BTN_L1) && lr == BTN_L1 && scroll > 0) scroll--, snd_playSe(SE_CURSOR);
    if ((g_padRepeat & BTN_R1) && lr == BTN_R1 && scroll < AHEAD - ROWS) scroll++, snd_playSe(SE_CURSOR);
    static int logged;
    if (scroll != logged) {
        extern char *getenv(const char *);
        void port_log(const char *, ...);
        if (getenv("FF9_CTB_LOG")) port_log("ctb: act list scrolled to %d\n", scroll);
        logged = scroll;
    }
}

int port_ctb_strip_top(void) {
    if (!port_ctb_on || g_gameState->mode != GS_MODE_BATTLE) return 0;
    Battle *b = g_gameState->gameData->ctx.battle;
    if (!b || b->phase != BTL_PHASE_COMBAT || !g_btluiState.enabled) return 0;
    BtlUnit *list[AHEAD];
    CtbPreview pv;
    BtlUnit *cur = port_ctb_current();
    int pvon = preview(cur, &pv), self;
    int n = port_ctb_forecast(list, AHEAD, pvon ? &pv : NULL, &self);
    /* (enemy units the game hides or won't let be targeted left out: their turns still come, unseen, as in FF9: the
     * Masked Man's fight has two such units, one of which acts, and they showed as enemies no one could aim at. Seen
     * between commands only: a spell's effect hides every model while it plays (Holy, about 4 s), and the Silver
     * Dragon left the list for it) */
    static u32 left_out;
    if (!b->curCmd) {
        left_out = 0;
        for (BtlUnit *v = b->unitList; v; v = v->next)
            if (!(v->flags & BTL_UNIT_PARTY) && ((v->flags & BTL_UNIT_HIDDEN) || !(v->flags & BTL_UNIT_TARGETABLE))) left_out |= v->unitBit;
    }
    int now_shown = cur != NULL, m = 0, self_m = -1;
    for (int k = 0; k < n; k++) {
        BtlUnit *u = list[k];
        if (!(u->flags & BTL_UNIT_PARTY) && (left_out & u->unitBit)) {
            if (k == 0) now_shown = 0;
            continue;
        }
        if (k == self) self_m = m;
        list[m++] = u;
    }
    n = m, self = self_m;
    if (n <= 0) return 0;
    /* (self-check: an enemy in two rows running, while a party member can still act, is what the play-tester saw
     * once and no test has made; the scheduler's state in the log (sdmc:/3ds/ff9/log.txt) the first time each list does it) */
    static BtlUnit *dup_seen[AHEAD];
    int dup = 0, alive = 0;
    for (BtlUnit *v = b->unitList; v; v = v->next)
        if ((v->flags & BTL_UNIT_PARTY) && v->hp) alive = 1;
    for (int k = 0; k + 1 < n && k + 1 < ROWS; k++)
        if (list[k] == list[k + 1] && !(list[k]->flags & BTL_UNIT_PARTY)) dup = 1;
    if (dup && alive && __builtin_memcmp(dup_seen, list, sizeof(BtlUnit *) * (unsigned)n)) {
        void port_ctb_dump(void);
        void port_log(const char *, ...);
        port_log("ctb: act list shows an enemy twice running (menu %d, preview %d rank %d targets %x):", g_btlUi->menuState,
                 pvon, pv.rank, pv.targets);
        for (int k = 0; k < n; k++) port_log(" %x", list[k]->unitBit);
        port_log("\n");
        port_ctb_dump();
        __builtin_memset(dup_seen, 0, sizeof dup_seen);
        __builtin_memcpy(dup_seen, list, sizeof(BtlUnit *) * (unsigned)n);
    }
    if (cur != scroll_cur) scroll = 0, scroll_cur = cur;
    if (scroll > n - ROWS) scroll = n - ROWS > 0 ? n - ROWS : 0;
    int shown = n - scroll < ROWS ? n - scroll : ROWS;
    int px = 400 - PAD - ROW_W - 2 * INSET, py = PAD;
    int x = px + INSET, y = py + INSET + 6; /* (6: room for the up arrow) */
    for (int i = 0; i < shown; i++, y += ROW_H + ROW_GAP) {
        int k = scroll + i;
        row(list[k], x, y);
        if (k == 0 && now_shown) frame(x, y, ROW_W, ROW_H, 0xF8F8F8);  /* (the turn now) */
        if (k == self && pvon) frame(x, y, ROW_W, ROW_H, FRAME_RGB);   /* (where its action puts the member's next turn) */
        /* (FF9's hand from the left at the turns of the unit(s) being targeted, as its own target cursor; the turn now
         * has its white frame) */
        if (pvon && g_btlUi->menuState == BTLUI_MENU_TARGET && (pv.targets & list[k]->unitBit)) {
            const SpriteDef *hand = &g_uiSprites[UI_SPRITE_HAND];
            ui_drawHand(px - hand->w + 2, y + (ROW_H - hand->h) / 2, 1);
        }
    }
    int ph = 6 + shown * (ROW_H + ROW_GAP) - ROW_GAP + 6 + 2 * INSET;
    int blink = ((u32)g_menuFrame >> 4 ^ 1) & 1; /* (the game's lists' arrows, menuConfig_drawScrollArrows) */
    ui_drawSprite(px + (ROW_W + 2 * INSET) / 2 - 4, py + 1, 1, UI_SPRITE_SCROLL_UP, scroll ? blink : 1);
    ui_drawSprite(px + (ROW_W + 2 * INSET) / 2 - 4, py + ph - 8, 1, UI_SPRITE_SCROLL_DOWN, scroll + shown < n ? blink : 1);
    RECT r = {(s16)px, (s16)py, (s16)(ROW_W + 2 * INSET), (s16)ph};
    win_drawBox(&r, 2, 2);
    return 1;
}

/* (FF9_CTB_LOG: the preview each time it changes, from ctb.c's update, on any build: the PC host draws no top screen) */
void port_ctb_preview_log(void) {
    static int logged = -2, lrank, ltargets;
    CtbPreview pv;
    BtlUnit *cur = port_ctb_current(), *list[AHEAD];
    if (!preview(cur, &pv)) { logged = -2; return; }
    int self, n = port_ctb_forecast(list, AHEAD, &pv, &self);
    if (self == logged && pv.rank == lrank && (int)pv.targets == ltargets) return;
    void port_log(const char *, ...);
    port_log("ctb: preview menu %d rank %d effect %d targets %x: next turn at %d of %d\n", g_btlUi->menuState, pv.rank, pv.effect,
             pv.targets, self, n);
    logged = self, lrank = pv.rank, ltargets = (int)pv.targets;
}
