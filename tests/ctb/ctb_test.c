/* Turn-based battles: the scheduler's arithmetic (port/game/ctb_core.c; docs/ctb.md §3-§6). make test-ctb */
#include <stdio.h>
#include <stdlib.h>
#include "../../port/game/ctb_core.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static int32_t max_atb(int speed) { return (60 - speed) * 160; }

int main(void) {
    /* the smallest counter goes first, and is taken off everyone's */
    CtbSlot s[4] = {{500, 1, 1, 0}, {200, 1, 0, 0}, {300, 1, 1, 1}, {100, 0, 0, 1}};
    CHECK(ctb_pick(s, 4) == 1);
    CHECK(s[0].counter == 300 && s[1].counter == 0 && s[2].counter == 100);
    CHECK(s[3].counter == 100); /* (not ready: its counter waits) */
    /* ties: the party first, then slot order */
    CtbSlot t[3] = {{50, 1, 0, 0}, {50, 1, 1, 2}, {50, 1, 1, 1}};
    CHECK(ctb_pick(t, 3) == 2);
    t[2].counter = 999;
    CHECK(ctb_pick(t, 3) == 1);
    CHECK(ctb_pick(t, 0) == -1);
    CtbSlot none[1] = {{5, 0, 1, 0}};
    CHECK(ctb_pick(none, 1) == -1);

    /* delays: rank 3 is one gauge and an action's time (4800); Haste halves, Slow doubles, both cancel */
    CHECK(ctb_delay(max_atb(30), 3, 0, 0) == 9600);
    CHECK(ctb_delay(max_atb(30), 1, 0, 0) == 3200);
    CHECK(ctb_delay(max_atb(30), 6, 0, 0) == 19200);
    CHECK(ctb_delay(max_atb(30), 3, 1, 0) == 4800);
    CHECK(ctb_delay(max_atb(30), 3, 0, 1) == 19200);
    CHECK(ctb_delay(max_atb(30), 3, 1, 1) == 9600);

    /* a Speed 40 unit against a Speed 20 one: 8000 vs 11200 points a turn, as FF9 plays them (a gauge and an action),
     * not the gauges' two to one */
    CtbSlot r[2] = {{0, 1, 1, 0}, {0, 1, 0, 0}};
    int32_t d[2] = {ctb_delay(max_atb(40), 3, 0, 0), ctb_delay(max_atb(20), 3, 0, 0)};
    r[0].counter = d[0], r[1].counter = d[1];
    int out[60], n = ctb_forecast(r, 2, d, out, 60), a = 0;
    CHECK(n == 60);
    for (int i = 0; i < n; i++) a += out[i] == 0;
    CHECK(a == 35); /* (11200 vs 8000 points: 1.4 to one) */
    /* Prison Cage 302 (Speed 49) against Zidane (23): about 1.6 turns to his one, as under ATB (7 to 4) */
    {
        CtbSlot q[2] = {{0, 1, 1, 0}, {0, 1, 0, 1}};
        int32_t e[2] = {ctb_delay(max_atb(23), 3, 0, 0), ctb_delay(max_atb(49), 3, 0, 0)};
        q[0].counter = e[0], q[1].counter = e[1];
        int o[52], z = 0, cnt = ctb_forecast(q, 2, e, o, 52);
        for (int i = 0; i < cnt; i++) z += o[i] == 0;
        CHECK(z == 20); /* (52 turns: 20 his, 32 the cage's) */
    }
    CHECK(r[0].counter == d[0]); /* (the forecast leaves the slots alone) */

    /* ranks (§5) */
    CHECK(ctb_rank(0x01, 0xB0) == 3); /* Attack */
    CHECK(ctb_rank(0x0E, 0xEC) == 2); /* Item (subNo is the item) */
    CHECK(ctb_rank(0x07, 0xB6) == 1); /* Change */
    CHECK(ctb_rank(0x04, 0xB3) == 2); /* Defend */
    CHECK(ctb_rank(0x16, 0x2F) == 5); /* Flare */
    CHECK(ctb_rank(0x11, 0x0D) == 4); /* Haste */
    CHECK(ctb_rank(0x1A, 0x73) == 6); /* Solution 9 */
    CHECK(ctb_rank(0x17, 0x1B) == 3); /* Dbl Blk: two Firagas, one normal turn */
    CHECK(ctb_rank(0x2F, 0x05) == 3); /* an enemy's */
    CHECK(ctb_rank(0x19, 0x65) == 2); /* Skill: Flee */

    /* statuses in whole turns (§4): FF9's timer by one fill a turn, rounded. Doom (scale 25, (60 - Spr) * 8) is
     * exactly 5 at Speed = Spirit, whatever both are; other stats give other whole numbers */
    for (int sp = 10; sp <= 50; sp += 5) CHECK(ctb_turns((60 - sp) * 8 * 25, max_atb(sp), 27) == 5);
    CHECK(ctb_turns((60 - 15) * 8 * 25, max_atb(25), 27) == 6);  /* (Spirit 15, Speed 25: 6.4) */
    CHECK(ctb_turns((60 - 35) * 8 * 25, max_atb(25), 27) == 4);  /* (Spirit 35: 3.6) */
    CHECK(ctb_turns(25 * 8 * 40, max_atb(25), 19) == 6);         /* (Haste, Spirit 25: 5.7) */
    CHECK(ctb_turns(1, max_atb(25), 21) == 1);                   /* (never none) */
    /* Poison once a turn: FF9's ticks of maxHP / 16 (every 10 * Spirit * 4 of the timer) in a fill: 8.75% at 25/25 */
    CHECK(ctb_dot(1600, max_atb(25), 10, 25 * 4, 16) == 140);
    CHECK(ctb_dot(1600, max_atb(25), 10, (60 - 25) * 4, 18) == 100); /* (Regen at 25/25: one tick, 1/16) */
    CHECK(ctb_dot(0, max_atb(25), 10, 100, 16) == 0);
    CHECK(ctb_dot(5, max_atb(25), 10, 100, 16) == 1);            /* (at least 1) */
    /* Regen at every turn's start, its per-turn amount shared out by the time passed: a turn's worth of time in
     * uneven pieces gives exactly the per-turn amount, the fractions carried */
    {
        int32_t frac = 0;
        int32_t d = ctb_delay(max_atb(25), 3, 0, 0), parts[] = {d / 7, d / 3, d / 5, 0}, sum = 0, got = 0;
        parts[3] = d - parts[0] - parts[1] - parts[2];
        for (int k = 0; k < 4; k++) got += ctb_regen_share(100, parts[k], d, &frac), sum += parts[k];
        CHECK(sum == d && got == 100);
        frac = 0, got = 0;
        for (int k = 0; k < 10; k++) got += ctb_regen_share(100, d, d, &frac);
        CHECK(got == 1000);
        frac = 0;
        CHECK(ctb_regen_share(100, d, d / 2, &frac) == 200);      /* (Haste: its turn half the time, twice the rate) */
        CHECK(ctb_regen_share(100, 0, d, &frac) == 0);
        CHECK(ctb_regen_share(0, d, d, &frac) == 0);
    }
    /* Run: about three of FF9's rolls at Speed 25, never none */
    CHECK(ctb_run_rolls(max_atb(25), 10, 0x3D) == 3);
    CHECK(ctb_run_rolls(1, 10, 0x3D) == 1);
    CHECK(ctb_run_rolls(max_atb(25), 0, 0) == 1);

    if (fails) return 1;
    printf("ctb: ok\n");
    return 0;
}
