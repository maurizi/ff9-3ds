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

/* ---- the game's window box (win_drawBox style 2: win_buildBorder's corners and edges, win_buildFill's fill), its
 * own textures, palettes and colours, with each edge and the fill laid as repeated copies of their small textures
 * instead of one sprite tiled through a texture window. In the top screen's UI list on a battle's drawn frames, the
 * tiled pieces were left out on the Old 3DS: the box flickered every fourth VBlank (captured with the agent). ---- */
#define PK_MAX 160
static u32 *pk[PK_MAX];
static int npk;
static u32 *pk_new(int words) { /* (a packet of words data words, kept in drawing order) */
    u32 *p = (u32 *)g_primPtr;
    p[0] = (u32)words << 24;
    g_primPtr = (u8 *)(p + 1 + words);
    if (npk < PK_MAX) pk[npk++] = p;
    return p;
}
static void pk_mode(u32 tpage) {
    u32 *p = pk_new(2);
    p[1] = get_mode(1, 1, tpage), p[2] = get_tw(&g_noTexWindow);
}
static void pk_tiles(int x, int y, int w, int h, int u, int v, int tw, int th, u32 rgbc, u32 clut) {
    if (tw <= 0 || th <= 0) return;
    for (int ty = 0; ty < h; ty += th)
        for (int tx = 0; tx < w; tx += tw) {
            u32 *p = pk_new(4);
            p[1] = rgbc;
            p[2] = (u32)((x + tx) & 0xFFFF) | (u32)(y + ty) << 16;
            p[3] = (u32)u | (u32)v << 8 | clut << 16;
            p[4] = (u32)(w - tx < tw ? w - tx : tw) | (u32)(h - ty < th ? h - ty : th) << 16;
        }
}
static void ff9_box(const RECT *r, int otz) {
    const int pal = CONFIG_WINDOW_COLOR(), style = 0, flag = 1;
    npk = 0;
    /* the fill, inside the border (win_drawBoxEx: 4 in) */
    u32 fclut = win_getClut(g_winFillSprite.clut, pal);
    pk_mode(g_winFillSprite.tpage);
    pk_tiles(r->x + 4, r->y + 4, r->w - 8, r->h - 8, g_winFillSprite.u, g_winFillSprite.v, g_winFillSprite.w,
             g_winFillSprite.h, GPU_RGBC(GPU_SPRT, GPU_RGB_NEUTRAL), fclut);
    /* the border: its edges (bottom and top, left and right), then its corners over them */
    u32 bclut = win_getClut(g_uiSprites[g_winCornerSprites[style][0]].uvclut >> 16, pal);
    const SpriteDef *e = &g_uiSprites[g_winVEdgeSprites[style][1]];
    pk_mode(e->tpage);
    for (int i = 0; i < 2; i++) {
        const SpriteDef *h = &g_uiSprites[g_winHEdgeSprites[style][i]];
        pk_tiles(r->x + 8, i ? r->y : r->y + r->h - 8, r->w - 16, 8, h->uvclut & 0xFF, h->uvclut >> 8 & 0xFF, h->w, 8,
                 g_winEdgeRgbc[flag], bclut);
        const SpriteDef *v = &g_uiSprites[g_winVEdgeSprites[style][i]];
        pk_tiles(i ? r->x + r->w - 8 : r->x, r->y + 8, 8, r->h - 16, v->uvclut & 0xFF, v->uvclut >> 8 & 0xFF, 8, v->h,
                 g_winEdgeRgbc[flag], bclut);
    }
    for (int i = 0; i < 4; i++) {
        const SpriteDef *c = &g_uiSprites[g_winCornerSprites[style][i]];
        u32 *p = pk_new(3);
        p[1] = g_winCornerRgbc[flag];
        p[2] = (u32)((r->x + (i & 1) * (r->w - 8)) & 0xFFFF) | (u32)(r->y + (i >> 1) * (r->h - 8)) << 16;
        p[3] = (c->uvclut & 0xFFFF) | bclut << 16;
    }
    /* (linked last to first: an ordering table's entry draws what was added to it last first) */
    for (int i = npk - 1; i >= 0; i--) addPrim(&g_ot[otz], pk[i]);
}

