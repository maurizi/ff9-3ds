/* Widescreen (psx_wide.h, docs/widescreen.md): the decoder's backend wrapped, each primitive drawn into a framebuffer
 * drawn again into the frame's 400x240 plane; VRAM writes outside the decoder (fills, copies, loads) repeated there.
 * The PC's software renderer's planes are here too (soft_ops); the 3DS's are render targets (port/3ds/render.c). */
#include <stdlib.h>
#include <string.h>

#include "gp0.h"
#include "psx_wide.h"
#include "psx_runtime.h"

int psx_wide_on, psx_wide_pass;
const PsxWideOps *psx_wide_ops;
extern unsigned int psx_gpu_env_version;
/* (a clock: drawing environments set, roughly frames drawn. Not VSync(-1), which runs the VBlank's callbacks: the
 * battle's UI list drawn in the middle of a primitive's second pass, into the plane unshifted) */
static long tick;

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
    psx_wide_pass = k + 1;
    plane[k].drawn = tick;
}
static void pass_end(void) {
    gp0_state = saved_state;
    psx_wide_pass = 0;
}

/* an untextured primitive across the whole drawing area (a clear, a fade, a tint) across the plane: its vertices on the
 * area's edges moved to the plane's where those are the frame's (pa: the plane's area, already extended) */
static void spread(Gp0Vtx *v, int n, const Gp0Mode *m) {
    if (m->textured) return;
    const Gp0State *s = &saved_state;
    int x0 = v[0].x, x1 = v[0].x, y0 = v[0].y, y1 = v[0].y;
    for (int i = 1; i < n; i++) {
        if (v[i].x < x0) x0 = v[i].x;
        if (v[i].x > x1) x1 = v[i].x;
        if (v[i].y < y0) y0 = v[i].y;
        if (v[i].y > y1) y1 = v[i].y;
    }
    /* (in plane coordinates: the area's edges shifted as the vertices were) */
    const int ax0 = s->area_x0 + cache.dx, ax1 = s->area_x1 + 1 + cache.dx;
    const int ay0 = s->area_y0 + cache.dy, ay1 = s->area_y1 + 1 + cache.dy;
    if (x0 <= ax0 && x1 >= ax1)
        for (int i = 0; i < n; i++) v[i].x = v[i].x == x0 ? cache.pa[0] : v[i].x == x1 ? cache.pa[2] + 1 : v[i].x;
    if (y0 <= ay0 && y1 >= ay1)
        for (int i = 0; i < n; i++) v[i].y = v[i].y == y0 ? cache.pa[1] : v[i].y == y1 ? cache.pa[3] + 1 : v[i].y;
}

static void w_poly(const Gp0Mode *m, const Gp0Vtx *v, int n) {
    inner->poly(m, v, n);
    const int k = area_plane();
    if (k < 0) return;
    Gp0Vtx t[4];
    for (int i = 0; i < n; i++) t[i] = v[i], t[i].x += cache.dx, t[i].y += cache.dy;
    pass_begin(k);
    spread(t, n, m);
    inner->poly(m, t, n);
    pass_end();
}
static void w_line(const Gp0Mode *m, const Gp0Vtx *a, const Gp0Vtx *b) {
    inner->line(m, a, b);
    const int k = area_plane();
    if (k < 0) return;
    Gp0Vtx t[2] = {*a, *b};
    for (int i = 0; i < 2; i++) t[i].x += cache.dx, t[i].y += cache.dy;
    pass_begin(k);
    inner->line(m, &t[0], &t[1]);
    pass_end();
}
static void w_rect(const Gp0Mode *m, const Gp0Vtx *v, int w, int h) {
    inner->rect(m, v, w, h);
    const int k = area_plane();
    if (k < 0) return;
    Gp0Vtx t[2] = {*v, *v};
    t[0].x += cache.dx, t[0].y += cache.dy;
    t[1].x = t[0].x + w, t[1].y = t[0].y + h;
    pass_begin(k);
    spread(t, 2, m);
    inner->rect(m, &t[0], t[1].x - t[0].x, t[1].y - t[0].y);
    pass_end();
}
/* (the backend's own fast paths take a primitive's words as they are: in a frame, given to the decoder instead) */
static int w_sprite16(unsigned int tp, unsigned int cmd, unsigned int xy, unsigned int uvc) {
    if (psx_wide_on && area_plane() >= 0) return 0;
    return inner->sprite16(tp, cmd, xy, uvc);
}
static int w_poly1(const unsigned int *w) {
    if (psx_wide_on && area_plane() >= 0) return 0;
    return inner->poly1(w);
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

/* PutDrawEnv's: whether the scene is wide is decided as each frame's drawing begins */
void psx_wide_env(void) {
    tick++;
    const int on = port_wide_wanted() && psx_wide_ops;
    if (on && !psx_wide_on)
        for (int k = 0; k < WIDE_PLANES; k++) plane[k].used = 0; /* (what they held is from before: drawn afresh) */
    if (on != psx_wide_on) port_log("wide: %s\n", on ? "on" : "off");
    psx_wide_on = on;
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
const PsxWideOps psx_wide_soft_ops = {soft_fill, soft_copy, soft_load};
