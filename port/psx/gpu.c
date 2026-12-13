/* libgpu: drawing state, a 1024x512 VRAM shadow, packet builders, and the ordering-table walker.
 *
 * VRAM: the game uploads textures and CLUTs (LoadImage), copies within VRAM (MoveImage, DR_MOVE packets), reads
 * back (StoreImage) and clears (ClearImage, isbg). All of that is kept exactly in the shadow, which the renderer
 * converts textures from (M2). Packet builders produce the GP0 words psx-spx documents, since game code may
 * build or patch packets by hand too.
 *
 * DrawOTag walks the ordering table in the PS1's order. OT links are 24-bit (P_TAG.addr): psx_ram lives in the
 * one 16 MB window both platforms share (DSi main RAM 0x02000000-0x02FFFFFF; the PC maps psx_ram there), so a
 * link rebuilds as (psx_ram & 0xFF000000) | addr24. The walker applies VRAM fills and copies to the shadow and
 * hands every packet to the GP0 decoder (gp0.c), which drives the active renderer backend.
 */
#include <stdlib.h>

#include "psyq_port.h"
#include "profile.h"
#include "psx_display.h"

#define VRAM_W 1024
#define VRAM_H 512
#define OT_END 0xFFFFFF

/* Allocated by psx_mem_init: 1 MB doesn't fit a 4 MB DS next to everything else, so there it stays NULL and VRAM
 * operations are skipped (a headless run that still exercises the game logic). */
u16 *psx_vram;

static DRAWENV draw_env;
static DISPENV disp_env;
static void (*drawsync_cb)(void);
static int drawsync_owed;
static int graph_debug;

/* PC --trace-gpu: log every VRAM write and read (fills, uploads, copies, readbacks) */
int psx_trace_gpu;

/* per-frame statistics (debug overlay, perf.md) */
unsigned int psx_gpu_packets, psx_gpu_words;

/* Drawing: every packet goes through the GP0 decoder (gp0.c), which keeps the drawing state and hands primitives to
 * the active backend (software reference, or the DS 3D hardware). */
#include "gp0.h"
#include "psx_wide.h"
/* (the code a primitive runs through, as one block: see render.c) */
#ifndef PORT_HOT_PRIM
#define PORT_HOT_PRIM
#endif

int psx_ui_copy(int sx, int sy, int dx, int dy, int w, int h);

/* the scene's walk on another core (below, at draw_ot) */
void psx_gpu_sync(void);
static unsigned int sync_line;
#define SYNC() (sync_line = __LINE__, psx_gpu_sync())
int psx_gpu_stage(int kind, const int *args, int nargs, const void *data, unsigned int bytes);
enum { STAGE_LOAD = 0x100, STAGE_MOVE, STAGE_WALK };
static volatile int ot_job_on;
static __thread int ot_on_job; /* this thread is the worker, in the walk */

static inline u32 *link_ptr(u32 addr24) {
    return (u32 *)(((u32)psx_ram & 0xFF000000) | addr24);
}

/* ---- VRAM ----------------------------------------------------------------------------------------------- */

static inline u16 *vram_at(int x, int y) {
    return &psx_vram[(y & (VRAM_H - 1)) * VRAM_W + (x & (VRAM_W - 1))];
}

/* DS renderer: VRAM area written, so textures made from it get rebuilt (render_gx.c) */
__attribute__((weak)) void psx_vram_touch(int x, int y, int w, int h) {
}
/* softgpu.c: rows y..y+h-1 written (its cached palettes check their CLUT rows); weak for tests without it */
__attribute__((weak)) void psx_raster_rows_written(int y, int h) { (void)y; (void)h; }

/* Hardware backends materialise rendered pixels before CPU/GPU readback. */
__attribute__((weak)) void psx_vram_read(int x, int y, int w, int h) {
}
/* A small read the backend can serve without materialising the whole scene: 1 if it put the pixels in place, which
 * psx_vram_peek_end puts back after the copy (gx_hybrid.c). */
__attribute__((weak)) int psx_vram_peek_begin(int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; return 0; }
__attribute__((weak)) void psx_vram_peek_end(void) {}

__attribute__((weak)) unsigned int psx_vram_generation; /* also in gp0.c */
__attribute__((weak)) unsigned int psx_display_generation;
__attribute__((weak)) int psx_display_watch[4];

/* A renderer that keeps scenes outside VRAM learns their clearing fills here (gx_hybrid.c). */
__attribute__((weak)) void psx_vram_filled(int x, int y, int w, int h, unsigned int rgb15) {
    (void)x; (void)y; (void)w; (void)h; (void)rgb15;
}

#if defined(__arm__)
/* `groups` (> 0) runs of four words of v from q, as STMIA bursts; returns the word after them. Its own ARM function
 * with the registers named: as inline asm in vram_fill's loop the compiler lost track of the count (fills ran past
 * their span: the battle HP panel's cached digits turned into black boxes). */
__attribute__((target("arm"), noinline)) u32 *fill_bursts(u32 *q, u32 v, unsigned groups) { /* (also gx_hybrid.c's) */
    __asm__ volatile("mov r4, %2\n\tmov r5, %2\n\tmov r6, %2\n\tmov r7, %2\n"
                     "1:\tstmia %0!, {r4-r7}\n\tsubs %1, %1, #1\n\tbne 1b"
                     : "+r"(q), "+r"(groups) : "r"(v) : "r4", "r5", "r6", "r7", "memory", "cc");
    return q;
}
#endif
/* the renderer's (render.c): the cells a fill covers whole, [ix0, ix1) x [iy0, iy1), kept by the GPU, which draws the
 * fill too (psx_vram_filled): the CPU's copy of them left alone, to be read back if the CPU ever reads them. 0: the
 * CPU fills it all */
__attribute__((weak)) int psx_vram_fill_kept(int x, int y, int w, int h, int *ix0, int *iy0, int *ix1, int *iy1) {
    (void)x; (void)y; (void)w; (void)h; (void)ix0; (void)iy0; (void)ix1; (void)iy1;
    return 0;
}
static void fill_rows(int x, int y, int w, int h, u16 c);
static void vram_fill(int x, int y, int w, int h, u16 c) {
    if (!psx_vram) {
        return;
    }
#ifdef PORT_PROBE_AT
    { extern long ctr_frames(void); if (ctr_frames() >= PORT_PROBE_AT - 12 && ctr_frames() <= PORT_PROBE_AT)
        port_log("probe: fill %d,%d %dx%d %04x\n", x, y, w, h, c); }
#endif
    psx_vram_filled(x, y, w, h, c);
    psx_wide_fill(x, y, w, h, c);
    int ix0, iy0, ix1, iy1;
    const int kept = psx_vram_fill_kept(x, y, w, h, &ix0, &iy0, &ix1, &iy1);
    psx_vram_generation++;
    psx_raster_rows_written(y, h);
    psx_display_written(x, y, w, h);
    psx_vram_touch(x, y, w, h);
    if (kept) { /* (the strips around the cells kept: a field's frame cleared every frame was 4-5% of an Old 3DS's main thread) */
        fill_rows(x, y, w, iy0 - y, c);
        fill_rows(x, iy1, w, y + h - iy1, c);
        fill_rows(x, iy0, ix0 - x, iy1 - iy0, c);
        fill_rows(ix1, iy0, x + w - ix1, iy1 - iy0, c);
    } else fill_rows(x, y, w, h, c);
}

static void fill_rows(int x, int y, int w, int h, u16 c) {
    /* Row segments up to the VRAM edge (wrapping as vram_at does), with paired 32-bit stores. */
    const u32 pair = c | (u32)c << 16;
    for (int j = 0; j < h; j++) {
        u16 *row = psx_vram + ((y + j) & (VRAM_H - 1)) * VRAM_W;
        int xs = x & (VRAM_W - 1), left = w;
        while (left > 0) {
            int span = left < VRAM_W - xs ? left : VRAM_W - xs;
            u16 *p = row + xs;
            int n = span;
            if (((uintptr_t)p & 2) && n) *p++ = c, n--;
            u32 *q = (u32 *)p;
#if defined(__arm__)
            /* burst stores (STMIA of four words): faster on the DS's main RAM than single ones */
            if (n >= 8) {
                unsigned groups = (unsigned)n / 8;
                q = fill_bursts(q, pair, groups);
                n -= (int)groups * 8;
            }
#endif
            for (; n >= 2; n -= 2) *q++ = pair;
            if (n) *(u16 *)q = c;
            left -= span;
            xs = 0;
        }
    }
}

