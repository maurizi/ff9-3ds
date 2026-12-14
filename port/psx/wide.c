/* Widescreen (psx_wide.h, docs/widescreen.md): the decoder's backend wrapped, each primitive drawn into a framebuffer
 * drawn again into the frame's 400x240 plane; VRAM writes outside the decoder (fills, copies, loads) repeated there.
 * The PC's software renderer's planes are here too (soft_ops); the 3DS's are render targets (port/3ds/render.c). */
#include <stdlib.h>
#include <string.h>

#include "gp0.h"
#include "psx_wide.h"
#include "psx_runtime.h"

int psx_wide_on, psx_wide_pass, psx_wide_dx, psx_wide_dy, psx_wide_area[4], psx_wide_direct;
const PsxWideOps *psx_wide_ops;
extern unsigned int psx_gpu_env_version;
/* (a clock: drawing environments set, roughly frames drawn. Not VSync(-1), which runs the VBlank's callbacks: the
 * battle's UI list drawn in the middle of a primitive's second pass, into the plane unshifted) */
static long tick;
static const PsxWideOps *last_ops; /* (the ops wide was last on with: told when it goes off) */

/* whether the scene is to be wide now (ui_split.c: the option, the game's mode); weak for tests */
__attribute__((weak)) int port_wide_wanted(void) { return 0; }

/* the planes: the frame each holds (origin, size), and when it was last drawn into */
static struct {
    int x, y, w, h, used;
    long drawn;
    int complete; /* (shown once the display has moved onto it after it was drawn into: a whole frame in it) */
} plane[WIDE_PLANES];

int psx_wide_frame(int k, int *x, int *y, int *w, int *h) {
    if (k < 0 || k >= WIDE_PLANES || !plane[k].used) return 0;
    *x = plane[k].x, *y = plane[k].y, *w = plane[k].w, *h = plane[k].h;
    return 1;
}

static int is_frame(int w, int h) { return w == 320 && h >= 200 && h <= WIDE_H; }

/* the plane for the frame (x, y, w, h), taken (and cleared) if none holds it */
static int plane_for(int x, int y, int w, int h) {
    int k, old = 0;
    for (k = 0; k < WIDE_PLANES; k++)
        if (plane[k].used && plane[k].x == x && plane[k].y == y && plane[k].w == w && plane[k].h == h) return k;
    for (k = 0; k < WIDE_PLANES; k++) {
        if (!plane[k].used) { old = k; break; }
        if (plane[k].drawn < plane[old].drawn) old = k;
    }
    plane[old].x = x, plane[old].y = y, plane[old].w = w, plane[old].h = h, plane[old].used = 1;
    plane[old].complete = 0;
    plane[old].drawn = tick;
    if (psx_wide_ops) psx_wide_ops->fill(old, 0, 0, WIDE_W, WIDE_H, 0);
    return old;
}

/* a VRAM rectangle [x0, x1) x [y0, y1) inside plane k's frame, in the plane's coordinates: clipped to the frame, and an
 * edge on the frame's edge moved to the plane's (extend). 0: outside the frame */
static int to_plane(int k, int x0, int y0, int x1, int y1, int extend, int r[4]) {
    const int fx = plane[k].x, fy = plane[k].y, fw = plane[k].w, fh = plane[k].h, oy = (WIDE_H - fh) / 2;
    if (x0 < fx) x0 = fx;
    if (y0 < fy) y0 = fy;
    if (x1 > fx + fw) x1 = fx + fw;
    if (y1 > fy + fh) y1 = fy + fh;
    if (x0 >= x1 || y0 >= y1) return 0;
    r[0] = extend && x0 == fx ? 0 : x0 - fx + WIDE_X;
    r[1] = extend && y0 == fy ? 0 : y0 - fy + oy;
    r[2] = extend && x1 == fx + fw ? WIDE_W : x1 - fx + WIDE_X;
    r[3] = extend && y1 == fy + fh ? WIDE_H : y1 - fy + oy;
    return 1;
}

/* the plane the current drawing area draws into, its area there (inclusive, as gp0_state's) and the shift of a vertex;
 * -1: none. Cached by the area and the environment's version (PutDrawEnv) */
static struct { int a[4]; unsigned ver; int on, k, pa[4], dx, dy; } cache = {.a = {-1}};
static int area_plane(void) {
    const Gp0State *s = &gp0_state;
    if (cache.a[0] == s->area_x0 && cache.a[1] == s->area_y0 && cache.a[2] == s->area_x1 && cache.a[3] == s->area_y1 &&
        cache.ver == psx_gpu_env_version && cache.on == psx_wide_on)
        return cache.k;
    cache.a[0] = s->area_x0, cache.a[1] = s->area_y0, cache.a[2] = s->area_x1, cache.a[3] = s->area_y1;
    cache.ver = psx_gpu_env_version, cache.on = psx_wide_on, cache.k = -1;
    if (!psx_wide_on) return -1;
    int x, y, w, h, r[4];
    psx_gpu_draw_area(&x, &y, &w, &h);
    if (!is_frame(w, h) || s->area_x0 < x || s->area_y0 < y || s->area_x1 >= x + w || s->area_y1 >= y + h) return -1;
    int k = plane_for(x, y, w, h);
    if (!to_plane(k, s->area_x0, s->area_y0, s->area_x1 + 1, s->area_y1 + 1, 1, r)) return -1;
    cache.pa[0] = r[0], cache.pa[1] = r[1], cache.pa[2] = r[2] - 1, cache.pa[3] = r[3] - 1;
    cache.dx = WIDE_X - x, cache.dy = (WIDE_H - h) / 2 - y;
    return cache.k = k;
}

/* ---- the wrapped backend ------------------------------------------------------------------------------------ */
static const Gp0Backend *inner;
static Gp0Backend wrapped;

/* gp0_state's area set to the plane's for the second pass, and back */
static Gp0State saved_state;
static void pass_begin(int k) {
    saved_state = gp0_state;
    gp0_state.area_x0 = cache.pa[0], gp0_state.area_y0 = cache.pa[1];
    gp0_state.area_x1 = cache.pa[2], gp0_state.area_y1 = cache.pa[3];
    psx_wide_area[0] = saved_state.area_x0, psx_wide_area[1] = saved_state.area_y0;
    psx_wide_area[2] = saved_state.area_x1, psx_wide_area[3] = saved_state.area_y1;
    psx_wide_dx = cache.dx, psx_wide_dy = cache.dy;
    psx_wide_pass = k + 1;
    plane[k].drawn = tick;
}
static void pass_end(void) {
    gp0_state = saved_state;
    psx_wide_pass = 0;
}

/* an untextured primitive across the whole drawing area (a clear, a fade, a tint) across the plane: its vertices on the
 * area's edges moved to the plane's where those are the frame's. In plane coordinates: a the area as the PS1 has it,
 * shifted (exclusive), pa the plane's (inclusive, already extended) */
/* an untextured primitive across the area spread across the plane; and an upright rectangle with an edge on the
 * area's edge, that edge on the plane's (a battle's tint and flashes are tiles across the frame: 8 of 80x110) */
/* a quad's two corners with p at e or e2 (an edge), the other two's q the same pair as theirs: the sides meeting the
 * edge run along the other axis */
