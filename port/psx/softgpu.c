/* The software PS1 GPU backend (gp0.h): rasterises decoded primitives into the VRAM shadow.
 *
 * It is the reference renderer: on the PC build it shows what the PS1 would display (frame dumps), and the DS 3D
 * renderer is checked against it. It models the drawing area, texture pages (4/8/15 bit, CLUTs), texture window,
 * the four semi-transparency modes, raw vs modulated textures, gouraud shading, dithering and mask bits. Exact
 * sub-pixel edge rules are not modelled. Edge functions and interpolants step per pixel (no division in the loop).
 */
#include "gp0.h"
#include "profile.h"
#include "psyq_port.h"
#include "psx_raster.h"

/* rows y with (y - this) % 5 == 4 not drawn (-1: all): a layer that a 5:4 nearest scaling then samples (gx_hybrid.c's
 * additive layer) never shows them */
#ifdef PORT_GX_HYBRID
int psx_softgpu_row_skip = -1;
#endif

#ifdef PORT_RASTER_ITCM
#define SG_HOT __attribute__((section(".itcm"), long_call))
#else
#define SG_HOT
#endif
/* DS mode's hybrid renderer draws polygons in 3D; the software ones (its additive layer, a scene gone software) run
 * from main RAM and leave ITCM to the renderer's per-primitive code (gx_hybrid.c GXH_HOT) */
#if defined(PORT_RASTER_ITCM) && !(defined(PORT_GX_HYBRID) && defined(PORT_DS_MODE))
#define SG_POLY_HOT SG_HOT
#else
#define SG_POLY_HOT
#endif
/* HWSOUND builds leave the exact mixer out of ITCM: some main-RAM raster code fits there too */
#if defined(PORT_RASTER_ITCM) && defined(PORT_HW_SOUND)
#define SG_HW_HOT __attribute__((section(".itcm"), long_call))
#else
#define SG_HW_HOT
#endif

#include "psx_wide.h"
#define VRAM_W 1024
#define VRAM_H 512

extern u16 *psx_vram;
static struct {
    u16 *pixels;
    u8 *known;
    int x, y, w, h;
    int clip_active, clip_x, clip_y, clip_w, clip_h;
} target;

/* psx_softgpu_set_marks: while set, every pixel a primitive writes sets its bit in this 1024x512 bit plane (VRAM
 * coordinates, 64 KB). Untextured polygons mark whole spans; other primitives take the generic per-pixel path. The hybrid renderer marks its software-drawn
 * additive glows this way (gx_hybrid.c). */
static u8 *marks;
void psx_softgpu_set_marks(u8 *plane, unsigned bit) { (void)bit; marks = plane; }

#ifndef PORT_SOFTGPU_REFERENCE
/* marks for pixels [x0, x1) of row y (x1 <= VRAM_W) */
static void mark_span(int y, int x0, int x1) {
    unsigned i = (unsigned)(y & (VRAM_H - 1)) * VRAM_W + (unsigned)x0, end = i + (unsigned)(x1 - x0);
    for (; i < end && (i & 7); ++i) marks[i >> 3] |= (u8)(1u << (i & 7));
    for (; i + 8 <= end; i += 8) marks[i >> 3] = 0xff;
    for (; i < end; ++i) marks[i >> 3] |= (u8)(1u << (i & 7));
}
#endif

static inline u16 *px(int x, int y) {
    return &psx_vram[(y & (VRAM_H - 1)) * VRAM_W + (x & (VRAM_W - 1))];
}
/* where pixels are written: VRAM, or a wide plane (psx_wide.h: the second pass of a primitive drawn into a frame) as
 * VRAM's shape, 1024 wide. Textures and CLUTs are read from VRAM either way (px) */
static inline u16 *dvram(void) { return psx_wide_pass ? psx_wide_plane(psx_wide_pass - 1) : psx_vram; }
static inline u16 *dpx(int x, int y) { return &dvram()[(y & (VRAM_H - 1)) * VRAM_W + (x & (VRAM_W - 1))]; }

#ifndef PORT_SOFTGPU_REFERENCE
/* Mode 1 for two 15-bit colours (bit 15 clear): each channel's sum, 31 where it carries out */
static inline u32 sat_add15(u32 a, u32 b) {
    u32 sum = a + b, carry = (sum - ((a ^ b) & 0x0421)) & 0x8420;
    return ((sum - carry) | (carry - (carry >> 5))) & 0x7FFF;
}
/* The four modes on all three channels at once (each checked against the per-channel version below for every
 * pair of colours): the average without carries between channels; the clamped sum; the clamped difference as
 * the complement of complement + front; a quarter of the front's channels added. */
static inline u16 blend(u16 back, u16 front, int abr) {
    u32 b = back & 0x7FFF, f = front & 0x7FFF;
    switch (abr) {
    case 0: return (u16)((((b & 0x7BDE) + (f & 0x7BDE)) >> 1) + (b & f & 0x0421));
    case 1: return (u16)sat_add15(b, f);
    case 2: return (u16)(sat_add15(b ^ 0x7FFF, f) ^ 0x7FFF);
    default: return (u16)sat_add15(b, (f >> 2) & 0x1CE7);
    }
}
#else
static inline u16 blend(u16 back, u16 front, int abr) {
    int br = back & 31, bg = (back >> 5) & 31, bb = (back >> 10) & 31;
    int fr = front & 31, fg = (front >> 5) & 31, fb = (front >> 10) & 31;
    int r, g, b;
    switch (abr) {
    case 0: r = (br + fr) >> 1; g = (bg + fg) >> 1; b = (bb + fb) >> 1; break;
    case 1: r = br + fr; g = bg + fg; b = bb + fb; break;
    case 2: r = br - fr; g = bg - fg; b = bb - fb; break;
    default: r = br + (fr >> 2); g = bg + (fg >> 2); b = bb + (fb >> 2); break;
    }
    r = r < 0 ? 0 : r > 31 ? 31 : r;
    g = g < 0 ? 0 : g > 31 ? 31 : g;
    b = b < 0 ? 0 : b > 31 ? 31 : b;
    return (u16)(r | g << 5 | b << 10);
}
#endif

static u32 large_palette[256];
static const u32 *shaded_palette = large_palette; /* the palette prepare_palette made ready */

#ifndef PORT_SOFTGPU_REFERENCE
/* VRAM writes per 8-row band (draws here, and fills, copies and uploads through psx_raster_rows_written): a
 * cached shaded palette stays valid while its CLUT row's band is unwritten. */
static u32 band_writes[512 / 8];
static inline void rows_written(int y0, int y1) { /* rows y0..y1-1 */
    if (y1 <= y0) return;
    if (y1 - y0 >= 512) { for (int i = 0; i < 64; ++i) ++band_writes[i]; return; }
    for (int y = y0 & ~7; y < y1; y += 8) ++band_writes[(y >> 3) & 63];
}
void psx_raster_rows_written(int y, int h) { rows_written(y, y + h); }
/* mem.c's in the game; the rasterizer's tests link without it (one caller: the palette cache) */
__attribute__((weak)) void *psx_spare_alloc(unsigned int size) {
    static u32 fallback[32 * 256];
    return size <= sizeof fallback ? fallback : NULL;
}
#else
#define rows_written(y0, y1) ((void)0)
#endif
static int palette_ready;
/* prepare_palette's cache of tinted palettes, 256 entries each: taken at start-up on the DS (display.c) */
#define PALETTE_SLOTS 16
static u32 (*cached)[256];
#ifndef PORT_SOFTGPU_REFERENCE /* (the differential test links the reference build beside this one) */
void psx_softgpu_spare_init(void) {
    if (!cached) cached = psx_spare_alloc(PALETTE_SLOTS * 256 * sizeof(u32));
}
#endif

static __attribute__((noinline)) void prepare_palette(const Gp0Mode *m, const Gp0Vtx *v,
                            int x0, int y0, int x1, int y1) {
    palette_ready = 0;
#ifndef PORT_SOFTGPU_REFERENCE
    if (!m->textured || m->gouraud || m->depth > 1) return;
    int count = m->depth == 0 ? 16 : 256;
    /* A small primitive's own palette pays only when tinted (colour other than 128: the alternative is shading
     * every texel) and then mostly from the cache below; untinted ones read the CLUT directly. */
    const int tinted = !m->raw && !(v->r == 128 && v->g == 128 && v->b == 128);
    const int small = (x1-x0)*(y1-y0) < count*4;
    if (small && !tinted) return;
    /* Palette reads must remain live when drawing can modify the CLUT.
     * Shadow polygons write a separate destination and cannot do so. */
    if (!target.pixels) {
        if (x0 < 0 || y0 < 0 || x1 > VRAM_W || y1 > VRAM_H) return;
        int cy = m->clut_y & (VRAM_H-1);
        if (cy >= y0 && cy < y1) {
            for (int i=0; i<count; ++i) {
                int cx = (m->clut_x+i) & (VRAM_W-1);
                if (cx >= x0 && cx < x1) return;
            }
        }
    }
    int r = v->r < 0 ? 0 : v->r > 255 ? 255 : v->r;
    int g = v->g < 0 ? 0 : v->g > 255 ? 255 : v->g;
    int b = v->b < 0 ? 0 : v->b > 255 ? 255 : v->b;
    u32 *out = large_palette;
    if (small) {
        /* tinted sprites and polygons: background tiles reuse a few CLUT rows in one colour */
        /* 16 KB, in PS1 RAM the port never uses (main's MIPS code range: psx_spare_alloc, which has no room left
         * for 32 slots in a battle with every lazily allocated buffer: battle 46's item menu, disc 4) */
        enum { SLOTS = PALETTE_SLOTS };
        static struct { u32 writes, used; u16 x, y; u8 depth, r, g, b; } key[SLOTS];
        static u32 clock;
        if (!cached) psx_softgpu_spare_init();
        const u32 writes = band_writes[(m->clut_y & 511) >> 3] + 1; /* 0: never built */
        int victim = 0;
        for (int k = 0; k < SLOTS; ++k) {
            if (key[k].writes == writes && key[k].x == m->clut_x && key[k].y == m->clut_y &&
                key[k].depth == m->depth && key[k].r == r && key[k].g == g && key[k].b == b) {
                key[k].used = ++clock;
                shaded_palette = cached[k];
                palette_ready = 1;
                return;
            }
            if (key[k].used < key[victim].used) victim = k;
        }
        key[victim].writes = writes; key[victim].used = ++clock;
        key[victim].x = (u16)m->clut_x; key[victim].y = (u16)m->clut_y; key[victim].depth = (u8)m->depth;
        key[victim].r = (u8)r; key[victim].g = (u8)g; key[victim].b = (u8)b;
        out = cached[victim];
    }
    for (int i=0; i<count; ++i) {
        u16 t = *px(m->clut_x+i, m->clut_y);
        int tr = (t & 31)*r >> 7, tg = ((t >> 5)&31)*g >> 7, tb = ((t >> 10)&31)*b >> 7;
        u16 c = (tr > 31 ? 31 : tr) | ((tg > 31 ? 31 : tg) << 5)
              | ((tb > 31 ? 31 : tb) << 10) | (t & 0x8000);
        if (m->raw) c = t;
        /* Keep the original texel for transparency and STP, even when colour
         * modulation turns an opaque texel into black. */
        out[i] = t | ((u32)c << 16);
    }
    shaded_palette = out;
    palette_ready = 1;
#endif
}

