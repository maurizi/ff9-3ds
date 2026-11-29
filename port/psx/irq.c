/* libetc and the BIOS interrupt/event services, as virtual interrupts.
 *
 * On the PS1 these run in interrupt context whenever the hardware fires. The port delivers them at defined points
 * instead: once per frame in VSync() (and the CD at every libcd call, cd.c). That is deterministic, which the
 * lockstep comparison with PCSX-Redux needs, and it keeps the game's interrupt handlers running unchanged.
 *
 * Per frame (psx_frame): CD pump, root counter 2 events (AKAO's 240 Hz tick: 4 per frame), DrawSync callback, pad
 * buffers, the VSync callback, then the platform's frame wait.
 */
#include "movie_fv.h"
#include "gp0.h"
#include "platform.h"
#include "psyq_port.h"
#include "psx_spu.h"

#define RCNT_HZ 4233600 /* root counter 2 at sysclk/8: 33.8688 MHz / 8 */

__attribute__((weak)) void port_canary(const char *where) { (void)where; } /* also in gp0.c */

static unsigned int vblanks;      /* VSync(-1) */
static unsigned int last_vsync;   /* frames given to the platform (shown, below) at the previous VSync(n >= 0) */
static void (*vsync_cb)(void);
static unsigned int polls; /* VSync(-1) calls since the last frame */
#define POLLS_PER_FRAME 512 /* (VSync below) */

/* ---- root counters -------------------------------------------------------------------------------------- */

typedef struct {
    unsigned int target, mode, running;
    unsigned int count;      /* counter value */
    unsigned int frac;       /* sub-tick accumulator (RCNT_HZ / 60 isn't an integer) */
} RCnt;

static RCnt rcnt[3];

static int rcnt_index(unsigned long spec) {
    return (int)(spec & 3); /* RCntCNT0..2 = 0xF2000000..0xF2000002 */
}

long SetRCnt(unsigned long spec, unsigned short target, long mode) {
    RCnt *c = &rcnt[rcnt_index(spec)];
    c->target = target;
    c->mode = (unsigned int)mode;
    c->count = 0;
    return 1;
}

long GetRCnt(unsigned long spec) {
    return (long)rcnt[rcnt_index(spec)].count;
}

long StartRCnt(unsigned long spec) {
    rcnt[rcnt_index(spec)].running = 1;
    return 1;
}

long StopRCnt(unsigned long spec) {
    rcnt[rcnt_index(spec)].running = 0;
    return 1;
}

long ResetRCnt(unsigned long spec) {
    rcnt[rcnt_index(spec)].count = 0;
    return 1;
}

/* ---- BIOS events (B(08h) OpenEvent ...) ------------------------------------------------------------------ */

#define MAX_EVENTS 16
#define EV_ENABLED 0x2000
#define EV_READY 0x4000

typedef struct {
    unsigned long desc, spec, mode;
    void (*func)(void);
    unsigned int status; /* 0 free, else EV_ENABLED / EV_READY bits | 0x1000 (open) */
} Event;

static Event events[MAX_EVENTS];

long OpenEvent(unsigned long desc, long spec, long mode, long (*func)(void)) {
    for (int i = 0; i < MAX_EVENTS; i++) {
        if (!events[i].status) {
            events[i] = (Event){desc, (unsigned long)spec, (unsigned long)mode, (void (*)(void))func, 0x1000};
            return 0xF1000000 | i;
        }
    }
    return -1;
}

static Event *event_of(unsigned long ev) {
    unsigned int i = ev & 0xFFFF;
    return i < MAX_EVENTS && events[i].status ? &events[i] : NULL;
}

long CloseEvent(unsigned long ev) {
    Event *e = event_of(ev);
    if (e) {
        e->status = 0;
    }
    return 1;
}

long EnableEvent(unsigned long ev) {
    Event *e = event_of(ev);
    if (e) {
        e->status |= EV_ENABLED;
    }
    return 1;
}

long DisableEvent(unsigned long ev) {
    Event *e = event_of(ev);
    if (e) {
        e->status &= ~EV_ENABLED;
    }
    return 1;
}

long TestEvent(unsigned long ev) {
    Event *e = event_of(ev);
    if (e && (e->status & EV_READY)) {
        e->status &= ~EV_READY;
        return 1;
    }
    return 0;
}

long WaitEvent(unsigned long ev) {
    Event *e = event_of(ev);
    while (e && (e->status & EV_ENABLED) && !(e->status & EV_READY)) {
        psx_frame();
    }
    if (e) {
        e->status &= ~EV_READY;
    }
    return 1;
}

/* Raise every enabled event matching (desc, spec): interrupt-mode events (EvMdINTR 0x1000) run their handler,
 * the others become ready for TestEvent/WaitEvent. */
void DeliverEvent(unsigned long desc, long spec) {
    for (int i = 0; i < MAX_EVENTS; i++) {
        Event *e = &events[i];
        if ((e->status & EV_ENABLED) && e->desc == desc && (e->spec & (unsigned long)spec)) {
            if ((e->mode & 0x1000) && e->func) {
                e->func();
            } else {
                e->status |= EV_READY;
            }
        }
    }
}

