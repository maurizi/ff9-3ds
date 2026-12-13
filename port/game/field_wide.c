/* Fields drawn 400x240 (TOP SCREEN: WIDE; docs/widescreen.md).
 *
 * The frame is the PS1's 320x224 with 40 columns and 8 lines more each side. Three things in ovl_0a assume 320x224:
 * - the camera's scroll limits (BgCamera.scrollMin/Max, centre values for a half-width of 160): pulled in by 40 (8),
 *   so the wide view at a limit shows what the PS1's showed there and no more; a camera whose range is narrower than
 *   that is held at its middle;
 * - the plain layers' tile cull (fldbg_drawOverlay: x -15..319, y -15..223): widened by config/patches.txt with
 *   port_fldwide_x/y;
 * - what lies past the background: the margins outside the visible layers' extent are masked black (actors walking
 *   past the background's edge stayed off the PS1's screen).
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
/* per layer: its tiles' extent relative to the layer's position (computed once per background) */
static struct { s16 x0, y0, x1, y1; } ovl_ext[OVLS];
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
    ovl_ext_done[j] = 1;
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
    for (int j = 0; j < h->overlayCount && j < OVLS; ++j) {
        if (!(o[j].flags & FLDBG_OVL_VISIBLE) || (o[j].flags & (FLDBG_OVL_LOOP | FLDBG_OVL_SKEW_LOOP | FLDBG_OVL_SCREEN)) ||
            o[j].cameraId != g_fieldBgState.cameraId || !o[j].tileCount)
            continue;
        layer_extent(h, &o[j], j);
        const int lx = (s16)o[j].screenX, ly = (s16)o[j].screenY; /* (fldbg_drawOverlay's x, y this frame) */
        if (lx + ovl_ext[j].x0 < x0) x0 = lx + ovl_ext[j].x0;
        if (ly + ovl_ext[j].y0 < y0) y0 = ly + ovl_ext[j].y0;
        if (lx + ovl_ext[j].x1 > x1) x1 = lx + ovl_ext[j].x1;
        if (ly + ovl_ext[j].y1 > y1) y1 = ly + ovl_ext[j].y1;
    }
    if (x0 > x1) return; /* (no plain layer: nothing to go by) */
    /* and what the PS1 could show at some scroll within the camera's limits as the game set them (a layer parked
     * where no scroll reaches, as the forest's title in field 250's top rows, stays hidden) */
    const int c = g_fieldBgState.cameraId;
    if (c < cam_count && cams[c].known) {
        const s16 *v = cams[c].ps1; /* (scroll: the view's centre; a scroll s at x 160) */
        const int sx = g_fieldBgState.scroll.x, sy = g_fieldBgState.scroll.y;
        if (v[0] > -0x7000 && v[1] < 0x7000) {
            if (v[0] - sx > x0) x0 = v[0] - sx;
            if (v[1] - sx + SCREEN_W < x1) x1 = v[1] - sx + SCREEN_W;
        }
        if (v[2] > -0x7000 && v[3] < 0x7000) {
            if (v[2] - sy > y0) y0 = v[2] - sy;
            if (v[3] - sy + SCREEN_H < y1) y1 = v[3] - sy + SCREEN_H;
        }
    }
    const int L = -WIDE_X, T = -WIDE_Y, R = SCREEN_W + WIDE_X, B = SCREEN_H + WIDE_Y;
    if (x0 < L) x0 = L;
    if (y0 < T) y0 = T;
    if (x1 > R) x1 = R;
    if (y1 > B) y1 = B;
    if (x0 > 0) x0 = 0;
    if (y0 > 0) y0 = 0;
    if (x1 < SCREEN_W) x1 = SCREEN_W;
    if (y1 < SCREEN_H) y1 = SCREEN_H;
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

/* ---- actors in the margins ----------------------------------------------------------------------------------
 * The PS1's screen edge hid actors the scripts place, show or move just past it: wide, they can be in view. Each field
 * frame (after the scripts, before the models are drawn: o0a_fldbg_draw) every actor's feet are projected as
 * fld_drawModels projects them. One that appears or jumps, once the field has begun, where only the wide view sees it
 * (a margin, its body outside the PS1's 320 columns) is held:
 * - while it stands there it isn't drawn (port_field_wide_filter: the PS1 didn't show it);
 * - once it moves it is drawn, and that side's margin is covered by a black bar until it is in the PS1's columns: it
 *   walks in from the bar's edge as it walked in from the PS1's screen edge. The bar then slides out to the screen's
 *   edge over a few frames.
 * Actors present as the field begins (under its fade) are left as they are.
 * Exits: while the player has no control (a scene), an actor outside the PS1's columns walking to a point in a margin
 * (evt_moveObjectTo, config/patches.txt: where the PS1 had it walk off its screen, the wide view would see it stop, and
 * mostly vanish) has that side's bar the same way, until it is gone or back in the PS1's columns. Memoria moves such
 * walks' targets further out, scene by scene: that changes a scene's timing and could leave an actor walking into the
 * walkmesh's edge, a script waiting on it for ever.
 * FF9_WIDE_LOG=1 (host) logs the events, and actors vanishing in a margin. */