static int edge_pairs(const int *p, const int *q, int e, int e2, int on[2], int off[2]) {
    int n_on = 0, n_off = 0;
    for (int i = 0; i < 4; i++) {
        if ((p[i] == e || p[i] == e2) && n_on < 2) on[n_on++] = q[i];
        else if (n_off < 2) off[n_off++] = q[i];
    }
    return n_on == 2 && n_off == 2 && ((on[0] == off[0] && on[1] == off[1]) || (on[0] == off[1] && on[1] == off[0]));
}
static void spread_xy(int *x, int *y, int n, const int a[4], const int pa[4], int textured) {
    int x0 = x[0], x1 = x[0], y0 = y[0], y1 = y[0];
    for (int i = 1; i < n; i++) {
        if (x[i] < x0) x0 = x[i];
        if (x[i] > x1) x1 = x[i];
        if (y[i] < y0) y0 = y[i];
        if (y[i] > y1) y1 = y[i];
    }
    int upright = n == 2;
    if (n == 4) { /* (two x values and two y values: an upright rectangle as a quad) */
        upright = 1;
        for (int i = 0; i < 4; i++)
            if ((x[i] != x0 && x[i] != x1) || (y[i] != y0 && y[i] != y1)) upright = 0;
    }
    if (textured) {
        /* (textured: an upright rectangle exactly the frame's width or height, an overlay across the screen (a summon's
         * veil, Leviathan's water), stretched to the plane's, as Memoria stretches its full-width faces. Not a face
         * of the scene reaching past the edges) */
        if (!upright) return;
        const int wx = x0 == a[0] && (x1 == a[2] || x1 == a[2] - 1), wy = y0 == a[1] && (y1 == a[3] || y1 == a[3] - 1);
        for (int i = 0; i < n; i++) {
            if (wx) x[i] = x[i] == x0 ? pa[0] : pa[2] + 1;
            if (wy) y[i] = y[i] == y0 ? pa[1] : pa[3] + 1;
        }
        return;
    }
    /* (across the whole area: an upright rectangle or a triangle. Not a turned quad: its outermost corners moved, the
     * screen wipe's two halves came apart along their seam) */
    const int whole_ok = upright || n == 3;
    const int whole_x = whole_ok && x0 <= a[0] && x1 >= a[2], whole_y = whole_ok && y0 <= a[1] && y1 >= a[3];
    /* (an edge on the area's: an upright rectangle's, or a side of two corners exactly there, as Ark's veil, a column
     * of trapezoids whose left sides are the frame's) */
    int on_l = 0, on_r = 0, on_t = 0, on_b = 0;
    for (int i = 0; i < n; i++) {
        on_l += x[i] == a[0], on_r += x[i] == a[2] || x[i] == a[2] - 1;
        on_t += y[i] == a[1], on_b += y[i] == a[3] || y[i] == a[3] - 1;
    }
    /* (such a side moved only where the quad's other two sides meeting it run along the other axis, as the veil's
     * top and bottom: a slanted beam the effect clamps to the edge keeps its shape (Dragon Breath)) */
    int ys_on[2] = {0, 0}, ys_off[2] = {0, 0}, xs_on[2] = {0, 0}, xs_off[2] = {0, 0};
    const int flat_l = n == 4 && on_l == 2 && edge_pairs(x, y, a[0], a[0], ys_on, ys_off);
    const int flat_r = n == 4 && on_r == 2 && (edge_pairs(x, y, a[2], a[2] - 1, ys_on, ys_off));
    const int flat_t = n == 4 && on_t == 2 && edge_pairs(y, x, a[1], a[1], xs_on, xs_off);
    const int flat_b = n == 4 && on_b == 2 && edge_pairs(y, x, a[3], a[3] - 1, xs_on, xs_off);
    /* (an upright rectangle reaching the edge or past it, too: a flash's grid of tiles laid out over 220 lines, the
     * battle's area 218) */
    /* (one only touching the edge from inside is a wash's only if it is wide across it: a star of an effect's field,
     * a pixel or two at the edge by chance, stays as it is, not drawn out across the margin as a line) */
    enum { WASH = 8 };
    const int to_l = whole_x || (upright && x0 <= a[0] && x1 > a[0] && (x0 < a[0] || x1 - x0 >= WASH)) || (flat_l && x0 == a[0]);
    const int to_r = whole_x || (upright && x1 >= a[2] - 1 && x0 < a[2] - 1 && (x1 > a[2] || x1 - x0 >= WASH)) ||
                     (flat_r && (x1 == a[2] || x1 == a[2] - 1));
    const int to_t = whole_y || (upright && y0 <= a[1] && y1 > a[1] && (y0 < a[1] || y1 - y0 >= WASH)) || (flat_t && y0 == a[1]);
    const int to_b = whole_y || (upright && y1 >= a[3] - 1 && y0 < a[3] - 1 && (y1 > a[3] || y1 - y0 >= WASH)) ||
                     (flat_b && (y1 == a[3] || y1 == a[3] - 1));
    if (to_l || to_r)
        for (int i = 0; i < n; i++) x[i] = to_l && x[i] == x0 ? pa[0] : to_r && x[i] == x1 ? pa[2] + 1 : x[i];
    if (to_t || to_b)
        for (int i = 0; i < n; i++) y[i] = to_t && y[i] == y0 ? pa[1] : to_b && y[i] == y1 ? pa[3] + 1 : y[i];
}
static void spread(Gp0Vtx *v, int n, const Gp0Mode *m) {
    if (m->textured && (n != 4 || m->depth == 2)) return; /* (a frame's own pixels: grab_margins) */
    const Gp0State *s = &saved_state;
    int x[4], y[4];
    /* (the area's edges shifted as the vertices were) */
    const int a[4] = {s->area_x0 + cache.dx, s->area_y0 + cache.dy, s->area_x1 + 1 + cache.dx, s->area_y1 + 1 + cache.dy};
    for (int i = 0; i < n; i++) x[i] = v[i].x, y[i] = v[i].y;
    spread_xy(x, y, n, a, cache.pa, m->textured);
    for (int i = 0; i < n; i++) v[i].x = x[i], v[i].y = y[i];
}
/* (direct: the area as the PS1 has it is psx_wide_area, the plane's gp0_state's) */
void psx_wide_spread_t(int *x, int *y, int n, int textured) {
    const int a[4] = {psx_wide_area[0] + psx_wide_dx, psx_wide_area[1] + psx_wide_dy, psx_wide_area[2] + 1 + psx_wide_dx,
                      psx_wide_area[3] + 1 + psx_wide_dy};
    const int pa[4] = {gp0_state.area_x0, gp0_state.area_y0, gp0_state.area_x1, gp0_state.area_y1};
    spread_xy(x, y, n, a, pa, textured);
}
void psx_wide_spread(int *x, int *y, int n) { psx_wide_spread_t(x, y, n, 0); }
static void spread_direct(Gp0Vtx *t, const Gp0Vtx *v, int n, int textured) {
    int x[4], y[4];
    for (int i = 0; i < n; i++) t[i] = v[i], x[i] = v[i].x, y[i] = v[i].y;
    psx_wide_spread_t(x, y, n, textured);
    for (int i = 0; i < n; i++) t[i].x = x[i], t[i].y = y[i];
}



/* ---- screen grabs --------------------------------------------------------------------------------------------
 * Battle effects draw the frame on screen back over the one being drawn, scaled (zoom and feedback blurs, a summon's
 * picture: a grid of upright 15-bit textured quads sampling the other framebuffer, semi-transparent). VRAM has the
 * PS1's 320 columns of it; its plane has them all. A quad with an edge on the frame's edge is carried on into the
 * margins, sampling the source frame's plane at the quad's own scale (ops->grab): the parts of the quad, extended to
 * the plane's edges, outside the quad itself. */
