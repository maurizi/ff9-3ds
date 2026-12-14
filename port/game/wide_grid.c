/* Battle effects' screen grids drawn wide (docs/widescreen.md).
 *
 * btlfx_drawScreenGrid (ovl_0b, renamed by config/renames.txt; 49 effect modules call it) draws the frame on screen
 * back over the one being drawn as a grid of 15-bit quads, turned, scaled and waved (Phoenix's ripple and glow, zoom
 * and feedback blurs). Its source is the PS1's 320 columns: a grid over the whole of them ends at their edges, and
 * wide, the margins beyond show what was drawn before it, a straight-edged box where the grid's picture stops.
 * While wide, a grid whose texels span the whole frame (to within a few texels), or upright drawn over all of it, is
 * carried on past it, upright or turned: up to 40 texels a side and the plane's rows above and below, in cells of the grid's own rows and columns, each corner through the grid's transform and vertex function as the
 * game's corners go, sampling the shown frame's wide plane (psx_wide_grab4_now). The cells are drawn where the
 * grid's are in the ordering table: a marker linked at its entry (gpu.c's port markers), whose cells the walk draws.
 * The grid's own cells are drawn from the plane too (wide.c grab_clip: psx_wide_grid_owns), the same rasterizer on
 * both sides of the seam between them.
 */
#include "psyq_port.h"
#include "ovl_0b.h"
#include "psx_mem.h"
#include "psx_wide.h"
#include "effect_bridge.h"
#include <stdint.h>

extern int psx_wide_on;
extern const unsigned char *psx_ot_marker_lo, *psx_ot_marker_hi;
void psx_gpu_sync(void);

void o0b_btlfx_drawScreenGrid_game(u32 otz, s32 centerX, s32 centerY, s32 cellW, s32 cellH, s32 cols, s32 rows, s32 ofsX,
                                   s32 ofsY, SVECTOR *rot, VECTOR *scale, CVECTOR *color, s32 abr, void (*vertexFn)(SVECTOR *));

#define MARKERS 8 /* (a draw buffer's: grids a frame) */
#define CELLS 64  /* (a grid's: at most 2 x (rows + 2) + 2 x cols) */
#define EXT_X 40
#define EXT_Y 12
typedef struct { float s[8], d[8]; } Cell;
typedef struct {
    const u8 *lo, *hi; /* (its quads' packets: wide.c's grab_margins leaves them, psx_wide_grid_owns) */
    int n, src_x, src_y, semi, abr, r, g, b, gouraud;
    Cell cell[CELLS];
    unsigned char rgb[CELLS][12]; /* (gouraud: each corner's colour, the radial glow's) */
} Grid;
static Grid grids[2][MARKERS];
static int grid_n[2];
static long grid_frame[2];
/* the markers: a word each (a packet of no words), in PS1 RAM the walk's links reach (after field_wide.c's masks: a
 * field's, unused in a battle) */
#define MARK_BASE ((u32 *)(PSX_PORT_PACKETS + 0x80))
_Static_assert(0x80 + 2 * MARKERS * 4 <= PSX_PORT_PACKETS_SIZE, "markers");

/* a packet of a grid carried on here (wide.c's grab_margins: not its own margins too) */
int psx_wide_grid_owns(const void *packet) {
    for (int b = 0; b < 2; b++)
        for (int i = 0; i < grid_n[b]; i++)
            if ((const u8 *)packet >= grids[b][i].lo && (const u8 *)packet < grids[b][i].hi) return 1;
    return 0;
}

/* gpu.c's walk at a marker (field_bg.c's port_ot_marker): 1 if it was a grid's */
int port_wide_grid_marker(unsigned int *m) {
    const uintptr_t i = (uintptr_t)((u32 *)m - MARK_BASE);
    if ((u32 *)m < MARK_BASE || i >= 2 * MARKERS) return 0;
    const Grid *gr = &grids[i / MARKERS][i % MARKERS];
    static float sv[8 * CELLS], dv[8 * CELLS]; /* (all its cells at once: a run, a batch a pass) */
    for (int c = 0; c < gr->n; c++)
        for (int k = 0; k < 8; k++) sv[8 * c + k] = gr->cell[c].s[k], dv[8 * c + k] = gr->cell[c].d[k];
    if (gr->n && gr->gouraud) psx_wide_grab4g_now(gr->src_x, gr->src_y, sv, dv, gr->n, gr->semi, gr->abr, 0, gr->rgb[0]);
    else if (gr->n) psx_wide_grab4_now(gr->src_x, gr->src_y, sv, dv, gr->n, gr->semi, gr->abr, 0, gr->r, gr->g, gr->b);
    return 1;
}

