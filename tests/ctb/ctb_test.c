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

    /* delays: rank 3 is one gauge; Haste halves, Slow doubles, both cancel */
    CHECK(ctb_delay(max_atb(30), 3, 0, 0) == 4800);
    CHECK(ctb_delay(max_atb(30), 1, 0, 0) == 1600);
    CHECK(ctb_delay(max_atb(30), 6, 0, 0) == 9600);
    CHECK(ctb_delay(max_atb(30), 3, 1, 0) == 2400);
    CHECK(ctb_delay(max_atb(30), 3, 0, 1) == 9600);
    CHECK(ctb_delay(max_atb(30), 3, 1, 1) == 4800);

    /* a Speed 40 unit acts twice per a Speed 20 unit's turn and a half: speeds keep FF9's ratio */
    CtbSlot r[2] = {{0, 1, 1, 0}, {0, 1, 0, 0}};
    int32_t d[2] = {ctb_delay(max_atb(40), 3, 0, 0), ctb_delay(max_atb(20), 3, 0, 0)};
    r[0].counter = d[0], r[1].counter = d[1];
    int out[60], n = ctb_forecast(r, 2, d, out, 60), a = 0;
    CHECK(n == 60);
    for (int i = 0; i < n; i++) a += out[i] == 0;
    CHECK(a == 40); /* (6400 vs 3200 points: two to one) */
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

    /* statuses in turns (§4): Doom at Speed = Spirit is 5 turns: FF9's timer (60 - Spr) * 8 * 25 by maxAtb / 4 */
    for (int sp = 10; sp <= 50; sp += 5) {
        int32_t timer = (60 - sp) * 8 * 25 - 1, q = ctb_doom_time(max_atb(sp)), turns = 0; /* (- 1: ctb.c's landing) */
        while (timer >= 0) timer -= q, turns++;
        CHECK(turns == 5);
    }
    /* other statuses: two fills a turn (the calibration): Poison at Speed = Spirit = 25 lasts 3 turns, not 6 */
    {
        int32_t timer = (60 - 25) * 8 * 30 - 1, q = ctb_turn_time(max_atb(25)), turns = 0;
        while (timer >= 0) timer -= q, turns++;
        CHECK(turns == 3);
    }
    /* Run: about three of FF9's rolls at Speed 25, never none */
    CHECK(ctb_run_rolls(max_atb(25), 10, 0x3D) == 3);
    CHECK(ctb_run_rolls(1, 10, 0x3D) == 1);
    CHECK(ctb_run_rolls(max_atb(25), 0, 0) == 1);

    if (fails) return 1;
    printf("ctb: ok\n");
    return 0;
}