/* psx_vram_read / psx_vram_touch over a rectangle that may wrap past VRAM's right or bottom edge (a copy's coordinates
 * wrap as the PS1's do): in up to four pieces. The renderer's cells clamp instead: Silent Voice copies a square from
 * y -24 (488 and on, then 0 and on), and only its 24 rows at the bottom were read back from the GPU's frame: the rest
 * of the copy was stale, a black disc */
static void vram_wrapped(void (*fn)(int, int, int, int), int x, int y, int w, int h) {
    x &= VRAM_W - 1, y &= VRAM_H - 1;
    int w0 = x + w > VRAM_W ? VRAM_W - x : w, h0 = y + h > VRAM_H ? VRAM_H - y : h;
    fn(x, y, w0, h0);
    if (w0 < w) fn(0, y, w - w0, h0);
    if (h0 < h) fn(x, 0, w0, h - h0);
    if (w0 < w && h0 < h) fn(0, 0, w - w0, h - h0);
}
static void vram_copy_cpu(int sx, int sy, int dx, int dy, int w, int h, int check_mask, u16 set_mask);
static void vram_copy(int sx, int sy, int dx, int dy, int w, int h) {
    if (!psx_vram || w <= 0 || h <= 0) {
        return;
    }
    /* Battle texture animation emits identity moves while its offset is zero.
     * They change no pixels and must not dirty immutable texture generations
     * or force deferred draws to rasterise. Preserve the ordinary path when
     * force-mask could make an otherwise identical copy change destination bits. */
    if (!gp0_state.set_mask && !((sx ^ dx) & 1023) && !((sy ^ dy) & 511)) return;
    const int check_mask=gp0_state.check_mask;
    const u16 set_mask=gp0_state.set_mask?0x8000:0;
    /* (without the mask check or a wrap, the renderer may copy it where it draws (set_mask: gp0_state's): the
     * field-to-battle swirl copies the frame on screen into the next every frame, with set_mask on, which read the
     * GPU's frame back to the CPU and sent it up again) */
    if (!check_mask && gp0_backend && gp0_backend->copy && (sx & 1023) + w <= VRAM_W && (dx & 1023) + w <= VRAM_W &&
        (sy & 511) + h <= VRAM_H && (dy & 511) + h <= VRAM_H && gp0_backend->copy(sx & 1023, sy & 511, dx & 1023, dy & 511, w, h)) {
        psx_vram_generation++;
        psx_raster_rows_written(dy, h);
        psx_display_written(dx, dy, w, h);
        psx_wide_copy(sx & 1023, sy & 511, dx & 1023, dy & 511, w, h);
        return;
    }
    vram_copy_cpu(sx, sy, dx, dy, w, h, check_mask, set_mask);
    psx_wide_copy(sx & 1023, sy & 511, dx & 1023, dy & 511, w, h);
}
static void vram_copy_cpu(int sx, int sy, int dx, int dy, int w, int h, int check_mask, u16 set_mask) {
    vram_wrapped(psx_vram_read, sx, sy, w, h);
    if (check_mask && (((sx ^ dx) & 1023) || ((sy ^ dy) & 511)))
        vram_wrapped(psx_vram_read, dx, dy, w, h);
    vram_wrapped(psx_vram_touch, dx, dy, w, h);
    psx_vram_generation++;
    psx_raster_rows_written(dy, h);
    psx_display_written(dx, dy, w, h);
    /* Snapshot each source row. Non-wrapping overlaps match the published
     * ps1-tests reference; cross-boundary overlap behavior remains unverified. */
    if (!check_mask && !set_mask && (sx & 1023) + w <= VRAM_W && (dx & 1023) + w <= VRAM_W) {
        /* no mask and no wrap across the edge: each row as one move (the same snapshot-then-write per row) */
        for (int j = 0; j < h; j++)
            __builtin_memmove(vram_at(dx, dy + j), vram_at(sx, sy + j), (unsigned)w * 2);
        return;
    }
    static u16 row[VRAM_W];
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            row[i] = *vram_at(sx + i, sy + j);
        }
        for (int i = 0; i < w; i++) {
            u16 *dst=vram_at(dx+i,dy+j);
            if (!check_mask || !(*dst&0x8000)) *dst=row[i]|set_mask;
        }
    }
}

static u16 rgb15(int r, int g, int b) {
    return (u16)(((r >> 3) & 0x1F) | (((g >> 3) & 0x1F) << 5) | (((b >> 3) & 0x1F) << 10));
}

/* set while a movie's frames come from its transcode (port/game/movie.c): the player's uploads of its (unused) MDEC
 * output are dropped */
int psx_load_image_skip;

/* Uploads recorded (port/game/rewards_top.c: the rewards' images loaded while the battle still draws from that VRAM):
 * each one's rectangle, what VRAM held there before and what it was given, to put either back */
int psx_load_record;
PsxLoadRec psx_load_recs[PSX_LOAD_RECS];
int psx_n_load_recs;
static void load_record(const RECT *r, const u32 *p) {
    if (psx_n_load_recs == PSX_LOAD_RECS || r->w <= 0 || r->h <= 0 || (r->x & 1023) + r->w > VRAM_W) return;
    PsxLoadRec *k = &psx_load_recs[psx_n_load_recs++];
    unsigned n = (unsigned)r->w * (unsigned)r->h;
    k->x = r->x, k->y = r->y, k->w = r->w, k->h = r->h;
    k->was = malloc(n * 2);
    k->given = malloc(n * 2);
    if (!k->was || !k->given) { free(k->was); free(k->given); psx_n_load_recs--; return; }
    for (int j = 0; j < r->h; j++) __builtin_memcpy(k->was + j * r->w, vram_at(r->x, r->y + j), (unsigned)r->w * 2);
    __builtin_memcpy(k->given, (const u16 *)((uintptr_t)p & ~(uintptr_t)3), n * 2);
}
void psx_load_records_free(void) {
    for (int i = 0; i < psx_n_load_recs; i++) free(psx_load_recs[i].was), free(psx_load_recs[i].given);
    psx_n_load_recs = 0;
}

int LoadImage(RECT *r, u32 *p) {
    if (psx_trace_gpu) {
        port_log("gpu: LoadImage %d,%d %dx%d\n", r->x, r->y, r->w, r->h);
    }
    if (!psx_vram || psx_load_image_skip) {
        return 0;
    }
    if (ot_job_on && !ot_on_job) { /* (behind the scene's walk, as libgpu queues it: its pixels copied, if they are few) */
        const int a[4] = {r->x, r->y, r->w, r->h};
        const unsigned int bytes = r->w > 0 && r->h > 0 ? (unsigned int)r->w * (unsigned int)r->h * 2 : 0;
        if (!psx_load_record && bytes && bytes <= 0x8000 &&
            psx_gpu_stage(STAGE_LOAD, a, 4, (const void *)((uintptr_t)p & ~(uintptr_t)3), bytes)) return 0;
        SYNC();
    }
    if (psx_load_record) load_record(r, p);
    const int check_mask=gp0_state.check_mask;
    const u16 set_mask=gp0_state.set_mask?0x8000:0;
    if (check_mask) psx_vram_read(r->x,r->y,r->w,r->h);
    psx_vram_touch(r->x, r->y, r->w, r->h);
    psx_vram_generation++;
    psx_raster_rows_written(r->y, r->h);
    psx_display_written(r->x, r->y, r->w, r->h);
    /* the PS1 moves these by DMA, which ignores an address's low two bits (FF9 passes odd ones: field 1403) */
    const u16 *src = (const u16 *)((uintptr_t)p & ~(uintptr_t)3);
    if (!check_mask && !set_mask && r->w > 0 && (r->x & 1023) + r->w <= VRAM_W) { /* (rows within the edge) */
        for (int j = 0; j < r->h; j++, src += r->w) __builtin_memcpy(vram_at(r->x, r->y + j), src, (unsigned)r->w * 2);
        psx_wide_load(r->x, r->y, r->w, r->h);
        return 0;
    }
    for (int j = 0; j < r->h; j++) {
        for (int i = 0; i < r->w; i++) {
            u16 *dst=vram_at(r->x+i,r->y+j);
            if (!check_mask || !(*dst&0x8000)) *dst=*src|set_mask;
            src++;
        }
    }
    psx_wide_load(r->x, r->y, r->w, r->h);
    return 0;
}