long VSync(long);
void port_log(const char *fmt, ...);
char *getenv(const char *);
int atoi(const char *);
int abs(int);
#define TRACK 32
#define LOAD_FRAMES 8 /* (the field's first frames: its setup, under the fade) */
#define HOLD_HIDDEN 1
#define HOLD_WALKING 2
static struct { const EvtObject *a; int sx, sy, x, z, vis, seen, hold, side, hx, hz, hsx, mx, mz, mframe, seen_exit; } track[TRACK];
static u32 track_loaded;
static int track_frames, bar_w[2], latch[2]; /* (frames since the field began; each side's bar width, 0-40; a scene's
                                              * bar held until the scene ends) */

/* the actor's feet on screen (fld_drawModels's projection; 0 behind the camera) */
static int project(const EvtObject *a, int *sx, int *sy) {
    const MATRIX *m = &g_gameState->gameData->viewMatrix;
    const int64_t vx = a->pos.vx, vy = a->pos.vy, vz = a->pos.vz;
    const int64_t X = ((m->m[0][0] * vx + m->m[0][1] * vy + m->m[0][2] * vz) >> 12) + m->t[0];
    const int64_t Y = ((m->m[1][0] * vx + m->m[1][1] * vy + m->m[1][2] * vz) >> 12) + m->t[1];
    const int64_t Z = ((m->m[2][0] * vx + m->m[2][1] * vy + m->m[2][2] * vz) >> 12) + m->t[2];
    if (Z <= 0) return 0;
    const BgCamera *cam = cam_ptr(g_fieldBgData, g_fieldBgState.cameraId);
    const int64_t H = *g_fieldBgState.projDist;
    *sx = (s16)cam->centerX + g_fieldBgState.geomOffsetX + (int)(X * H / Z);
    *sy = (s16)cam->centerY + g_fieldBgState.geomOffsetY + (int)(Y * H / Z);
    return 1;
}
/* where only the wide view sees an actor standing there: -1 the left margin, 1 the right, 0 not (a body some 16
 * wide each side of its feet, 80 tall) */
static int margin_side(int sx, int sy) {
    if (sy <= -WIDE_Y || sy - 80 >= SCREEN_H + WIDE_Y) return 0;
    if (sx + 16 < 0 && sx + 16 > -WIDE_X) return -1;
    if (sx - 16 >= SCREEN_W && sx - 16 < SCREEN_W + WIDE_X) return 1;
    return 0;
}
static int in_ps1_columns(int sx) { return sx + 16 >= 0 && sx - 16 < SCREEN_W; }
static int wide_log(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("FF9_WIDE_LOG"); on = e && *e == '1'; }
    return on;
}
static void reveal_event(const char *ev, const EvtObject *a, int sx, int sy) {
    if (!wide_log()) return;
    port_log("wide-reveal field %d story %d uid %d: %s at %d,%d (frame %d)\n", g_gameState->gameData->fieldId,
             g_evtGlobalVars.h[0], a->uid, ev, sx, sy, track_frames);
}
static void hold(int k, int side, const EvtObject *a, int sx) {
    track[k].hold = HOLD_HIDDEN, track[k].side = side, track[k].hx = a->pos.vx, track[k].hz = a->pos.vz, track[k].hsx = sx;
}
static void bars_draw(void);
/* Scenes seen 4:3 as a whole, both bars up: Memoria's list (Assembly-CSharp/Global/Field/Map/NarrowMapList.cs,
 * RestrictedWidthScenesList; its entries for screens wider than 432-478 only are left out): field, the map index
 * (global var h[1], Memoria's MAP_INDEX_SVR) and the story counter (h[0]), ANY where it isn't tested */