/* a corner: the texel (sx, sy) of the frame, through the grid's transform as btlfx_drawScreenGrid takes its own */
static void corner(float *s, float *d, int sx, int sy, int cx, int cy, void (*vertexFn)(SVECTOR *)) {
    SVECTOR v = {(s16)(sx - cx), (s16)(sy - cy), 0, 0};
    if (vertexFn) port_effect_call_words((u32)(uintptr_t)vertexFn, (u32[]){(u32)(uintptr_t)&v}, 1);
    long sxy, p, flag;
    RotTransPers(&v, &sxy, &p, &flag);
    s[0] = (float)sx, s[1] = (float)sy;
    d[0] = (float)(s16)(sxy & 0xFFFF), d[1] = (float)(s16)(sxy >> 16);
}

void o0b_btlfx_drawScreenGrid(u32 otz, s32 centerX, s32 centerY, s32 cellW, s32 cellH, s32 cols, s32 rows, s32 ofsX, s32 ofsY,
                              SVECTOR *rot, VECTOR *scale, CVECTOR *color, s32 abr, void (*vertexFn)(SVECTOR *)) {
    CVECTOR col = *color; /* (the game's call sets its code: the colour as it was) */
    u8 *const prim0 = g_btlfxEnv->prim; /* (its packets: from here to where it leaves g_btlfxEnv->prim) */
    o0b_btlfx_drawScreenGrid_game(otz, centerX, centerY, cellW, cellH, cols, rows, ofsX, ofsY, rot, scale, color, abr, vertexFn);
    if (!psx_wide_on || otz >= OT_LEN || cellW <= 0 || cellH <= 0 || cols <= 0 || rows <= 0) return;
    const RECT *disp = &g_btlfxEnv->dispEnv->disp;
    /* (the grid's texels: the frame's x0..x1, y0..y1. Only one over the whole frame is carried on, or within a few
     * texels of it: Madeen's zoom blur takes 6..314 x 2..222, scaled up past the frame's edges) */
    const int x0 = centerX - ofsX * cellW, x1 = x0 + cols * cellW, y0 = centerY - ofsY * cellH, y1 = y0 + rows * cellH;
    enum { NEAR = 16, NEAR_D = 8 };
    int whole_x = x0 <= NEAR && x1 >= disp->w - NEAR, whole_y = y0 <= NEAR && y1 >= disp->h - NEAR;
    /* (or, upright and unwaved, one drawn over the whole frame: a zoom of the frame's middle, texels 20..300 scaled
     * 1.125 to 2.5..317.5 (an enemy's meteor, encounter 57), its margins what the zoom shows past them) */
    if (!rot->vx && !rot->vy && !rot->vz && !vertexFn) {
        const long sx = scale->vx, sy = scale->vy;
        const long dx0 = centerX + (x0 - centerX) * sx / ONE, dx1 = centerX + (x1 - centerX) * sx / ONE;
        const long dy0 = centerY + (y0 - centerY) * sy / ONE, dy1 = centerY + (y1 - centerY) * sy / ONE;
        whole_x |= dx0 <= NEAR_D && dx1 >= disp->w - NEAR_D;
        whole_y |= dy0 <= NEAR_D && dy1 >= disp->h - NEAR_D;
    }
    if (!whole_x && !whole_y) return;
    const int buf = g_gameState->gameData->drawBuf & 1;
    long VSync(long);
    if (grid_frame[buf] != VSync(-1)) grid_frame[buf] = VSync(-1), grid_n[buf] = 0;
    if (grid_n[buf] >= MARKERS) return;
    Grid *gr = &grids[buf][grid_n[buf]];
    u32 *mark = MARK_BASE + buf * MARKERS + grid_n[buf]++;
    gr->n = 0, gr->lo = gr->hi = NULL, gr->src_x = disp->x, gr->src_y = disp->y, gr->gouraud = 0;
    gr->semi = abr != BTLFX_ABR_OPAQUE, gr->abr = abr == BTLFX_ABR_OPAQUE ? 0 : abr;
    gr->r = col.r, gr->g = col.g, gr->b = col.b;
    /* (the lattice: the grid's lines, and beyond them the margins' (one cell each way)) */
    int xs[40], ys[40], nx = 0, ny = 0;
    /* (as far as the source's plane reaches: 40 columns a side, (240 - h) / 2 rows) */
    const int mx = EXT_X, my = (240 - disp->h) / 2 < EXT_Y ? (240 - disp->h) / 2 : EXT_Y;
    if (whole_x && x0 > -mx) xs[nx++] = x0 - EXT_X < -mx ? -mx : x0 - EXT_X;
    for (int i = 0; i <= cols && nx < 38; i++) xs[nx++] = x0 + i * cellW;
    if (whole_x && x1 < disp->w + mx) xs[nx++] = x1 + EXT_X > disp->w + mx ? disp->w + mx : x1 + EXT_X;
    if (whole_y && y0 > -my) ys[ny++] = y0 - EXT_Y < -my ? -my : y0 - EXT_Y;
    for (int j = 0; j <= rows && ny < 38; j++) ys[ny++] = y0 + j * cellH;
    if (whole_y && y1 < disp->h + my) ys[ny++] = y1 + EXT_Y > disp->h + my ? disp->h + my : y1 + EXT_Y;
    long ox, oy;
    ReadGeomOffset(&ox, &oy);
    SetGeomOffset(centerX, centerY);
    MATRIX mat;
    math_rotMatrixYXZ(rot, &mat);
    VECTOR sc = *scale;
    sc.vz = ONE;
    ScaleMatrix(&mat, &sc);
    mat.t[0] = mat.t[1] = 0;
    mat.t[2] = ReadGeomScreen();
    SetRotMatrix(&mat);
    SetTransMatrix(&mat);
    for (int j = 0; j + 1 < ny; j++)
        for (int i = 0; i + 1 < nx; i++) {
            const int in_x = xs[i] >= x0 && xs[i + 1] <= x1, in_y = ys[j] >= y0 && ys[j + 1] <= y1;
            if (in_x && in_y) continue; /* (the game's own) */
            if (gr->n == CELLS) break;
            Cell *c = &gr->cell[gr->n++];
            corner(&c->s[0], &c->d[0], xs[i], ys[j], centerX, centerY, vertexFn);
            corner(&c->s[2], &c->d[2], xs[i + 1], ys[j], centerX, centerY, vertexFn);
            corner(&c->s[4], &c->d[4], xs[i], ys[j + 1], centerX, centerY, vertexFn);
            corner(&c->s[6], &c->d[6], xs[i + 1], ys[j + 1], centerX, centerY, vertexFn);
        }
    SetGeomOffset(ox, oy);
    psx_ot_marker_lo = (const unsigned char *)MARK_BASE;
    psx_ot_marker_hi = (const unsigned char *)(MARK_BASE + 2 * MARKERS);
    gr->lo = prim0, gr->hi = g_btlfxEnv->prim; /* (its quads' own margins not drawn by wide.c's grab_margins too) */
    *mark = 0; /* (a packet of no words: the walk's marker) */
    addPrim(&g_btlfxEnv->ot[otz], mark);
}

