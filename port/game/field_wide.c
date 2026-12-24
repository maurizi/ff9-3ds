/* Fields drawn 400x240 (TOP SCREEN: WIDE; docs/widescreen.md).
 *
 * The frame is the PS1's 320x224 with 40 columns and 8 lines more each side. Three things in ovl_0a assume 320x224:
 * - the camera's scroll limits (BgCamera.scrollMin/Max, centre values for a half-width of 160): pulled in by 40 (8),
 *   so the wide view at a limit shows what the PS1's showed there and no more; a camera whose range is narrower than
 *   that is held at its middle;
 * - the plain layers' tile cull (fldbg_drawOverlay: x -15..319, y -15..223): widened by config/patches.txt with
 *   port_fldwide_x/y;
 * - what lies past the background: the margins outside the visible layers' extent are masked black (actors walking
 *   past the background's edge stayed off the PS1's screen), and outside a darkness layer's (every tile subtracting,
 *   over the whole PS1 screen: field 50's before the candle).
 * With wide off the limits are put back as the game set them and nothing is added.
 */
#include "psyq_port.h"
#include "ovl_0a.h"
#include <stdint.h>

int port_setting_get(int k);
#include "psx_mem.h"

int port_fldwide_x, port_fldwide_y; /* (the tile cull's widening: 40, 8 while wide, else 0) */

#define WIDE_X 40
#define WIDE_Y 8
#define CAMS 16
#define OVLS 160

/* per camera of the loaded background: the limits as the game set them, and as written while wide */
typedef struct { s16 ps1[4], adj[4], prev_ps1[4], prev_adj[4]; u8 known; } CamLimits;
static CamLimits cams[CAMS];
static int cam_count;
static u32 loaded; /* (the background loaded: its place, field and layout) */
/* per layer: its tiles' extent relative to the layer's position, and whether every tile of it subtracts (a darkness
 * over the scene: field 50's, before the candle) (computed once per background) */
static struct { s16 x0, y0, x1, y1; u8 dark; } ovl_ext[OVLS];
static u8 ovl_ext_done[OVLS];

static int wide_now(void) {
    return port_setting_get(1) == 2 && g_gameState && g_gameState->mode == GS_MODE_FIELD;
}

static BgCamera *cam_ptr(BgFile *h, int c) { return (BgCamera *)((u8 *)h + h->cameraOffset) + c; }

/* the PS1's limits on one axis made the wide view's; unlimited (fldbg_disableScrollLimits) is left so */
static void adjust_axis(s16 lo, s16 hi, int by, s16 *alo, s16 *ahi) {
    if (lo <= -0x7000 || hi >= 0x7000 || lo > hi) { *alo = lo, *ahi = hi; return; }
    int a = lo + by, b = hi - by;
    if (a > b) a = b = (lo + hi) / 2;
    *alo = (s16)a, *ahi = (s16)b;
}

static void sync_camera(BgCamera *cam, CamLimits *r, int wide) {
    s16 *v = &cam->scrollMinX; /* (scrollMinX, scrollMaxX, scrollMinY, scrollMaxY) */
    int same = r->known, i;
    for (i = 0; i < 4; ++i)
        if (v[i] != (wide ? r->adj[i] : r->ps1[i])) same = 0;
    if (same) return;
    if (r->known) {
        int was_adj = 1, was_prev = 1;
        for (i = 0; i < 4; ++i) {
            if (v[i] != r->adj[i]) was_adj = 0;
            if (v[i] != r->prev_adj[i]) was_prev = 0;
        }
        if (was_adj) { /* (wide went off: the game's own back) */
            if (!wide) for (i = 0; i < 4; ++i) v[i] = r->ps1[i];
            return;
        }
        if (was_prev) /* (fldbg_enableScrollLimits put back what it saved while wide: that camera's earlier pair) */
            for (i = 0; i < 4; ++i) v[i] = r->prev_ps1[i];
        for (i = 0; i < 4; ++i) r->prev_ps1[i] = r->ps1[i], r->prev_adj[i] = r->adj[i];
    }
    /* (the game set new limits: fldbg_setScrollLimits, a load, or wide just came on) */
    for (i = 0; i < 4; ++i) r->ps1[i] = v[i];
    adjust_axis(r->ps1[0], r->ps1[1], WIDE_X, &r->adj[0], &r->adj[1]);
    adjust_axis(r->ps1[2], r->ps1[3], WIDE_Y, &r->adj[2], &r->adj[3]);
    if (!r->known) for (i = 0; i < 4; ++i) r->prev_ps1[i] = r->ps1[i], r->prev_adj[i] = r->adj[i];
    r->known = 1;
    if (wide) for (i = 0; i < 4; ++i) v[i] = r->adj[i];
}