void UnDeliverEvent(unsigned long desc, long spec) {
    for (int i = 0; i < MAX_EVENTS; i++) {
        if (events[i].desc == desc && (events[i].spec & (unsigned long)spec)) {
            events[i].status &= ~EV_READY;
        }
    }
}

/* ---- libetc ---------------------------------------------------------------------------------------------- */

void ResetCallback(void) {
    vsync_cb = NULL;
}

void VSyncCallback(void (*f)(void)) {
    vsync_cb = f;
}

/* Advance the root counters by one frame and raise their target events (AKAO's tick on counter 2). */
static void rcnt_frame(void) {
    /* Counters 0/1 still have no dot/hblank implementation. SPU time advances
     * independently of counter 2, including when AKAO stops its timer. */
    RCnt *c = &rcnt[2];
    unsigned ticks = (RCNT_HZ + c->frac) / 60;
    c->frac = (RCNT_HZ + c->frac) % 60;
    while (ticks) {
        if (!c->running || !c->target) {
            psx_spu_advance(ticks);
            break;
        }
        unsigned step = c->target - c->count;
        if (step > ticks) step = ticks;
        psx_spu_advance(step);
        ticks -= step;
        c->count += step;
        if (c->count == c->target) {
            c->count = 0;
            DeliverEvent(0xF2000002, 0x0002); /* RCntCNT2, EvSpINT */
        }
    }
}

__attribute__((weak)) void psx_spu_irq_poll(void) {} /* (spu.c's; the SPU unit tests link without it) */
/* (port/ds/movie_fv.c; nothing elsewhere) */
__attribute__((weak)) void movie_fv_idle(void) {
}

static int in_frame; /* (a poll inside the frame's own work doesn't start another) */
/* A busy-wait's poll (VSync(-1), the CD loader's state): a run of POLLS_PER_FRAME of them stands for a frame, as the
 * PS1's interrupts and counters keep going while code spins */
int psx_poll_frame; /* (the frame a busy-wait let pass: no new picture, platform.c) */
void psx_poll_wait(void) {
    if (++polls >= POLLS_PER_FRAME && !in_frame) { psx_poll_frame = 1; psx_frame(); psx_poll_frame = 0; }
}

/* A VBlank's interrupt work run ahead (psx_frame_early): on the PS1 the VBlank's interrupts come whenever it does, so
 * also while the game waits for the GPU in DrawSync. Here a frame's parts follow one another on the game's thread: the
 * scene's walk finished (gpu.c: on another core while the game built the next frame, the rest here), then each VBlank's
 * CD pump, root counter events (AKAO) and callbacks, then the present. Where the walk is what a frame waits for (an
 * Old 3DS over new ground in the airship: the other core walks at some 60% of this one's speed) those 2 ms a VBlank
 * stood between one walk and the next. DrawSync now does them first, for as many VBlanks as the last VSync ran, while
 * the other core walks on; psx_frame then finds them done. The game's own count of VBlanks (VSync(-1)) moves with
 * them, as the PS1's does during a wait; VSync's waits and its return count the frames given to the platform. */
static unsigned int shown;    /* frames given to the platform (psx_frame) */
static unsigned int early;    /* VBlanks whose interrupt work was run ahead */
static unsigned int last_run = 1; /* frames the last waiting VSync ran */
volatile unsigned long long psx_irq_us; /* (the heartbeat's: this work's time) */
__attribute__((weak)) unsigned long long plat_time_us(void);
/* (a handler that took long: logged, with the CD's sectors) */
extern unsigned int psx_cd_sectors_read, psx_cd_last_lba;
void port_log(const char *fmt, ...);
static void timed_cd_frame(void) {
    const unsigned long long t0 = plat_time_us ? plat_time_us() : 0;
    extern unsigned long long psx_cd_read_us, psx_cd_file_us; extern unsigned int psx_cd_file_reads;
    const unsigned int n0 = psx_cd_sectors_read, f0 = psx_cd_file_reads;
    const unsigned long long r0 = psx_cd_read_us, fu0 = psx_cd_file_us;
    psx_cd_frame();
    const unsigned long long t = plat_time_us ? plat_time_us() - t0 : 0;
    if (t > 20000) port_log("cd: a VBlank's pump took %u ms (%u sectors, the last %u; %u ms reading them, %u file reads %u ms)\n", (unsigned)(t / 1000),
                            psx_cd_sectors_read - n0, psx_cd_last_lba, (unsigned)((psx_cd_read_us - r0) / 1000), psx_cd_file_reads - f0,
                            (unsigned)((psx_cd_file_us - fu0) / 1000));
}
static void timed_rcnt_frame(void) {
    const unsigned long long t0 = plat_time_us ? plat_time_us() : 0;
    rcnt_frame();
    const unsigned long long t = plat_time_us ? plat_time_us() - t0 : 0;
    if (t > 20000) port_log("irq: a VBlank's root counter events (AKAO) took %u ms\n", (unsigned)(t / 1000));
}
int psx_frame_early(void) {
    if (in_frame || early >= last_run || early >= 4) return 0;
    const unsigned long long t0 = plat_time_us ? plat_time_us() : 0;
    in_frame++;
    timed_cd_frame();
    port_canary("CD frame (early)");
    timed_rcnt_frame();
    port_canary("root counters (SPU/AKAO) (early)");
    psx_spu_irq_poll();
    vblanks++;
    psx_pad_update();
    if (vsync_cb) {
        vsync_cb();
    }
    port_canary("VSync callback (early)");
    early++;
    in_frame--;
    if (plat_time_us) psx_irq_us += plat_time_us() - t0;
    return 1;
}