#ifndef PORT_SOFTGPU_REFERENCE
__attribute__((always_inline))
#endif
static inline u32 texel(const Gp0Mode *m, int u, int v) {
    const Gp0State *s = &gp0_state;
    u = (int)(((unsigned)u & ~s->twin_mask_x) | (s->twin_off_x & s->twin_mask_x)) & 0xFF;
    v = (int)(((unsigned)v & ~s->twin_mask_y) | (s->twin_off_y & s->twin_mask_y)) & 0xFF;
    switch (m->depth) {
    case 0: {
        u16 w = *px(m->tx + (u >> 2), m->ty + v);
        int i = (w >> ((u & 3)*4)) & 15;
        return palette_ready ? shaded_palette[i] : *px(m->clut_x+i, m->clut_y);
    }
    case 1: {
        u16 w = *px(m->tx + (u >> 1), m->ty + v);
        int i = (w >> ((u & 1)*8)) & 255;
        return palette_ready ? shaded_palette[i] : *px(m->clut_x+i, m->clut_y);
    }
    default:
        return *px(m->tx + u, m->ty + v);
    }
}

#ifndef PORT_SOFTGPU_REFERENCE
__attribute__((always_inline))
#endif
static inline u16 dither_colour(int r,int g,int b,int x,int y) {
    static const signed char offsets[16]={-4,0,-3,1,2,-2,3,-1,-3,1,-4,0,3,-1,2,-2};
    int bias=offsets[((y&3)<<2)|(x&3)];
    r+=bias;g+=bias;b+=bias;
    r=r<0?0:r>255?255:r;
    g=g<0?0:g>255?255:g;
    b=b<0?0:b>255?255:b;
    return (u16)((r>>3)|((g>>3)<<5)|((b>>3)<<10));
}

static inline void plot(const Gp0Mode *m, int x, int y, int r, int g, int b, int u, int v, int dither) {
    /* Fixed-point interpolation can round an edge channel one step below
     * zero. Keep colours in their architectural eight-bit range before packing. */
    r = r < 0 ? 0 : r > 255 ? 255 : r;
    g = g < 0 ? 0 : g > 255 ? 255 : g;
    b = b < 0 ? 0 : b > 255 ? 255 : b;
    int index = 0;
    u16 *d;
    if (target.pixels) {
        if (x < target.x || y < target.y || x >= target.x + target.w || y >= target.y + target.h) return;
        index = (y - target.y)*target.w + x - target.x;
        d = target.pixels + index;
        if (gp0_state.check_mask && !target.known[index]) return;
    } else d = dpx(x, y);
    if (gp0_state.check_mask && (*d & 0x8000)) {
        return;
    }
    u16 c;
    int semi = m->semi;
    if (m->textured) {
        u32 sample = texel(m, u, v);
        u16 t = sample;
        if (t == 0) {
            return;
        }
        semi = semi && (t & 0x8000);
        if (m->raw) {
            c = t;
        } else if (palette_ready) {
            c = sample >> 16;
        } else if (dither) {
            /* Retain the modulation's low three bits until dithering. Doing
             * the old five-bit multiply first loses the threshold changes. */
            c=dither_colour((t&31)*r>>4,((t>>5)&31)*g>>4,((t>>10)&31)*b>>4,x,y)|(t&0x8000);
        } else {
            int tr = (t & 31) * r >> 7, tg = ((t >> 5) & 31) * g >> 7, tb = ((t >> 10) & 31) * b >> 7;
            c = (u16)((tr > 31 ? 31 : tr) | (tg > 31 ? 31 : tg) << 5 | (tb > 31 ? 31 : tb) << 10 | (t & 0x8000));
        }
    } else {
        c = dither ? dither_colour(r,g,b,x,y) : (u16)((r >> 3) | (g >> 3) << 5 | (b >> 3) << 10);
    }
    if (semi) {
        c = (u16)(blend(*d, c, m->abr) | (c & 0x8000));
    }
    *d = c | (gp0_state.set_mask ? 0x8000 : 0);
    if (target.pixels && !semi) target.known[index] = 1;
    if (marks && !target.pixels) {
        unsigned i = (unsigned)(y & (VRAM_H - 1)) * VRAM_W + (unsigned)(x & (VRAM_W - 1));
        marks[i >> 3] |= (u8)(1u << (i & 7));
    }
}

/* Interpolants outside a thin triangle can exceed signed 16.16 range while
 * traversing its bounding box. Match 32-bit register addition without C signed
 * overflow; only covered pixels are consumed. */
static inline int step_attribute(int value, int delta) {
    return (int)((unsigned int)value + (unsigned int)delta);
}

#ifndef PORT_SOFTGPU_REFERENCE
/* Intersect a row with one biased half-plane. Only a crossing edge needs
 * division; fully accepted/rejected rows use their endpoint signs. */
/* n / d for n >= 0, d > 0, through *inv = 0xFFFFFFFF / d (made on first use: an edge's divisor is the same on
 * every row) and at most two corrections */
static inline int div_edge(u32 n, u32 d, u32 *inv) {
    if (!*inv) *inv = 0xFFFFFFFFu / d;
    u32 q = (u32)(((unsigned long long)n * *inv) >> 32);
    u32 r = n - q * d;
    if (r >= d) { ++q; r -= d; }
    if (r >= d) ++q;
    return (int)q;
}
static inline int clip_span(int edge,int step,int width,int *left,int *right,u32 *inv) {
    int end=edge+step*(width-1);
    if(edge>=0 && end>=0) return 1;
    if(edge<0 && end<0) return 0;
    /* a narrow row finds the crossing by stepping to it (at most width steps) rather than dividing */
    if(step>0) {
        int first;
        if(width<=16) { first=0; for(int e=edge;e<0;e+=step) ++first; }
        else first=div_edge((u32)(-edge+step-1),(u32)step,inv); /* -edge > 0 here */
        if(first>*left) *left=first;
    } else {
        int last;
        if(width<=16) { last=0; for(int e=edge;e>=0;e+=step) ++last; }
        else last=div_edge((u32)edge,(u32)-step,inv)+1; /* edge >= 0 here */
        if(last<*right) *right=last;
    }
    return *left<*right;
}
#define RASTER_COVERED 1
#define RASTER_STEP_EDGES() ((void)0)
#else
#define RASTER_COVERED ((w0+bias0)>=0 && (w1+bias1)>=0 && (w2+bias2)>=0)
#define RASTER_STEP_EDGES() do {w0+=A0;w1+=A1;w2+=A2;} while(0)
#endif

/* ---- triangle: edge functions and 12-fractional-bit GPU interpolants -------------------------------- */

#ifndef PORT_SOFTGPU_REFERENCE
/* A textured polygon row on the common path: opaque, no mask test, no dithering, drawn into VRAM, with the
 * colour per texel either from the shaded palette, the texel itself (raw or neutral 128 modulation), or a flat
 * modulation (`mod`, r/g/b fixed for the polygon). Texel and CLUT reads happen per pixel, as plot() does, so a
 * polygon that draws over its own texture or CLUT sees the same values. */
static SG_POLY_HOT __attribute__((noinline)) void poly_row_textured(const Gp0Mode *m, u16 *dst, int width, int u, int v,
        int dudx, int dvdx, u16 mask, int mod, int r, int g, int b, int dither, int x, int y) {
    const Gp0State *st = &gp0_state;
    const unsigned keep_x = ~st->twin_mask_x, wx = st->twin_off_x & st->twin_mask_x;
    const unsigned keep_y = ~st->twin_mask_y, wy = st->twin_off_y & st->twin_mask_y;
    const u16 *const vram = psx_vram; /* locals: the stores below could otherwise alias the globals */
    const int ready = palette_ready;
    const u16 *clut = vram + (m->clut_y & 511) * 1024;
    const unsigned clut_x = m->clut_x, tx = m->tx, ty = m->ty, depth = m->depth;
    for (; width > 0; --width, ++dst, ++x, u = step_attribute(u, dudx), v = step_attribute(v, dvdx)) {
        unsigned uu = (((unsigned)(u >> 16) & keep_x) | wx) & 0xFF;
        unsigned vv = (((unsigned)(v >> 16) & keep_y) | wy) & 0xFF;
        const u16 *row = vram + ((ty + vv) & 511) * 1024;
        u16 t, c;
        if (depth == 0) {
            unsigned i = (row[(tx + (uu >> 2)) & 1023] >> ((uu & 3) * 4)) & 15;
            if (ready) { u32 p = shaded_palette[i]; t = (u16)p; c = p >> 16; }
            else t = c = clut[(clut_x + i) & 1023];
        } else if (depth == 1) {
            unsigned i = (row[(tx + (uu >> 1)) & 1023] >> ((uu & 1) * 8)) & 255;
            if (ready) { u32 p = shaded_palette[i]; t = (u16)p; c = p >> 16; }
            else t = c = clut[(clut_x + i) & 1023];
        } else {
            t = c = row[(tx + uu) & 1023];
        }
        if (!t) continue;
        if (dither) {
            /* plot()'s dithered modulation: eight-bit products, the 4x4 offset, then five bits (palette is off) */
            c = dither_colour((t & 31) * r >> 4, ((t >> 5) & 31) * g >> 4, ((t >> 10) & 31) * b >> 4, x, y) |
                (t & 0x8000);
        } else if (mod && !ready) {
            int tr = (t & 31) * r >> 7, tg = ((t >> 5) & 31) * g >> 7, tb = ((t >> 10) & 31) * b >> 7;
            c = (u16)((tr > 31 ? 31 : tr) | (tg > 31 ? 31 : tg) << 5 | (tb > 31 ? 31 : tb) << 10 | (t & 0x8000));
        }
        *dst = c | mask;
    }
}
#endif

#ifndef PORT_SOFTGPU_REFERENCE
/* The common battle polygon row: indexed texels, no texture window, unwrapped CLUT, dithered flat modulation.
 * dither_colour's arithmetic as a table per 4x4 dither position and channel, rebuilt when the polygon colour
 * changes (rarely: a few hundred times per thousand battle frames): dtab[y & 3][x & 3][ch][t5] is
 * clamp((t5 * colour >> 4) + offset, 0, 255) >> 3, shifted into the channel's place. Without dithering the offsets
 * are zero, which is plot's (t5 * colour >> 7) clamped to 31; a raw texture is colour 128 (t5 itself). */
static u16 dtab[4][4][3][32];
static unsigned dtab_key = ~0u;
static inline unsigned dither_key(int r, int g, int b, int dither) {
    return (unsigned)r | (unsigned)g << 8 | (unsigned)b << 16 | (unsigned)!!dither << 24;
}

static void dither_tables(int r, int g, int b, int dither) {
    static const signed char dithered[16] = {-4,0,-3,1,2,-2,3,-1,-3,1,-4,0,3,-1,2,-2}, plain[16] = {0};
    const signed char *offsets = dither ? dithered : plain;
    unsigned key = dither_key(r, g, b, dither);
    if (key == dtab_key) return;
    dtab_key = key;
    const int colour[3] = {r, g, b};
    for (int p = 0; p < 16; ++p)
        for (int ch = 0; ch < 3; ++ch)
            for (int t = 0; t < 32; ++t) {
                int v = (t * colour[ch] >> 4) + offsets[p];
                dtab[p >> 2][p & 3][ch][t] = (u16)(((v < 0 ? 0 : v > 255 ? 255 : v) >> 3) << (5 * ch));
            }
}