/* as much of the enemy's name as fits in maxw pixels, measured as the game draws it (text_measure), whole characters
 * only: a code at or past the font's extCode (or, in JP, the kanji font's codeBase) takes two bytes. Returns its width */
static int fit_name(BtlUnit *u, u8 *out, int size, int maxw) {
    const u8 *s = o0b_btl_getUnitName(u);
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
enum { ROW_W = 34, ROW_H = 34, ROW_GAP = 2, ROWS = 5, PAD = 8, INSET = 4, AHEAD = 16 };
static int scroll;          /* rows scrolled down from the turn now */
static BtlUnit *scroll_cur; /* (the turn it was scrolled in: a new turn shows the list from its top) */

/* a party member's row: the portrait's whole 32x32 face, 1:1, the card's own image (its HUD slot and key, battle_ui.c
 * draw_cards) */
static int face_row(BtlUnit *u, int x, int y) {
    int card = port_battle_card_of(u);
    Character *c = u->menu ? u->menu->chr : NULL;
    if (card < 0 || !c) return 0;
    int p = g_portraitByKind[c->info.b.kind];
    const u8 *e = port_portrait(p), *f = port_portrait_face(p);
    if (!e || !f) return 0;
    ctr_hud_image(4 + card, 0x200u | (u32)p, (const u16 *)e, f, 32, 32);
    ctr_hud_draw_top(4 + card, x + (ROW_W - 32) / 2, y + (ROW_H - 32) / 2, 32, 32, 32, 32);
    rect(x, y, ROW_W, ROW_H, 0x502818); /* (behind it: the row's dark blue) */
    return 1;
}

static void row(BtlUnit *u, int x, int y) {
    if ((u->flags & BTL_UNIT_PARTY) && face_row(u, x, y)) return;
    /* (an enemy: as much of its name as fits, in the game's own font and text (any release's: kana and kanji too),
     * on FFX's red; the letter under it) */
    u8 t[24];
    int w = fit_name(u, t, sizeof t, ROW_W - 4);
    int letter = port_ctb_enemy_letter(u), ty = letter ? y + 3 : y + (ROW_H - 14) / 2;
    text_drawBlock(x + (ROW_W - w) / 2, ty, 1, t, 0);
    if (letter) {
        u8 l[2] = {(u8)letter, 0};
        ui_drawSmallDigits(x + (ROW_W - 7) / 2 + 1, y + ROW_H - 12, 1, l, TEXT_PAL_YELLOW);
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
    if (n <= 0) return 0;
    if (cur != scroll_cur) scroll = 0, scroll_cur = cur;
    if (scroll > n - ROWS) scroll = n - ROWS > 0 ? n - ROWS : 0;
    int shown = n - scroll < ROWS ? n - scroll : ROWS;
    int px = 400 - PAD - ROW_W - 2 * INSET, py = PAD;
    int x = px + INSET, y = py + INSET + 6; /* (6: room for the up arrow) */
    for (int i = 0; i < shown; i++, y += ROW_H + ROW_GAP) {
        int k = scroll + i;
        row(list[k], x, y);
        if (k == 0 && cur) frame(x, y, ROW_W, ROW_H, 0xF8F8F8);        /* (the turn now) */
        if (k == self && pvon) frame(x, y, ROW_W, ROW_H, FRAME_RGB);   /* (where its action puts the member's next turn) */
    }
    int ph = 6 + shown * (ROW_H + ROW_GAP) - ROW_GAP + 6 + 2 * INSET;
    int blink = ((u32)g_menuFrame >> 4 ^ 1) & 1; /* (the game's lists' arrows, menuConfig_drawScrollArrows) */
    ui_drawSprite(px + (ROW_W + 2 * INSET) / 2 - 4, py + 1, 1, UI_SPRITE_SCROLL_UP, scroll ? blink : 1);
    ui_drawSprite(px + (ROW_W + 2 * INSET) / 2 - 4, py + ph - 8, 1, UI_SPRITE_SCROLL_DOWN, scroll + shown < n ? blink : 1);
    RECT r = {(s16)px, (s16)py, (s16)(ROW_W + 2 * INSET), (s16)ph};
    ff9_box(&r, 2);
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