/* Ark's Earth (fx_17d_1's STATE_RISE: fx_17d_1_drawTexGrid, config/patches.txt): a 256 x 240 picture laid out 384 wide
 * centred on x 150 + frame / 2, panning to 190 over the shot. Its art ends there: wide, the plane's x -40..360 showed
 * black past it (17 columns right at the start, 37 left at the end). While wide its quads are zoomed about one fixed
 * point, the least that covers the plane on every frame of the pan (400 / 344, 1.163: 1.175 with a pixel either side),
 * the pan taken along as a zoomed camera's would be. (x 227: the right edge at the start and the left at the end land
 * a pixel past the plane's; y 112, the picture's centre: its 240 rows cover the plane's with that to spare.) */
void x17d_1_fx_17d_1_drawTexGrid(s32 ot, s32 x, s32 y, s32 w, s32 h, s32 c, s32 tpage, s32 clut, s32 u, s32 v, s32 abr);
void port_wide_ark_earth(s32 ot, s32 x, s32 y, s32 w, s32 h, s32 c, s32 tpage, s32 clut, s32 u, s32 v, s32 abr) {
    POLY_FT4 *const p0 = (POLY_FT4 *)g_btlfxEnv->prim;
    x17d_1_fx_17d_1_drawTexGrid(ot, x, y, w, h, c, tpage, clut, u, v, abr);
    if (!psx_wide_on) return;
    enum { S = 1175, PX = 227, PY = 112 }; /* (S / 1000) */
    for (POLY_FT4 *p = p0; p < (POLY_FT4 *)g_btlfxEnv->prim; p++) {
        s16 *xy[4][2] = {{&p->x0, &p->y0}, {&p->x1, &p->y1}, {&p->x2, &p->y2}, {&p->x3, &p->y3}};
        for (int i = 0; i < 4; i++) {
            const int dx = (*xy[i][0] - PX) * S, dy = (*xy[i][1] - PY) * S;
            *xy[i][0] = (s16)(PX + (dx >= 0 ? dx + 500 : dx - 500) / 1000);
            *xy[i][1] = (s16)(PY + (dy >= 0 ? dy + 500 : dy - 500) / 1000);
        }
    }
}