/* each field frame, before the game's background is drawn (field_bg.c o0a_fldbg_draw) */
void port_field_wide_sync(void) {
    BgFile *h = g_fieldBgData;
    const int wide = wide_now();
    port_fldwide_x = wide ? WIDE_X : 0;
    port_fldwide_y = wide ? WIDE_Y : 0;
    if (!h) return;
    const int field = g_gameState && g_gameState->gameData ? g_gameState->gameData->fieldId : 0;
    const u32 id = (u32)(uintptr_t)h ^ (u32)field << 16 ^ (u32)h->overlayCount << 4 ^ (u32)h->cameraOffset << 8 ^
                   (u32)h->orgX << 20 ^ (u32)h->orgY;
    if (id != loaded) { /* (another background: its limits are the file's) */
        loaded = id;
        for (int c = 0; c < CAMS; ++c) cams[c].known = 0;
        for (int j = 0; j < OVLS; ++j) ovl_ext_done[j] = 0;
        cam_count = *(const u16 *)((const u8 *)h + 0xA); /* (the file's camera count) */
        if (cam_count < 1 || cam_count > CAMS) cam_count = 1;
        if (!wide) return;
    }
    for (int c = 0; c < cam_count; ++c)
        if (wide || cams[c].known) sync_camera(cam_ptr(h, c), &cams[c], wide);
}

/* the layer's tiles' extent from its position, once per background */
static void layer_extent(const BgFile *h, const BgOverlay *o, int j) {
    if (ovl_ext_done[j]) return;
    const BgPos *pos = (const BgPos *)((const u8 *)h + o->posOffset);
    int x0 = 0x7FFF, y0 = 0x7FFF, x1 = -0x8000, y1 = -0x8000;
    for (int i = 0; i < o->tileCount; ++i) {
        const int x = pos[i].x, y = pos[i].y;
        if (x < x0) x0 = x;
        if (y < y0) y0 = y;
        if (x + 16 > x1) x1 = x + 16;
        if (y + 16 > y1) y1 = y + 16;
    }
    ovl_ext[j].x0 = x0, ovl_ext[j].y0 = y0, ovl_ext[j].x1 = x1, ovl_ext[j].y1 = y1;
    const BgTile *t = (const BgTile *)((const u8 *)h + o->tileOffset);
    int dark = o->tileCount >= 16;
    for (int i = 0; i < o->tileCount && dark; ++i) dark = t[i].trans && t[i].abr == 2;
    ovl_ext[j].dark = (u8)dark;
    ovl_ext_done[j] = 1;
}

static int shown_x0 = -WIDE_X, shown_x1 = SCREEN_W + WIDE_X; /* (the mask's this frame: the columns it leaves shown) */
static int inner_x1 = SCREEN_W + WIDE_X; /* (and the furthest in its right edge comes as the camera moves: below) */
/* the right edge of the field's picture in the PS1 frame's columns at its innermost, wherever the camera goes within
 * its limits (320 + WIDE_X with no mask): field_hud.c's SAVING, kept on the picture and off a black margin, and still
 * while the view scrolls under it */