/* a packet whose margins wide_grid.c draws itself (a screen grid it carries on): grab_margins leaves it */
__attribute__((weak)) int psx_wide_grid_owns(const void *packet) { (void)packet; return 0; }
static void grab_margins(const Gp0Mode *m, const int x[4], const int y[4], const int u[4], const int v[4], int kd,
                         const int fa[4], const int pa[4], int r, int g, int b) {
    if (!psx_wide_ops || !psx_wide_ops->grab || !m->textured || m->depth != 2) return;
    { extern const unsigned int *psx_gpu_packet;
      if (psx_wide_grid_owns(psx_gpu_packet)) return; }
    int xa = x[0], xb = x[0], ya = y[0], yb = y[0];
    for (int i = 1; i < 4; i++) {
        if (x[i] < xa) xa = x[i];
        if (x[i] > xb) xb = x[i];
        if (y[i] < ya) ya = y[i];
        if (y[i] > yb) yb = y[i];
    }
    if (xa == xb || ya == yb) return;
    int ua = 0, ub = 0, va = 0, vb = 0;
    for (int i = 0; i < 4; i++) { /* (upright, its texels mapped along each axis alone) */
        if ((x[i] != xa && x[i] != xb) || (y[i] != ya && y[i] != yb)) return;
        if (x[i] == xa) ua = u[i]; else ub = u[i];
        if (y[i] == ya) va = v[i]; else vb = v[i];
    }
    for (int i = 0; i < 4; i++)
        if (u[i] != (x[i] == xa ? ua : ub) || v[i] != (y[i] == ya ? va : vb)) return;
    const int to_l = xa <= fa[0], to_r = xb >= fa[2] - 1, to_t = ya <= fa[1], to_b = yb >= fa[3] - 1;
    if (!to_l && !to_r && !to_t && !to_b) return;
    /* (the source: the frame its texels lie in) */
    const int X = m->tx + ua, Y = m->ty + va;
    int ks = 0;
    for (; ks < WIDE_PLANES; ks++)
        if (plane[ks].used && X >= plane[ks].x && X < plane[ks].x + plane[ks].w && Y >= plane[ks].y && Y < plane[ks].y + plane[ks].h) break;
    if (ks == WIDE_PLANES) return;
    const float dudx = (float)(ub - ua) / (float)(xb - xa), dvdy = (float)(vb - va) / (float)(yb - ya);
    const float px0 = (float)(X - plane[ks].x + WIDE_X), py0 = (float)(Y - plane[ks].y + (WIDE_H - plane[ks].h) / 2);
    const int ex0 = to_l ? pa[0] : xa, ex1 = to_r ? pa[2] : xb, ey0 = to_t ? pa[1] : ya, ey1 = to_b ? pa[3] : yb;
    /* (left and right full height, top and bottom between them) */
    const int s[4][4] = {{ex0, ey0, xa, ey1}, {xb, ey0, ex1, ey1}, {xa, ey0, xb, ya}, {xa, yb, xb, ey1}};
    for (int i = 0; i < 4; i++) {
        if (s[i][2] <= s[i][0] || s[i][3] <= s[i][1]) continue;
        const float sx0 = px0 + (float)(s[i][0] - xa) * dudx, sx1 = px0 + (float)(s[i][2] - xa) * dudx;
        const float sy0 = py0 + (float)(s[i][1] - ya) * dvdy, sy1 = py0 + (float)(s[i][3] - ya) * dvdy;
        psx_wide_ops->grab(ks, sx0, sy0, sx1, sy1, kd, s[i][0], s[i][1], s[i][2] - s[i][0], s[i][3] - s[i][1], m->semi,
                           m->abr, m->raw, r, g, b);
    }
    plane[kd].drawn = tick;
}
static void grab_poly(const Gp0Mode *m, const Gp0Vtx *v, int n, int kd, const int fa[4], const int pa[4]) {
    if (n != 4 || !m->textured || m->depth != 2) return;
    int x[4], y[4], u[4], vv[4];
    for (int i = 0; i < 4; i++) x[i] = v[i].x, y[i] = v[i].y, u[i] = v[i].u, vv[i] = v[i].v;
    grab_margins(m, x, y, u, vv, kd, fa, pa, v[0].r, v[0].g, v[0].b);
}
/* (direct: the frame's area and the plane's, in the plane's coordinates, ends exclusive) */
static void direct_areas(int fa[4], int pa[4]) {
    fa[0] = psx_wide_area[0] + psx_wide_dx, fa[1] = psx_wide_area[1] + psx_wide_dy;
    fa[2] = psx_wide_area[2] + 1 + psx_wide_dx, fa[3] = psx_wide_area[3] + 1 + psx_wide_dy;
    pa[0] = gp0_state.area_x0, pa[1] = gp0_state.area_y0, pa[2] = gp0_state.area_x1 + 1, pa[3] = gp0_state.area_y1 + 1;
}


/* A grab's polygon drawn wide (a 15-bit one sampling a frame): the rectangle of it whose texels lie in that frame,
 * in the coordinates its corners are in. Zoomed out or shifted, a grab's polygons reach past the frame, and their
 * parts there sample VRAM past it: below a battle's 218 lines, rows that aren't the picture (a strip of junk along
 * the bottom margin: Doomsday's blur, Phoenix's heat haze). The PS1's drawing area cut them; wide, the area is the
 * plane's. An axis is cut where the polygon's texture coordinate on it follows its screen coordinate on it alone
 * (u of x, v of y: upright quads, and sheared ones such as Phoenix's); on an axis where it doesn't, its texels must
 * all lie in the frame. 0: nothing to cut, or a polygon this can't cut (drawn as it is). */