/* Phoenix's glow (fx_0d3's fxm_drawRadialScreenGrid, config/patches.txt): a fan of 15-bit quads copying the shown
 * frame back onto itself, added, round a centre in rings (gouraud, fading to the outermost), its corners waved by the
 * effect's vertex function, each texel the corner's own place before the wave. Its texels are kept to the PS1's
 * frame (columns 0-319, rows 0-239): wide, the rings reaching into the margins stretched the frame's edge column
 * across them (straight edges where a quad's clamp began), and read the rows below the battle's 218, not picture (a
 * darker patch, a seam along a ring, in the bottom corners). While wide the same quads are drawn here, from the
 * shown frame's plane (its texels as the game takes them, the plane's margins where they lie past the frame, kept
 * to the plane), at the game's entry in the ordering table (a marker, as the screen grids'). Wide off: the game's. */
s32 math_cos(s32);
s32 math_sin(s32);
s32 o0b_btlfx_lerpRatio(s32, s32, s32, s32);
void port_wide_radial_grid(u32 ot, s32 x, s32 y, s32 segs, s32 rings, s32 dr, s32 from, s32 to, RECT *src,
                           void (*fn)(s32, s32, s32, s32, DVECTOR *)) {
    (void)src; /* (Phoenix's: none, the shown frame) */
    if (ot >= OT_LEN || segs <= 0 || segs > 16 || rings <= 0 || segs * rings > CELLS) return;
    const RECT *disp = &g_btlfxEnv->dispEnv->disp;
    const int buf = g_gameState->gameData->drawBuf & 1;
    long VSync(long);
    if (grid_frame[buf] != VSync(-1)) grid_frame[buf] = VSync(-1), grid_n[buf] = 0;
    if (grid_n[buf] >= MARKERS) return;
    Grid *gr = &grids[buf][grid_n[buf]];
    u32 *mark = MARK_BASE + buf * MARKERS + grid_n[buf]++;
    gr->n = 0, gr->lo = gr->hi = NULL, gr->src_x = disp->x, gr->src_y = disp->y, gr->gouraud = 1;
    gr->semi = 1, gr->abr = BTLFX_ABR_ADD, gr->r = gr->g = gr->b = 128;
    const float lx = -(float)EXT_X, hx = (float)(disp->w + EXT_X), my = (float)((240 - disp->h) / 2);
    const float ly = -my, hy = (float)disp->h + my;
    DVECTOR pos[17], uv[17]; /* (the ring before's corners, as the game's pts: placed and waved, and texels) */
    for (int i = 0; i <= segs; i++) pos[i].vx = pos[i].vy = 0, uv[i].vx = (s16)x, uv[i].vy = (s16)y;
    const s32 step = 0x1000 / segs;
    s32 radius = 0;
    for (int j = 1; j <= rings; j++) {
        const s32 in = o0b_btlfx_lerpRatio(from, to, j - 1, rings), out = o0b_btlfx_lerpRatio(from, to, j, rings);
        radius += dr;
        DVECTOR inPrev = {0, 0}, outPrev = {0, 0}, inUvPrev = {0, 0}, outUvPrev = {0, 0};
        s32 ang = 0;
        for (int i = 0; i <= segs; i++, ang += step) {
            DVECTOR inPos = pos[i], inUv = uv[i], outPos, outUv;
            if (i < segs) {
                outPos.vx = (s16)((math_cos(ang) * radius) >> 12), outPos.vy = (s16)((math_sin(ang) * radius) >> 12);
                outUv.vx = (s16)(outPos.vx + x), outUv.vy = (s16)(outPos.vy + y);
            } else outPos = pos[0], outUv = uv[0];
            uv[i] = outUv;
            if (i < segs && fn) fn(radius, j, ang, i, &outPos);
            pos[i] = outPos;
            inPos.vx += x, inPos.vy += y, outPos.vx += x, outPos.vy += y;
            if (i) {
                Cell *c = &gr->cell[gr->n];
                unsigned char *rgb = gr->rgb[gr->n++];
                const DVECTOR *pv[4] = {&inPos, &outPos, &inPrev, &outPrev}, *tv[4] = {&inUv, &outUv, &inUvPrev, &outUvPrev};
                const s32 lv[4] = {in, out, in, out};
                for (int h = 0; h < 4; h++) {
                    float u = tv[h]->vx, v = tv[h]->vy;
                    c->s[2 * h] = u < lx ? lx : u > hx ? hx : u, c->s[2 * h + 1] = v < ly ? ly : v > hy ? hy : v;
                    c->d[2 * h] = pv[h]->vx, c->d[2 * h + 1] = pv[h]->vy;
                    rgb[3 * h] = rgb[3 * h + 1] = rgb[3 * h + 2] = (unsigned char)lv[h];
                }
            }
            inPrev = inPos, outPrev = outPos, inUvPrev = inUv, outUvPrev = outUv;
        }
    }
    psx_ot_marker_lo = (const unsigned char *)MARK_BASE;
    psx_ot_marker_hi = (const unsigned char *)(MARK_BASE + 2 * MARKERS);
    *mark = 0;
    addPrim(&g_btlfxEnv->ot[ot], mark);
}