int StoreImage(RECT *r, u32 *p) {
    if (psx_trace_gpu) {
        port_log("gpu: StoreImage %d,%d %dx%d\n", r->x, r->y, r->w, r->h);
    }
    if (!psx_vram) {
        return 0;
    }
    SYNC();
    int peek = psx_vram_peek_begin(r->x, r->y, r->w, r->h);
    if (!peek) psx_vram_read(r->x, r->y, r->w, r->h);
    /* by DMA, word-aligned: FF9 stores a single pixel to an odd address (Fossil Roo, field 1403): unaligned, the
     * pixel and the transfer's padding halfword landed two bytes past the PS1's word, over a pointer */
    u16 *dst = (u16 *)((uintptr_t)p & ~(uintptr_t)3);
    if (r->w > 0 && (r->x & 1023) + r->w <= VRAM_W) /* (rows within the edge) */
        for (int j = 0; j < r->h; j++, dst += r->w) __builtin_memcpy(dst, vram_at(r->x, r->y + j), (unsigned)r->w * 2);
    else
        for (int j = 0; j < r->h; j++) {
            for (int i = 0; i < r->w; i++) {
                *dst++ = *vram_at(r->x + i, r->y + j);
            }
        }
    /* The PSX transfer is word-sized: ceil(w*h/2) GPUREAD words. An odd
     * final pixel has a zero high halfword, not the caller's previous data. */
    if (r->w > 0 && r->h > 0 && ((r->w * r->h) & 1)) *dst = 0;
    if (peek) psx_vram_peek_end();
    return 0;
}

int MoveImage(RECT *r, int x, int y) {
    if (psx_trace_gpu) {
        port_log("gpu: MoveImage %d,%d %dx%d -> %d,%d\n", r->x, r->y, r->w, r->h, x, y);
    }
    if (ot_job_on && !ot_on_job) {
        const int a[6] = {r->x, r->y, r->w, r->h, x, y};
        if (psx_gpu_stage(STAGE_MOVE, a, 6, NULL, 0)) return 0;
    }
    vram_copy(r->x, r->y, x, y, r->w, r->h);
    return 0;
}

void ClearImage(RECT *r, s32 cr, s32 cg, s32 cb) {
    if (psx_trace_gpu) {
        port_log("gpu: ClearImage %d,%d %dx%d rgb %ld,%ld,%ld\n", r->x, r->y, r->w, r->h, (long)cr, (long)cg, (long)cb);
    }
    SYNC();
    vram_fill(r->x, r->y, r->w, r->h, rgb15(cr, cg, cb));
}

u16 GetTPage(int tp, int abr, int x, int y) {
    return (u16)(((tp & 3) << 7) | ((abr & 3) << 5) | ((y & 0x100) >> 4) | ((x & 0x3FF) >> 6) | ((y & 0x200) << 2));
}

u16 GetClut(int x, int y) {
    return (u16)((y << 6) | ((x >> 4) & 0x3F));
}

u16 LoadTPage(u32 *pix, s32 tp, s32 abr, s32 x, s32 y, s32 w, s32 h) {
    RECT r = {(s16)x, (s16)y, (s16)(tp == 0 ? w / 4 : tp == 1 ? w / 2 : w), (s16)h};
    LoadImage(&r, pix);
    return GetTPage(tp, abr, x, y);
}

u16 LoadClut(u32 *clut, s32 x, s32 y) {
    RECT r = {(s16)x, (s16)y, 256, 1};
    LoadImage(&r, clut);
    return GetClut(x, y);
}

/* ---- environments --------------------------------------------------------------------------------------- */

int ResetGraph(int mode) {
    return 0;
}

int SetGraphDebug(int level) {
    int old = graph_debug;
    graph_debug = level;
    return old;
}

void SetDispMask(int mask) {
}

DRAWENV *SetDefDrawEnv(DRAWENV *env, int x, int y, int w, int h) {
    env->clip.x = (s16)x, env->clip.y = (s16)y, env->clip.w = (s16)w, env->clip.h = (s16)h;
    env->ofs[0] = (s16)x, env->ofs[1] = (s16)y;
    env->tw.x = env->tw.y = env->tw.w = env->tw.h = 0;
    env->tpage = GetTPage(0, 0, 640, 0);
    env->dtd = 1;
    env->dfe = 1;
    env->isbg = 0;
    env->r0 = env->g0 = env->b0 = 0;
    return env;
}

DISPENV *SetDefDispEnv(DISPENV *env, int x, int y, int w, int h) {
    env->disp.x = (s16)x, env->disp.y = (s16)y, env->disp.w = (s16)w, env->disp.h = (s16)h;
    env->screen.x = env->screen.y = env->screen.w = env->screen.h = 0;
    env->isinter = 0;
    env->isrgb24 = 0;
    env->pad0 = env->pad1 = 0;
    return env;
}

static int env_limit(int value, int limit) {
    value = (s16)value;
    return value < 0 ? 0 : value >= limit ? limit - 1 : value;
}

static u32 area_tl(const RECT *r) {
    return 0xE3000000 | (env_limit(r->y, VRAM_H) << 10) | env_limit(r->x, VRAM_W);
}

static u32 area_br(const RECT *r) {
    return 0xE4000000 | (env_limit(r->y + r->h - 1, VRAM_H) << 10)
        | env_limit(r->x + r->w - 1, VRAM_W);
}

static u32 offset_word(int x, int y) {
    return 0xE5000000 | ((y & 0x7FF) << 11) | (x & 0x7FF);
}

static inline void set_len(void *p, unsigned int len) /* via P_TAG: psx_ram is accessed through any type */ {
    ((P_TAG *)p)->len = len;
}

static void make_draw_env(DR_ENV *dr, DRAWENV *env, int immediate) {
    unsigned int n = 0;
    dr->code[n++] = area_tl(&env->clip);
    dr->code[n++] = area_br(&env->clip);
    dr->code[n++] = offset_word(env->ofs[0], env->ofs[1]);
    dr->code[n++] = get_mode(env->dfe, env->dtd, env->tpage);
    dr->code[n++] = get_tw(&env->tw);
    dr->code[n++] = 0xE6000000;
    if (env->isbg) {
        int w = env_limit(env->clip.w, VRAM_W), h = env_limit(env->clip.h, VRAM_H);
        /* PsyQ SetDrawEnv always clears with a clipped TILE. PutDrawEnv's
         * internal builder uses an absolute fill only for 64-pixel alignment.
         * In particular, an unaligned saved environment must never fill VRAM
         * outside its drawing area and overwrite resident texture pages. */
        int fill = immediate && !(env->clip.x & 63) && !(w & 63);
        int x = env->clip.x - (fill ? 0 : env->ofs[0]);
        int y = env->clip.y - (fill ? 0 : env->ofs[1]);
        dr->code[n++] = (fill ? 0x02000000 : 0x60000000)
            | (env->b0 << 16) | (env->g0 << 8) | env->r0;
        dr->code[n++] = ((u32)(u16)y << 16) | (u16)x;
        dr->code[n++] = ((u32)h << 16) | (u16)w;
    }
    set_len(dr, n);
}

void SetDrawEnv(DR_ENV *dr, DRAWENV *env) {
    make_draw_env(dr, env, 0);
}

static void draw_packet(u32 *p);

/* bumped when the drawing or display area may change (the hybrid's target caches its lookups by it) */
unsigned int psx_gpu_env_version;

extern int port_frame_skipped; /* (fast mode's undrawn steps: irq.c) */

DRAWENV *PutDrawEnv(DRAWENV *env) {
    if (port_frame_skipped) return env;
    SYNC();
    psx_gpu_env_version++;
    psx_wide_env(); /* (whether this frame is drawn wide too: psx_wide.h) */
    make_draw_env(&env->dr_env, env, 1);
    ((P_TAG *)&env->dr_env)->addr = OT_END;
    __builtin_memcpy(&draw_env, env, sizeof draw_env);
    draw_packet((u32 *)&env->dr_env);
    return env;
}

/* primitives drawn since the display last moved (gp0.c), and the most a scene had (sizing the DS's hybrid scene
 * buffers) */
extern unsigned int psx_gpu_scene_prims;
unsigned int psx_gpu_scene_prims_max;

DISPENV *PutDispEnv(DISPENV *env) {
    if (port_frame_skipped) return env;
    SYNC();
    if (env->disp.x != disp_env.disp.x || env->disp.y != disp_env.disp.y) {
        if (psx_gpu_scene_prims > psx_gpu_scene_prims_max) psx_gpu_scene_prims_max = psx_gpu_scene_prims;
        psx_gpu_scene_prims = 0;
    }
    __builtin_memcpy(&disp_env, env, sizeof disp_env);
    psx_gpu_env_version++;
    return env;
}

/* the display area the game last set (PutDispEnv): what the TV shows */
const DISPENV *psx_gpu_dispenv(void) {
    return &disp_env;
}

void psx_gpu_display_info(PsxDisplayInfo *info) {
    *info = (PsxDisplayInfo){disp_env.disp.x, disp_env.disp.y,
                           disp_env.disp.w, disp_env.disp.h, !!disp_env.isrgb24};
}