typedef struct { float x, y, s, t; } CVtx; /* (a polygon's corner: where, and its texel in its source's plane) */
static struct { int ok, k, n, p[4], c[4]; CVtx v[4]; } rest; /* (grab_clip's: grab_rest's) */
static int grab_clip(const Gp0Mode *m, const Gp0Vtx *v, int n, int c[4]) {
    if ((n != 4 && n != 3) || !m->textured || m->depth != 2) return 0;
    int u0 = v[0].u, v0 = v[0].v;
    for (int i = 1; i < n; i++) {
        if (v[i].u < u0) u0 = v[i].u;
        if (v[i].v < v0) v0 = v[i].v;
    }
    const int X = m->tx + u0, Y = m->ty + v0;
    int k = 0;
    for (; k < WIDE_PLANES; k++)
        if (plane[k].used && X >= plane[k].x && X < plane[k].x + plane[k].w && Y >= plane[k].y && Y < plane[k].y + plane[k].h) break;
    if (k == WIDE_PLANES) return 0;
    const int top = (WIDE_H - plane[k].h) / 2;
    float lo[2], hi[2], plo[2], phi[2], tr[2][4];
    int cut = 0, whole = 0;
    extern const unsigned int *psx_gpu_packet;
    const int owned = psx_wide_grid_owns(psx_gpu_packet);
    for (int ax = 0; ax < 2; ax++) {
        float p[4];
        for (int i = 0; i < n; i++) {
            p[i] = (float)(ax ? v[i].y : v[i].x);
            tr[ax][i] = ax ? (float)(m->ty + v[i].v - plane[k].y) : (float)(m->tx + v[i].u - plane[k].x); /* (frame's) */
        }
        int a = 0, b = 0;
        for (int i = 1; i < n; i++) {
            if (p[i] < p[a]) a = i;
            if (p[i] > p[b]) b = i;
        }
        if (p[a] == p[b]) return 0;
        const float fw = (float)(ax ? plane[k].h : plane[k].w), gm = (float)(ax ? top : WIDE_X);
        const float slope = (tr[ax][b] - tr[ax][a]) / (p[b] - p[a]);
        float tmin = tr[ax][0], tmax = tr[ax][0];
        int affine = 1;
        for (int i = 0; i < n; i++) {
            const float e = tr[ax][i] - (tr[ax][a] + slope * (p[i] - p[a]));
            if (e > 1.0f || e < -1.0f) affine = 0;
            if (tr[ax][i] < tmin) tmin = tr[ax][i];
            if (tr[ax][i] > tmax) tmax = tr[ax][i];
        }
        lo[ax] = plo[ax] = p[a], hi[ax] = phi[ax] = p[b];
        /* (a cell of a grid wide_grid.c carries on: drawn as its cells beyond are, from the plane, the same rasterizer
         * on both sides of their seam (else a dashed line along the grid's edge); cut to the plane's texels as below) */
        if (owned) whole = 1;
        if (owned ? tmin >= -gm && tmax <= fw + gm : tmin >= 0 && tmax <= fw) continue; /* (nothing to cut) */
        if (!affine || slope == 0) { /* (turned: no rectangle to cut it to. Drawn whole from the plane, if all of it
                                      * lies there: a turned grid's cells reaching the rows below a battle's 218) */
            if (tmin < -gm || tmax > fw + gm) return 0;
            whole = 1;
            continue;
        }
        const float f[2] = {0, fw}, g[2] = {-gm, fw + gm};
        float e0 = p[a] + (f[0] - tr[ax][a]) / slope, e1 = p[a] + (f[1] - tr[ax][a]) / slope;
        if (e0 > e1) { const float t = e0; e0 = e1, e1 = t; }
        if (e0 > lo[ax]) lo[ax] = e0;
        if (e1 < hi[ax]) hi[ax] = e1;
        e0 = p[a] + (g[0] - tr[ax][a]) / slope, e1 = p[a] + (g[1] - tr[ax][a]) / slope;
        if (e0 > e1) { const float t = e0; e0 = e1, e1 = t; }
        if (e0 > plo[ax]) plo[ax] = e0;
        if (e1 < phi[ax]) phi[ax] = e1;
        cut = 1;
    }
    if (!cut && !whole) return 0;
    if (whole && (!psx_wide_ops || !psx_wide_ops->grab4)) return 0;
    c[0] = (int)lo[0], c[1] = (int)lo[1], c[2] = (int)hi[0] - 1, c[3] = (int)hi[1] - 1; /* (inclusive, as an area) */
    if (whole) c[0] = (int)plo[0], c[2] = c[0] - 1; /* (none of it from the frame) */
    /* (and the rest of it, as far as the source's plane reaches: drawn from there, as the frame's own part from the
     * frame: a feedback blur's zoomed-out picture carried on into the margins, not left with the frame before's) */
    rest.ok = 0;
    if (!psx_wide_ops || !psx_wide_ops->grab4) return 1;
    rest.ok = 1, rest.k = k, rest.n = n;
    rest.p[0] = (int)plo[0], rest.p[1] = (int)plo[1], rest.p[2] = (int)phi[0], rest.p[3] = (int)phi[1];
    rest.c[0] = c[0], rest.c[1] = c[1], rest.c[2] = c[2] + 1, rest.c[3] = c[3] + 1;
    for (int i = 0; i < n; i++)
        rest.v[i] = (CVtx){(float)v[i].x, (float)v[i].y, tr[0][i] + WIDE_X, tr[1][i] + (float)top};
    return 1;
}
/* a convex polygon's part on one side of x (ax 0) or y (ax 1) = e: keep >= e (ge) or < e */
static int clip_side(const CVtx *in, int n, CVtx *out, int ax, float e, int ge) {
    int m = 0;
    for (int i = 0; i < n; i++) {
        const CVtx *a = &in[i], *b = &in[(i + 1) % n];
        const float da = (ax ? a->y : a->x) - e, db = (ax ? b->y : b->x) - e;
        const int ia = ge ? da >= 0 : da < 0, ib = ge ? db >= 0 : db < 0;
        if (ia) out[m++] = *a;
        if (ia != ib) {
            const float t = da / (da - db);
            out[m++] = (CVtx){a->x + (b->x - a->x) * t, a->y + (b->y - a->y) * t, a->s + (b->s - a->s) * t, a->t + (b->t - a->t) * t};
        }
    }
    return m;
}
/* the polygon's parts outside its frame-sampling rectangle and inside its plane-sampling one, from the plane: up to
 * four strips round the first (left, right full height; top, bottom between), each of the PS1's triangles of it cut
 * to them (its texels as the PS1 maps them, a triangle at a time). kd the plane drawn into */
static void grab_rest(const Gp0Mode *m, int kd, int r, int g, int b) {
    if (!rest.ok) return;
    const int *P = rest.p, *C = rest.c;
    const int s[4][4] = {{P[0], P[1], C[0], P[3]}, {C[2], P[1], P[2], P[3]}, {C[0], P[1], C[2], C[1]}, {C[0], C[3], C[2], P[3]}};
    static const int tri[2][3] = {{0, 1, 2}, {1, 3, 2}};
    static float S[8 * 64], D[8 * 64];
    int q = 0;
    for (int i = 0; i < 4; i++) {
        int x0 = s[i][0], y0 = s[i][1], x1 = s[i][2], y1 = s[i][3];
        if (x0 < P[0]) x0 = P[0];
        if (x1 > P[2]) x1 = P[2];
        if (y0 < P[1]) y0 = P[1];
        if (y1 > P[3]) y1 = P[3];
        if (x1 <= x0 || y1 <= y0) continue;
        for (int t = 0; t < (rest.n == 4 ? 2 : 1); t++) {
            CVtx a[8], z[8];
            int k = 3;
            for (int j = 0; j < 3; j++) a[j] = rest.v[tri[t][j]];
            k = clip_side(a, k, z, 0, (float)x0, 1), k = clip_side(z, k, a, 0, (float)x1, 0);
            k = clip_side(a, k, z, 1, (float)y0, 1), k = clip_side(z, k, a, 1, (float)y1, 0);
            for (int j = 1; j + 1 < k && q < 64; j++, q++) { /* (a fan, each triangle a quad with its last corner twice) */
                const CVtx *w[4] = {&a[0], &a[j], &a[j + 1], &a[j + 1]};
                for (int h = 0; h < 4; h++)
                    S[8 * q + 2 * h] = w[h]->s, S[8 * q + 2 * h + 1] = w[h]->t, D[8 * q + 2 * h] = w[h]->x, D[8 * q + 2 * h + 1] = w[h]->y;
            }
        }
    }
    if (!q) return;
    psx_wide_ops->grab4(rest.k, S, kd, D, q, m->semi, m->abr, m->raw, r, g, b, NULL);
    plane[kd].drawn = tick;
}
/* a grab's polygon wholly outside the PS1's drawing area fa (ends exclusive): the PS1 drew none of it, and the
 * polygons reaching the area's edge carry the picture on past it (grab_margins, grab_rest). Drawn too, it went over
 * theirs twice (a grid's row below a battle's 218 lines: an additive white strip). Not a turned grid's cell
 * wide_grid.c carries on (its cells beyond the grid's own are drawn there, not by its neighbours here) */
static int grab_beyond(const Gp0Mode *m, const Gp0Vtx *v, int n, const int fa[4]) {
    if ((n != 4 && n != 3) || !m->textured || m->depth != 2) return 0;
    int xa = v[0].x, xb = v[0].x, ya = v[0].y, yb = v[0].y, u0 = v[0].u, v0 = v[0].v;
    for (int i = 1; i < n; i++) {
        if (v[i].x < xa) xa = v[i].x;
        if (v[i].x > xb) xb = v[i].x;
        if (v[i].y < ya) ya = v[i].y;
        if (v[i].y > yb) yb = v[i].y;
        if (v[i].u < u0) u0 = v[i].u;
        if (v[i].v < v0) v0 = v[i].v;
    }
    if (xb > fa[0] && xa < fa[2] && yb > fa[1] && ya < fa[3]) return 0;
    const int X = m->tx + u0, Y = m->ty + v0;
    int k = 0;
    for (; k < WIDE_PLANES; k++)
        if (plane[k].used && X >= plane[k].x && X < plane[k].x + plane[k].w && Y >= plane[k].y && Y < plane[k].y + plane[k].h) break;
    if (k == WIDE_PLANES) return 0;
    extern const unsigned int *psx_gpu_packet;
    return !psx_wide_grid_owns(psx_gpu_packet);
}
/* the drawing area narrowed to c (inclusive) for a primitive, and back */
static Gp0State clip_saved;
static int clip_begin(const int c[4]) {
    clip_saved = gp0_state;
    if (c[0] > gp0_state.area_x0) gp0_state.area_x0 = c[0];
    if (c[1] > gp0_state.area_y0) gp0_state.area_y0 = c[1];
    if (c[2] < gp0_state.area_x1) gp0_state.area_x1 = c[2];
    if (c[3] < gp0_state.area_y1) gp0_state.area_y1 = c[3];
    return gp0_state.area_x0 <= gp0_state.area_x1 && gp0_state.area_y0 <= gp0_state.area_y1;
}
static void clip_end(void) { gp0_state = clip_saved; }

