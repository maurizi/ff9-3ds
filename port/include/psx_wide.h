/* Widescreen (docs/widescreen.md): the scene drawn 400x240 instead of the PS1's 320-wide frame.
 *
 * Every primitive drawn into a framebuffer (a drawing area inside one of the game's frames) is drawn a second time
 * into that frame's wide plane: 400x240, the frame's (0,0) at (WIDE_X, (240 - h) / 2). An edge of the drawing area
 * that is the frame's edge becomes the plane's edge, so what the game clips there (3D geometry) carries on into the
 * margins, and what spans the frame (clears, fades, tints) spans the plane. Fills, copies and loads touching a frame
 * do the same to its plane. VRAM, and the mirror of it, keep the PS1's frame as it was: whatever reads the frame
 * back (screen grabs, the swirl, StoreImage) reads what it always did. A backend draws the second pass into the
 * plane while psx_wide_pass is set (1 + the plane), in plane coordinates, with gp0_state's area the plane's. */
#ifndef PSX_WIDE_H
#define PSX_WIDE_H

#define WIDE_W 400
#define WIDE_H 240
#define WIDE_X ((WIDE_W - 320) / 2)
#define WIDE_PLANES 2

extern int psx_wide_on;   /* wanted: the port's (port_wide_update, each frame) */
extern int psx_wide_pass; /* 1 + the plane a primitive is being drawn into (0: VRAM) */

/* a backend's own planes (the PC's software renderer: buffers; the 3DS: render targets) */
typedef struct {
    void (*fill)(int k, int x, int y, int w, int h, unsigned short bgr555); /* in plane coordinates, clipped */
    /* plane ks's rectangle to plane kd's (ks == kd possible: a frame's own pixels moved) */
    void (*copy)(int ks, int sx, int sy, int kd, int dx, int dy, int w, int h);
    void (*load)(int k, int x, int y, int sx, int sy, int w, int h); /* VRAM's (sx, sy) to the plane's (x, y) */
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