int port_wide_shown_right(void) { return port_fldwide_x && g_fieldBgData ? inner_x1 : SCREEN_W + WIDE_X; }
/* A script's camera pan (EVT_OP_BG_SCROLL_TO): fldbg_scrollTo takes its target as given, no scroll limits, and a
 * scene's scripts park the camera anywhere in the PS1's range: field 54's Ruby scene at x 256 of 160..272, where the
 * wide view's right 24 columns lay past the background's art, masked black (the user's video). While wide, a target
 * within the camera's PS1 limits is held within the wide view's (pulled in by 40, 8): the PS1's 320x224 of it still
 * all on screen, the margins on art. A target outside the PS1's limits (a scene that lifted them) is left as given. */
void port_wide_scroll_to(int *x, int *y) {
    if (!port_fldwide_x || !g_fieldBgData) return;
    const int c = g_fieldBgState.cameraId;
    if (c < 0 || c >= cam_count || !cams[c].known) return;
    const s16 *p = cams[c].ps1, *a = cams[c].adj;
    s16 tx = (s16)*x, ty = (s16)*y;
    if (p[0] > -0x7000 && p[1] < 0x7000 && tx >= p[0] && tx <= p[1]) *x = tx < a[0] ? a[0] : tx > a[1] ? a[1] : tx;
    if (p[2] > -0x7000 && p[3] < 0x7000 && ty >= p[2] && ty <= p[3]) *y = ty < a[2] ? a[2] : ty > a[3] ? a[3] : ty;
}

/* the margins outside the background, or outside what the PS1 could show, masked: black tiles at the front of the scene's OT (under the fade's, which
 * has its own), never inside the PS1's 320x224 (in PSX_PORT_PACKETS: the walk's links reach it) */