#define ANY (-5)
static const s16 narrow_scenes[][3] = {
    {150, 325, ANY},    /* Zidane infiltrates Alexandria Castle: the "Alex" text */
    {254, 26, ANY},     /* Evil Forest, its movie */
    {352, 3, ANY},      /* arrival at Dali: Vivi seen before he sleeps */
    {615, 58, 3140},    /* Lindblum tower scene, part 2 */
    {1554, ANY, 6300}, {1554, ANY, 6305}, /* roots, a movie */
    {1602, 16, ANY},    /* Madain Sari at night, Vivi, Zidane and Eiko eavesdropping */
    {1652, ANY, 6700}, {1652, ANY, 6710}, /* Iifa's entrance */
    {1807, ANY, 8500}, {1807, ANY, 8600}, /* Cid and the others arrive at Alexandria's attack */
    {2007, ANY, 8340}, {2007, ANY, 8400}, /* Alexandria Castle changing, a movie */
    {2404, 25, ANY},    /* Baku seen waiting on the docks too soon */
    {2705, -1, ANY}, {2706, -1, ANY}, {2707, -1, ANY}, {2708, -1, ANY}, /* Pandemonium, "you're not alone" */
    {2711, 0, ANY},     /* Pandemonium, people waiting in line after Kuja is defeated */
    {2905, ANY, 11620}, /* Memoria's pink castle, a movie */
};
static int narrow_scene(void) {
    const int field = g_gameState->gameData->fieldId, idx = (s16)g_evtGlobalVars.h[1], ctr = g_evtGlobalVars.h[0];
    for (unsigned i = 0; i < sizeof narrow_scenes / sizeof narrow_scenes[0]; i++)
        if (narrow_scenes[i][0] == field && (narrow_scenes[i][1] == ANY || narrow_scenes[i][1] == idx) &&
            (narrow_scenes[i][2] == ANY || narrow_scenes[i][2] == ctr))
            return 1;
    return 0;
}
/* evt_moveObjectTo's start (config/patches.txt): the actor's walk target this frame */
void port_field_wide_move(const EvtObject *a, int x, int z) {
    if (!port_fldwide_x || !a) return;
    for (int k = 0; k < TRACK; k++)
        if (track[k].a == a) { track[k].mx = x, track[k].mz = z, track[k].mframe = track_frames; return; }
}
void port_field_wide_actors(void) {
    if (!port_fldwide_x || !g_fieldBgData) {
        bar_w[0] = bar_w[1] = latch[0] = latch[1] = 0;
        for (int i = 0; i < TRACK; i++) track[i].hold = 0;
        return;
    }
    if (track_loaded != loaded) {
        track_loaded = loaded, track_frames = 0, bar_w[0] = bar_w[1] = latch[0] = latch[1] = 0;
        for (int i = 0; i < TRACK; i++) track[i].a = NULL, track[i].vis = track[i].hold = 0, track[i].mframe = -100;
    }
    static int hold_all = -1; /* (FF9_WIDE_HOLD_ALL=1, a test: the field's first actors held too) */
    if (hold_all < 0) { const char *e = getenv("FF9_WIDE_HOLD_ALL"); hold_all = e && *e == '1'; }
    const int begun = (++track_frames > LOAD_FRAMES || hold_all) && !(g_gameState->gameData->flags & GD_HIDE_MODELS);
    int walking[2] = {0, 0}, needs[2] = {0, 0};
    const int scene = g_evtState && !g_evtState->controlEnabled;
    for (int i = 0; i < TRACK; i++) track[i].seen = 0;
    for (EvtListNode *n = evt_getObjectList(); n; n = n->next) {
        const EvtObject *a = n->obj;
        if (a->kind != EVT_KIND_ACTOR) continue;
        const int vis = a->state == EVT_STATE_RUNNING && (a->flags & EVT_OBJ_ENABLED);
        int k, sx = 0, sy = 0, free_k = -1;
        for (k = 0; k < TRACK && track[k].a != a; k++)
            if (!track[k].a && free_k < 0) free_k = k;
        if (k == TRACK) {
            if (free_k < 0) continue;
            k = free_k, track[k].a = a, track[k].vis = track[k].hold = track[k].seen_exit = 0, track[k].mframe = -100;
        }
        track[k].seen = 1;
        const int on = vis && project(a, &sx, &sy);
        const int side = on ? margin_side(sx, sy) : 0;
        const int64_t dx = a->pos.vx - track[k].x, dz = a->pos.vz - track[k].z;
        if (on && !track[k].vis && side) {
            reveal_event("appears", a, sx, sy);
            if (begun) hold(k, side, a, sx);
        } else if (on && track[k].vis && side && dx * dx + dz * dz > 256 * 256) {
            reveal_event("jumps", a, sx, sy);
            if (begun) hold(k, side, a, sx);
        } else if (!on && track[k].vis && margin_side(track[k].sx, track[k].sy) && !track[k].hold)
            reveal_event("vanishes", a, track[k].sx, track[k].sy);
        /* (an exit: walking, in a scene, past the PS1's columns to a point in the margin) */
        if (on && side && !track[k].hold && track_frames - track[k].mframe <= 2 && g_evtState && !g_evtState->controlEnabled) {
            EvtObject d = *a;
            int dsx, dsy;
            d.pos.vx = track[k].mx, d.pos.vz = track[k].mz;
            if (project(&d, &dsx, &dsy) && margin_side(dsx, dsy) == side) {
                walking[side > 0] = needs[side > 0] = 1;
                if (track[k].mframe == track_frames && !track[k].seen_exit) reveal_event("walks out", a, sx, sy), track[k].seen_exit = 1;
            }
        }
        /* (the field's setup done in a scene: who stands in a margin is placed for it, to walk in: Memoria's "seen too
         * soon", fields 1816, 2105; outside a scene they are the field's people, as field 103's jump-rope girls) */
        if (on && side && !track[k].hold && track_frames == LOAD_FRAMES + 1 && g_evtState && !g_evtState->controlEnabled) {
            reveal_event("placed for the scene", a, sx, sy);
            hold(k, side, a, sx);
        }
        if (track[k].hold) {
            const int64_t hx = a->pos.vx - track[k].hx, hz = a->pos.vz - track[k].hz;
            if (!on || in_ps1_columns(sx)) track[k].hold = 0; /* (gone, or where the PS1 shows it: as the PS1's) */
            else if (track[k].hold == HOLD_HIDDEN && g_evtState && g_evtState->controlEnabled) track[k].hold = 0;
            /* (moving, or the camera moving: on its way into the PS1's columns, shown behind the bar) */
            else if (track[k].hold == HOLD_HIDDEN && (hx * hx + hz * hz > 8 * 8 || abs(sx - track[k].hsx) > 2))
                track[k].hold = HOLD_WALKING;
            if (track[k].hold == HOLD_WALKING) walking[track[k].side > 0] = 1;
            if (track[k].hold) needs[track[k].side > 0] = 1;
        }
        track[k].vis = on, track[k].sx = sx, track[k].sy = sy, track[k].x = a->pos.vx, track[k].z = a->pos.vz;
    }
    for (int i = 0; i < TRACK; i++)
        if (track[i].a && !track[i].seen) track[i].a = NULL, track[i].hold = 0;
    static int test_bar = -1; /* (FF9_WIDE_TEST_BAR=N, a test: the left bar held from the field's frame N for 30) */
    if (test_bar < 0) { const char *e = getenv("FF9_WIDE_TEST_BAR"); test_bar = e ? atoi(e) : 0; }
    if (test_bar && track_frames >= test_bar && track_frames < test_bar + 30) walking[0] = 1;
    /* (in a scene, a side that needed its bar keeps it until the scene ends: no bar coming and going in it) */
    const int forced = narrow_scene();
    /* (both sides: a scene seen 4:3 as on the PS1, as Memoria shows its listed scenes, not one bar off centre) */
    for (int s = 0; s < 2; s++) {
        latch[s] = scene && (latch[0] || latch[1] || needs[0] || needs[1]);
        bar_w[s] = walking[s] || latch[s] || forced ? WIDE_X : bar_w[s] > 8 ? bar_w[s] - 8 : 0;
    }
    bars_draw();
}
/* each side's bar: at the front of the scene's OT with the masks, from the screen's edge */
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
/* fld_drawModels's list (fld_collectVisibleModels, config/patches.txt) without the held actors that stand where only
 * the wide view sees them, nor the models attached to theirs */
int port_field_wide_filter(void **list, int count) {
    if (!port_fldwide_x) return count;
    int held = 0; /* (an actor behind its side's bar is drawn: the bar covers it) */
    for (int i = 0; i < TRACK; i++) held |= track[i].hold == HOLD_HIDDEN && bar_w[track[i].side > 0] < WIDE_X;
    if (!held) return count;
    FieldObjSlot **l = (FieldObjSlot **)list;
    int n = 0;
    for (int i = 0; i < count; i++) {
        FieldObjSlot *slot = l[i];
        int drop = 0;
        if (slot) {
            for (int k = 0; k < TRACK; k++)
                if (track[k].hold == HOLD_HIDDEN && bar_w[track[k].side > 0] < WIDE_X && track[k].a == slot->actor) drop = 1;
            for (int j = 0; j < n && !drop && slot->model->parent; j++) /* (kept ones: a dropped parent isn't) */
                if (l[j] && l[j]->model == slot->model->parent) goto keep;
            if (!drop && slot->model->parent) drop = 1; /* (its parent dropped) */
        }
        if (drop) continue;
    keep:
        l[n++] = slot;
    }
    return n;
}

