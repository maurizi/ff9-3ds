/* Touch on the bottom screen: a tap moves the game's own cursor there and confirms.
 *
 * FF9's menus point at the selected entry with a hand (render.c records where the UI layer drew it). A tap sets a
 * goal; the driver then presses the d-pad, one press at a time, until the hand points at the tapped row (and
 * column), and presses cross. The game's own cursor logic (wrapping, skipped entries, sub-menus) is never
 * bypassed: touch is a faster way of pressing the buttons the player could press. A tap with no hand on screen
 * does nothing. A swipe instead of a tap: left is back (circle), up or down steps the cursor once per 24 pixels
 * (scrolling a list); on the open dialogue log a vertical drag scrolls the log instead (field_hud.c).
 * AUTOTOUCH="X,Y@FRAME ..." scripts taps for tests (X,Y@FRAME+N holds, X,Y>X2,Y2@FRAME+N drags). */
#include <3ds.h>
#include "port_buttons.h"
#include <stdlib.h>

#include "ctr.h"
#include "psx_runtime.h"

enum { PAD_UP = 0x0010, PAD_RIGHT = 0x0020, PAD_DOWN = 0x0040, PAD_LEFT = 0x0080, PAD_CIRCLE = 0x2000,
       PAD_CROSS = 0x4000 };
#define HAND_W 23
#define HAND_H 13
#define ROW_AT 2  /* the middle of the entry the hand points at, from the hand's top (its text is 4 pixels higher) */
#define PRESS 2   /* frames a press is held */
#define SETTLE 5  /* frames released after it, so the game moves the cursor and redraws the hand */
#define MAX_STEPS 32

static int goal, gx, gy, steps, timer;
static unsigned held;
/* the stylus while it is down: where it went down, and how far a vertical swipe has stepped */
static int down, dx0, dy0, swiped, vsteps, last_x, last_y;
static int log_drag; /* the stylus went down on the open dialogue log (field_hud.c): its drag scrolls the log; 2 once it
                      * moved; 3: it went down on an options slider instead */
static unsigned queued, nqueued; /* presses a swipe asked for, done one at a time */
static unsigned seq[16];
static int nseq, iseq; /* presses a tap on the bottom screen's own buttons stands for (port/game/field_hud.c) */

extern int ctr_ui_oy; /* render.c: the UI layer's row 0 on the bottom screen */
static void tap(int x, int y) {
    y -= ctr_ui_oy;
    port_log("touch: tap %d,%d (UI %s, %d hands)\n", x, y, ctr_ui_active() ? "on" : "off", ctr_ui_nhands);
    if (!ctr_ui_active()) return;
    goal = 1;
    gx = x;
    gy = y;
    steps = 0;
    timer = 0;
}

#if defined(PORT_AGENT) && !defined(PORT_AUTOTOUCH)
#define PORT_AUTOTOUCH ""
#endif
#ifdef PORT_AUTOTOUCH
const char *ctr_touch_script = PORT_AUTOTOUCH; /* (a job's: agent.c) */
static struct { int x, y, x2, y2; long frame, hold; } script[512];
static int nscript, script_parsed;
static void parse_script(void) {
    const char *p = ctr_touch_script;
    script_parsed = 1;
    while (*p && nscript < 512) {
        char *e;
        int x = (int)strtol(p, &e, 10);
        if (*e != ',') break;
        int y = (int)strtol(e + 1, &e, 10), x2 = x, y2 = y;
        if (*e == '>') { /* X,Y>X2,Y2: a drag, X,Y to X2,Y2 over the hold */
            x2 = (int)strtol(e + 1, &e, 10);
            if (*e != ',') break;
            y2 = (int)strtol(e + 1, &e, 10);
        }
        if (*e != '@') break;
        long f = strtol(e + 1, &e, 10), hold = 0;
        if (*e == '+') hold = strtol(e + 1, &e, 10);
        script[nscript].x = x; script[nscript].y = y; script[nscript].frame = f; script[nscript].hold = hold;
        script[nscript].x2 = x2; script[nscript].y2 = y2;
        nscript++;
        while (*e == ' ' || *e == ',') e++;
        p = e;
    }
}
#endif

/* the next button to press toward the goal, 0 when there is nothing to do */
static unsigned step(void) {
    if (!ctr_ui_nhands) { goal = 0; return 0; }
    /* the hand nearest the goal (the battle shows one; lists with a second, inactive hand are rare) */
    int best = 0, bestd = 1 << 30;
    for (int i = 0; i < ctr_ui_nhands; i++) {
        int dx = gx - (ctr_ui_hands[i][0] + HAND_W), dy = gy - (ctr_ui_hands[i][1] + ROW_AT);
        int d = abs(dx) + abs(dy);
        if (d < bestd) bestd = d, best = i;
    }
    int hx = ctr_ui_hands[best][0], hy = ctr_ui_hands[best][1] + ROW_AT;
    if (++steps > MAX_STEPS) { goal = 0; return 0; }
    extern int port_game_mode(void);
    if (port_game_mode() == 9) { /* the card game: small cells in a grid, the hand's tip on the one it points at */
        int tx = hx + HAND_W + 6;
        if (gy > hy + 7) return PAD_DOWN;
        if (gy < hy - 7) return PAD_UP;
        if (gx > tx + 9) return PAD_RIGHT;
        if (gx < tx - 9) return PAD_LEFT;
        goal = 0;
        return PORT_PAD_CONFIRM;
    }
    if (gy > hy + 7) return PAD_DOWN;
    if (gy < hy - 7) return PAD_UP;
    if (gx < hx - 4) return PAD_LEFT;              /* left of the hand: the column before */
    if (gx > hx + HAND_W + 112) return PAD_RIGHT;  /* well right of its entry: the next column */
    goal = 0;
    return PORT_PAD_CONFIRM;
}