typedef struct { u32 masks[2][4][4], bars[2][2][4]; } PortPackets; /* (and the walk-ins' bars, below) */
_Static_assert(sizeof(PortPackets) <= PSX_PORT_PACKETS_SIZE, "port packets");
void port_field_wide_mask(void) {
    if (!port_fldwide_x || !g_fieldBgData) return;
    u32 (*masks)[4][4] = ((PortPackets *)PSX_PORT_PACKETS)->masks;
    const BgFile *h = g_fieldBgData;
    const BgOverlay *o = (const BgOverlay *)((const u8 *)h + h->overlayOffset);
    const int buf = *g_fieldBgCtx.bufIndex;
    int x0 = 0x7FFF, y0 = 0x7FFF, x1 = -0x8000, y1 = -0x8000;
    int dx0 = -0x8000, dy0 = -0x8000, dx1 = 0x7FFF, dy1 = 0x7FFF; /* (a darkness layer's, over the PS1's screen) */
    /* (and the right edge at the camera's scroll limits, the wide ones: while it follows the player it goes anywhere
     * within them, and a script's pan within the PS1's is held there, port_wide_scroll_to. A plain layer moves left
     * as the camera goes right, a parallax one less (fldbg_updateOverlays: its x moved by scrollX/256 of the scroll);
     * a script's pan goes to its target, and a camera not following, or held where a pan left it, stays where it is) */
    const int c = g_fieldBgState.cameraId, sx = g_fieldBgState.scroll.x, scroll = g_fieldBgState.flags & FLDBG_SCROLL_MODE;
    const int follows = (g_fieldBgState.flags & FLDBG_FOLLOW) && (scroll == 0 || scroll == FLDBG_SCROLL_TO_PLAYER) &&
                        c < cam_count && cams[c].known && cams[c].adj[0] > -0x7000 && cams[c].adj[1] < 0x7000;
    const int pan = scroll == FLDBG_SCROLL_START || scroll == FLDBG_SCROLL_RUN;
    const int at[2] = {follows ? cams[c].adj[0] : sx, follows ? cams[c].adj[1] : pan ? g_fieldBgState.scrollToX : sx};
    int at_x1[2] = {-0x8000, -0x8000};
    for (int j = 0; j < h->overlayCount && j < OVLS; ++j) {
        if (!(o[j].flags & FLDBG_OVL_VISIBLE) || (o[j].flags & (FLDBG_OVL_LOOP | FLDBG_OVL_SKEW_LOOP | FLDBG_OVL_SCREEN)) ||
            o[j].cameraId != g_fieldBgState.cameraId || !o[j].tileCount)
            continue;
        layer_extent(h, &o[j], j);
        const int lx = (s16)o[j].screenX, ly = (s16)o[j].screenY; /* (fldbg_drawOverlay's x, y this frame) */
        if (ovl_ext[j].dark && lx + ovl_ext[j].x0 <= 0 && ly + ovl_ext[j].y0 <= 0 && lx + ovl_ext[j].x1 >= SCREEN_W &&
            ly + ovl_ext[j].y1 >= SCREEN_H) {
            /* (a darkness the game moves with the light it leaves (field 50, Zidane before the candle), sized to
             * cover the PS1's screen wherever it goes: wide, past its edge lay the room unlit. Its edge is dark: the
             * margins past it masked as the rest) */
            if (lx + ovl_ext[j].x0 > dx0) dx0 = lx + ovl_ext[j].x0;
            if (ly + ovl_ext[j].y0 > dy0) dy0 = ly + ovl_ext[j].y0;
            if (lx + ovl_ext[j].x1 < dx1) dx1 = lx + ovl_ext[j].x1;
            if (ly + ovl_ext[j].y1 < dy1) dy1 = ly + ovl_ext[j].y1;
        }
        if (lx + ovl_ext[j].x0 < x0) x0 = lx + ovl_ext[j].x0;
        if (ly + ovl_ext[j].y0 < y0) y0 = ly + ovl_ext[j].y0;
        if (lx + ovl_ext[j].x1 > x1) x1 = lx + ovl_ext[j].x1;
        if (ly + ovl_ext[j].y1 > y1) y1 = ly + ovl_ext[j].y1;
        const int rate = (o[j].flags & FLDBG_OVL_PARALLAX) && o[j].scrollX != FLDBG_OVL_NO_SCROLL ? o[j].scrollX - 256 : -256;
        for (int k = 0; k < 2; ++k) {
            const int e = lx + ovl_ext[j].x1 + rate * (at[k] - sx) / 256;
            if (e > at_x1[k]) at_x1[k] = e;
        }
    }
    if (x0 > x1) return; /* (no plain layer: nothing to go by) */
    /* and what the PS1 could show at some scroll within the camera's limits as the game set them (a layer parked
     * where no scroll reaches, as the forest's title in field 250's top rows, stays hidden) */
    if (c < cam_count && cams[c].known) {
        const s16 *v = cams[c].ps1; /* (scroll: the view's centre; a scroll s at x 160) */
        const int sy = g_fieldBgState.scroll.y;
        if (v[0] > -0x7000 && v[1] < 0x7000) {
            if (v[0] - sx > x0) x0 = v[0] - sx;
            if (v[1] - sx + SCREEN_W < x1) x1 = v[1] - sx + SCREEN_W;
            for (int k = 0; k < 2; ++k)
                if (v[1] - at[k] + SCREEN_W < at_x1[k]) at_x1[k] = v[1] - at[k] + SCREEN_W;
        }
        if (v[2] > -0x7000 && v[3] < 0x7000) {
            if (v[2] - sy > y0) y0 = v[2] - sy;
            if (v[3] - sy + SCREEN_H < y1) y1 = v[3] - sy + SCREEN_H;
        }
    }
    if (dx0 > x0) x0 = dx0;
    if (dy0 > y0) y0 = dy0;
    if (dx1 < x1) x1 = dx1;
    if (dy1 < y1) y1 = dy1;
    const int L = -WIDE_X, T = -WIDE_Y, R = SCREEN_W + WIDE_X, B = SCREEN_H + WIDE_Y;
    int in = x1; /* (the innermost of now and either limit: each layer's edge goes straight with the scroll) */
    for (int k = 0; k < 2; ++k) {
        const int e = at_x1[k] < dx1 ? at_x1[k] : dx1;
        if (e < in) in = e;
    }
    inner_x1 = in > R ? R : in < SCREEN_W ? SCREEN_W : in;
    if (x0 < L) x0 = L;
    if (y0 < T) y0 = T;
    if (x1 > R) x1 = R;
    if (y1 > B) y1 = B;
    if (x0 > 0) x0 = 0;
    if (y0 > 0) y0 = 0;
    if (x1 < SCREEN_W) x1 = SCREEN_W;
    if (y1 < SCREEN_H) y1 = SCREEN_H;
    shown_x0 = x0, shown_x1 = x1; /* (actor_log: what the margins show) */
    /* left, right (full height), top, bottom (between them) */
    const int r[4][4] = {{L, T, x0 - L, B - T}, {x1, T, R - x1, B - T}, {x0, T, x1 - x0, y0 - T}, {x0, y1, x1 - x0, B - y1}};
    u32 *ot = g_fieldBgCtx.ot[buf];
    for (int k = 0; k < 4; ++k) {
        if (r[k][2] <= 0 || r[k][3] <= 0) continue;
        u32 *p = masks[buf][k];
        p[0] = 3u << 24;
        p[1] = 0x60000000u; /* (a TILE, black) */
        p[2] = (u32)(r[k][0] & 0xFFFF) | (u32)(r[k][1] & 0xFFFF) << 16;
        p[3] = (u32)r[k][2] | (u32)r[k][3] << 16;
        addPrim(ot, p);
    }
}