static SG_POLY_HOT __attribute__((noinline)) void poly_row_dither_indexed(const Gp0Mode *m, u16 *dst, int width, int u,
        int v, int dudx, int dvdx, u16 mask, int x, int y) {
    const u16 (*phase)[3][32] = dtab[y & 3];
    const u16 *const vram = psx_vram; /* a local: the stores below could otherwise alias the global pointer */
    const u16 *clut = vram + (m->clut_y & 511) * 1024 + m->clut_x;
    const unsigned tx = m->tx, ty = m->ty;
    if (m->depth) {
        for (; width > 0; --width, ++dst, ++x, u = step_attribute(u, dudx), v = step_attribute(v, dvdx)) {
            unsigned uu = (unsigned)(u >> 16) & 0xFF, vv = (unsigned)(v >> 16) & 0xFF;
            u16 t = clut[(vram[((ty + vv) & 511) * 1024 + ((tx + (uu >> 1)) & 1023)] >> ((uu & 1) * 8)) & 255];
            if (!t) continue;
            const u16 (*d)[32] = phase[x & 3];
            *dst = d[0][t & 31] | d[1][(t >> 5) & 31] | d[2][(t >> 10) & 31] | (t & 0x8000) | mask;
        }
    } else {
        for (; width > 0; --width, ++dst, ++x, u = step_attribute(u, dudx), v = step_attribute(v, dvdx)) {
            unsigned uu = (unsigned)(u >> 16) & 0xFF, vv = (unsigned)(v >> 16) & 0xFF;
            u16 t = clut[(vram[((ty + vv) & 511) * 1024 + ((tx + (uu >> 2)) & 1023)] >> ((uu & 3) * 4)) & 15];
            if (!t) continue;
            const u16 (*d)[32] = phase[x & 3];
            *dst = d[0][t & 31] | d[1][(t >> 5) & 31] | d[2][(t >> 10) & 31] | (t & 0x8000) | mask;
        }
    }
}
#endif

#ifndef PORT_SOFTGPU_REFERENCE
/* plot()'s untextured pixel for a row: colour (interpolated, or the flat colour with zero steps), optional
 * dither, then blend mode `abr` (-1: opaque). No mask test and no shadow target. A row whose colour does not
 * change (flat, or Gouraud with zero x steps: fades) uses its four dithered colours. */
static inline __attribute__((always_inline)) void constant_row(u16 *dst, int width, const u16 *colours, u16 mask,
                                                               int x, const int abr) {
    for (; width > 0; --width, ++dst, ++x) {
        u16 c = colours[x & 3];
        *dst = (abr < 0 ? c : blend(*dst, c, abr)) | mask;
    }
}

static SG_POLY_HOT __attribute__((noinline)) void poly_row_untextured(const Gp0Mode *m, u16 *dst, int width, int r, int g,
        int b, int drdx, int dgdx, int dbdx, int dither, u16 mask, int x, int y) {
    const int abr = m->semi ? m->abr : -1;
    if (!drdx && !dgdx && !dbdx) {
        int cr = r >> 16, cg = g >> 16, cb = b >> 16;
        cr = cr < 0 ? 0 : cr > 255 ? 255 : cr;
        cg = cg < 0 ? 0 : cg > 255 ? 255 : cg;
        cb = cb < 0 ? 0 : cb > 255 ? 255 : cb;
        u16 colours[4];
        for (int i = 0; i < 4; ++i)
            colours[(x + i) & 3] = dither ? dither_colour(cr, cg, cb, x + i, y)
                                          : (u16)((cr >> 3) | (cg >> 3) << 5 | (cb >> 3) << 10);
        /* fade polygons at rest: adding or subtracting black keeps the colour (and replaces the mask bit);
         * subtracting white leaves black, adding white leaves white */
        if (abr > 0 && !(colours[0] | colours[1] | colours[2] | colours[3])) {
            for (; width > 0; --width, ++dst) *dst = (*dst & 0x7FFF) | mask;
            return;
        }
        if ((abr == 1 || abr == 2) && (colours[0] & colours[1] & colours[2] & colours[3]) == 0x7FFF) {
            u16 c = (abr == 1 ? 0x7FFF : 0) | mask;
            for (; width > 0; --width, ++dst) *dst = c;
            return;
        }
        switch (abr) {
        case -1: constant_row(dst, width, colours, mask, x, -1); break;
        case 0: constant_row(dst, width, colours, mask, x, 0); break;
        case 1: constant_row(dst, width, colours, mask, x, 1); break;
        case 2: constant_row(dst, width, colours, mask, x, 2); break;
        default: constant_row(dst, width, colours, mask, x, 3); break;
        }
        return;
    }
    for (; width > 0; --width, ++dst, ++x, r = step_attribute(r, drdx), g = step_attribute(g, dgdx),
                                           b = step_attribute(b, dbdx)) {
        int cr = r >> 16, cg = g >> 16, cb = b >> 16;
        cr = cr < 0 ? 0 : cr > 255 ? 255 : cr;
        cg = cg < 0 ? 0 : cg > 255 ? 255 : cg;
        cb = cb < 0 ? 0 : cb > 255 ? 255 : cb;
        u16 c = dither ? dither_colour(cr, cg, cb, x, y) : (u16)((cr >> 3) | (cg >> 3) << 5 | (cb >> 3) << 10);
        *dst = (abr < 0 ? c : blend(*dst, c, abr)) | mask;
    }
}

/* plot()'s dithered flat textured pixel with semi-transparency (blend mode abr on texels with bit 15), any
 * texel depth, no texture window, unwrapped CLUT: dtab (dither_tables) gives the modulated colour. */
static SG_POLY_HOT __attribute__((noinline)) void poly_row_dither_semi(const Gp0Mode *m, u16 *dst, int width, int u, int v,
        int dudx, int dvdx, u16 mask, int x, int y) {
    const u16 (*phase)[3][32] = dtab[y & 3];
    const u16 *const vram = psx_vram; /* a local: the stores below could otherwise alias the global pointer */
    const u16 *clut = vram + (m->clut_y & 511) * 1024 + m->clut_x;
    const unsigned tx = m->tx, ty = m->ty, depth = m->depth;
    const int abr = m->abr;
    for (; width > 0; --width, ++dst, ++x, u = step_attribute(u, dudx), v = step_attribute(v, dvdx)) {
        unsigned uu = (unsigned)(u >> 16) & 0xFF, vv = (unsigned)(v >> 16) & 0xFF;
        const u16 *row = vram + ((ty + vv) & 511) * 1024;
        u16 t;
        if (depth == 2) t = row[(tx + uu) & 1023];
        else if (depth == 1) t = clut[(row[(tx + (uu >> 1)) & 1023] >> ((uu & 1) * 8)) & 255];
        else t = clut[(row[(tx + (uu >> 2)) & 1023] >> ((uu & 3) * 4)) & 15];
        if (!t) continue;
        const u16 (*d)[32] = phase[x & 3];
        u16 c = d[0][t & 31] | d[1][(t >> 5) & 31] | d[2][(t >> 10) & 31];
        if (t & 0x8000) c = blend(*dst, c, abr) | 0x8000;
        *dst = c | mask;
    }
}
#endif

#ifndef PORT_SOFTGPU_REFERENCE
/* poly_row_dither_semi for a small polygon in a colour other than the tables' (plot's arithmetic per pixel, no
 * tables; in main RAM: ITCM is full) */
static __attribute__((noinline)) void poly_row_semi_small(const Gp0Mode *m, u16 *dst, int width, int u, int v,
        int dudx, int dvdx, u16 mask, int x, int y, int r, int g, int b, int dither) {
    static const signed char offsets[16]={-4,0,-3,1,2,-2,3,-1,-3,1,-4,0,3,-1,2,-2};
    const signed char *phase = offsets + ((y & 3) << 2);
    const u16 *const vram = psx_vram;
    const u16 *clut = vram + (m->clut_y & 511) * 1024 + m->clut_x;
    const unsigned tx = m->tx, ty = m->ty, depth = m->depth, raw = m->raw;
    const int abr = m->abr;
    for (; width > 0; --width, ++dst, ++x, u = step_attribute(u, dudx), v = step_attribute(v, dvdx)) {
        unsigned uu = (unsigned)(u >> 16) & 0xFF, vv = (unsigned)(v >> 16) & 0xFF;
        const u16 *row = vram + ((ty + vv) & 511) * 1024;
        u16 t, c;
        if (depth == 2) t = row[(tx + uu) & 1023];
        else if (depth == 1) t = clut[(row[(tx + (uu >> 1)) & 1023] >> ((uu & 1) * 8)) & 255];
        else t = clut[(row[(tx + (uu >> 2)) & 1023] >> ((uu & 3) * 4)) & 15];
        if (!t) continue;
        if (raw) c = t;
        else if (dither) {
            int bias = phase[x & 3];
            int cr = ((t & 31) * r >> 4) + bias, cg = (((t >> 5) & 31) * g >> 4) + bias,
                cb = (((t >> 10) & 31) * b >> 4) + bias;
            cr = cr < 0 ? 0 : cr > 255 ? 255 : cr;
            cg = cg < 0 ? 0 : cg > 255 ? 255 : cg;
            cb = cb < 0 ? 0 : cb > 255 ? 255 : cb;
            c = (u16)((cr >> 3) | (cg >> 3) << 5 | (cb >> 3) << 10 | (t & 0x8000));
        } else {
            int tr = (t & 31) * r >> 7, tg = ((t >> 5) & 31) * g >> 7, tb = ((t >> 10) & 31) * b >> 7;
            c = (u16)((tr > 31 ? 31 : tr) | (tg > 31 ? 31 : tg) << 5 | (tb > 31 ? 31 : tb) << 10 | (t & 0x8000));
        }
        if (t & 0x8000) c = blend(*dst, c, abr) | 0x8000;
        *dst = c | mask;
    }
}
#endif

#ifndef PORT_SOFTGPU_REFERENCE
/* The same for a 4-bit dithered texture, set up once per polygon by semi4_setup: Alexandria's lights sample a
 * 32x32 texture of mostly transparent texels, so the loop finds those without the CLUT (`opaque`: the CLUT entries
 * other than 0) and does the colour work for the rest. A 4-bit page never wraps VRAM (tx <= 960, ty 0 or 256). */
