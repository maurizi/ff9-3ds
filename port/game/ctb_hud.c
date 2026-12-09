/* Turn-based battles' Act List (docs/ctb.md §7): a strip of the coming turns down the top screen's right margin, beside
 * the battle's picture. The unit whose turn it is at the top, then the next ones from ctb.c's counters. Party members
 * are their portraits (the cards' own images), enemies plain tiles with their name's first letters and, when several
 * share a name, a letter (A, B...: the same as on the bottom screen's target buttons, battle_ui.c). While a party
 * member chooses, the slot of their own next turn is framed and moves with the command, spell, item or target
 * highlighted: its rank, and Haste, Slow or Stop on the targets' turns. Drawn into the top screen's UI list
 * (field_hud.c top_draw), at the screen plane. */
#define M2CTX
#include "ovl_0b.h"
#include "port_settings.h"
#include "psx_display.h"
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

#define SLOTS 8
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

/* the enemy's name as the small font's capitals: its first n letters (game text: 0x10 A .. 0x29 Z, 0x30 a .. 0x49 z,
 * 0 .. 9 digits; anything else ends it) */
static void short_name(BtlUnit *u, u8 *out, int n) {
    const u8 *s = o0b_btl_getUnitName(u);
    int k = 0;
    for (int i = 0; i < 32 && k < n && s[i] != TEXT_END; i++) {
        int c = s[i];
        if (c >= 0x10 && c <= 0x29) out[k++] = (u8)('A' + c - 0x10);
        else if (c >= 0x30 && c <= 0x49) out[k++] = (u8)('A' + c - 0x30);
        else if (c <= 9) out[k++] = (u8)('0' + c);
        else if (k) break;
    }
    out[k] = 0;
}

static void tile(BtlUnit *u, int x, int y, int sz) {
    if (u->flags & BTL_UNIT_PARTY) {
        int card = port_battle_card_of(u);
        Character *c = u->menu ? u->menu->chr : NULL;
        if (card >= 0 && c) {
            int p = g_portraitByKind[c->info.b.kind];
            const u8 *e = port_portrait(p);
            if (e) { /* (the card's own image: its slot and key, battle_ui.c draw_cards) */
                ctr_hud_image(4 + card, 0x200u | (u32)p, (const u16 *)e, port_portrait_face(p), 32, 32);
                ctr_hud_draw_top(4 + card, x, y, 32, 32, sz, sz);
                return;
            }
        }
    }
    /* (an FFX-style tile: dark, a thin light edge, the name's first letters, the letter under them) */
    int letter = port_ctb_enemy_letter(u);
    u8 name[8];
    short_name(u, name, sz >= 30 ? 4 : 3);
    int w = 0;
    for (u8 *q = name; *q; q++) w += 7;
    int ty = letter ? y + sz / 2 - 9 : y + (sz - 8) / 2;
    ui_drawSmallDigits(x + (sz - w) / 2 + 1, ty, 1, name, TEXT_PAL_WHITE);
    if (letter) {
        u8 l[2] = {(u8)letter, 0};
        ui_drawSmallDigits(x + (sz - 7) / 2 + 1, ty + 10, 1, l, TEXT_PAL_YELLOW);
    }
    rect(x, y, sz, 1, 0x907860), rect(x, y + sz - 1, sz, 1, 0x907860);
    rect(x, y + 1, 1, sz - 2, 0x907860), rect(x + sz - 1, y + 1, 1, sz - 2, 0x907860);
    rect(x + 1, y + 1, sz - 2, sz - 2, 0x402010);
}

int port_ctb_strip_top(void) {
    if (!port_ctb_on || g_gameState->mode != GS_MODE_BATTLE) return 0;
    Battle *b = g_gameState->gameData->ctx.battle;
    if (!b || b->phase != BTL_PHASE_COMBAT || !g_btluiState.enabled) return 0;
    /* the margin right of the picture: its width scaled as render.c top_scale (to the 240 lines, or 1:1 with SHARP) */
    PsxDisplayInfo d;
    psx_gpu_display_info(&d);
    int fw = d.w ? d.w : 320, fh = d.h ? d.h : 240;
    int dw = port_setting_get(SET_SHARP) ? fw : fw * 240 / fh > 400 ? 400 : fw * 240 / fh;
    int x0 = (400 + dw + 1) / 2, mw = 400 - x0;
    if (mw < 20) return 0;
    int sz = mw - 4 > 32 ? 32 : mw - 4, x = x0 + (mw - sz) / 2;
    BtlUnit *list[SLOTS];
    CtbPreview pv;
    BtlUnit *cur = port_ctb_current();
    int pvon = preview(cur, &pv), self;
    int n = port_ctb_forecast(list, SLOTS, pvon ? &pv : NULL, &self);
    int y = 6;
    for (int i = 0; i < n && y + sz <= 236; i++) {
        tile(list[i], x, y, sz);
        if (i == 0 && cur) frame(x, y, sz, sz, 0xF8F8F8); /* (the turn now) */
        if (i == self && pvon) frame(x, y, sz, sz, FRAME_RGB); /* (where its action puts the member's next turn) */
        y += sz + (i == 0 ? 8 : 4);
    }
    return n > 0;
}

/* (FF9_CTB_LOG: the preview each time it changes, from ctb.c's update, on any build: the PC host draws no top screen) */
void port_ctb_preview_log(void) {
    static int logged = -2, lrank, ltargets;
    CtbPreview pv;
    BtlUnit *cur = port_ctb_current(), *list[SLOTS];
    if (!preview(cur, &pv)) { logged = -2; return; }
    int self, n = port_ctb_forecast(list, SLOTS, &pv, &self);
    if (self == logged && pv.rank == lrank && (int)pv.targets == ltargets) return;
    void port_log(const char *, ...);
    port_log("ctb: preview menu %d rank %d effect %d targets %x: next turn at %d of %d\n", g_btlUi->menuState, pv.rank, pv.effect,
             pv.targets, self, n);
    logged = self, lrank = pv.rank, ltargets = (int)pv.targets;
}