/* ---- Memoria's widescreen fixes -------------------------------------------------------------------------------
 * The PS1's screen edge hid actors the scripts place, show or walk just past it: wide, some are seen too soon, or stop
 * in view. Memoria (Albeoris/Memoria) fixed them scene by scene, from play; its fixes as data (its
 * Assembly-CSharp/Global/Event/Engine/EventEngine.DoEventCode.cs and Field/Map/NarrowMapList.cs), applied while wide:
 * - scenes seen 4:3 as a whole (both margins black);
 * - actors' start positions (event ops 0x1D, 0xBF) and walk targets (0x23, 0xA2) moved further out, and two walks'
 *   actors hidden once at the edge;
 * - field 103's square: its NPCs not hidden when off the PS1's screen (0x93; they would vanish in view).
 * Keyed by field, story counter (global var h[0]), map index (h[1]) and the object's script (EvtObject.scriptIdx,
 * Memoria's sid). Memoria's ultrawide-only ones (wider than 400) are left out. The hooks: config/patches.txt. */
#define ANY (-5)
void port_log(const char *fmt, ...);
#define STORY ((int)g_evtGlobalVars.h[0])
/* FF9_WIDE_NOFIX=1 (host, tools/wide_scenes.py): Memoria's fixes off, to see each scene without them */
static int nofix(void) {
    static int v = -1;
    if (v < 0) { char *getenv(const char *); const char *e = getenv("FF9_WIDE_NOFIX"); v = e && *e == '1'; }
    return v;
}
static int fixes_on(void) { return wide_now() && !nofix(); }
static int field_id(void) { return g_gameState && g_gameState->gameData ? g_gameState->gameData->fieldId : -1; }