/* The framebuffer selected by PutDrawEnv, independent of subsequent GP0 clipping commands. */
void psx_gpu_draw_area(int *x, int *y, int *w, int *h) {
    *x = draw_env.clip.x;
    *y = draw_env.clip.y;
    *w = draw_env.clip.w;
    *h = draw_env.clip.h;
}

void psx_gpu_display_area(int *x, int *y, int *w, int *h) {
    *x = disp_env.disp.x;
    *y = disp_env.disp.y;
    *w = disp_env.disp.w;
    *h = disp_env.disp.h;
}

void GetDrawEnv2(DR_ENV *p) {
    /* GPU readback captures the current GP0 registers, including state changed
     * by packets after PutDrawEnv. Battle inserts this packet after its UI OT
     * to restore the interrupted scene's drawing state. No framebuffer clear. */
    const Gp0State *s = &gp0_state;
    int a[4] = {s->area_x0, s->area_y0, s->area_x1, s->area_y1}, o[2] = {s->ofs_x, s->ofs_y};
    if (psx_wide_direct) psx_wide_raw(a, o); /* (the registers as the game set them: gp0_state's are the wide plane's) */
    p->code[0] = 0xE3000000 | ((a[1] & 0x3FF) << 10) | (a[0] & 0x3FF);
    p->code[1] = 0xE4000000 | ((a[3] & 0x3FF) << 10) | (a[2] & 0x3FF);
    p->code[2] = offset_word(o[0], o[1]);
    p->code[3] = 0xE1000000 | (s->texpage & 0xFFF);
    p->code[4] = 0xE2000000 | ((s->twin_mask_x >> 3) & 31)
        | (((s->twin_mask_y >> 3) & 31) << 5)
        | (((s->twin_off_x >> 3) & 31) << 10)
        | (((s->twin_off_y >> 3) & 31) << 15);
    p->code[5] = 0xE6000000 | (s->set_mask != 0) | ((s->check_mask != 0) << 1);
    set_len(p, 6);
}

/* ---- packet builders ------------------------------------------------------------------------------------ */

void SetDrawArea(DR_AREA *p, RECT *r) {
    ((u32 *)p)[1] = area_tl(r);
    ((u32 *)p)[2] = area_br(r);
    set_len(p, 2);
}

void SetDrawOffset(DR_OFFSET *p, s16 *ofs) {
    ((u32 *)p)[1] = offset_word(ofs[0], ofs[1]);
    ((u32 *)p)[2] = 0;
    set_len(p, 2);
}

void SetTexWindow(void *p, RECT *r) {
    ((u32 *)p)[1] = get_tw(r);
    ((u32 *)p)[2] = 0;
    set_len(p, 2);
}

void SetDrawMove(void *p, RECT *r, int x, int y) {
    u32 *w = p;
    set_len(p, (r->w && r->h) ? 5 : 0);
    w[1] = 0x01000000;
    w[2] = 0x80000000;
    w[3] = ((u32)r->y << 16) | (u16)r->x;
    w[4] = ((u32)y << 16) | (u16)x;
    w[5] = ((u32)r->h << 16) | (u16)r->w;
}

void SetDrawStp(DR_STP *p, int pbw) {
    ((u32 *)p)[1] = 0xE6000000 | (pbw & 3);
    ((u32 *)p)[2] = 0;
    set_len(p, 2);
}

void SetDrawTPage(void *p, int dfe, int dtd, int tpage) {
    ((u32 *)p)[1] = get_mode(dfe, dtd, tpage);
    set_len(p, 1);
}

static inline void init_prim(void *p, unsigned int len, u8 code) {
    set_len(p, len);
    ((P_TAG *)p)->code = code;
}

void SetPolyF3(POLY_F3 *p) { init_prim(p, 4, 0x20); }
void SetPolyF4(POLY_F4 *p) { init_prim(p, 5, 0x28); }
void SetPolyG3(POLY_G3 *p) { init_prim(p, 6, 0x30); }
void SetPolyG4(POLY_G4 *p) { init_prim(p, 8, 0x38); }
void SetPolyFT4(POLY_FT4 *p) { init_prim(p, 9, 0x2C); }
void SetSprt(SPRT *p) { init_prim(p, 4, 0x64); }
void SetSprt16(SPRT_16 *p) { init_prim(p, 3, 0x7C); }
void SetTile(TILE *p) { init_prim(p, 3, 0x60); }
void SetLineF2(LINE_F2 *p) { init_prim(p, 3, 0x40); }
void SetLineG2(LINE_G2 *p) { init_prim(p, 4, 0x50); }

void SetSemiTrans(void *p, int abe) {
    if (abe) {
        ((P_TAG *)p)->code |= 2;
    } else {
        ((P_TAG *)p)->code &= ~2;
    }
}

void AddPrim(void *ot, void *p) {
    ((P_TAG *)p)->addr = ((P_TAG *)ot)->addr;
    ((P_TAG *)ot)->addr = (u32)p & 0xFFFFFF;
}

int MargePrim(void *p0, void *p1) {
    unsigned int n = ((P_TAG *)p0)->len + ((P_TAG *)p1)->len + 1;
    if (n > 16) {
        return -1;
    }
    set_len(p0, n);
    *(u32 *)p1 = 0;
    return 0;
}

/* the scene's ordering tables, 0x1000 entries and up, the two most recently cleared (PSX_OT_OUTSIDE, psx_mem.h) */
unsigned int *psx_big_ot[2], psx_big_ot_n[2];
static void note_big_ot(u32 *ot, int n) {
    if (n < 0x1000) return;
    int k = psx_big_ot[0] == (unsigned int *)ot ? 0 : psx_big_ot[1] == (unsigned int *)ot ? 1 : -1;
    if (k < 0) { /* (a new one replaces the older) */
        psx_big_ot[1] = psx_big_ot[0], psx_big_ot_n[1] = psx_big_ot_n[0];
        k = 0;
    }
    psx_big_ot[k] = (unsigned int *)ot, psx_big_ot_n[k] = (unsigned int)n;
}

u32 *ClearOTag(u32 *ot, int n) {
    note_big_ot(ot, n);
    for (int i = 0; i < n - 1; i++) {
        ot[i] = (u32)&ot[i + 1] & 0xFFFFFF;
    }
    ot[n - 1] = OT_END;
    return ot;
}

/* The scene's main OT (the largest ClearOTagR'd, 0x1000 entries and up: battle's 0x1010) and the entry of it the
 * walk last passed (draw_ot): the hybrid renderer places native meshes among the packets by it (gx_hybrid.c). */
unsigned int *psx_main_ot;
unsigned int psx_main_ot_n, psx_ot_slot, psx_ot_generation; /* generation: bumped when the main OT is cleared */

u32 *ClearOTagR(u32 *ot, int n) {
    if (n >= 0x1000) {
        psx_main_ot = (unsigned int *)ot; psx_main_ot_n = (unsigned int)n; ++psx_ot_generation;
        if (!ot_job_on) psx_ot_slot = (unsigned int)n; /* (a walk on the worker has it, with the table it began in) */
    }
    note_big_ot(ot, n);
    ot[0] = OT_END;
    int i = 1;
    for (u32 a = (u32)(uintptr_t)ot; i + 4 <= n; i += 4) { /* (four a step: the battle's 0x1010 every frame) */
        u32 e = (a + (u32)(i - 1) * 4) & 0xFFFFFF;
        ot[i] = e; ot[i + 1] = (e + 4) & 0xFFFFFF; ot[i + 2] = (e + 8) & 0xFFFFFF; ot[i + 3] = (e + 12) & 0xFFFFFF;
    }
    for (; i < n; i++) {
        ot[i] = (u32)&ot[i - 1] & 0xFFFFFF;
    }
    return ot;
}

/* ---- drawing -------------------------------------------------------------------------------------------- */