/* (direct: the vertices are the plane's already; an untextured one across the area spread) */
static void w_poly(const Gp0Mode *m, const Gp0Vtx *v, int n) {
    if (psx_wide_direct) {
        Gp0Vtx t[4];
        if (psx_wide_pass && n <= 4 && (!m->textured || (n == 4 && m->depth != 2))) spread_direct(t, v, n, m->textured), v = t;
        int c[4];
        if (psx_wide_pass && n >= 3) {
            int fa[4], pa[4];
            direct_areas(fa, pa);
            if (grab_beyond(m, v, n, fa)) return;
        }
        if (psx_wide_pass && grab_clip(m, v, n, c)) { /* (a grab's quad: its parts sampling past its frame cut) */
            if (clip_begin(c)) inner->poly(m, v, n);
            clip_end();
            grab_rest(m, psx_wide_pass - 1, v[0].r, v[0].g, v[0].b); /* (and those, from the plane) */
        } else
            inner->poly(m, v, n);
        if (psx_wide_pass && n == 4 && m->textured && m->depth == 2) {
            int fa[4], pa[4];
            direct_areas(fa, pa);
            grab_poly(m, v, n, psx_wide_pass - 1, fa, pa);
        }
        return;
    }
    inner->poly(m, v, n);
    const int k = area_plane();
    if (k < 0) return;
    Gp0Vtx t[4];
    for (int i = 0; i < n; i++) t[i] = v[i], t[i].x += cache.dx, t[i].y += cache.dy;
    {
        const Gp0State *st = &gp0_state;
        const int fa[4] = {st->area_x0 + cache.dx, st->area_y0 + cache.dy, st->area_x1 + 1 + cache.dx, st->area_y1 + 1 + cache.dy};
        if (grab_beyond(m, t, n, fa)) return;
    }
    pass_begin(k);
    spread(t, n, m);
    int c[4];
    if (grab_clip(m, t, n, c)) { /* (a grab's quad: its parts sampling past its frame cut) */
        if (clip_begin(c)) inner->poly(m, t, n);
        clip_end();
        grab_rest(m, k, t[0].r, t[0].g, t[0].b); /* (and those, from the plane) */
    } else
        inner->poly(m, t, n);
    pass_end();
    if (n == 4 && m->textured && m->depth == 2) {
        const Gp0State *st = &saved_state;
        const int fa[4] = {st->area_x0 + cache.dx, st->area_y0 + cache.dy, st->area_x1 + 1 + cache.dx, st->area_y1 + 1 + cache.dy};
        const int pa[4] = {cache.pa[0], cache.pa[1], cache.pa[2] + 1, cache.pa[3] + 1};
        grab_poly(m, t, n, k, fa, pa);
    }
}
static void w_line(const Gp0Mode *m, const Gp0Vtx *a, const Gp0Vtx *b) {
    inner->line(m, a, b);
    if (psx_wide_direct) return;
    const int k = area_plane();
    if (k < 0) return;
    Gp0Vtx t[2] = {*a, *b};
    for (int i = 0; i < 2; i++) t[i].x += cache.dx, t[i].y += cache.dy;
    pass_begin(k);
    inner->line(m, &t[0], &t[1]);
    pass_end();
}
/* A large textured rectangle (a sprite: an effect's smoke or veil, 64 or more each way) that crosses the area's top
 * or bottom edge and ends inside the margin: laid out to cover the PS1's screen (Madeen's smoke to row 224, the
 * battle's area 218), it stops a few lines short of the plane's edge, a dark band below it. Drawn as a quad stretched
 * to that edge (at most 11 lines on 64 or more). a: the area, pa: the plane's, ends exclusive. 0: not such a one */
static int rect_stretch(const Gp0Mode *m, const Gp0Vtx *v, int w, int h, const int a[4], const int pa[4], Gp0Vtx q[4]) {
    if (!m->textured || w < 64 || h < 64 || v->u + w > 255 || v->v + h > 255) return 0;
    const int y0 = v->y, y1 = v->y + h;
    const int top = y0 < a[1] && y0 > pa[1] && y1 > a[1], bot = y1 > a[3] && y1 < pa[3] && y0 < a[3];
    if (!top && !bot) return 0;
    const int Y0 = top ? pa[1] : y0, Y1 = bot ? pa[3] : y1;
    for (int i = 0; i < 4; i++) {
        q[i] = *v;
        q[i].x = v->x + (i & 1 ? w : 0), q[i].y = i & 2 ? Y1 : Y0;
        q[i].u = v->u + (i & 1 ? w : 0), q[i].v = v->v + (i & 2 ? h : 0);
    }
    return 1;
}
static void w_rect(const Gp0Mode *m, const Gp0Vtx *v, int w, int h) {
    if (psx_wide_direct) {
        if (psx_wide_pass && !m->textured) {
            Gp0Vtx t[2] = {*v, *v};
            t[1].x += w, t[1].y += h;
            spread_direct(t, t, 2, 0);
            inner->rect(m, &t[0], t[1].x - t[0].x, t[1].y - t[0].y);
            return;
        }
        if (psx_wide_pass && inner->poly) {
            int fa[4], pa[4];
            Gp0Vtx q[4];
            direct_areas(fa, pa);
            if (rect_stretch(m, v, w, h, fa, pa, q)) {
                Gp0Mode mq = *m;
                mq.gouraud = 0;
                inner->poly(&mq, q, 4);
                return;
            }
        }
        inner->rect(m, v, w, h);
        return;
    }
    inner->rect(m, v, w, h);
    const int k = area_plane();
    if (k < 0) return;
    Gp0Vtx t[2] = {*v, *v};
    t[0].x += cache.dx, t[0].y += cache.dy;
    t[1].x = t[0].x + w, t[1].y = t[0].y + h;
    const int fa[4] = {gp0_state.area_x0 + cache.dx, gp0_state.area_y0 + cache.dy, gp0_state.area_x1 + 1 + cache.dx,
                       gp0_state.area_y1 + 1 + cache.dy};
    const int pa[4] = {cache.pa[0], cache.pa[1], cache.pa[2] + 1, cache.pa[3] + 1};
    Gp0Vtx q[4];
    pass_begin(k);
    if (inner->poly && rect_stretch(m, &t[0], w, h, fa, pa, q)) {
        Gp0Mode mq = *m;
        mq.gouraud = 0;
        inner->poly(&mq, q, 4);
    } else {
        spread(t, 2, m);
        inner->rect(m, &t[0], t[1].x - t[0].x, t[1].y - t[0].y);
    }
    pass_end();
}
/* (the backend's own fast paths take a primitive's words as they are: in a frame, given to the decoder instead) */
static int w_sprite16(unsigned int tp, unsigned int cmd, unsigned int xy, unsigned int uvc) {
    if (psx_wide_on && !psx_wide_direct && area_plane() >= 0) return 0;
    return inner->sprite16(tp, cmd, xy, uvc);
}
static int w_poly1(const unsigned int *w) {
    if (psx_wide_on && !psx_wide_direct && area_plane() >= 0) return 0;
    const int r = inner->poly1(w);
    /* (a textured quad, flat: POLY_FT4's words, the 3DS's fast path) */
    if (r && psx_wide_pass && (w[0] >> 26) == (0x2C >> 2) && ((w[4] >> 16) >> 7 & 3) == 2) {
        const unsigned tp = w[4] >> 16;
        Gp0Mode m = {1, (int)(w[0] >> 24) & 1, (int)(w[0] >> 25) & 1, 0, (int)(tp >> 5) & 3, 2, (int)(tp & 15) * 64,
                     (int)((tp >> 4) & 1) * 256, 0, 0};
        int x[4], y[4], u[4], v[4], fa[4], pa[4];
        for (int i = 0; i < 4; i++) {
            const unsigned xy = w[1 + 2 * i], uv = w[2 + 2 * i];
            x[i] = (int)(xy & 0x7FF) - (int)((xy & 0x400) << 1) + gp0_state.ofs_x;
            y[i] = (int)((xy >> 16) & 0x7FF) - (int)((xy >> 15) & 0x800) + gp0_state.ofs_y;
            u[i] = uv & 0xFF, v[i] = (uv >> 8) & 0xFF;
        }
        direct_areas(fa, pa);
        grab_margins(&m, x, y, u, v, psx_wide_pass - 1, fa, pa, w[0] & 0xFF, (w[0] >> 8) & 0xFF, (w[0] >> 16) & 0xFF);
    }
    return r;
}