#ifndef SEMI4_AREA
#define SEMI4_AREA 1024
#endif
static struct {
    const u16 *tex, *clut;
    u32 opaque;
    int r, g, b, abr;
} s4;
static __attribute__((noinline)) int semi4_setup(const Gp0Mode *m, int r, int g, int b, int miny, int maxy) {
    if (m->tx > 1024 - 64 || m->ty > 256) return 0;
    if ((m->clut_y & 511) >= miny && (m->clut_y & 511) < maxy) return 0; /* (drawing over its CLUT: opaque changes) */
    s4.tex = psx_vram + m->ty * 1024 + m->tx;
    s4.clut = psx_vram + (m->clut_y & 511) * 1024 + m->clut_x;
    u32 opaque = 0;
    for (int i = 0; i < 16; ++i) if (s4.clut[i]) opaque |= 1u << i;
    s4.opaque = opaque; s4.r = r; s4.g = g; s4.b = b; s4.abr = m->abr;
    return 1;
}
static inline __attribute__((always_inline)) void semi4_loop(u16 *dst, int width, unsigned u, unsigned v, unsigned dudx,
                                                            unsigned dvdx, u16 mask, int y, const int abr) {
    static const signed char offsets[16]={-4,0,-3,1,2,-2,3,-1,-3,1,-4,0,3,-1,2,-2};
    const u16 *const tex = s4.tex;
    const u32 opaque = s4.opaque;
    u16 *const end = dst + width;
    for (; dst != end; ++dst, u += dudx, v += dvdx) {
        unsigned uu = (u >> 16) & 0xFF, vv = (v >> 16) & 0xFF;
        unsigned i = (tex[vv * 1024 + (uu >> 2)] >> ((uu & 3) * 4)) & 15;
        if (!(opaque >> i & 1)) continue;
        u16 t = s4.clut[i], c;
        if (!t) continue;
        int bias = offsets[((y & 3) << 2) | ((dst - dvram()) & 3)];
        int cr = ((t & 31) * s4.r >> 4) + bias, cg = (((t >> 5) & 31) * s4.g >> 4) + bias,
            cb = (((t >> 10) & 31) * s4.b >> 4) + bias;
        cr = cr < 0 ? 0 : cr > 255 ? 255 : cr;
        cg = cg < 0 ? 0 : cg > 255 ? 255 : cg;
        cb = cb < 0 ? 0 : cb > 255 ? 255 : cb;
        c = (u16)((cr >> 3) | (cg >> 3) << 5 | (cb >> 3) << 10 | (t & 0x8000));
        if (t & 0x8000) c = blend(*dst, c, abr) | 0x8000;
        *dst = c | mask;
    }
}
/* (one loop per mode: blend's switch folded) */
static __attribute__((noinline)) void poly_row_semi4(u16 *dst, int width, unsigned u, unsigned v, unsigned dudx,
                                                     unsigned dvdx, u16 mask, int y) {
    switch (s4.abr) {
    case 0: semi4_loop(dst, width, u, v, dudx, dvdx, mask, y, 0); break;
    case 1: semi4_loop(dst, width, u, v, dudx, dvdx, mask, y, 1); break;
    case 2: semi4_loop(dst, width, u, v, dudx, dvdx, mask, y, 2); break;
    default: semi4_loop(dst, width, u, v, dudx, dvdx, mask, y, 3); break;
    }
}
#endif

#ifndef PORT_SOFTGPU_REFERENCE
/* num / area for area > 0 and |num| < 2^31, with inv = 0xFFFFFFFF / area: the estimate is at most 2 low */
static inline int div_by_area(int num, u32 area, u32 inv) {
    u32 n = num < 0 ? 0u - (u32)num : (u32)num;
    u32 q = (u32)(((unsigned long long)n * inv) >> 32);
    u32 r = n - q * area;
    if (r >= area) { ++q; r -= area; }
    if (r >= area) ++q;
    return num < 0 ? -(int)q : (int)q;
}
#endif

static SG_POLY_HOT void triangle(const Gp0Mode *m, const Gp0Vtx *a, const Gp0Vtx *b, const Gp0Vtx *c) {
    /* The GPU seeds attributes at the leftmost input vertex. Preserve input
     * order for tied X before changing winding for edge coverage below. */
    const Gp0Vtx *anchor = b->x <= a->x ? b : a;
    if (c->x < anchor->x || (anchor == b && c->x == anchor->x)) anchor = c;
    int area = (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);
    if (area == 0) {
        return;
    }
    if (area < 0) {
        const Gp0Vtx *t = b;
        b = c;
        c = t;
        area = -area;
    }
    int minx = a->x, maxx = a->x, miny = a->y, maxy = a->y;
    const Gp0Vtx *vs[3] = {a, b, c};
    for (int i = 1; i < 3; i++) {
        if (vs[i]->x < minx) minx = vs[i]->x;
        if (vs[i]->x > maxx) maxx = vs[i]->x;
        if (vs[i]->y < miny) miny = vs[i]->y;
        if (vs[i]->y > maxy) maxy = vs[i]->y;
    }
    if (maxx - minx >= 1024 || maxy - miny >= 512) {
        return; /* the GPU skips polygons this large */
    }
    if (minx < gp0_state.area_x0) minx = gp0_state.area_x0;
    if (miny < gp0_state.area_y0) miny = gp0_state.area_y0;
    if (maxx > gp0_state.area_x1 + 1) maxx = gp0_state.area_x1 + 1;
    if (maxy > gp0_state.area_y1 + 1) maxy = gp0_state.area_y1 + 1;
    if (minx >= maxx || miny >= maxy) {
        return;
    }
#ifndef PORT_SOFTGPU_REFERENCE
    if (!target.pixels) rows_written(miny, maxy);
#endif
    int dither=(gp0_state.texpage&0x200) && (m->textured?!m->raw:m->gouraud);
    if(dither) palette_ready=0;
    else prepare_palette(m, a, minx, miny, maxx, maxy);
    /* edge function e_i(x, y) = A_i x + B_i y + C_i, for the edge opposite vertex i */
    int A0 = b->y - c->y, B0 = c->x - b->x, A1 = c->y - a->y, B1 = a->x - c->x, A2 = a->y - b->y, B2 = b->x - a->x;
    int w0row = A0 * (minx - b->x) + B0 * (miny - b->y);
    int w1row = A1 * (minx - c->x) + B1 * (miny - c->y);
    int w2row = A2 * (minx - a->x) + B2 * (miny - a->y);
    /* top-left rule: on a right/bottom edge the pixel belongs to the neighbour (bias the edge by -1) */
    int bias0 = (A0 > 0 || (A0 == 0 && B0 > 0)) ? 0 : -1;
    int bias1 = (A1 > 0 || (A1 == 0 && B1 > 0)) ? 0 : -1;
    int bias2 = (A2 > 0 || (A2 == 0 && B2 > 0)) ? 0 : -1;
    /* Quantize slopes to twelve fractional bits, truncating toward zero.
     * Keep the existing 16.16 stepping representation (four low bits zero).
     * A half-unit seed rounds RGB/UV at pixels instead of flooring them.
     * Decoded attributes are bytes. After the extent rejection above, each
     * determinant is bounded by 255*1023, so scaling by 4096 fits signed 32
     * bits. Avoid a software 64-bit divide for every attribute slope. */
#ifdef PORT_SOFTGPU_REFERENCE
#define GRAD_DIV(num) ((num) / area)
#else
    /* every slope divides by the area: one reciprocal, then each quotient by multiplication (at most two
     * corrections; identical to the division's, truncated toward zero) */
    const u32 area_inv = 0xFFFFFFFFu / (u32)area;
#define GRAD_DIV(num) div_by_area((num), (u32)area, area_inv)
#endif
#define GRAD(fa, fb, fc) \
    (int)((unsigned)GRAD_DIV(((fa) * A0 + (fb) * A1 + (fc) * A2) * 4096) * 16u), \
    (int)((unsigned)GRAD_DIV(((fa) * B0 + (fb) * B1 + (fc) * B2) * 4096) * 16u)
    /* Flat primitives use the first vertex colour directly. Do not compute
     * or step RGB interpolants that cannot affect their pixels. */
#ifdef PORT_SOFTGPU_REFERENCE
    const int interpolate_rgb = 1;
    const int interpolate_uv = 1;
#else
    const int interpolate_rgb = m->gouraud;
    const int interpolate_uv = m->textured;
#endif
    int drdx = 0, drdy = 0, dgdx = 0, dgdy = 0, dbdx = 0, dbdy = 0;
    int dudx = 0, dudy = 0, dvdx = 0, dvdy = 0;
    if (interpolate_rgb) {
        int tr[2] = {GRAD(a->r, b->r, c->r)};
        int tg[2] = {GRAD(a->g, b->g, c->g)};
        int tb[2] = {GRAD(a->b, b->b, c->b)};
        drdx = tr[0]; drdy = tr[1];
        dgdx = tg[0]; dgdy = tg[1];
        dbdx = tb[0]; dbdy = tb[1];
    }
    if (interpolate_uv) {
        int t[2] = {GRAD(a->u, b->u, c->u)}; dudx = t[0]; dudy = t[1];
    }
    if (interpolate_uv) {
        int t[2] = {GRAD(a->v, b->v, c->v)}; dvdx = t[0]; dvdy = t[1];
    }
#undef GRAD
#undef GRAD_DIV
    /* Evaluate from the same vertex using the quantized slopes. Computing
     * an independent barycentric value here loses the GPU's accumulated
     * rounding error when clipping or stepping from that vertex. */
#define AT(value, dx, dy) \
    (int)(((unsigned)(value) << 16) + 0x8000u + \
          (unsigned)(dx) * (unsigned)(minx - anchor->x) + \
          (unsigned)(dy) * (unsigned)(miny - anchor->y))
    int rrow = 0, grow = 0, brow = 0;
    if (interpolate_rgb) {
        rrow = AT(anchor->r, drdx, drdy);
        grow = AT(anchor->g, dgdx, dgdy);
        brow = AT(anchor->b, dbdx, dbdy);
    }
    int urow = 0, vrow = 0;
    if (interpolate_uv) {
        urow = AT(anchor->u, dudx, dudy);
        vrow = AT(anchor->v, dvdx, dvdy);
    }
#undef AT
    if (target.clip_active) {
        int skip_x = target.clip_x > minx ? target.clip_x - minx : 0;
        int skip_y = target.clip_y > miny ? target.clip_y - miny : 0;
        if (maxx > target.clip_x + target.clip_w) maxx = target.clip_x + target.clip_w;
        if (maxy > target.clip_y + target.clip_h) maxy = target.clip_y + target.clip_h;
        minx += skip_x; miny += skip_y;
        if (minx >= maxx || miny >= maxy) return;
        w0row += A0 * skip_x + B0 * skip_y;
        w1row += A1 * skip_x + B1 * skip_y;
        w2row += A2 * skip_x + B2 * skip_y;
#define ADVANCE(value, dx, dy) ((int)((unsigned)(value) + (unsigned)(dx) * (unsigned)skip_x + (unsigned)(dy) * (unsigned)skip_y))
        rrow = ADVANCE(rrow, drdx, drdy); grow = ADVANCE(grow, dgdx, dgdy); brow = ADVANCE(brow, dbdx, dbdy);
        urow = ADVANCE(urow, dudx, dudy); vrow = ADVANCE(vrow, dvdx, dvdy);
#undef ADVANCE
    }
#ifndef PORT_SOFTGPU_REFERENCE
    /* plot()'s colour for these pixels, decided once per polygon: see poly_row_textured. Gouraud texturing,
     * blending, mask tests, dithering and shadow targets keep the general path. */
    const int neutral = m->raw || (a->r == 128 && a->g == 128 && a->b == 128);
    const int fast_textured = m->textured && !m->gouraud && !m->semi && !gp0_state.check_mask &&
                              !target.pixels && !marks;
    const int modulate = !neutral;
    /* dither implies a modulated (non-raw) texture and no palette cache: see poly_row_dither_indexed */
    int dither_indexed = fast_textured && dither && m->depth < 2 && !gp0_state.twin_mask_x &&
                               !gp0_state.twin_mask_y && m->clut_x + (m->depth ? 256 : 16) <= VRAM_W;
    const int flat_r = a->r < 0 ? 0 : a->r > 255 ? 255 : a->r;
    const int flat_g = a->g < 0 ? 0 : a->g > 255 ? 255 : a->g;
    const int flat_b = a->b < 0 ? 0 : a->b > 255 ? 255 : a->b;
    /* the same for semi-transparent polygons (any depth), and untextured polygons */
    const int plain_target = !gp0_state.check_mask && !target.pixels && !marks;
    int dither_semi = m->textured && !m->gouraud && m->semi && plain_target &&
                            !gp0_state.twin_mask_x && !gp0_state.twin_mask_y &&
                            (m->depth == 2 || m->clut_x + (m->depth ? 256 : 16) <= VRAM_W);
    const int untextured = !m->textured && !gp0_state.check_mask && !target.pixels; /* marks: whole spans */
    /* Rebuilding the tables (1536 entries) costs more than a small polygon's pixels: a small one in a colour
     * other than the tables' takes the per-pixel paths instead (field characters: each polygon its own light). */
    int semi_small = 0;
    /* (semi4's 4-bit dithered loop costs a table rebuild's 1536 entries only past some 700 pixels) */
    if (area < 128) {
        if (dither_indexed && dither_key(flat_r, flat_g, flat_b, 1) != dtab_key) dither_indexed = 0;
    }
    if (dither_semi && (area < 128 || (area < SEMI4_AREA && !m->depth && dither))) {
        if (dither_key(m->raw ? 128 : flat_r, m->raw ? 128 : flat_g, m->raw ? 128 : flat_b, dither) !=
                               dtab_key) dither_semi = 0, semi_small = !palette_ready;
    }
    if (semi_small && m->depth == 0 && dither && !m->raw && semi4_setup(m, flat_r, flat_g, flat_b, miny, maxy)) semi_small = 2;
    if (dither_indexed) dither_tables(flat_r, flat_g, flat_b, 1);
    if (dither_semi) dither_tables(m->raw ? 128 : flat_r, m->raw ? 128 : flat_g, m->raw ? 128 : flat_b, dither);
#endif
#ifndef PORT_SOFTGPU_REFERENCE
    u32 inv0 = 0, inv1 = 0, inv2 = 0;
#endif
    for (int y = miny; y < maxy; y++) {
#ifdef PORT_GX_HYBRID
        if (psx_softgpu_row_skip >= 0 && (unsigned)(y - psx_softgpu_row_skip) % 5u == 4u) goto next_row;
#endif
        int w0 = w0row, w1 = w1row, w2 = w2row;
        int r = rrow, g = grow, bl = brow, u = urow, v = vrow;
        int left=minx,right=maxx;
#ifndef PORT_SOFTGPU_REFERENCE
        int first=0,last=maxx-minx,width=last;
        if(!clip_span(w0+bias0,A0,width,&first,&last,&inv0) ||
           !clip_span(w1+bias1,A1,width,&first,&last,&inv1) ||
           !clip_span(w2+bias2,A2,width,&first,&last,&inv2)) last=first;
        left+=first;right=minx+last;
        /* Skipping uncovered pixels must reproduce repeated 32-bit adds,
         * including thin-triangle interpolants that wrap outside coverage. */
        if(interpolate_rgb) {
            r=(int)((unsigned)r+(unsigned)drdx*(unsigned)first);
            g=(int)((unsigned)g+(unsigned)dgdx*(unsigned)first);
            bl=(int)((unsigned)bl+(unsigned)dbdx*(unsigned)first);
        }
        if(interpolate_uv) {
            u=(int)((unsigned)u+(unsigned)dudx*(unsigned)first);
            v=(int)((unsigned)v+(unsigned)dvdx*(unsigned)first);
        }
#endif
#ifndef PORT_SOFTGPU_REFERENCE
        if (dither_indexed && right <= VRAM_W) {
            if (right > left) {
                poly_row_dither_indexed(m, dvram() + (y & 511) * 1024 + left, right - left, u, v, dudx, dvdx,
                                        gp0_state.set_mask ? 0x8000 : 0, left, y);
            }
        } else if (dither_semi && right <= VRAM_W) {
            if (right > left)
                poly_row_dither_semi(m, dvram() + (y & 511) * 1024 + left, right - left, u, v, dudx, dvdx,
                                     gp0_state.set_mask ? 0x8000 : 0, left, y);
        } else if (semi_small == 2 && right <= VRAM_W) {
            if (right > left)
                poly_row_semi4(dvram() + (y & 511) * 1024 + left, right - left, u, v, dudx, dvdx,
                               gp0_state.set_mask ? 0x8000 : 0, y);
        } else if (semi_small && right <= VRAM_W) {
            if (right > left)
                poly_row_semi_small(m, dvram() + (y & 511) * 1024 + left, right - left, u, v, dudx, dvdx,
                                    gp0_state.set_mask ? 0x8000 : 0, left, y, flat_r, flat_g, flat_b, dither);
        } else if (untextured && right <= VRAM_W) {
            if (right > left) {
                if (m->gouraud)
                    poly_row_untextured(m, dvram() + (y & 511) * 1024 + left, right - left, r, g, bl, drdx, dgdx,
                                        dbdx, dither, gp0_state.set_mask ? 0x8000 : 0, left, y);
                else
                    poly_row_untextured(m, dvram() + (y & 511) * 1024 + left, right - left, a->r << 16, a->g << 16,
                                        a->b << 16, 0, 0, 0, dither, gp0_state.set_mask ? 0x8000 : 0, left, y);
                if (marks) mark_span(y, left, right);
            }
        } else if (fast_textured && right <= VRAM_W) { /* rows past x 1023 wrap per pixel: general path */
            if (right > left)
                poly_row_textured(m, dvram() + (y & 511) * 1024 + left, right - left, u, v, dudx, dvdx,
                                  gp0_state.set_mask ? 0x8000 : 0, modulate, flat_r, flat_g, flat_b, dither, left, y);
        } else if (!m->gouraud) {
            for (int x = left; x < right; x++) {
                if (RASTER_COVERED)
                    plot(m, x, y, a->r, a->g, a->b, u >> 16, v >> 16, dither);
                RASTER_STEP_EDGES();
                u = step_attribute(u, dudx); v = step_attribute(v, dvdx);
            }
        } else if (!m->textured) {
            /* Battle lighting overlays interpolate RGB but never consume UV.
             * Avoid both UV setup and the two per-pixel attribute steps. */
            for (int x = left; x < right; x++) {
                if (RASTER_COVERED)
                    plot(m, x, y, r >> 16, g >> 16, bl >> 16, 0, 0, dither);
                RASTER_STEP_EDGES();
                r = step_attribute(r, drdx); g = step_attribute(g, dgdx);
                bl = step_attribute(bl, dbdx);
            }
        } else
#endif
        for (int x = left; x < right; x++) {
            if (RASTER_COVERED) {
                if (m->gouraud) {
                    plot(m, x, y, r >> 16, g >> 16, bl >> 16, u >> 16, v >> 16, dither);
                } else {
                    plot(m, x, y, a->r, a->g, a->b, u >> 16, v >> 16, dither);
                }
            }
            RASTER_STEP_EDGES();
            r = step_attribute(r, drdx); g = step_attribute(g, dgdx);
            bl = step_attribute(bl, dbdx); u = step_attribute(u, dudx); v = step_attribute(v, dvdx);
        }
#ifdef PORT_GX_HYBRID
    next_row:
#endif
        w0row += B0;
        w1row += B1;
        w2row += B2;
        rrow = step_attribute(rrow, drdy); grow = step_attribute(grow, dgdy);
        brow = step_attribute(brow, dbdy); urow = step_attribute(urow, dudy); vrow = step_attribute(vrow, dvdy);
    }
}