/* Words used by the GP0 command at w[0] (psx-spx "GPU Command Summary"); `avail` caps it. */
unsigned int psx_gp0_len(const u32 *w, unsigned int avail) {
    u32 cmd = w[0] >> 24;
    unsigned int n = 1;
    if (cmd >= 0x20 && cmd < 0x40) { /* polygon */
        int gouraud = (cmd >> 4) & 1, nv = (cmd & 8) ? 4 : 3, tex = (cmd >> 2) & 1;
        n = 1 + nv * (1 + tex) + (gouraud ? nv - 1 : 0);
    } else if (cmd >= 0x40 && cmd < 0x60) { /* line / polyline (terminated by 0x5xxx5xxx) */
        int gouraud = (cmd >> 4) & 1;
        if (cmd & 8) {
            n = 1;
            while (n < avail && (w[n] & 0xF000F000) != 0x50005000) {
                n++;
            }
            n++;
        } else {
            n = gouraud ? 4 : 3;
        }
    } else if (cmd >= 0x60 && cmd < 0x80) { /* rectangle */
        n = 2 + ((cmd >> 2) & 1) + (((cmd >> 3) & 3) == 0);
    } else if (cmd == 0x02) { /* fill */
        n = 3;
    } else if (cmd >= 0x80 && cmd < 0xA0) { /* VRAM to VRAM copy */
        n = 4;
    } else if (cmd >= 0xA0 && cmd < 0xC0) { /* CPU to VRAM: header + data */
        n = 3;
        if (avail >= 3) {
            n += ((w[2] & 0xFFFF) * (w[2] >> 16) + 1) / 2;
        }
    } else if (cmd >= 0xC0 && cmd < 0xE0) { /* VRAM to CPU */
        n = 3;
    }
    return n < avail ? n : avail;
}

/* One packet: walked command by command; VRAM fills and copies go to the shadow, everything goes to the
 * renderer. */
/* the packet being drawn (a renderer may route packets by where they are: port/3ds/render.c) */
const u32 *psx_gpu_packet;

static void draw_packet_rest(u32 *w, unsigned int len);
PORT_HOT_PRIM static void draw_packet(u32 *p) {
    unsigned int len = ((P_TAG *)p)->len;
    psx_gpu_packet = p;
    u32 *w = p + 1;
    psx_gpu_packets++;
    psx_gpu_words += len;
    if (len - 4 <= 8 && gp0_poly_packet(w, len)) return;
    if (len == 4 && w[0] >> 24 == 0xE1 && w[1] >> 26 == 0x7C >> 2 && gp0_tpage_sprite16(w)) return;
    if (len == 3 && w[0] >> 26 == 0x7C >> 2) { /* (a 16x16 sprite alone, the page as it is: a spell's particles, thousands a frame in Holy) */
        const unsigned int t[4] = {gp0_state.texpage & 0xFFFFFF, w[0], w[1], w[2]};
        if (gp0_tpage_sprite16(t)) return;
    }
    if (len == 5 && w[0] >> 24 == 0xE1 && !w[1] && w[2] >> 26 == 0x7C >> 2) { /* (MargePrim's: the sprite's tag is a NOP between) */
        const unsigned int t[4] = {w[0], w[2], w[3], w[4]};
        if (gp0_tpage_sprite16(t)) return;
    }
    draw_packet_rest(w, len);
}
/* (every other packet: out of the per-primitive block, which is as large as an Old 3DS's instruction cache: what few
 * packets run must not take its room) */
static __attribute__((noinline)) void draw_packet_rest(u32 *w, unsigned int len) {
    for (unsigned int i = 0; i < len;) {
        i += gp0_run_plain(w + i, len - i); /* (primitives and drawing state: nearly all of them) */
        if (i >= len) break;
        u32 cmd = w[i] >> 24;
        unsigned int n = psx_gp0_len(w + i, len - i);
        if (cmd == 0x02 && n == 3) { /* fill rectangle */
            u32 c = w[i];
            if (psx_trace_gpu) {
                port_log("gpu: fill %d,%d %dx%d color %06X\n", (int)(w[i + 1] & 0x3F0), (int)((w[i + 1] >> 16) & 0x1FF),
                         (int)(((w[i + 2] & 0x3FF) + 15) & ~15), (int)((w[i + 2] >> 16) & 0x1FF), (unsigned)(c & 0xFFFFFF));
            }
            vram_fill(w[i + 1] & 0x3F0, (w[i + 1] >> 16) & 0x1FF, ((w[i + 2] & 0x3FF) + 15) & ~15,
                      (w[i + 2] >> 16) & 0x1FF, rgb15(c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF));
            gp0_run(w+i,n); /* hardware backends also submit the visible fill */
        } else if (cmd >= 0x80 && cmd < 0xA0 && n == 4) { /* VRAM to VRAM copy */
            int width=((w[i+3]-1)&0x3ff)+1;
            int height=(((w[i+3]>>16)-1)&0x1ff)+1;
            if (psx_ui_copy(w[i + 1] & 0x3FF, (w[i + 1] >> 16) & 0x1FF, w[i + 2] & 0x3FF, (w[i + 2] >> 16) & 0x1FF,
                            width, height)) { i += n; continue; }
            if (psx_trace_gpu) {
                port_log("gpu: copy %d,%d -> %d,%d %dx%d\n", (int)(w[i + 1] & 0x3FF), (int)((w[i + 1] >> 16) & 0x1FF),
                         (int)(w[i + 2] & 0x3FF), (int)((w[i + 2] >> 16) & 0x1FF), width, height);
            }
            vram_copy(w[i + 1] & 0x3FF, (w[i + 1] >> 16) & 0x1FF, w[i + 2] & 0x3FF, (w[i + 2] >> 16) & 0x1FF,
                      width, height);
        } else gp0_run(w+i,n);
        i += n;
    }
}

void DrawPrim(void *p) {
    if (port_frame_skipped) return;
    SYNC();
    draw_packet(p);
}

/* Port markers: native memory an OT may link into (registered by port code, port/game/field_bg.c), each packet there
 * handed to port_ot_marker instead of being drawn. Their links are 24-bit as the game's: the range shares the
 * ordering tables' high byte. */
const unsigned char *psx_ot_marker_lo, *psx_ot_marker_hi;
__attribute__((weak)) void port_ot_marker(unsigned int *m) { (void)m; }

/* A VRAM copy inside a packet: 1 if the renderer takes it (the battle UI's row cache, which it doesn't need). */
__attribute__((weak)) int psx_ui_copy(int sx, int sy, int dx, int dy, int w, int h) {
    (void)sx; (void)sy; (void)dx; (void)dy; (void)w; (void)h;
    return 0;
}

/* A hardware renderer submits what an ordering table recorded (port/3ds/render.c). */
__attribute__((weak)) void psx_gpu_ot_done(void) {}

__attribute__((weak)) void psx_gpu_ot_begin(const u32 *ot) { (void)ot; }
/* the entry of the ordering table being walked that the current packet hangs from, counted from where the walk
 * started (a renderer can infer a 2D primitive's depth from it: port/3ds/render.c) */
int psx_ot_entry = -1;
/* 1 while a walk that started in the scene's ordering table (psx_main_ot) is in another table's entries: the game's UI
 * ordering table (message windows, menus) linked from it. The 3DS keeps those at the screen plane: a window's text
 * and its clip rectangle must not shift apart between the eyes. */
int psx_ot_side;

/* ---- the scene's walk on another core --------------------------------------------------------------------------
 * The PS1's DrawOTag returns at once: its GPU draws the list while the game works on the next frame, in the other
 * ordering table and packet buffer, and the game waits for it (DrawSync(0), or any other GPU call: libgpu queues them
 * behind the list) before it touches either again. Here a scene's walk may run the same way, on a thread of the platform's on another
 * core (plat_draw_async), where the renderer says so (psx_gpu_defer_ok: an Old 3DS, port/3ds/render.c): everything the walk
 * draws with (the decoder's state, the VRAM shadow, the renderer's) is the walk's alone until psx_gpu_sync, which
 * every other way into the GPU or the renderer starts with. A sync stops the worker at its next packet and walks the
 * rest here (the game has nothing else to do then). The few calls the port makes while a frame is built that only
 * note something for its own walk (psx_gpu_stage: packet ranges, the world map's texture uploads and copies) are kept
 * in order and made at the sync, after the walk: the renderer sees the calls it would have, in the same order. */
typedef struct {
    u32 *p;
    const u32 *head;
    u32 head_window;
    unsigned int guard;
    int from_main, ram_window;
    uintptr_t marker_lo, marker_size;
    const void *native_buffer;
    unsigned int native_size;
    unsigned int *main_ot; /* (as the walk began: the game clears the next frame's while this one is drawn) */
    unsigned int main_ot_n;
} OtWalk;
static OtWalk ot_job;
static volatile int ot_job_stop, ot_job_finished;
unsigned int psx_gpu_deferred, psx_gpu_defer_helped; /* walks sent to the worker; of them, finished here */
/* (the heartbeat's: microseconds the worker walked, the game's thread waited for it to stop, and walked the rest) */
__attribute__((weak)) unsigned long long plat_time_us(void) { return 0; }
/* (the heartbeat's: this thread's time by where a frame is. From a mark to the next: 0 a VBlank's end (the frame being
 * built), 1 the scene's walk begun on the worker, 2 DrawSync entered, 3 DrawSync left, 4 the VBlank's end entered) */