void psx_wide_wrap(void) {
    if (!gp0_backend || gp0_backend == &wrapped) return;
    inner = gp0_backend;
    wrapped = *inner;
    if (inner->poly) wrapped.poly = w_poly;
    if (inner->line) wrapped.line = w_line;
    if (inner->rect) wrapped.rect = w_rect;
    if (inner->sprite16) wrapped.sprite16 = w_sprite16;
    if (inner->poly1) wrapped.poly1 = w_poly1;
    gp0_backend = &wrapped;
}

/* ---- direct (ops.once): the drawing state the plane's while a frame is drawn ----------------------------------
 * gp0_state's area and offset are the plane's while the area set is inside the frame PutDrawEnv began: every way a
 * primitive is drawn (the decoder, the backend's own walks of the packets) puts it in the plane as it would have put
 * it in the frame, once. What the PS1 set is kept here (and psx_wide_area while in a plane) */
static int raw_area[4], raw_ofs[2];
static void direct_apply(void) {
    Gp0State *s = &gp0_state;
    int x, y, w, h, r[4], k = -1;
    psx_gpu_draw_area(&x, &y, &w, &h);
    if (is_frame(w, h) && raw_area[0] >= x && raw_area[1] >= y && raw_area[2] < x + w && raw_area[3] < y + h) {
        k = plane_for(x, y, w, h);
        if (!to_plane(k, raw_area[0], raw_area[1], raw_area[2] + 1, raw_area[3] + 1, 1, r)) k = -1;
    }
    if (k < 0) {
        s->area_x0 = raw_area[0], s->area_y0 = raw_area[1], s->area_x1 = raw_area[2], s->area_y1 = raw_area[3];
        s->ofs_x = raw_ofs[0], s->ofs_y = raw_ofs[1];
        psx_wide_pass = 0;
        return;
    }
    psx_wide_dx = WIDE_X - x, psx_wide_dy = (WIDE_H - h) / 2 - y;
    s->area_x0 = r[0], s->area_y0 = r[1], s->area_x1 = r[2] - 1, s->area_y1 = r[3] - 1;
    s->ofs_x = raw_ofs[0] + psx_wide_dx, s->ofs_y = raw_ofs[1] + psx_wide_dy;
    for (int i = 0; i < 4; i++) psx_wide_area[i] = raw_area[i];
    psx_wide_pass = k + 1;
    plane[k].drawn = tick;
}
/* gp0.c: GP0 E3 (0), E4 (1) or E5 (2) has just set gp0_state's field as the PS1 has it */
void psx_wide_cmd(int which) {
    const Gp0State *s = &gp0_state;
    if (which == 0) raw_area[0] = s->area_x0, raw_area[1] = s->area_y0;
    else if (which == 1) raw_area[2] = s->area_x1, raw_area[3] = s->area_y1;
    else raw_ofs[0] = s->ofs_x, raw_ofs[1] = s->ofs_y;
    direct_apply();
}
static void direct_set(int on) {
    Gp0State *s = &gp0_state;
    if (on == psx_wide_direct) return;
    if (on) {
        raw_area[0] = s->area_x0, raw_area[1] = s->area_y0, raw_area[2] = s->area_x1, raw_area[3] = s->area_y1;
        raw_ofs[0] = s->ofs_x, raw_ofs[1] = s->ofs_y;
        psx_wide_direct = 1;
        direct_apply();
    } else {
        s->area_x0 = raw_area[0], s->area_y0 = raw_area[1], s->area_x1 = raw_area[2], s->area_y1 = raw_area[3];
        s->ofs_x = raw_ofs[0], s->ofs_y = raw_ofs[1];
        psx_wide_direct = psx_wide_pass = 0;
    }
}

/* the PS1's drawing area and offset while gp0_state holds the plane's (GetDrawEnv2: the GPU's registers as the game
 * set them) */
void psx_wide_raw(int area[4], int ofs[2]) {
    for (int i = 0; i < 4; i++) area[i] = raw_area[i];
    ofs[0] = raw_ofs[0], ofs[1] = raw_ofs[1];
}
/* a walk paused and resumed (gpu.c): what the drawing in between changed of the walk's, put back with its gp0_state */
void psx_wide_ctx_get(PsxWideCtx *c) {
    for (int i = 0; i < 4; i++) c->raw_area[i] = raw_area[i], c->area[i] = psx_wide_area[i];
    c->raw_ofs[0] = raw_ofs[0], c->raw_ofs[1] = raw_ofs[1];
    c->pass = psx_wide_pass, c->dx = psx_wide_dx, c->dy = psx_wide_dy, c->direct = psx_wide_direct;
}
_Static_assert(sizeof(PsxWideCtx) <= sizeof(((Gp0Saved *)0)->wide), "Gp0Saved too small");
void gp0_save(Gp0Saved *s) { s->gp0 = gp0_state, psx_wide_ctx_get((PsxWideCtx *)s->wide); }
void gp0_restore(const Gp0Saved *s) { gp0_state = s->gp0, psx_wide_ctx_set((const PsxWideCtx *)s->wide); }
void psx_wide_ctx_set(const PsxWideCtx *c) {
    if (c->direct != psx_wide_direct) return; /* (wide came on or went off meanwhile: its own state stands) */
    for (int i = 0; i < 4; i++) raw_area[i] = c->raw_area[i], psx_wide_area[i] = c->area[i];
    raw_ofs[0] = c->raw_ofs[0], raw_ofs[1] = c->raw_ofs[1];
    psx_wide_pass = c->pass, psx_wide_dx = c->dx, psx_wide_dy = c->dy;
}

/* PutDrawEnv's: whether the scene is wide is decided as each frame's drawing begins */
void psx_wide_env(void) {
    tick++;
    const int on = port_wide_wanted() && psx_wide_ops;
    if (on && !psx_wide_on)
        for (int k = 0; k < WIDE_PLANES; k++) plane[k].used = 0; /* (what they held is from before: drawn afresh) */
    if (on != psx_wide_on) {
        port_log("wide: %s\n", on ? "on" : "off");
        const PsxWideOps *ops = on ? psx_wide_ops : last_ops;
        if (ops && ops->state) ops->state(on);
    }
    if (on) last_ops = psx_wide_ops;
    psx_wide_on = on;
    direct_set(on && psx_wide_ops->once);
    if (psx_wide_direct) direct_apply(); /* (the frame begun: its plane, the PS1's state as it was until set again) */
}

