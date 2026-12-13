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
typedef u32 MaskTiles[2][4][4];
_Static_assert(sizeof(MaskTiles) <= PSX_PORT_PACKETS_SIZE, "masks");
void port_field_wide_mask(void) {
    if (!port_fldwide_x || !g_fieldBgData) return;
    u32 (*masks)[4][4] = *(MaskTiles *)PSX_PORT_PACKETS;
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