unsigned long long psx_span_us[5];
void psx_span_mark(int k) {
    static unsigned long long at;
    static int cur;
    const unsigned long long now = plat_time_us();
    if (at) psx_span_us[cur] += now - at;
    at = now, cur = k;
}
void psx_gpu_handoff(void);
volatile unsigned long long psx_gpu_defer_us[4];

/* 0 when *stop was set before the walk's end (s says where it is) */
#ifndef PORT_HOT_ANCHOR
#define PORT_HOT_ANCHOR(n)
#endif
/* (PORT_HOT_PRIM: in the per-primitive block, see render.c's) */
/* (psx_packet_timing 1: the walk's packets timed by their first primitive's command, by thread (0 the game's, 1 the
 * worker) and by where they draw (1: a drawing area at y 256 or under, an effect's own): the heartbeat's) */
int psx_packet_timing;
unsigned int psx_packet_us[2][2][256], psx_packet_n[2][2][256];
static __attribute__((noinline)) void draw_packet_timed(u32 *p) {
    const u32 *w = p + 1;
    unsigned int len = ((P_TAG *)p)->len, i = 0;
    while (i + 1 < len && w[i] >> 24 >= 0xE0) i++; /* (the state before it: its primitive's) */
    const unsigned int cmd = w[i] >> 24, off = gp0_state.area_y0 >= 256, th = ot_on_job;
    const unsigned long long t0 = plat_time_us();
    draw_packet(p);
    psx_packet_us[th][off][cmd] += (unsigned int)(plat_time_us() - t0), psx_packet_n[th][off][cmd]++;
}
PORT_HOT_PRIM static int ot_walk(OtWalk *s, const volatile int *stop) {
    u32 *p = s->p;
    const u32 *const head = s->head;
    unsigned int *const main_ot = s->main_ot;
    const unsigned int main_ot_n = s->main_ot_n;
    const int from_main = s->from_main, ram_window = s->ram_window;
    const uintptr_t marker_lo = s->marker_lo, marker_size = s->marker_size;
    while (((u32)p & 0xFFFFFF) != OT_END) {
        if (stop && *stop) { s->p = p; return 0; }
        /* ClearOTagR's empty entries each link to the word before: a run of them is stepped over by comparison
         * (both branches below would go to p - 1 for these) */
        if (ram_window && (unsigned char *)p > psx_ram && (unsigned char *)p < psx_ram + PSX_RAM_SIZE)
            while ((unsigned char *)p > psx_ram && *p == (((u32)(p - 1)) & 0xFFFFFF)) --p;
        if ((unsigned int)((unsigned int *)p - main_ot) < main_ot_n) psx_ot_slot = (unsigned int)((unsigned int *)p - main_ot);
        if (!((P_TAG *)p)->len && (uintptr_t)p - marker_lo >= marker_size) { /* an ordering table's entry (within 64K
                                                                                   * entries of the head; not a marker): how far into it the walk is */
            int d = (int)(head - p);
            if (d < 0) d = -d;
            if (d < 0x10000) psx_ot_entry = d;
            psx_ot_side = from_main && (unsigned int)((unsigned int *)p - main_ot) >= main_ot_n;
        }
        u32 addr = *p & 0xFFFFFF;
        if (((P_TAG *)p)->len) {
            if (__builtin_expect(psx_packet_timing, 0)) draw_packet_timed(p);
            else draw_packet(p);
        }
        else if ((uintptr_t)p - marker_lo < marker_size)
            port_ot_marker(p);
        if (addr == OT_END) {
            break;
        }
        u32 candidate = s->head_window | addr;
        if (s->native_size && candidate - (u32)s->native_buffer < s->native_size)
            p = (u32 *)candidate;
        else {
            p = link_ptr(addr);
            if (((unsigned char *)p < psx_ram || (unsigned char *)p >= psx_ram + PSX_RAM_SIZE) &&
                (uintptr_t)p - marker_lo >= marker_size)
                port_fatal("DrawOTag: link 0x%06X outside known buffers", addr);
        }
        if (++s->guard > 1000000) {
            port_fatal("DrawOTag: ordering table loops");
        }
    }
    s->p = p;
    return 1;
}
static void ot_walk_begin(const OtWalk *s) {
    psx_gpu_ot_begin(s->head);
    psx_ot_slot = ~0u; /* (set as the walk enters the main OT's entries; another OT's packets have none) */
    psx_ot_entry = 0;
    psx_ot_side = 0;
}
static void ot_walk_end(void) {
    psx_gpu_ot_done();
    psx_ot_entry = -1;
    psx_ot_side = 0;
}
static void ot_job_main(void *arg) {
    OtWalk *s = arg;
    unsigned int profile_start = port_profile_begin();
    const unsigned long long t0 = plat_time_us();
    ot_on_job = 1;
    if (!s->guard) ot_walk_begin(s), s->guard = 1; /* (not begun: a job the caller runs itself comes here twice) */
    if (ot_walk(s, &ot_job_stop)) ot_walk_end(), ot_job_finished = 1;
    psx_gpu_handoff();
    ot_on_job = 0;
    psx_gpu_defer_us[0] += plat_time_us() - t0;
    port_profile_detail_end(PORT_PROFILE_OT_WALK, profile_start);
}

/* The drawing changes threads (the game's thread about to send a walk to the worker; the worker leaving it, stopped or
 * done): a renderer whose GPU reads memory writes out what this thread's core still holds in its cache (a 3DS:
 * port/3ds/render.c). */
__attribute__((weak)) void psx_gpu_handoff(void) {}
/* 0: a walk that may go to the worker is only put off, and walked whole by the game's thread at the sync (for telling
 * what the other thread does from what the later walk does: port/3ds/render.c ctr_sw_defer_thread) */
__attribute__((weak)) int psx_gpu_defer_thread(void) { return 1; }
/* 1 if the scene's walk may run on the worker now (the renderer: port/3ds/render.c) */
__attribute__((weak)) int psx_gpu_defer_ok(void) { return 0; }
__attribute__((weak)) int plat_draw_async(void (*fn)(void *), void *arg) { (void)fn; (void)arg; return 0; }
__attribute__((weak)) void plat_draw_wait(void) {}
__attribute__((weak)) int plat_async_busy(void) { return 0; }

/* calls kept for the sync (psx_gpu_stage): each its kind, its arguments and its data */
#define STAGE_BYTES (192 * 1024)
#define STAGE_ARGS 6
static u32 *stage_buf;
static unsigned int stage_used;
__attribute__((weak)) void psx_gpu_staged(int kind, const int *args) { (void)kind; (void)args; }
static void stage_replay(void);

/* The scene's walk, if one is on the worker, finished: what follows may use the GPU's state and the renderer's. */
/* (which call of this file ended a walk the worker had not finished: the heartbeat's, by line; 0 = from elsewhere) */
unsigned int psx_sync_line[8], psx_sync_n[8];
/* The walk on the worker paused (psx_gpu_pause ... psx_gpu_resume): the worker is out of it at a packet's end, and this
 * thread has the renderer for something that is not the scene's (the battle UI's list at a VBlank, a present), as a
 * PS1's battle breaks the list its GPU is drawing at each VBlank, draws its UI's and continues (BreakDraw,
 * ContinueDraw). The walk's own state (the drawing state, where in the ordering table it is) is kept and put back; a
 * list drawn meanwhile is walked here at once; an image load is still kept for the walk's end, as the PS1 queues it
 * behind the list. A sync asked meanwhile finds nothing to wait for (the renderer's entries ask one each); one this
 * file asks, which needs the scene drawn, is counted (psx_gpu_pause_syncs: none are expected). */