/* every plane's margins black (the encounter swirl: field_wide.c) */
void psx_wide_margins_black(void) {
    if (!psx_wide_on) return;
    for (int k = 0; k < WIDE_PLANES; k++) {
        if (!plane[k].used) continue;
        const int top = (WIDE_H - plane[k].h) / 2, bottom = top + plane[k].h;
        psx_wide_ops->fill(k, 0, 0, WIDE_X, WIDE_H, 0);
        psx_wide_ops->fill(k, WIDE_X + plane[k].w, 0, WIDE_W - WIDE_X - plane[k].w, WIDE_H, 0);
        if (top > 0) psx_wide_ops->fill(k, WIDE_X, 0, plane[k].w, top, 0);
        if (bottom < WIDE_H) psx_wide_ops->fill(k, WIDE_X, bottom, plane[k].w, WIDE_H - bottom, 0);
        plane[k].drawn = tick;
    }
}

/* a quad into the plane of the frame being drawn (psx_wide.h): the walk's own drawing area's frame, the source the
 * frame at (src_x, src_y) */
static void grab4_now(int src_x, int src_y, const float *s, const float *d, int n, int semi, int abr, int raw, int r, int g,
                      int b, const unsigned char *rgb) {
    if (!psx_wide_on || !psx_wide_ops || !psx_wide_ops->grab4) return;
    int x, y, w, h, ks = -1, kd = -1;
    psx_gpu_draw_area(&x, &y, &w, &h);
    for (int k = 0; k < WIDE_PLANES; k++) {
        if (!plane[k].used) continue;
        if (plane[k].x == x && plane[k].y == y) kd = k;
        if (src_x >= plane[k].x && src_x < plane[k].x + plane[k].w && src_y >= plane[k].y && src_y < plane[k].y + plane[k].h) ks = k;
    }
    if (kd < 0 || ks < 0 || ks == kd) return;
    static float q[8 * 64], t[8 * 64];
    if (n > 64) n = 64;
    const int top = (WIDE_H - plane[kd].h) / 2, stop = (WIDE_H - plane[ks].h) / 2;
    for (int i = 0; i < 4 * n; i++) {
        q[2 * i] = d[2 * i] + WIDE_X, q[2 * i + 1] = d[2 * i + 1] + (float)top;
        t[2 * i] = s[2 * i] + WIDE_X, t[2 * i + 1] = s[2 * i + 1] + (float)stop;
    }
    psx_wide_ops->grab4(ks, t, kd, q, n, semi, abr, raw, r, g, b, rgb);
    plane[kd].drawn = tick;
}

void psx_wide_grab4_now(int src_x, int src_y, const float *s, const float *d, int n, int semi, int abr, int raw, int r,
                        int g, int b) {
    grab4_now(src_x, src_y, s, d, n, semi, abr, raw, r, g, b, NULL);
}
void psx_wide_grab4g_now(int src_x, int src_y, const float *s, const float *d, int n, int semi, int abr, int raw,
                         const unsigned char *rgb) {
    grab4_now(src_x, src_y, s, d, n, semi, abr, raw, 128, 128, 128, rgb);
}

/* ---- VRAM written outside the decoder ----------------------------------------------------------------------- */
void psx_wide_fill(int x, int y, int w, int h, unsigned short c) {
    int r[4];
    if (!psx_wide_on) return;
    for (int k = 0; k < WIDE_PLANES; k++)
        if (plane[k].used && to_plane(k, x, y, x + w, y + h, 1, r))
            psx_wide_ops->fill(k, r[0], r[1], r[2] - r[0], r[3] - r[1], c), plane[k].drawn = tick;
}

/* a copy from a frame to a frame takes the margins along where its source reaches the frame's edge (the battle's
 * display-to-draw copy, in strips); into a frame from elsewhere, only the frame's part */
void psx_wide_copy(int sx, int sy, int dx, int dy, int w, int h) {
    int rs[4], rd[4];
    if (!psx_wide_on) return;
    for (int kd = 0; kd < WIDE_PLANES; kd++) {
        if (!plane[kd].used || !to_plane(kd, dx, dy, dx + w, dy + h, 0, rd)) continue;
        int ks = 0;
        for (; ks < WIDE_PLANES; ks++)
            if (plane[ks].used && plane[ks].w == plane[kd].w && plane[ks].h == plane[kd].h &&
                to_plane(ks, sx, sy, sx + w, sy + h, 0, rs))
                break;
        if (ks < WIDE_PLANES && sx - plane[ks].x == dx - plane[kd].x && sy - plane[ks].y == dy - plane[kd].y) {
            /* (the same place in another frame: with the margins its edges reach) */
            to_plane(ks, sx, sy, sx + w, sy + h, 1, rs);
            psx_wide_ops->copy(ks, rs[0], rs[1], kd, rs[0], rs[1], rs[2] - rs[0], rs[3] - rs[1]);
        } else if (ks < WIDE_PLANES) { /* (moved within frames: as the PS1 moves it) */
            psx_wide_ops->copy(ks, rs[0], rs[1], kd, rd[0], rd[1], rs[2] - rs[0], rs[3] - rs[1]);
        } else { /* (from elsewhere in VRAM: an image put into the frame) */
            psx_wide_ops->load(kd, rd[0], rd[1], sx + (rd[0] - WIDE_X + plane[kd].x - dx),
                               sy + (rd[1] - (WIDE_H - plane[kd].h) / 2 + plane[kd].y - dy), rd[2] - rd[0], rd[3] - rd[1]);
        }
        plane[kd].drawn = tick;
    }
}

void psx_wide_load(int x, int y, int w, int h) {
    int r[4];
    if (!psx_wide_on) return;
    for (int k = 0; k < WIDE_PLANES; k++)
        if (plane[k].used && to_plane(k, x, y, x + w, y + h, 0, r))
            psx_wide_ops->load(k, r[0], r[1], plane[k].x + r[0] - WIDE_X, plane[k].y + r[1] - (WIDE_H - plane[k].h) / 2,
                               r[2] - r[0], r[3] - r[1]);
}

int psx_wide_shown(int x, int y, int *oy) {
    static int last_x = -1, last_y = -1;
    if (!psx_wide_on) return -1;
    for (int k = 0; k < WIDE_PLANES; k++) {
        if (!plane[k].used || plane[k].x != x || plane[k].y != y) continue;
        /* (the display moved onto it: what was drawn into it since it was taken is a whole frame) */
        if (x != last_x || y != last_y) plane[k].complete = 1;
        last_x = x, last_y = y;
        if (!plane[k].complete || tick - plane[k].drawn > 16) return -1;
        if (oy) *oy = (WIDE_H - plane[k].h) / 2;
        return k;
    }
    last_x = x, last_y = y;
    return -1;
}

