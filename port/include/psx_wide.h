/* Widescreen (docs/widescreen.md): the scene drawn 400x240 instead of the PS1's 320-wide frame.
 *
 * Every primitive drawn into a framebuffer (a drawing area inside one of the game's frames) is drawn a second time
 * into that frame's wide plane: 400x240, the frame's (0,0) at (WIDE_X, (240 - h) / 2). An edge of the drawing area
 * that is the frame's edge becomes the plane's edge, so what the game clips there (3D geometry) carries on into the
 * margins, and what spans the frame (clears, fades, tints) spans the plane. Fills, copies and loads touching a frame
 * do the same to its plane. VRAM, and the mirror of it, keep the PS1's frame as it was: whatever reads the frame
 * back (screen grabs, the swirl, StoreImage) reads what it always did. A backend draws the second pass into the
 * plane while psx_wide_pass is set (1 + the plane), in plane coordinates, with gp0_state's area the plane's.
 *
 * A backend with ops.once (the 3DS) draws a frame once, into its plane alone: gp0_state's drawing area and offset are
 * the plane's while the frame is drawn (psx_wide_direct). It keeps its copy of the frame in VRAM up to date itself,
 * from the plane, when something reads it. What it would have drawn elsewhere (a window into a UI layer) it draws
 * there, unshifted (psx_wide_dx, psx_wide_dy, psx_wide_area). */
#ifndef PSX_WIDE_H
#define PSX_WIDE_H

#define WIDE_W 400
#define WIDE_H 240
#define WIDE_X ((WIDE_W - 320) / 2)
#define WIDE_PLANES 2

extern int psx_wide_on;   /* wanted now (port_wide_wanted, at each PutDrawEnv) */
extern int psx_wide_pass; /* 1 + the plane a primitive is being drawn into (0: VRAM) */
/* in a pass: the shift from VRAM's coordinates to the plane's, and the drawing area as it was (VRAM's, inclusive) */
extern int psx_wide_dx, psx_wide_dy, psx_wide_area[4];
/* ops.once's way: gp0_state's area and offset are the plane's while a frame is drawn (psx_wide_pass set the while), so
 * the backend's own fast paths draw into it too, once. gp0.c tells wide.c of each E3-E5 (psx_wide_cmd) */
extern int psx_wide_direct;
void psx_wide_cmd(int which);
/* an untextured primitive's vertices (plane coordinates) across the whole area: spread across the plane */
void psx_wide_spread(int *x, int *y, int n);
void psx_wide_margins_black(void);
int psx_wide_grid_owns(const void *packet); /* (wide_grid.c: a grid's packet, carried on there) */
/* n quads (8 floats each in s and d) drawn now (an ordering table's walk) into the plane of the frame being drawn: d its corners in that frame's
 * coordinates, s its texels in the coordinates of the frame at VRAM (src_x, src_y) (past its edges: its plane's
 * margins; wide_grid.c) */
void psx_wide_grab4_now(int src_x, int src_y, const float *s, const float *d, int n, int semi, int abr, int raw, int r,
                        int g, int b);
/* the same, gouraud: rgb 12 a quad (each corner's r, g, b, 128 = as it is) */
void psx_wide_grab4g_now(int src_x, int src_y, const float *s, const float *d, int n, int semi, int abr, int raw,
                         const unsigned char *rgb); /* (every plane's margins black: the encounter swirl) */
/* (textured: an upright rectangle exactly the frame's width or height alone, stretched; not a frame's own pixels) */
void psx_wide_spread_t(int *x, int *y, int n, int textured);
/* direct: the PS1's drawing area (x0, y0, x1, y1 inclusive) and offset, gp0_state holding the plane's */
void psx_wide_raw(int area[4], int ofs[2]);
/* direct: the decoder's wide state, kept across a paused walk with its gp0_state (gpu.c) */
typedef struct { int raw_area[4], raw_ofs[2], area[4], pass, dx, dy, direct; } PsxWideCtx;
void psx_wide_ctx_get(PsxWideCtx *c);
void psx_wide_ctx_set(const PsxWideCtx *c);

/* a backend's own planes (the PC's software renderer: buffers; the 3DS: render targets) */
typedef struct {
    void (*fill)(int k, int x, int y, int w, int h, unsigned short bgr555); /* in plane coordinates, clipped */
    /* plane ks's rectangle to plane kd's (ks == kd possible: a frame's own pixels moved) */
    void (*copy)(int ks, int sx, int sy, int kd, int dx, int dy, int w, int h);
    void (*load)(int k, int x, int y, int sx, int sy, int w, int h); /* VRAM's (sx, sy) to the plane's (x, y) */
    int once;                /* a frame's primitives drawn into the plane alone (above) */
    void (*state)(int on);   /* (optional) wide coming on or going off, before psx_wide_on changes */
    /* (optional) a screen grab's part in the margins: plane ks's rectangle [sx0,sx1)x[sy0,sy1) (sub-pixel: a grab
     * scales) drawn into plane kd's (dx, dy, w, h) as a 15-bit textured primitive of the PS1 draws a frame's pixels:
     * texel 0 left out, semi-transparent (abr) where semi and the texel's bit 15 set, modulated by r, g, b (128 = as
     * it is) unless raw */
    void (*grab)(int ks, float sx0, float sy0, float sx1, float sy1, int kd, int dx, int dy, int w, int h, int semi,
                 int abr, int raw, int r, int g, int b);
    /* (optional) the same for n quads of plane kd (d: 8 a quad, corners x, y in the PS1's order, triangles 0-1-2,
     * 1-3-2) from plane ks's texels at s (8 a quad; a screen grid's cells, drawn together: wide_grid.c). rgb: NULL,
     * or each corner's own (12 a quad, in the corners' order: gouraud, the radial glow's rings), r, g, b unused */
    void (*grab4)(int ks, const float *s, int kd, const float *d, int n, int semi, int abr, int raw, int r, int g, int b,
                  const unsigned char *rgb);
} PsxWideOps;
extern const PsxWideOps *psx_wide_ops;
extern const PsxWideOps psx_wide_soft_ops; /* (the software renderer's: wide.c) */

/* the decoder's backend wrapped (call after setting gp0_backend; again whenever it changes) */
void psx_wide_wrap(void);
void psx_wide_env(void); /* (PutDrawEnv: whether the frame begun is drawn wide too) */
/* gpu.c's: VRAM written outside the decoder (fills, copies, CPU loads) */
void psx_wide_fill(int x, int y, int w, int h, unsigned short bgr555);
void psx_wide_copy(int sx, int sy, int dx, int dy, int w, int h);
void psx_wide_load(int x, int y, int w, int h);
/* the plane showing the frame at (x, y) (the display's origin), drawn into lately: 0-based, -1 none. *oy: the line
 * of the plane the frame's first is on */
int psx_wide_shown(int x, int y, int *oy);
/* the PC's software renderer's planes: 1024 wide (VRAM's stride), allocated when first drawn into */
unsigned short *psx_wide_plane(int k);
/* the frame's origin and size a plane holds (0: none) */
int psx_wide_frame(int k, int *x, int *y, int *w, int *h);

#endif