static int ot_job_paused;
static struct { Gp0Saved gp0; unsigned int slot; int entry, side; const u32 *packet; } pause_ctx;
static int ot_job_area[4]; /* (the walk's drawing area as it began: x, y, w, h) */
unsigned int psx_gpu_pauses, psx_gpu_pause_syncs, psx_gpu_sync_ret[4];
__attribute__((weak)) int psx_gpu_pause_ok(void) { return 0; }
__attribute__((weak)) void psx_gpu_paused(int on) { (void)on; }
__attribute__((weak)) void psx_gpu_pause_wait(void) {}
unsigned long long psx_gpu_pause_us[4]; /* (the heartbeat's: the wait before, the worker's stop, paused, the resume) */
static unsigned long long pause_at;
int psx_gpu_is_paused(void) { return ot_job_paused; }
int psx_gpu_walking(void) { return ot_job_on && !ot_on_job && !ot_job_paused && !ot_job_finished; }
int psx_gpu_pause(void) {
    if (!ot_job_on || ot_on_job || ot_job_paused || !psx_gpu_pause_ok()) return 0;
    { /* (only a walk that draws nowhere in the displayed buffer: what is shown meanwhile is whole) */
        PsxDisplayInfo d;
        psx_gpu_display_info(&d);
        const int dw = d.w ? d.w : 320, dh = d.h ? d.h : 240;
        if (ot_job_area[0] < d.x + dw && ot_job_area[0] + ot_job_area[2] > d.x && ot_job_area[1] < d.y + dh &&
            ot_job_area[1] + ot_job_area[3] > d.y) return 0;
    }
    const unsigned long long t0 = plat_time_us();
    psx_gpu_pause_wait(); /* (the renderer's wait for its GPU, if the pause's drawing would make one: before, the walk going on) */
    const unsigned long long t1 = plat_time_us();
    ot_job_stop = 1;
    plat_draw_wait();
    ot_job_stop = 0;
    pause_at = plat_time_us();
    psx_gpu_pause_us[0] += t1 - t0, psx_gpu_pause_us[1] += pause_at - t1;
    if (ot_job_finished) return 0; /* (done meanwhile: the caller's sync ends it) */
    gp0_save(&pause_ctx.gp0), pause_ctx.slot = psx_ot_slot, pause_ctx.entry = psx_ot_entry, pause_ctx.side = psx_ot_side;
    pause_ctx.packet = psx_gpu_packet;
    psx_ot_slot = ~0u, psx_ot_entry = -1, psx_ot_side = 0;
    ot_job_paused = 1;
    psx_gpu_pauses++;
    psx_gpu_paused(1);
    return 1;
}
void psx_gpu_resume(void) {
    if (!ot_job_paused) return;
    psx_gpu_paused(0);
    gp0_restore(&pause_ctx.gp0), psx_ot_slot = pause_ctx.slot, psx_ot_entry = pause_ctx.entry, psx_ot_side = pause_ctx.side;
    psx_gpu_packet = pause_ctx.packet;
    ot_job_paused = 0;
    const unsigned long long t0 = plat_time_us();
    psx_gpu_pause_us[2] += t0 - pause_at;
    psx_gpu_handoff();
    if (!plat_draw_async(ot_job_main, &ot_job)) sync_line = __LINE__, psx_gpu_sync(); /* (no worker: the rest here) */
    psx_gpu_pause_us[3] += plat_time_us() - t0;
}
void psx_gpu_sync(void) {
    if (!ot_job_on || ot_on_job) { if (!ot_on_job) sync_line = 0; return; }
    if (ot_job_paused) {
        if (sync_line) psx_gpu_pause_syncs++;
        sync_line = 0;
        return;
    }
    const unsigned int from = sync_line;
    sync_line = 0;
    unsigned int profile_start = port_profile_begin();
    const unsigned long long t0 = plat_time_us();
    ot_job_stop = 1;
    plat_draw_wait();
    ot_job_stop = 0;
    ot_job_on = 0; /* (the worker is out of it: the rest is this thread's, as any walk) */
    const unsigned long long t1 = plat_time_us();
    psx_gpu_defer_us[1] += t1 - t0;
    if (!ot_job_finished) {
        psx_gpu_defer_helped++;
        { void port_tl(const char *, int); port_tl("walk's rest here", (int)from); }
        int i;
        for (i = 0; i < 7 && psx_sync_n[i] && psx_sync_line[i] != from; i++) ;
        psx_sync_line[i] = from, psx_sync_n[i]++;
        if (!from) psx_gpu_sync_ret[psx_sync_n[i] & 3] = (unsigned int)(uintptr_t)__builtin_return_address(0);
        if (!ot_job.guard) ot_walk_begin(&ot_job), ot_job.guard = 1;
        ot_walk(&ot_job, NULL);
        ot_walk_end();
        psx_gpu_defer_us[2] += plat_time_us() - t1;
        { void port_tl(const char *, int); port_tl("walk's rest done", 0); }
    }
    port_profile_detail_end(PORT_PROFILE_OT_WALK, profile_start);
    const unsigned long long t2 = plat_time_us();
    stage_replay();
    psx_gpu_defer_us[3] += plat_time_us() - t2; /* (the calls kept for the sync, made) */
}

/* A call that only notes something for the next walk: 1 if it was kept for the sync (a walk is on the worker; the
 * caller returns), 0 if the caller makes it now (no walk, or no room: the walk is finished first). data: `bytes` the
 * call reads later, copied (the game may change them before the sync). */
int port_step_undrawn; /* the game's frame now being made is one fast forward will not draw (boosters.c) */
int psx_gpu_stage(int kind, const int *args, int nargs, const void *data, unsigned int bytes) {
    /* (an undrawn step of fast forward, port/game/boosters.c: its list is never walked, so what it notes for the
     * renderer about its packets, from the step's start to its end, is dropped here. Kept, the notes outlived the
     * step and named packets since overwritten: on the world map a drawn frame's map went to the top screen, and
     * flying the airship the sky's polygons were drawn as the terrain's. Its texture loads and moves are the game's
     * VRAM, and are made) */
    if ((port_step_undrawn || port_frame_skipped) && kind < STAGE_LOAD) return 1;
    if (!ot_job_on || ot_on_job) return 0;
    const unsigned int need = (2 + STAGE_ARGS) * 4 + ((bytes + 3) & ~3u);
    if (!stage_buf) stage_buf = malloc(STAGE_BYTES);
    if (!stage_buf || stage_used + need > STAGE_BYTES) { SYNC(); return 0; }
    u32 *r = (u32 *)((u8 *)stage_buf + stage_used);
    r[0] = (u32)kind, r[1] = bytes;
    for (int i = 0; i < STAGE_ARGS; i++) r[2 + i] = i < nargs ? (u32)args[i] : 0;
    if (bytes) __builtin_memcpy(r + 2 + STAGE_ARGS, data, bytes);
    stage_used += need;
    return 1;
}
/* A DrawOTag while a walk is on the worker (a battle's frame is two lists, one right after the other): kept as a call
 * for the sync, where it is walked after the first, as the PS1's GPU draws the lists it is sent in order while the
 * game goes on (which leaves a list alone until it has waited for the GPU). The second list ended the first's walk on
 * the worker at once: every frame of a battle was walked by the game's thread (psx_gpu_stage_walk_ok: the renderer's
 * switch). */
typedef struct { u32 *p; const void *native_buffer; unsigned int native_size; } StagedWalk;
static int stage_walking;
__attribute__((weak)) int psx_gpu_stage_walk_ok(void) { return 1; }
static void draw_ot(u32 *p, const void *native_buffer, unsigned int native_size);
static void stage_replay(void) {
    for (unsigned int at = 0; at < stage_used;) { /* (nothing is staged meanwhile: no walk is on the worker) */
        const u32 *r = (const u32 *)((const u8 *)stage_buf + at);
        const int *a = (const int *)(r + 2);
        at += (2 + STAGE_ARGS) * 4 + ((r[1] + 3) & ~3u);
        if (r[0] == STAGE_LOAD) {
            RECT rc = {(s16)a[0], (s16)a[1], (s16)a[2], (s16)a[3]};
            LoadImage(&rc, (u32 *)(r + 2 + STAGE_ARGS));
        } else if (r[0] == STAGE_MOVE) {
            RECT rc = {(s16)a[0], (s16)a[1], (s16)a[2], (s16)a[3]};
            MoveImage(&rc, a[4], a[5]);
        } else if (r[0] == STAGE_WALK) {
            StagedWalk w;
            __builtin_memcpy(&w, r + 2 + STAGE_ARGS, sizeof w);
            stage_walking = 1; /* (walked here, now: the calls kept after it follow it) */
            draw_ot(w.p, w.native_buffer, w.native_size);
            stage_walking = 0;
        } else psx_gpu_staged((int)r[0], a);
    }
    stage_used = 0;
}