unsigned int ctr_ui_pad_buttons(long frame) {
    u32 kd = hidKeysDown(), kh = hidKeysHeld();
    touchPosition t = {0, 0};
    if (kh & KEY_TOUCH) hidTouchRead(&t);
#ifdef PORT_AUTOTOUCH
    /* scripted: X,Y@FRAME taps (the cursor driver's tap), X,Y@FRAME+N holds the stylus there for N frames */
    if (!script_parsed) parse_script();
    for (int i = 0; i < nscript; i++) {
        if (!script[i].hold && script[i].frame == frame) tap(script[i].x, script[i].y);
        if (script[i].hold && frame >= script[i].frame && frame < script[i].frame + script[i].hold) {
            if (frame == script[i].frame) kd |= KEY_TOUCH;
            kh |= KEY_TOUCH;
            long k = frame - script[i].frame, n = script[i].hold > 1 ? script[i].hold - 1 : 1;
            if (k > n / 4) k = n; /* (a drag reaches its end within its first quarter, then holds there) */
            t.px = (u16)(script[i].x + (script[i].x2 - script[i].x) * k / n);
            t.py = (u16)(script[i].y + (script[i].y2 - script[i].y) * k / n);
        }
    }
#else
    (void)frame;
#endif
    if (kh & KEY_TOUCH) {
        if (kd & KEY_TOUCH) {
            int port_hud_drag_begin(int x, int y);
            down = 1, dx0 = t.px, dy0 = t.py, swiped = 0, vsteps = 0;
            log_drag = port_hud_drag_begin(t.px, t.py);
        }
        last_x = t.px;
        last_y = t.py;
        int mx = t.px - dx0, my = t.py - dy0;
        if (log_drag == 3) { /* (an options slider: its value follows the stylus; no tap, no swipe) */
            void port_hud_slide(int x);
            port_hud_slide(t.px);
        } else if (log_drag) { /* (the log scrolls with the stylus; moved, it is no tap) */
            void port_hud_drag(int dy);
            if (abs(my) >= 6) log_drag = 2;
            if (log_drag == 2) port_hud_drag(my);
        } else if (!swiped && mx < -48 && abs(my) < 32) { /* swipe left: back */
            swiped = 1;
            queued = PORT_PAD_CANCEL, nqueued = 1; /* (cancel: Circle, Cross in JP) */
        } else if (!swiped || vsteps) {
            int want = my / 24; /* swipe up/down: a step per 24 pixels */
            if (abs(mx) < 32 && want != vsteps) {
                swiped = 1;
                queued = want > vsteps ? PAD_DOWN : PAD_UP;
                nqueued += (unsigned)abs(want - vsteps);
                vsteps = want;
            }
        }
    } else if (down) {
        down = 0;
        /* a tap: on release, where it was; on the field screen's buttons (port/game/field_hud.c), their button */
        int port_hud_tap(int x, int y, int oy, unsigned *seq, int max);
        if (log_drag == 3) { void port_hud_slide_end(void); port_hud_slide_end(); }
        if (log_drag >= 2) swiped = 1; /* (a drag of the log or of a slider, not a tap) */
        log_drag = 0;
        int n = swiped ? 0 : port_hud_tap(last_x, last_y, ctr_ui_oy, seq, 16);
        if (n > 0) nseq = n, iseq = 0;
        else if (!n && !swiped) tap(last_x, last_y);
    }
    if (iseq < nseq && timer == 0) { /* (a sequence the bottom screen asked for: one press at a time; bits 24-31: frames
                                       * it is held longer) */
        held = seq[iseq] & 0xFFFFFF;
        timer = PRESS + (int)(seq[iseq++] >> 24) + SETTLE - 1;
        goal = 0;
        return held;
    }
    if (nqueued && timer == 0) {
        nqueued--;
        held = queued;
        timer = PRESS + SETTLE - 1;
        goal = 0;
        return held;
    }
    if (timer > 0) {
        timer--;
        return timer >= SETTLE ? held : 0;
    }
    if (!goal) { /* (the bottom screen may be steering the game's cursor toward something tapped) */
        unsigned port_hud_drive(void);
        unsigned b = port_hud_drive();
        if (!b) return 0;
        held = b;
        timer = PRESS + SETTLE - 1;
        return held;
    }
    held = step();
    if (ctr_ui_nhands) port_log("touch: hand %d,%d -> %04x\n", ctr_ui_hands[0][0], ctr_ui_hands[0][1], held);
    if (!held) return 0;
    timer = PRESS + SETTLE - 1;
    return held;
}

/* the stylus held now, and where (screen pixels): for buttons that act while held (battle_ui.c's RUN) */
int ctr_touch_held(int *x, int *y) {
    if (!down || swiped) return 0;
    *x = last_x, *y = last_y;
    return 1;
}
