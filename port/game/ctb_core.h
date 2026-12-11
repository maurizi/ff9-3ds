/* Turn-based battles (FFX's CTB, docs/ctb.md): the scheduler's arithmetic, without the game (tests/ctb/ runs it on the
 * host). Time is counted in ATB points: a unit's counter is what its gauge still needed (maxAtb - atb). */
#ifndef CTB_CORE_H
#define CTB_CORE_H

#include <stdint.h>

#define CTB_UNITS 8 /* Battle.units */

typedef struct {
    int32_t counter; /* ATB points until its turn */
    uint8_t ready;   /* it takes turns now (not KO, Petrify, Stop, held by a script...) */
    uint8_t party;   /* ties: the party first, */
    uint8_t order;   /* then the lower of these (slot order) */
} CtbSlot;

/* the unit whose turn comes next among the ready ones (-1: none). Its counter is taken off every ready unit's. */
int ctb_pick(CtbSlot *s, int n);

/* The time an action takes to play, in ATB points (docs/ctb.md §3): under ATB a unit's gauge doesn't fill while its
 * action waits and plays, and everyone else's does, so a real turn is a gauge and an action. Measured in Prison Cage
 * 302 under ATB (the cage, Speed 49, 7 turns to Zidane's (23) and Steiner's (18) 4 each) and by the status
 * calibration (§16: a turn about two gauges at Speed 25). A Speed 49 enemy gets about 1.6 turns per Speed 23 unit's,
 * not FF9's raw 3.4. */
#define CTB_ACTION_TIME 4800
/* the counter a unit's action sets: (maxAtb + CTB_ACTION_TIME) * rank / 3, halved with Haste, doubled with Slow (both:
 * neither) */
int32_t ctb_delay(int32_t maxAtb, int rank, int haste, int slow);

/* an action's rank (1 instant .. 6 heaviest; 3 normal): BtlCmd.cmdNo and subNo (the ability, or the item) */
int ctb_rank(int cmdNo, int subNo);

/* the next count turns from these counters, each unit's next one delay[i] after its last (out: unit indexes).
 * Returns how many were found. The slots are not changed. */
int ctb_forecast(const CtbSlot *s, int n, const int32_t *delay, int *out, int count);

/* Statuses in turns (docs/ctb.md §4). FF9 counts a status's timer down by the gauge's step, so one gauge's fill takes
 * maxAtb / 4 off it (ctb_fill_time): a status lasts timer / fill of its unit's turns, from FF9's own timer (its scale,
 * the unit's Spirit and Speed). Here that is made a whole number when the status lands (ctb_turns: rounded, at least
 * one) and goes down by exactly one at the end of each of the unit's own turns. */
static inline int32_t ctb_fill_time(int32_t maxAtb) { return maxAtb / 4; }
/* the turns a timer of FF9's lasts, times the status's balance scale (bit: 16-31, BTL_STATUS_*) */
int ctb_turns(int32_t timer, int32_t maxAtb, int bit);
/* Poison, Venom and Regen once a turn: what FF9's ticks (max / 16 each, every tickScale * base of the timer) take or
 * give in one turn's fill, times the balance scale (bit 1 Venom, 16 Poison, 18 Regen); at least 1 */
int ctb_dot(int max, int32_t maxAtb, int tickScale, int base, int bit);
/* Regen at the start of every unit's turn (FFX's): the share of its per-turn amount (ctb_dot) that the time passed
 * since the last turn makes, in its own turn's time (turnTime: its rank-3 delay, Haste and Slow in). frac keeps the
 * rest, under half an HP either way (1/65536ths) for the next, so the total over a turn is the per-turn amount exactly. */
int ctb_regen_share(int perTurn, int32_t elapsed, int32_t turnTime, int32_t *frac);

/* Run's rolls of FF9's escape chance: as many as the L1+R1 hold would have made in a rank-1 delay at the normal
 * battle speed (one roll every hold + 1 vsyncs, the gauge filling atbSpeed a vsync: the release's own constants,
 * BTL_ATB_SPEED_NORMAL and BTLUI_ESCAPE_HOLD_FRAMES; the port runs every release's at 60 Hz, PAL_TV 0). At least one. */
int ctb_run_rolls(int32_t maxAtb, int atbSpeed, int holdFrames);

/* what the action highlighted in a menu would do (the Act List's preview, ctb.c port_ctb_forecast) */
enum { CTB_PV_NONE, CTB_PV_HASTE, CTB_PV_SLOW, CTB_PV_STOP };
typedef struct {
    int rank;          /* its rank (0: a normal turn's) */
    unsigned targets;  /* the units it aims at (BtlUnit.unitBit mask) */
    int effect;        /* CTB_PV_*: on those units' turns */
} CtbPreview;

#endif