static const s16 narrow_scenes[][3] = { /* field, map index, story counter (NarrowMapList.RestrictedWidthScenesList) */
    /* (where actors stand in these margins unfixed: tools/wide_scenes.py's counts) */
    {150, 325, ANY},    /* Zidane infiltrates Alexandria Castle */
    {352, 3, ANY},      /* arrival at Dali: Vivi seen before he sleeps */
    {1602, 16, ANY},    /* Madain Sari at night, Vivi, Zidane and Eiko eavesdropping */
    {1807, ANY, 8500},  /* Cid and the others arrive at Alexandria's attack */
    {2707, -1, ANY},    /* Pandemonium, "you're not alone" */
    /* (movie backgrounds, 320 wide: the scene round the movie too) */
    {254, 26, ANY},     /* Evil Forest */
    {1554, ANY, 6300}, {1554, ANY, 6305}, /* roots */
    {2007, ANY, 8340}, {2007, ANY, 8400}, /* Alexandria Castle changing */
    {2905, ANY, 11620}, /* Memoria's pink castle */
    /* Memoria's others left out, seen fine at 400 (no actor in these margins, nothing else amiss): 615 (Lindblum
     * tower), 1652 (Iifa's entrance; Memoria's trouble there was its own 3D offset), 1807 at 8600, 2404 (Baku on the
     * docks), 2705, 2706, 2708, 2711 (Pandemonium) */
};
static int narrow_scene(void) {
    const int field = field_id(), idx = (s16)g_evtGlobalVars.h[1], ctr = STORY;
    for (unsigned i = 0; i < sizeof narrow_scenes / sizeof narrow_scenes[0]; i++)
        if (narrow_scenes[i][0] == field && (narrow_scenes[i][1] == ANY || narrow_scenes[i][1] == idx) &&
            (narrow_scenes[i][2] == ANY || narrow_scenes[i][2] == ctr))
            return 1;
    return 0;
}

/* start positions: field, story, script, x, z -> new x, z. Each tried at 400 columns (tools/wide_scenes.py: the actor's
 * frames where only the wide view sees it, unfixed and fixed); Memoria's for fields 1811 (Vivi), 1901 (Gilgamesh) and
 * 2651 (Mikoto) left out: there the actor never stands in these margins unfixed (in 2651 its new place walked it
 * through the right one) */
static const s16 start_fix[][7] = {
    {1816, 7200, 18, -2390, 856, -2890, 856},     /* the dock: Beatrix visible too soon */
    {2105, 8800, 14, -831, 358, -1031, 158},      /* Baku and Marcus visible too soon */
    {2105, 8800, 25, -714, -190, -914, -390},
    {2173, 9050, 6, -1705, 177, -2700, 1400},     /* Quina ashore ATE: the guard seen too soon */
    {2211, 9200, 5, -465, -5796, -200, -5796},    /* Kuja's ATE: Zorn and Thorn */
    {2211, 9200, 6, -465, -5796, 0, -5796},
    {2600, 10700, 8, 1173, -1685, 1173, -2285},   /* Dagger appears in frame (Memoria -1985: her head still in view at 400) */
};
void port_wide_pos(const EvtObject *o, s32 *x, s32 *z) {
    if (!fixes_on() || !o) return; /* (not port_fldwide_x: a field's setup runs before its first draw) */
    const int field = field_id(), story = STORY;
    for (unsigned i = 0; i < sizeof start_fix / sizeof start_fix[0]; i++) {
        const s16 *f = start_fix[i];
        if (f[0] == field && f[1] == story && f[2] == o->scriptIdx && f[3] == *x && f[4] == *z) {
            port_log("wide: field %d, script %d placed at %d,%d (was %d,%d)\n", field, o->scriptIdx, f[5], f[6], f[3], f[4]);
            *x = f[5], *z = f[6];
            return;
        }
    }
}

/* walk targets (op 0x23): field, story (ANY), script (ANY), x, z (ANY) -> new x, z; hide: past this x (0 none, the
 * sign the side) the actor is hidden (flags 0-5 = 14, as op 0x93 with 14). Memoria's for field 1901's ATE left out: at
 * 400 its chase never reaches the margins */