void psx_frame(void) {
    port_canary("game code before psx_frame");
    polls = 0;
    in_frame++;
    const unsigned long long t0 = plat_time_us ? plat_time_us() : 0;
    movie_fv_idle(); /* (a transcoded movie's decoding goes on between the frame's parts) */
    if (early) { /* (its interrupt work was done while DrawSync waited) */
        early--;
        psx_drawsync_pending();
        port_canary("DrawSync callback");
        movie_fv_idle();
    } else {
        timed_cd_frame();
        port_canary("CD frame");
        psx_drawsync_pending();
        port_canary("DrawSync callback");
        timed_rcnt_frame();
        port_canary("root counters (SPU/AKAO)");
        psx_spu_irq_poll(); /* (an SPU IRQ the mixer saw: its callback, here on the game thread) */
        movie_fv_idle();
        vblanks++;
        psx_pad_update();
        if (vsync_cb) {
            vsync_cb();
        }
        port_canary("VSync callback");
    }
    { void port_scenario_vblank(unsigned); port_scenario_vblank(vblanks); } /* (a test scenario's own drawing: scenario.c) */
    shown++;
    if (gp0_backend && gp0_backend->frame) {
        gp0_backend->frame();
    }
    if (plat_time_us) psx_irq_us += plat_time_us() - t0;
    plat_wait_frame();
    port_canary("present/wait");
    in_frame--;
}

/* VSync(mode) (libetc): -1 the vblank count; 1 hblanks since the last vblank (no wait); 0 wait for the next
 * vblank; n > 1 wait until n vblanks have passed since the previous VSync call. Virtual time only advances here,
 * so VSync(n) is n frames. Returns the hblanks since the previous call (263 per NTSC frame). */
/* Polls of the vblank count within one frame before the port treats them as a busy-wait and lets a frame pass. On
 * the PS1 the counter moves in real time while code spins on it (func_800B2C80 in the field loader waits that
 * way); here virtual time only moves at frame boundaries, so a long run of polls stands in for that time. */
__attribute__((weak)) void plat_vsync_begin(unsigned int frames) { (void)frames; }
/* 1 while the game's frame is one of fast mode's undrawn steps (port/game/boosters.c): its waits take no time (no
 * VBlank passes: the sound, made a VBlank's worth each, the clock and the disc stay in real time) and what it sends
 * to the GPU is left out (gpu.c). */
int port_frame_skipped;
/* whether real time is already past the end of the next virtual VBlank (it would not be waited for): platform.c */
__attribute__((weak)) int plat_frame_late(void) { return 0; }

long VSync(long mode) {
    if (mode < 0) {
        psx_poll_wait();
        return (long)vblanks;
    }
    if (mode == 1) {
        return 0;
    }
    if (port_frame_skipped) {
        /* (no wait. But where the steps took longer than the VBlanks the drawn frame waits for, the VBlanks that have
         * really passed are counted here, up to the game's own number, or the sound would fall behind real time) */
        unsigned int n = mode == 0 ? 1 : (unsigned int)mode, ran = 0;
        while (ran < n && plat_frame_late()) {
            port_frame_skipped = 0;
            psx_frame();
            port_frame_skipped = 1;
            ran++;
        }
        return (long)n * 263;
    }
    unsigned int want = mode == 0 ? 1 : (unsigned int)mode;
    unsigned int start = shown;
    unsigned int passed = shown - last_vsync;
    plat_vsync_begin(mode == 0 || passed >= want ? 1 : want - passed); /* the frames the loop below runs */
    while (shown - last_vsync < want || shown == start) {
        psx_frame();
        if (mode == 0) {
            break;
        }
    }
    last_run = shown - start;
    long h = (long)(shown - last_vsync) * 263;
    last_vsync = shown;
    return h;
}

/* ---- BIOS / SN runtime ---------------------------------------------------------------------------------- */

void __main(void) {
    /* SN startup: walks an empty constructor list */
}

/* B(17h)-style critical sections (EnterCriticalSection, ExitCriticalSection):
 * nothing runs asynchronously in the port. */
long EnterCriticalSection(void) {
    return 1;
}

void ExitCriticalSection(void) {
}

void FlushCache(void) {
}

void SystemError(char c, long n) {
    port_fatal("SystemError('%c', %ld)", c, n);
}