static void draw_ot(u32 *p, const void *native_buffer, unsigned int native_size) {
    if (ot_job_on && !ot_on_job && !ot_job_paused && psx_gpu_stage_walk_ok()) {
        const StagedWalk sw = {p, native_buffer, native_size};
        if (psx_gpu_stage(STAGE_WALK, NULL, 0, &sw, sizeof sw)) {
            if (drawsync_cb) drawsync_owed = 1;
            return;
        }
    }
    if (!ot_job_paused) SYNC();
    unsigned int profile_start = port_profile_begin();
    OtWalk w = {0};
    w.p = p, w.head = p;
    w.main_ot = psx_main_ot, w.main_ot_n = psx_main_ot_n;
    w.from_main = psx_main_ot && (unsigned int)((unsigned int *)p - psx_main_ot) < psx_main_ot_n;
    /* Explicit bounds disambiguate stack links whose low 24 bits alias arena RAM. */
    w.head_window = (u32)p & 0xFF000000;
    w.ram_window = w.head_window == ((u32)psx_ram & 0xFF000000);
    /* (the markers' range, set before the walk: a marker is a packet of no words) */
    w.marker_lo = (uintptr_t)psx_ot_marker_lo, w.marker_size = (uintptr_t)psx_ot_marker_hi - w.marker_lo;
    w.native_buffer = native_buffer, w.native_size = native_size;
    if (drawsync_cb) {
        drawsync_owed = 1;
    }
    if (ot_job_paused && !ot_on_job) { /* (a list drawn while the scene's walk is paused: here, now; the renderer's
                                        * walk-begin and -end are the scene's) */
        w.guard = 1;
        ot_walk(&w, NULL);
        psx_ot_slot = ~0u, psx_ot_entry = -1, psx_ot_side = 0;
        port_profile_detail_end(PORT_PROFILE_OT_WALK, profile_start);
        return;
    }
    if (w.from_main && !ot_on_job && !stage_walking && psx_ot_entry < 0 && !native_size && psx_gpu_defer_ok() && !plat_async_busy()) {
        psx_gpu_handoff();
        ot_job = w;
        psx_gpu_draw_area(&ot_job_area[0], &ot_job_area[1], &ot_job_area[2], &ot_job_area[3]);
        ot_job_finished = 0;
        ot_job_on = 1;
        psx_span_mark(1);
        if (!psx_gpu_defer_thread() || plat_draw_async(ot_job_main, &ot_job)) {
            psx_gpu_deferred++;
            port_profile_detail_end(PORT_PROFILE_OT_WALK, profile_start);
            return;
        }
        ot_job_on = 0;
    }
    ot_walk_begin(&w);
    w.guard = 1;
    ot_walk(&w, NULL);
    ot_walk_end();
    port_profile_detail_end(PORT_PROFILE_OT_WALK, profile_start);
}
void DrawOTag(u32 *p) {
    if (port_frame_skipped) return;
    draw_ot(p, NULL, 0);
}
void port_draw_ot_buffer(u32 *p, const void *buffer, unsigned int size) {
    draw_ot(p, buffer, size);
}

void DrawOTagEnv(u32 *p, DRAWENV *env) {
    PutDrawEnv(env);
    DrawOTag(p);
}

int DrawSyncCallback(void (*func)(void)) {
    void (*old)(void) = drawsync_cb;
    drawsync_cb = func;
    return (int)(u32)old;
}

/* Deliver an owed DrawSync callback (the GPU "finished"): at DrawSync and once per frame. */
void psx_drawsync_pending(void) {
    if (drawsync_owed && drawsync_cb) {
        SYNC(); /* (the GPU has finished: what the callback is told) */
        drawsync_owed = 0;
        drawsync_cb();
    }
}

/* 1 where the VBlanks' interrupt work may be done while DrawSync waits for a walk on the worker (irq.c
 * psx_frame_early; the renderer says where: port/3ds/render.c) */
__attribute__((weak)) int psx_gpu_early_ok(void) { return 0; }
int psx_frame_early(void);
unsigned int psx_gpu_early_frames; /* (the heartbeat's) */

__attribute__((weak)) void port_tl(const char *what, int v) { (void)what; (void)v; }
int DrawSync(int mode) {
    psx_span_mark(2);
    port_tl("DrawSync in", mode);
    /* (the game's own wait for the GPU: with the walk still on the worker, the coming VBlanks' interrupt work first,
     * as a PS1's interrupts come during the wait; anything in it that goes to the GPU ends the walk as ever) */
    if (mode == 0 && ot_job_on && !ot_on_job && psx_gpu_early_ok())
        while (ot_job_on && !ot_job_finished && psx_frame_early()) psx_gpu_early_frames++;
    /* (a walk the worker may go on with through the coming VBlanks, paused for each one's own drawing: the game's wait
     * ends here, and whatever needs the scene drawn (the display's move to it, a read of it) waits for it then) */
    if (mode == 0 && ot_job_on && !ot_on_job && !ot_job_paused && !drawsync_cb && psx_gpu_pause_ok()) {
        psx_span_mark(3);
        port_tl("DrawSync out (walk goes on)", 0);
        return 0;
    }
    SYNC();
    if (mode == 0) {
        psx_drawsync_pending();
    }
    port_tl("DrawSync out", 0);
    psx_span_mark(3);
    return 0;
}

s32 IsIdleGPU(s32 max) {
    return 0;
}

s32 BreakDraw(void) {
    /* DrawOTag finishes synchronously, so there is no outstanding DMA chain.
     * Zero means idle; -1 would mean DMA is busy in a non-list transfer. */
    return 0;
}

/* The platform may draw the list the game inserts at VBlank less often than every VBlank (DS: display.c). */
__attribute__((weak)) int psx_skip_vblank_list(void) { return 0; }
/* ... or draw it itself (the battle UI's native renderer: port/game/btlui_native.c); 1: drawn */
__attribute__((weak)) int psx_vblank_list_native(u32 *list) { (void)list; return 0; }
__attribute__((weak)) int ctr_keep_layers;

/* The renderer may draw the inserted list (the battle UI) somewhere of its own: the 3DS's bottom screen
 * (port/3ds/render.c). Between the two calls every primitive belongs to it. */
__attribute__((weak)) void psx_ui_list_begin(void) {}
__attribute__((weak)) void psx_ui_list_begin_keep(void) {}
__attribute__((weak)) int psx_ui_list_begin_part(int x0, int y0, int x1, int y1) { (void)x0; (void)y0; (void)x1; (void)y1; return 0; }
__attribute__((weak)) void psx_ui_list_begin_at(int x, int y) { (void)x; (void)y; }
__attribute__((weak)) int port_battle_help_on;
__attribute__((weak)) int port_battle_hud_on, port_battle_hud_targets;
int psx_ui_list_battle; /* the list being drawn is the battle UI's (its OT has 0x18 entries, head g_ot[0x17]) */
__attribute__((weak)) void psx_ui_list_end(void) {}

/* The VBlank's list drawn again, from a cleared layer (the port's battle screen, port/game/field_hud.c). Which of the
 * PS1's windows the list leaves to the port's screen (port_battle_hud_on and the others) is what that screen drew a
 * VBlank before; when it changes (the target window opening: the port's targets in its place from this VBlank on) the
 * list has drawn windows the port's screen is about to draw its own for, into the displayed buffer's layer, and
 * nothing cleared them again: the screen's drawing, the same from then on, was kept as it was. The PS1's target window
 * showed beside the port's on every second frame (that buffer's) until the screen next changed, some 0.6 s. */
static u32 *vblank_list;
unsigned int psx_vblank_list_serial, psx_vblank_list_flags;
void psx_vblank_list_again(void) {
    if (!vblank_list) return;
    psx_ui_list_battle = 1;
    psx_ui_list_begin();
    DrawOTag(vblank_list);
    psx_ui_list_end();
    psx_ui_list_battle = 0;
    psx_vblank_list_flags = (port_battle_hud_on != 0) | (port_battle_hud_targets != 0) << 1 | (port_battle_help_on != 0) << 2;
}
int psx_scene_only;
void ContinueDraw(u32 *insaddr, s32 contaddr) {
    /* Even when BreakDraw returns zero, the inserted list must execute. FF9
     * uses this at VBlank for battle commands, status bars and text. */
    const int paused = !contaddr && psx_gpu_pause(); /* (the battle's VBlank list, the scene's walk still on the worker) */
    if (!paused) SYNC();
    if (paused && (psx_scene_only || psx_skip_vblank_list())) { psx_gpu_resume(); return; }
    if (!contaddr && psx_scene_only) return; /* (the host's --scene-only: the battle's UI list is a 3DS's bottom screen's) */
    if (!contaddr && psx_skip_vblank_list()) return;
    if (insaddr && !(!contaddr && psx_vblank_list_native(insaddr))) {
        psx_ui_list_battle = 1;
        psx_ui_list_begin();
        DrawOTag(insaddr);
        psx_ui_list_end();
        psx_ui_list_battle = 0;
        vblank_list = insaddr, psx_vblank_list_serial++;
        psx_vblank_list_flags = (port_battle_hud_on != 0) | (port_battle_hud_targets != 0) << 1 | (port_battle_help_on != 0) << 2;
    }
    if (paused) psx_gpu_resume();
    if (contaddr && ((u32)contaddr & 0xFFFFFF) != OT_END)
        DrawOTag(link_ptr((u32)contaddr & 0xFFFFFF));
}