/* (the host's --scene-only: the packets the port draws on a 3DS's bottom screen are not drawn, so that a frame is the
 * scene a 3DS's top screen shows: tools/sweep.py's comparison) */
__attribute__((weak)) int psx_scene_skip(void) { return 0; }
static void sg_poly(const Gp0Mode *m, const Gp0Vtx *v, int n) {
    if (psx_scene_skip()) return;
    if (!psx_vram) {
        return;
    }
    unsigned int profile_start=port_profile_begin();
    triangle(m, &v[0], &v[1], &v[2]);
    if (n == 4) {
        /* Strip order matters for the attribute seed when X coordinates tie,
         * even though reversing these first two vertices covers the same area. */
        triangle(m, &v[2], &v[1], &v[3]);
    }
    port_profile_draw_end(0,profile_start);
}

void psx_softgpu_shadow_poly(const Gp0Mode *m, const Gp0Vtx *v, int n,
                            u16 *pixels, u8 *known, int x, int y, int w, int h) {
    target.pixels = pixels; target.known = known;
    target.x = x; target.y = y; target.w = w; target.h = h;
    Gp0State saved = gp0_state;
    if (gp0_state.area_x0 < x) gp0_state.area_x0 = x;
    if (gp0_state.area_y0 < y) gp0_state.area_y0 = y;
    if (gp0_state.area_x1 >= x+w) gp0_state.area_x1 = x+w-1;
    if (gp0_state.area_y1 >= y+h) gp0_state.area_y1 = y+h-1;
    sg_poly(m, v, n);
    gp0_state = saved;
    target.pixels = NULL;
}

void psx_softgpu_shadow_poly_region(const Gp0Mode *m, const Gp0Vtx *v, int n,
                                  u16 *pixels, u8 *known, int x, int y, int w, int h,
                                  int clip_x, int clip_y, int clip_w, int clip_h) {
    target.clip_active = 1;
    target.clip_x = clip_x; target.clip_y = clip_y; target.clip_w = clip_w; target.clip_h = clip_h;
    psx_softgpu_shadow_poly(m, v, n, pixels, known, x, y, w, h);
    target.clip_active = 0;
}

/* Lines are rare in FF9: kept out of ITCM. */
static void sg_line(const Gp0Mode *m, const Gp0Vtx *a, const Gp0Vtx *b) {
    if (psx_scene_skip()) return;
    palette_ready = 0;
    if (!psx_vram) {
        return;
    }
    int dx = b->x - a->x, dy = b->y - a->y;
    int adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
    int n = adx > ady ? adx : ady;
    if (n >= 1024) {
        return;
    }
    /* (wholly outside the drawing area: no pixel; Burmecia's rain drew 50,000 such lines pixel by pixel) */
    if ((a->x < b->x ? a->x : b->x) > gp0_state.area_x1 || (a->x > b->x ? a->x : b->x) < gp0_state.area_x0 ||
        (a->y < b->y ? a->y : b->y) > gp0_state.area_y1 || (a->y > b->y ? a->y : b->y) < gp0_state.area_y0)
        return;
    unsigned int profile_start=port_profile_begin();
    if (!target.pixels) rows_written(a->y < b->y ? a->y : b->y, (a->y > b->y ? a->y : b->y) + 1);
#ifndef PORT_SOFTGPU_REFERENCE
    if (n) { /* delta * i / n truncated toward zero, stepped: |delta| / n and its remainder (no division a pixel) */
#define LSTEP_INIT(d, q, r, dq, dr, neg) do { unsigned ad_ = (d) < 0 ? 0u - (unsigned)(d) : (unsigned)(d); \
        neg = (d) < 0; q = 0; r = 0; dq = (int)(ad_ / (unsigned)n); dr = (int)(ad_ % (unsigned)n); } while (0)
#define LSTEP(q, r, dq, dr) do { q += dq; r += dr; if (r >= n) { r -= n; ++q; } } while (0)
        int qx, rx, dqx, drx, nx, qy, ry, dqy, dry, ny;
        LSTEP_INIT(dx, qx, rx, dqx, drx, nx);
        LSTEP_INIT(dy, qy, ry, dqy, dry, ny);
        const int x0 = gp0_state.area_x0, x1 = gp0_state.area_x1, y0 = gp0_state.area_y0, y1 = gp0_state.area_y1;
        const int dither = gp0_state.texpage & 0x200;
        if (!m->gouraud) {
            for (int i = 0; i <= n; i++) {
                int x = a->x + (nx ? -qx : qx), y = a->y + (ny ? -qy : qy);
                if (x >= x0 && x <= x1 && y >= y0 && y <= y1) plot(m, x, y, a->r, a->g, a->b, 0, 0, dither);
                LSTEP(qx, rx, dqx, drx); LSTEP(qy, ry, dqy, dry);
            }
        } else {
            int qr, rr, dqr, drr, nr, qg, rg, dqg, drg, ng, qb, rb, dqb, drb, nb;
            LSTEP_INIT(b->r - a->r, qr, rr, dqr, drr, nr);
            LSTEP_INIT(b->g - a->g, qg, rg, dqg, drg, ng);
            LSTEP_INIT(b->b - a->b, qb, rb, dqb, drb, nb);
            for (int i = 0; i <= n; i++) {
                int x = a->x + (nx ? -qx : qx), y = a->y + (ny ? -qy : qy);
                if (x >= x0 && x <= x1 && y >= y0 && y <= y1)
                    plot(m, x, y, a->r + (nr ? -qr : qr), a->g + (ng ? -qg : qg), a->b + (nb ? -qb : qb), 0, 0, dither);
                LSTEP(qx, rx, dqx, drx); LSTEP(qy, ry, dqy, dry);
                LSTEP(qr, rr, dqr, drr); LSTEP(qg, rg, dqg, drg); LSTEP(qb, rb, dqb, drb);
            }
        }
#undef LSTEP_INIT
#undef LSTEP
        port_profile_draw_end(2,profile_start);
        return;
    }