static const s16 walk_fix[][9] = {
    {1815, 7070, ANY, -2312, -245, -3000, -245, 0, 0}, /* Steiner visible on the dock */
    {1861, ANY, 24, 137, 420, -550, 800, 0, 0},        /* Eiko in the pub: not going far enough */
    {2173, 9050, 4, -2612, 1558, -3900, 2558, -3500, 0}, /* Quina ashore ATE: the guards not leaving the scene */
    {2173, 9050, 5, -2612, 1558, -3900, 2558, -3500, 0},
    {2173, 9050, 6, -2612, 1558, -3900, 2558, -3500, 0},
};
void port_wide_walk(EvtObject *o, s32 *x, s32 *z) {
    if (!fixes_on() || !o) return; /* (not port_fldwide_x: a field's setup runs before its first draw) */
    const int field = field_id(), story = STORY;
    for (unsigned i = 0; i < sizeof walk_fix / sizeof walk_fix[0]; i++) {
        const s16 *f = walk_fix[i];
        if (f[0] != field || (f[1] != ANY && f[1] != story) || (f[2] != ANY && f[2] != o->scriptIdx) || f[3] != *x ||
            (f[4] != ANY && f[4] != *z))
            continue;
        static const void *logged[8]; /* (the op repeats each frame until there: logged once an actor) */
        int seen = 0;
        for (int k = 0; k < 8; k++) seen |= logged[k] == o;
        if (!seen) {
            for (int k = 7; k > 0; k--) logged[k] = logged[k - 1];
            logged[0] = o;
            port_log("wide: field %d, script %d walks to %d (was %d)\n", field, o->scriptIdx, f[5], f[3]);
        }
        *x = f[5];
        if (f[6] != ANY) *z = f[6];
        if ((f[7] > 0 && o->pos.vx > f[7]) || (f[7] < 0 && o->pos.vx < f[7]))
            o->flags = (o->flags & ~EVT_OBJ_SCRIPT_BITS) | 14; /* (hidden: still in view at the edge) */
        return;
    }
}
/* walk targets in 3D (op 0xA2): Quina runs to eat the Moogle (field 1550) */
void port_wide_walk3(const EvtObject *o, s32 *x) {
    if (!fixes_on() || !o || field_id() != 1550) return;
    if ((o->scriptIdx == 18 && *x == 1798) || (o->scriptIdx == 2 && *x == 1797)) {
        static const void *logged;
        if (logged != o) port_log("wide: field 1550, script %d walks to 2800 (was %d)\n", o->scriptIdx, (int)*x), logged = o;
        *x = 2800;
    }
}
/* object flags (op 0x93): field 103's square hides its NPCs (uids 6-17: the jump rope among them) while they are off
 * the PS1's screen (the script sets flags 14 again and again); wide, they would vanish in view. Each time, one standing
 * where the wide view sees it (a body some 16 wide each side, 80 tall) keeps the flags it was shown with; one past even
 * the wide view is hidden as the game hides it (kept shown everywhere, the square drew all of its crowd every frame:
 * twice the model groups of the PS1's, a fifth of an Old 3DS's frame) */
int port_wide_flags_saved;
static int actor_screen(const EvtObject *a, int *sx, int *sy); /* (below) */
static u8 shown_flags[32], shown_known[32]; /* (each NPC's flags when the script last showed it) */
int port_wide_cflag(const EvtObject *o, int flags) {
    if (!fixes_on() || field_id() != 103 || !o || o->uid < 6 || o->uid > 17) return flags;
    if (flags != 14) { shown_flags[o->uid] = (u8)flags, shown_known[o->uid] = 1; return flags; }
    int sx, sy;
    if (!actor_screen(o, &sx, &sy) || sx + 16 <= -WIDE_X || sx - 16 >= SCREEN_W + WIDE_X || sy <= -WIDE_Y || sy - 80 >= SCREEN_H + WIDE_Y)
        return flags; /* (out of the wide view too: hidden, as the PS1 hides it) */
    return shown_known[o->uid] ? shown_flags[o->uid] : port_wide_flags_saved;
}