/* ---- the software renderer's planes (PC) -------------------------------------------------------------------- */
extern unsigned short *psx_vram;
static unsigned short *soft[WIDE_PLANES];
unsigned short *psx_wide_plane(int k) {
    if (!soft[k] && !(soft[k] = calloc(1024 * 512, 2))) abort();
    return soft[k];
}
static void soft_fill(int k, int x, int y, int w, int h, unsigned short c) {
    unsigned short *p = psx_wide_plane(k);
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++) p[j * 1024 + i] = c;
}
static void soft_copy(int ks, int sx, int sy, int kd, int dx, int dy, int w, int h) {
    unsigned short *s = psx_wide_plane(ks), *d = psx_wide_plane(kd);
    for (int j = 0; j < h; j++) memmove(&d[(dy + j) * 1024 + dx], &s[(sy + j) * 1024 + sx], (size_t)w * 2);
}
static void soft_load(int k, int x, int y, int sx, int sy, int w, int h) {
    unsigned short *d = psx_wide_plane(k);
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) d[(y + j) * 1024 + x + i] = psx_vram[((sy + j) & 511) * 1024 + ((sx + i) & 1023)];
}
static unsigned short soft_blend(unsigned short bk, unsigned short f, int abr) {
    int c[3];
    for (int i = 0; i < 3; i++) {
        const int b = (bk >> (5 * i)) & 31, t = (f >> (5 * i)) & 31;
        int o = abr == 0 ? (b + t) >> 1 : abr == 1 ? b + t : abr == 2 ? b - t : b + (t >> 2);
        c[i] = o < 0 ? 0 : o > 31 ? 31 : o;
    }
    return (unsigned short)(c[0] | c[1] << 5 | c[2] << 10);
}
static void soft_grab(int ks, float sx0, float sy0, float sx1, float sy1, int kd, int dx, int dy, int w, int h, int semi,
                      int abr, int raw, int r, int g, int b) {
    const unsigned short *s = psx_wide_plane(ks);
    unsigned short *d = psx_wide_plane(kd);
    const int mod[3] = {r, g, b};
    for (int j = 0; j < h; j++) {
        const int sy = (int)(sy0 + (sy1 - sy0) * ((float)j + 0.5f) / (float)h);
        if (dy + j < 0 || dy + j >= WIDE_H || sy < 0 || sy >= WIDE_H) continue;
        for (int i = 0; i < w; i++) {
            const int sx = (int)(sx0 + (sx1 - sx0) * ((float)i + 0.5f) / (float)w);
            if (dx + i < 0 || dx + i >= 1024 || sx < 0 || sx >= 1024) continue;
            const unsigned short t = s[sy * 1024 + sx];
            if (!t) continue; /* (texel 0: transparent) */
            unsigned short c = t & 0x7FFF;
            if (!raw) {
                int o = 0;
                for (int k = 0; k < 3; k++) {
                    int v = ((c >> (5 * k)) & 31) * mod[k] / 128;
                    o |= (v > 31 ? 31 : v) << (5 * k);
                }
                c = (unsigned short)o;
            }
            unsigned short *p = &d[(dy + j) * 1024 + dx + i];
            if (gp0_state.check_mask && (*p & 0x8000)) continue; /* (the GPU's mask bits, as the frame's own) */
            *p = (semi && (t & 0x8000) ? soft_blend(*p, c, abr) : c) | (t & 0x8000) | (gp0_state.set_mask ? 0x8000 : 0);
        }
    }
}
/* a pixel centre inside a triangle, those on an edge to one of the two triangles sharing it (the top-left rule: a
 * grab's quads added, a seam drawn twice is a bright line) */
static float tri_e(const float *a, const float *b, float x, float y) { return (b[0] - a[0]) * (y - a[1]) - (b[1] - a[1]) * (x - a[0]); }
static int tri_in(const float *d0, const float *d1, const float *d2, float den, float x, float y) {
    const float *e[3][2] = {{d1, d2}, {d2, d0}, {d0, d1}};
    for (int i = 0; i < 3; i++) {
        const float *a = den > 0 ? e[i][0] : e[i][1], *b = den > 0 ? e[i][1] : e[i][0];
        const float w = tri_e(a, b, x, y);
        if (w < 0 || (w == 0 && !(b[1] - a[1] < 0 || (b[1] == a[1] && b[0] - a[0] > 0)))) return 0;
    }
    return 1;
}
/* a textured triangle into plane kd from plane ks (affine, the pixel centres; a 15-bit texel as soft_grab's) */
static void soft_tri(const unsigned short *src, unsigned short *dst, const float *d0, const float *d1, const float *d2,
                     const float *s0, const float *s1, const float *s2, int semi, int abr, int raw, const int mod[3][3]) {
    const float den = (d1[0] - d0[0]) * (d2[1] - d0[1]) - (d2[0] - d0[0]) * (d1[1] - d0[1]);
    if (den == 0) return;
    float fx0 = d0[0], fx1 = d0[0], fy0 = d0[1], fy1 = d0[1];
    const float *dv[3] = {d0, d1, d2};
    for (int i = 1; i < 3; i++) {
        if (dv[i][0] < fx0) fx0 = dv[i][0];
        if (dv[i][0] > fx1) fx1 = dv[i][0];
        if (dv[i][1] < fy0) fy0 = dv[i][1];
        if (dv[i][1] > fy1) fy1 = dv[i][1];
    }
    int x0 = (int)fx0, x1 = (int)fx1 + 1, y0 = (int)fy0, y1 = (int)fy1 + 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > WIDE_W) x1 = WIDE_W;
    if (y1 > WIDE_H) y1 = WIDE_H;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            const float fx = (float)x + 0.5f, fy = (float)y + 0.5f;
            const float b1 = ((fx - d0[0]) * (d2[1] - d0[1]) - (d2[0] - d0[0]) * (fy - d0[1])) / den;
            const float b2 = ((d1[0] - d0[0]) * (fy - d0[1]) - (fx - d0[0]) * (d1[1] - d0[1])) / den;
            if (!tri_in(d0, d1, d2, den, fx, fy)) continue;
            const float b0 = 1 - b1 - b2;
            const int sx = (int)(b0 * s0[0] + b1 * s1[0] + b2 * s2[0]), sy = (int)(b0 * s0[1] + b1 * s1[1] + b2 * s2[1]);
            if (sx < 0 || sx >= WIDE_W || sy < 0 || sy >= WIDE_H) continue;
            const unsigned short tx = src[sy * 1024 + sx];
            if (!tx) continue;
            unsigned short c = tx & 0x7FFF;
            if (!raw) {
                int o = 0;
                for (int k = 0; k < 3; k++) {
                    const int mk = (int)(b0 * (float)mod[0][k] + b1 * (float)mod[1][k] + b2 * (float)mod[2][k] + 0.5f);
                    const int vv = ((c >> (5 * k)) & 31) * mk / 128;
                    o |= (vv > 31 ? 31 : vv) << (5 * k);
                }
                c = (unsigned short)o;
            }
            unsigned short *p = &dst[y * 1024 + x];
            if (gp0_state.check_mask && (*p & 0x8000)) continue;
            *p = (semi && (tx & 0x8000) ? soft_blend(*p, c, abr) : c) | (tx & 0x8000) | (gp0_state.set_mask ? 0x8000 : 0);
        }
}
static void soft_grab4(int ks, const float *s, int kd, const float *d, int n, int semi, int abr, int raw, int r, int g,
                       int b, const unsigned char *rgb) {
    for (int i = 0; i < n; i++, s += 8, d += 8) {
        int c[4][3];
        for (int h = 0; h < 4; h++)
            for (int k = 0; k < 3; k++) c[h][k] = rgb ? rgb[12 * i + 3 * h + k] : (k == 0 ? r : k == 1 ? g : b);
        const int m0[3][3] = {{c[0][0], c[0][1], c[0][2]}, {c[1][0], c[1][1], c[1][2]}, {c[2][0], c[2][1], c[2][2]}};
        const int m1[3][3] = {{c[1][0], c[1][1], c[1][2]}, {c[3][0], c[3][1], c[3][2]}, {c[2][0], c[2][1], c[2][2]}};
        soft_tri(psx_wide_plane(ks), psx_wide_plane(kd), d, d + 2, d + 4, s, s + 2, s + 4, semi, abr, raw, m0);
        soft_tri(psx_wide_plane(ks), psx_wide_plane(kd), d + 2, d + 6, d + 4, s + 2, s + 6, s + 4, semi, abr, raw, m1);
    }
}
const PsxWideOps psx_wide_soft_ops = {soft_fill, soft_copy, soft_load, 0, 0, soft_grab, soft_grab4};