#endif
    for (int i = 0; i <= n; i++) {
        int x = n ? a->x + dx * i / n : a->x, y = n ? a->y + dy * i / n : a->y;
        if (x < gp0_state.area_x0 || x > gp0_state.area_x1 || y < gp0_state.area_y0 || y > gp0_state.area_y1) {
            continue;
        }
        int r = a->r, g = a->g, bl = a->b;
        if (m->gouraud && n) {
            r += (b->r - a->r) * i / n;
            g += (b->g - a->g) * i / n;
            bl += (b->b - a->b) * i / n;
        }
        plot(m, x, y, r, g, bl, 0, 0, gp0_state.texpage&0x200);
    }
    port_profile_draw_end(2,profile_start);
}

#ifndef PORT_SOFTGPU_REFERENCE
/* effects is constant at each call site, retaining the opaque pixel loop
 * without mask/blend branches. The slow variants preserve original STP even
 * when modulation turns a nonzero source colour into black. */
static inline __attribute__((always_inline)) void sprite_pixel(
        const Gp0Mode *m, u16 *dst, u16 original, u16 colour, u16 mask, int effects) {
    if (!original) return;
    if (effects) {
        if (gp0_state.check_mask && (*dst & 0x8000)) return;
        if (m->semi && (original & 0x8000))
            colour = blend(*dst, colour, m->abr) | (colour & 0x8000);
    }
    *dst = colour | mask;
}

/* The row loops of fast_indexed_row, out of line so their few values stay in registers. src is the first
 * texel's halfword, lead the texel's position inside it; width >= 1. */
static __attribute__((noinline)) void row_direct8(const u16 *src, const u16 *cl, u16 *dst, unsigned lead,
                                                         unsigned width, u16 mask) {
    if (lead) { u16 c = cl[*src++ >> 8]; if (c) *dst = c | mask; ++dst; --width; }
    /* byte offsets into the CLUT, each one instruction (ldrh takes no scaled index) */
    const u8 *cb = (const u8 *)cl;
    if (!mask && width >= 6) {
        /* four texels a word load once src is word-aligned */
        if ((unsigned long)src & 2) {
            unsigned w = *src++;
            u16 a = *(const u16 *)(cb + ((w << 1) & 0x1FE)), b = *(const u16 *)(cb + ((w >> 7) & 0x1FE));
            if (a) dst[0] = a;
            if (b) dst[1] = b;
            dst += 2; width -= 2;
        }
        const u32 *s32 = (const u32 *)src;
        for (; width >= 4; width -= 4, dst += 4) {
            u32 w = *s32++;
            u16 a = *(const u16 *)(cb + ((w << 1) & 0x1FE)), b = *(const u16 *)(cb + ((w >> 7) & 0x1FE));
            u16 c = *(const u16 *)(cb + ((w >> 15) & 0x1FE)), d = *(const u16 *)(cb + ((w >> 23) & 0x1FE));
            if (a) dst[0] = a;
            if (b) dst[1] = b;
            if (c) dst[2] = c;
            if (d) dst[3] = d;
        }
        src = (const u16 *)s32;
    }
    for (; width >= 2; width -= 2, dst += 2) {
        unsigned w = *src++;
        u16 a = *(const u16 *)(cb + ((w << 1) & 0x1FE)), b = *(const u16 *)(cb + ((w >> 7) & 0x1FE));
        if (a) dst[0] = a | mask;
        if (b) dst[1] = b | mask;
    }
    if (width) { u16 c = cl[*src & 255]; if (c) *dst = c | mask; }
}

static __attribute__((noinline)) void row_palette8(const u16 *src, const u32 *pal, u16 *dst, unsigned lead,
                                                          unsigned width, u16 mask) {
    if (lead) { u32 p = pal[*src++ >> 8]; if ((u16)p) *dst = (u16)(p >> 16) | mask; ++dst; --width; }
    for (; width >= 2; width -= 2, dst += 2) {
        u16 w = *src++;
        u32 a = pal[w & 255], b = pal[w >> 8];
        if ((u16)a) dst[0] = (u16)(a >> 16) | mask;
        if ((u16)b) dst[1] = (u16)(b >> 16) | mask;
    }
    if (width) { u32 p = pal[*src & 255]; if ((u16)p) *dst = (u16)(p >> 16) | mask; }
}

static SG_HOT __attribute__((noinline)) void row_direct4(const u16 *src, const u16 *cl, u16 *dst, unsigned lead,
                                                         unsigned width, u16 mask) {
    for (unsigned w = *src++ >> (lead * 4), k = lead; width; --width, ++dst) {
        u16 c = cl[w & 15];
        if (c) *dst = c | mask;
        if (++k == 4 && width > 1) { k = 0; w = *src++; } else w >>= 4; /* no read past the last texel */
    }
}

static SG_HOT __attribute__((noinline)) void row_palette4(const u16 *src, const u32 *pal, u16 *dst, unsigned lead,
                                                          unsigned width, u16 mask) {
    for (unsigned w = *src++ >> (lead * 4), k = lead; width; --width, ++dst) {
        u32 p = pal[w & 15];
        if ((u16)p) *dst = (u16)(p >> 16) | mask;
        if (++k == 4 && width > 1) { k = 0; w = *src++; } else w >>= 4; /* no read past the last texel */
    }
}

/* The common sprite row: indexed texels, no texture window, no wrap in u, texture X or CLUT, opaque, and a
 * destination that neither this row's texels nor its CLUT entries overlap (so reading each source halfword
 * once for its 2 or 4 pixels sees the same values as per-pixel reads). Returns 0 for the general loop. */
static inline __attribute__((always_inline)) int fast_indexed_row(
        const Gp0Mode *m, const u16 *row, unsigned row_y, u16 *dst, int y, int x0, int x1, unsigned cursor,
        unsigned keep_x, unsigned window_x, u16 mask, int direct) {
    if (keep_x != ~0u || window_x) return 0;
    /* A rectangle clipped to nothing can have x1 < x0: nothing to draw, but the unsigned width would wrap the
     * u range check below and run the row loop over ~4 GiB (seen on DS as stray pixels in DTCM). */
    if (x1 <= x0) return 1;
    unsigned u = cursor & 255, width = (unsigned)(x1 - x0);
    if (width > 256 || u + width > 256) return 0;
    unsigned shift = m->depth ? 1 : 2; /* texels per halfword: 2 or 4 */
    unsigned tx0 = m->tx + (u >> shift), tx1 = m->tx + ((u + width - 1) >> shift);
    if (tx1 >= 1024) return 0;
    unsigned entries = m->depth ? 256 : 16;
    const u16 *clut = psx_vram + (m->clut_y & 511) * 1024;
    if (direct && m->clut_x + entries > 1024) return 0;
    if (row_y == (unsigned)y && tx0 < (unsigned)x1 && tx1 >= (unsigned)x0) return 0;
    if (direct && (m->clut_y & 511) == (unsigned)y && (unsigned)m->clut_x < (unsigned)x1 &&
        m->clut_x + entries > (unsigned)x0) return 0;
    const u16 *src = row + tx0;
    if (direct) {
        if (m->depth) row_direct8(src, clut + m->clut_x, dst, u & 1, width, mask);
        else row_direct4(src, clut + m->clut_x, dst, u & 3, width, mask);
    } else {
        if (m->depth) row_palette8(src, shaded_palette, dst, u & 1, width, mask);
        else row_palette4(src, shaded_palette, dst, u & 3, width, mask);
    }
    return 1;
}

/* An unmodulated indexed sprite's row with semi-transparency (blend mode abr on texels with bit 15; no mask
 * test): 4-bit (depth 0) or 8-bit texels from src, colours from the CLUT cl. Mode 0, the average, takes all three
 * channels at once: (b + f) >> 1 per channel is ((b & ~1) + (f & ~1)) >> 1 plus the bit both have at 1. */
static SG_HOT __attribute__((noinline)) void row_semi_direct(const u16 *src, const u16 *cl, u16 *dst, unsigned lead,
                                                             unsigned width, u16 mask, int depth, int abr) {
    /* 8-bit, modes 0 and 1: two texels a halfword, all three channels blended in one operation (the average as
     * above; the saturating sum through the carries out of each channel, checked against the per-channel sum for
     * every pair of colours) */
#define SEMI8_LOOP(BLEND) \
        for (unsigned k = lead; width; --width, ++k, ++dst) { \
            unsigned w = src[k >> 1] >> ((k & 1) << 3); \
            u16 t = *(const u16 *)(cb + ((w << 1) & 0x1FE)); \
            if (!t) continue; \
            if (t & 0x8000) { u32 d = *dst & 0x7FFF, f = t & 0x7FFF; t = (u16)(BLEND) | 0x8000; } \
            *dst = t | mask; \
        }
    if (depth && abr <= 1) {
        const u8 *cb = (const u8 *)cl;
        if (!abr) SEMI8_LOOP((((d & 0x7BDE) + (f & 0x7BDE)) >> 1) + (d & f & 0x0421))
        else SEMI8_LOOP(sat_add15(d, f))
        return;
    }
#undef SEMI8_LOOP
    const unsigned per = depth ? 1 : 2, low = depth ? 1 : 3, bits = depth ? 3 : 2, entries = depth ? 255 : 15;
    for (unsigned k = lead; width; --width, ++k, ++dst) {
        u16 t = cl[(src[k >> per] >> ((k & low) << bits)) & entries];
        if (!t) continue;
        u16 c = t;
        if (t & 0x8000) {
            u16 d = *dst;
            c = abr ? blend(d, t, abr) | 0x8000
                    : (u16)((((d & 0x7BDE) + (t & 0x7BDE)) >> 1) + (d & t & 0x0421)) | 0x8000;
        }
        *dst = c | mask;
    }
}