/* ---- the bars: a listed scene's margins black -------------------------------------------------------------------- */
static int bar_w[2]; /* (each side's width, 0-40: on at once, sliding out over five frames) */
static void bars_draw(void) {
    const int buf = *g_fieldBgCtx.bufIndex;
    u32 *ot = g_fieldBgCtx.ot[buf];
    for (int s = 0; s < 2; s++) {
        if (!bar_w[s]) continue;
        u32 *p = ((PortPackets *)PSX_PORT_PACKETS)->bars[buf][s];
        const int x = s ? SCREEN_W + WIDE_X - bar_w[s] : -WIDE_X;
        p[0] = 3u << 24;
        p[1] = 0x60000000u;
        p[2] = (u32)(x & 0xFFFF) | (u32)(-WIDE_Y & 0xFFFF) << 16;
        p[3] = (u32)bar_w[s] | (u32)(SCREEN_H + 2 * WIDE_Y) << 16;
        addPrim(ot, p);
    }
}
/* an actor's feet on the PS1's screen, as fld_drawModels projects them: 0 behind the camera */
static int actor_screen(const EvtObject *a, int *sx, int *sy) {
    if (!g_fieldBgData) return 0;
    const MATRIX *m = &g_gameState->gameData->viewMatrix;
    const BgCamera *cam = cam_ptr(g_fieldBgData, g_fieldBgState.cameraId);
    const int64_t vx = a->pos.vx, vy = a->pos.vy, vz = a->pos.vz;
    const int64_t X = ((m->m[0][0] * vx + m->m[0][1] * vy + m->m[0][2] * vz) >> 12) + m->t[0];
    const int64_t Y = ((m->m[1][0] * vx + m->m[1][1] * vy + m->m[1][2] * vz) >> 12) + m->t[1];
    const int64_t Z = ((m->m[2][0] * vx + m->m[2][1] * vy + m->m[2][2] * vz) >> 12) + m->t[2];
    if (Z <= 0) return 0;
    const int64_t H = *g_fieldBgState.projDist;
    *sx = (s16)cam->centerX + g_fieldBgState.geomOffsetX + (int)(X * H / Z);
    *sy = (s16)cam->centerY + g_fieldBgState.geomOffsetY + (int)(Y * H / Z);
    return 1;
}
/* FF9_WIDE_ACTORLOG=1 (host, tools/wide_scenes.py): each field frame, every actor standing where only the wide view
 * sees it (its feet projected as fld_drawModels projects them; a body some 16 wide each side, 80 tall) logged */
static void actor_log(void) {
    static int on = -1;
    if (on < 0) { char *getenv(const char *); const char *e = getenv("FF9_WIDE_ACTORLOG"); on = e && *e == '1'; }
    if (!on || (g_gameState->gameData->flags & GD_HIDE_MODELS)) return;
    for (EvtListNode *n = evt_getObjectList(); n; n = n->next) {
        const EvtObject *a = n->obj;
        if (a->kind != EVT_KIND_ACTOR || a->state != EVT_STATE_RUNNING || !(a->flags & EVT_OBJ_ENABLED)) continue;
        int sx, sy;
        if (!actor_screen(a, &sx, &sy)) continue;
        if (sy <= -WIDE_Y || sy - 80 >= SCREEN_H + WIDE_Y) continue;
        const int side = sx + 16 < 0 && sx + 16 > -WIDE_X ? -1 : sx - 16 >= SCREEN_W && sx - 16 < SCREEN_W + WIDE_X ? 1 : 0;
        if (side < 0 && (sx + 16 <= shown_x0 || bar_w[0] == WIDE_X)) continue; /* (under the mask or a scene's bar) */
        if (side > 0 && (sx - 16 >= shown_x1 || bar_w[1] == WIDE_X)) continue;
        if (side) port_log("wide-actor field %d sid %d uid %d side %d at %d,%d\n", field_id(), a->scriptIdx, a->uid, side, sx, sy);
    }
}
/* each field frame, after the background is drawn (field_bg.c) */
void port_field_wide_actors(void) {
    if (!port_fldwide_x || !g_fieldBgData) { bar_w[0] = bar_w[1] = 0; return; }
    actor_log();
    const int on = !nofix() && narrow_scene();
    static int was;
    if (on != was) port_log("wide: field %d, scene %s 4:3\n", field_id(), on ? "seen" : "no longer"), was = on;
    for (int s = 0; s < 2; s++) bar_w[s] = on ? WIDE_X : bar_w[s] > 8 ? bar_w[s] - 8 : 0;
    bars_draw();
}