/* An opaque indexed sprite whose texels and CLUT lie outside its own destination, without texture window or
 * wrap: each row is the same row loop over the next texture row, so the per-row checks are made once for the
 * rectangle (stricter than fast_indexed_row's per-row ones; 0 means the caller's path draws it). */
/* rect_rows with a texture window: a row is runs of consecutive texture coordinates (until the window's free low
 * bits or the page wrap), each drawn by the row routines. The texture page and CLUT must lie apart from the
 * destination (checked as whole page and CLUT row: conservative). */
static __attribute__((noinline)) int window_rows(const Gp0Mode *m, int u0, int v0, int x0, int y0, int x1, int y1,
                                                 int direct) {
    const unsigned page_w = m->depth ? 128 : 64, entries = m->depth ? 256 : 16;
    if (m->tx + page_w > 1024 || (direct && m->clut_x + entries > 1024)) return 0;
    if ((unsigned)m->tx < (unsigned)x1 && m->tx + page_w > (unsigned)x0 && (unsigned)m->ty < (unsigned)y1 &&
        (unsigned)m->ty + 256 > (unsigned)y0) return 0;
    if (direct && (unsigned)m->clut_y < (unsigned)y1 && (unsigned)m->clut_y >= (unsigned)y0 &&
        (unsigned)m->clut_x < (unsigned)x1 && m->clut_x + entries > (unsigned)x0) return 0;
    const unsigned keep_x = ~gp0_state.twin_mask_x, window_x = gp0_state.twin_off_x & gp0_state.twin_mask_x;
    const unsigned keep_y = ~gp0_state.twin_mask_y, window_y = gp0_state.twin_off_y & gp0_state.twin_mask_y;
    /* the coordinates run on until the lowest masked bit carries (or past 255) */
    const unsigned span = gp0_state.twin_mask_x ? (gp0_state.twin_mask_x & -gp0_state.twin_mask_x) : 256;
    const unsigned shift = m->depth ? 1 : 2, low = m->depth ? 1 : 3;
    const u16 *cl = psx_vram + m->clut_y * 1024 + m->clut_x;
    u16 mask = gp0_state.set_mask ? 0x8000 : 0;
    for (int y = y0; y < y1; ++y) {
        unsigned tv = ((((unsigned)v0 + (unsigned)y) & keep_y) | window_y) & 255;
        const u16 *row = psx_vram + ((m->ty + tv) & 511) * 1024 + m->tx;
        u16 *dst = dvram() + y * 1024 + x0;
        unsigned cursor = (unsigned)u0 + (unsigned)x0, left = (unsigned)(x1 - x0);
        while (left) {
            unsigned u = ((cursor & keep_x) | window_x) & 255;
            unsigned run = span - (cursor & (span - 1));
            if (run > 256 - u) run = 256 - u;
            if (run > left) run = left;
            const u16 *src = row + (u >> shift);
            if (m->semi) row_semi_direct(src, cl, dst, u & low, run, mask, m->depth, m->abr);
            else if (direct) {
                if (m->depth) row_direct8(src, cl, dst, u & low, run, mask);
                else row_direct4(src, cl, dst, u & low, run, mask);
            } else {
                if (m->depth) row_palette8(src, shaded_palette, dst, u & low, run, mask);
                else row_palette4(src, shaded_palette, dst, u & low, run, mask);
            }
            dst += run; cursor += run; left -= run;
        }
    }
    return 1;
}

/* row_semi_direct through prepare_palette's shaded palette (a tinted semi-transparent sprite: the texel's own
 * value low, its tinted colour high), as sprite_pixel draws it with effects (in main RAM: ITCM is full); one loop
 * per depth and mode (blend's switch folded) */
static inline __attribute__((always_inline)) void semi_palette_loop(const u16 *src, const u32 *pal, u16 *dst, unsigned lead,
                                                                    unsigned width, u16 mask, const int depth, const int abr) {
    const unsigned per = depth ? 1 : 2, low = depth ? 1 : 3, bits = depth ? 3 : 2, entries = depth ? 255 : 15;
    for (unsigned k = lead; width; --width, ++k, ++dst) {
        const u32 sample = pal[(src[k >> per] >> ((k & low) << bits)) & entries];
        const u16 t = (u16)sample;
        if (!t) continue;
        u16 c = (u16)(sample >> 16);
        if (t & 0x8000) c = (u16)(blend(*dst, c, abr) | (c & 0x8000));
        *dst = c | mask;
    }
}
static __attribute__((noinline)) void row_semi_palette(const u16 *src, const u32 *pal, u16 *dst, unsigned lead,
                                                       unsigned width, u16 mask, int depth, int abr) {
#define SEMI_PAL(D) switch (abr) { \
        case 0: semi_palette_loop(src, pal, dst, lead, width, mask, D, 0); break; \
        case 1: semi_palette_loop(src, pal, dst, lead, width, mask, D, 1); break; \
        case 2: semi_palette_loop(src, pal, dst, lead, width, mask, D, 2); break; \
        default: semi_palette_loop(src, pal, dst, lead, width, mask, D, 3); break; }
    if (depth) SEMI_PAL(1) else SEMI_PAL(0)
#undef SEMI_PAL
}

/* rect_rows' semi-transparent rows (out of ITCM) */
static __attribute__((noinline)) void rect_rows_semi(const u16 *src, const u16 *cl, u16 *dst, unsigned lead, unsigned width,
                                                     unsigned rows, u16 mask, int depth, int abr, int direct) {
    for (; rows; --rows, src += 1024, dst += 1024) {
        if (direct) row_semi_direct(src, cl, dst, lead, width, mask, depth, abr);
        else row_semi_palette(src, shaded_palette, dst, lead, width, mask, depth, abr);
    }
}

static __attribute__((noinline)) int rect_rows(const Gp0Mode *m, int u0, int v0, int x0, int y0, int x1, int y1, int direct) {
    if (x1 <= x0 || y1 <= y0) return 0;
    if (gp0_state.check_mask) return 0;
    if (gp0_state.twin_mask_x | gp0_state.twin_mask_y) /* (window_rows: semi-transparent ones unmodulated) */
        return m->semi && !direct ? 0 : window_rows(m, u0, v0, x0, y0, x1, y1, direct);
    unsigned u = (unsigned)(u0 + x0) & 255, tv = (unsigned)(v0 + y0) & 255;
    unsigned width = (unsigned)(x1 - x0), rows = (unsigned)(y1 - y0);
    if (u + width > 256 || tv + rows > 256) return 0;
    unsigned shift = m->depth ? 1 : 2;
    unsigned tx0 = m->tx + (u >> shift), tx1 = m->tx + ((u + width - 1) >> shift);
    unsigned ty0 = m->ty + tv;
    if (tx1 >= 1024 || ty0 + rows > 512) return 0;
    if (tx0 < (unsigned)x1 && tx1 >= (unsigned)x0 && ty0 < (unsigned)y1 && ty0 + rows > (unsigned)y0) return 0;
    unsigned entries = m->depth ? 256 : 16;
    if (direct && (m->clut_x + entries > 1024 ||
                   ((unsigned)m->clut_y < (unsigned)y1 && (unsigned)m->clut_y >= (unsigned)y0 &&
                    (unsigned)m->clut_x < (unsigned)x1 && m->clut_x + entries > (unsigned)x0))) return 0;
    const u16 *src = psx_vram + ty0 * 1024 + tx0, *cl = psx_vram + m->clut_y * 1024 + m->clut_x;
    u16 *dst = dvram() + y0 * 1024 + x0;
    u16 mask = gp0_state.set_mask ? 0x8000 : 0;
    unsigned lead = u & (m->depth ? 1 : 3);
    if (m->semi) { rect_rows_semi(src, cl, dst, lead, width, rows, mask, m->depth, m->abr, direct); return 1; }
    for (; rows; --rows, src += 1024, dst += 1024) {
        if (direct) {
            if (m->depth) row_direct8(src, cl, dst, lead, width, mask);
            else row_direct4(src, cl, dst, lead, width, mask);
        } else {
            if (m->depth) row_palette8(src, shaded_palette, dst, lead, width, mask);
            else row_palette4(src, shaded_palette, dst, lead, width, mask);
        }
    }
    return 1;
}

static inline __attribute__((always_inline)) void sprite_rows(
        const Gp0Mode *m, int u0, int v0, int x0, int y0, int x1, int y1, int effects, int direct) {
    unsigned keep_x=~gp0_state.twin_mask_x,keep_y=~gp0_state.twin_mask_y;
    unsigned window_x=gp0_state.twin_off_x&gp0_state.twin_mask_x;
    unsigned window_y=gp0_state.twin_off_y&gp0_state.twin_mask_y;
    u16 mask=gp0_state.set_mask ? 0x8000 : 0;
    for(int y=y0;y<y1;y++) {
        unsigned tv=((((unsigned)v0+(unsigned)y)&keep_y)|window_y)&255;
        const u16 *row=psx_vram+(((m->ty+tv)&511)*1024);
        u16 *dst=dvram()+y*1024+x0;
        unsigned cursor=(unsigned)u0+(unsigned)x0;
        if(m->depth<2 && !effects && fast_indexed_row(m, row, (unsigned)((m->ty+tv)&511), dst, y, x0, x1,
                                                      cursor, keep_x, window_x, mask, direct))
            continue;
        if(direct) {
            /* Unmodulated indexed texels: the colour is the CLUT entry itself, read live from VRAM as plot()
             * does, so a sprite that overwrites its own CLUT still sees each entry as it is at that pixel. */
            const u16 *clut=psx_vram+(m->clut_y&511)*1024;
            unsigned clut_x=m->clut_x;
            if(m->depth==0) for(int x=x0;x<x1;x++,cursor++,dst++) {
                unsigned u=((cursor&keep_x)|window_x)&255;
                u16 packed=row[(m->tx+(u>>2))&1023];
                u16 sample=clut[(clut_x+((packed>>((u&3)*4))&15))&1023];
                sprite_pixel(m, dst, sample, sample, mask, effects);
            }
            else for(int x=x0;x<x1;x++,cursor++,dst++) {
                unsigned u=((cursor&keep_x)|window_x)&255;
                u16 packed=row[(m->tx+(u>>1))&1023];
                u16 sample=clut[(clut_x+((packed>>((u&1)*8))&255))&1023];
                sprite_pixel(m, dst, sample, sample, mask, effects);
            }
        }
        else if(m->depth==0) for(int x=x0;x<x1;x++,cursor++,dst++) {
            unsigned u=((cursor&keep_x)|window_x)&255;
            u16 packed=row[(m->tx+(u>>2))&1023];
            u32 sample=shaded_palette[(packed>>((u&3)*4))&15];
            sprite_pixel(m, dst, (u16)sample, sample >> 16, mask, effects);
        }
        else if(m->depth==1) for(int x=x0;x<x1;x++,cursor++,dst++) {
            unsigned u=((cursor&keep_x)|window_x)&255;
            u16 packed=row[(m->tx+(u>>1))&1023];
            u32 sample=shaded_palette[(packed>>((u&1)*8))&255];
            sprite_pixel(m, dst, (u16)sample, sample >> 16, mask, effects);
        }
        else for(int x=x0;x<x1;x++,cursor++,dst++) {
            unsigned u=((cursor&keep_x)|window_x)&255;
            u16 sample=row[(m->tx+u)&1023];
            sprite_pixel(m, dst, sample, sample, mask, effects);
        }
    }
}
#endif

#ifndef PORT_SOFTGPU_REFERENCE
/* A tinted indexed sprite (colour other than 128) without a shaded palette (its CLUT lies under it; otherwise
 * prepare_palette builds or reuses one): each texel's channels are scaled
 * through three 32-entry tables, read live like plot() but without its per-pixel setup. */
static __attribute__((noinline)) void tinted_pixel(const Gp0Mode *m, u16 *dst, u16 t, u16 c, u16 mask) {
    sprite_pixel(m, dst, t, c, mask, 1);
}
static __attribute__((noinline)) void tinted_rows(const Gp0Mode *m, const Gp0Vtx *v, int u0, int v0,
                                                  int x0, int y0, int x1, int y1) {
    u16 tr[32], tg[32], tb[32];
    int r = v->r < 0 ? 0 : v->r > 255 ? 255 : v->r;
    int g = v->g < 0 ? 0 : v->g > 255 ? 255 : v->g;
    int b = v->b < 0 ? 0 : v->b > 255 ? 255 : v->b;
    for (int i = 0; i < 32; ++i) {
        int cr = i * r >> 7, cg = i * g >> 7, cb = i * b >> 7;
        tr[i] = (u16)(cr > 31 ? 31 : cr);
        tg[i] = (u16)((cg > 31 ? 31 : cg) << 5);
        tb[i] = (u16)((cb > 31 ? 31 : cb) << 10);
    }
    const int effects = m->semi || gp0_state.check_mask;
    unsigned keep_x = ~gp0_state.twin_mask_x, keep_y = ~gp0_state.twin_mask_y;
    unsigned window_x = gp0_state.twin_off_x & gp0_state.twin_mask_x;
    unsigned window_y = gp0_state.twin_off_y & gp0_state.twin_mask_y;
    u16 mask = gp0_state.set_mask ? 0x8000 : 0;
    const u16 *clut = psx_vram + (m->clut_y & 511) * 1024;
    unsigned clut_x = m->clut_x;
    /* 4-bit: 4 texels a halfword; 8-bit: 2 */
    const unsigned per = m->depth ? 1 : 2, low = m->depth ? 1 : 3, bits = m->depth ? 3 : 2, entries = m->depth ? 255 : 15;
    for (int y = y0; y < y1; y++) {
        unsigned tv = ((((unsigned)v0 + (unsigned)y) & keep_y) | window_y) & 255;
        const u16 *row = psx_vram + (((m->ty + tv) & 511) * 1024);
        u16 *dst = dvram() + y * 1024 + x0;
        unsigned cursor = (unsigned)u0 + (unsigned)x0;
        for (int x = x0; x < x1; x++, cursor++, dst++) {
            unsigned u = ((cursor & keep_x) | window_x) & 255;
            u16 t = clut[(clut_x + ((row[(m->tx + (u >> per)) & 1023] >> ((u & low) << bits)) & entries)) & 1023];
            if (!t) continue;
            u16 c = tr[t & 31] | tg[(t >> 5) & 31] | tb[(t >> 10) & 31] | (t & 0x8000);
            if (effects) tinted_pixel(m, dst, t, c, mask);
            else *dst = c | mask;
        }
    }
}
#endif

#ifndef PORT_SOFTGPU_REFERENCE
/* sprite_rows for semi-transparent or mask-tested sprites that rect_rows doesn't take (texture window, wrap,
 * overlap, modulated through the palette): out of line, to leave ITCM to the common paths */
static __attribute__((noinline)) void sprite_rows_effects(const Gp0Mode *m, int u0, int v0, int x0, int y0,
                                                          int x1, int y1, int direct) {
    if (direct) sprite_rows(m, u0, v0, x0, y0, x1, y1, 1, 1);
    else sprite_rows(m, u0, v0, x0, y0, x1, y1, 1, 0);
}
#endif

#ifndef PORT_SOFTGPU_REFERENCE
/* blend() on two pixels at once (bit 15 of each clear): no carry crosses into the other half (each half's sum stays
 * under 0x10000, and the carry corrections stay within their fields) */
static inline u32 sat_add15x2(u32 a, u32 b) {
    u32 sum = a + b, carry = (sum - ((a ^ b) & 0x04210421u)) & 0x84208420u;
    return ((sum - carry) | (carry - (carry >> 5))) & 0x7FFF7FFFu;
}
static inline u32 blend2(u32 b, u32 f, int abr) {
    switch (abr) {
    case 0: return (((b & 0x7BDE7BDEu) + (f & 0x7BDE7BDEu)) >> 1) + (b & f & 0x04210421u);
    case 1: return sat_add15x2(b, f);
    case 2: return sat_add15x2(b ^ 0x7FFF7FFFu, f) ^ 0x7FFF7FFFu;
    default: return sat_add15x2(b, (f >> 2) & 0x1CE71CE7u);
    }
}

/* A semi-transparent tile (the fades): plot's blend, two pixels a word (in main RAM: ITCM is full) */
static __attribute__((noinline)) void tile_semi(const Gp0Mode *m, const Gp0Vtx *v, int x0, int y0, int x1, int y1) {
    int r = v->r < 0 ? 0 : v->r > 255 ? 255 : v->r;
    int g = v->g < 0 ? 0 : v->g > 255 ? 255 : v->g;
    int b = v->b < 0 ? 0 : v->b > 255 ? 255 : v->b;
    const u16 c = (u16)((r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10)), setm = gp0_state.set_mask ? 0x8000 : 0;
    const u32 c2 = c | (u32)c << 16, setm2 = setm | (u32)setm << 16;
    const int abr = m->abr, check = gp0_state.check_mask;
    for (int y = y0; y < y1; ++y) {
        u16 *row = dpx(x0, y);
        int x = x0;
        if (!check) {
            if ((x & 1) && x < x1) { *row = (u16)(blend(*row, c, abr) | setm); ++row; ++x; }
            u32 *w = (u32 *)row;
            for (; x + 2 <= x1; x += 2, ++w) *w = blend2(*w & 0x7FFF7FFFu, c2, abr) | setm2;
            row = (u16 *)w;
        }
        for (; x < x1; ++x, ++row) {
            if (check && (*row & 0x8000)) continue;
            *row = (u16)(blend(*row, c, abr) | setm);
        }
        if (marks) mark_span(y, x0, x1);
    }
}
#endif

static void sg_rect(const Gp0Mode *m, const Gp0Vtx *v, int w, int h) {
    if (psx_scene_skip()) return;
    if (!psx_vram) {
        return;
    }
    unsigned int profile_start=port_profile_begin();
    int x0 = v->x, y0 = v->y, x1 = v->x + w, y1 = v->y + h;
    int u0 = v->u - x0, v0 = v->v - y0;
    if (x0 < gp0_state.area_x0) x0 = gp0_state.area_x0;
    if (y0 < gp0_state.area_y0) y0 = gp0_state.area_y0;
    if (x1 > gp0_state.area_x1 + 1) x1 = gp0_state.area_x1 + 1;
    if (y1 > gp0_state.area_y1 + 1) y1 = gp0_state.area_y1 + 1;
#ifndef PORT_SOFTGPU_REFERENCE
    if (x1 <= x0 || y1 <= y0) { /* nothing to draw (text draws 0-wide glyphs for spaces) */
        port_profile_draw_end(1,profile_start);
        return;
    }
    if (!target.pixels) rows_written(y0, y1);
    if (!m->textured && !m->semi && !gp0_state.check_mask && !target.pixels
        && x0 >= 0 && y0 >= 0 && x1 <= VRAM_W && y1 <= VRAM_H) {
        int r = v->r < 0 ? 0 : v->r > 255 ? 255 : v->r;
        int g = v->g < 0 ? 0 : v->g > 255 ? 255 : v->g;
        int b = v->b < 0 ? 0 : v->b > 255 ? 255 : v->b;
        u16 c = (r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10)
              | (gp0_state.set_mask ? 0x8000 : 0);
        for (int y=y0; y<y1; ++y) {
            u16 *row = dpx(x0,y);
            for (int x=x0; x<x1; ++x) *row++ = c;
        }
        port_profile_draw_end(1,profile_start);
        return;
    }
    if (!m->textured && m->semi && !target.pixels && !(marks && gp0_state.check_mask)
        && x0 >= 0 && y0 >= 0 && x1 <= VRAM_W && y1 <= VRAM_H) {
        tile_semi(m, v, x0, y0, x1, y1);
        port_profile_draw_end(1,profile_start);
        return;
    }
#endif
    prepare_palette(m, v, x0, y0, x1, y1);
#ifndef PORT_SOFTGPU_REFERENCE
    const int unmodulated = m->raw || (v->r==128 && v->g==128 && v->b==128);
    if(m->textured && !target.pixels &&
       x0>=0 && y0>=0 && x1<=VRAM_W && y1<=VRAM_H &&
       (palette_ready || unmodulated)) {
        /* Cached-indexed or unmodulated sprites avoid per-pixel colour setup. Keep texture and CLUT reads live
         * for overlapping source/dest. prepare_palette rejects CLUT feedback; shadows use generic plot.
         * Neutral 128 modulation reproduces each texel exactly, as raw does. */
        const int direct = !palette_ready && m->depth < 2;
        if (m->depth < 2 && rect_rows(m, u0, v0, x0, y0, x1, y1, direct)) {
        } else if (m->semi || gp0_state.check_mask) {
            sprite_rows_effects(m, u0, v0, x0, y0, x1, y1, direct);
        } else {
            if (direct) sprite_rows(m, u0, v0, x0, y0, x1, y1, 0, 1);
            else sprite_rows(m, u0, v0, x0, y0, x1, y1, 0, 0);
        }
        port_profile_draw_end(1,profile_start);
        return;
    }
    if (m->textured && m->depth < 2 && !target.pixels && x0>=0 && y0>=0 && x1<=VRAM_W && y1<=VRAM_H) {
        tinted_rows(m, v, u0, v0, x0, y0, x1, y1);
        port_profile_draw_end(1,profile_start);
        return;
    }
#endif
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            plot(m, x, y, v->r, v->g, v->b, u0 + x, v0 + y, 0);
        }
    }
    port_profile_draw_end(1,profile_start);
}

void psx_softgpu_shadow_rect(const Gp0Mode *m, const Gp0Vtx *v, int width, int height,
                             u16 *pixels, u8 *known, int x, int y, int w, int h) {
    target.pixels = pixels; target.known = known;
    target.x = x; target.y = y; target.w = w; target.h = h;
    Gp0State saved = gp0_state;
    if (gp0_state.area_x0 < x) gp0_state.area_x0 = x;
    if (gp0_state.area_y0 < y) gp0_state.area_y0 = y;
    if (gp0_state.area_x1 >= x + w) gp0_state.area_x1 = x + w - 1;
    if (gp0_state.area_y1 >= y + h) gp0_state.area_y1 = y + h - 1;
    sg_rect(m, v, width, height);
    gp0_state = saved;
    target.pixels = NULL;
}

const Gp0Backend psx_softgpu = {sg_poly, sg_line, sg_rect, 0, 0, 0, 0, 0};

/* PC --render / DS debug: rasterise into the VRAM shadow */
void psx_softgpu_enable(int on) {
    gp0_backend = on ? &psx_softgpu : 0;
    psx_wide_ops = on ? &psx_wide_soft_ops : 0;
    psx_wide_wrap();
}
