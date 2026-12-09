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

/* the counter a unit's action sets: maxAtb * rank / 3, halved with Haste, doubled with Slow (both: neither) */
int32_t ctb_delay(int32_t maxAtb, int rank, int haste, int slow);

/* an action's rank (1 instant .. 6 heaviest; 3 normal): BtlCmd.cmdNo and subNo (the ability, or the item) */
int ctb_rank(int cmdNo, int subNo);

/* the next count turns from these counters, each unit's next one delay[i] after its last (out: unit indexes).
 * Returns how many were found. The slots are not changed. */
int ctb_forecast(const CtbSlot *s, int n, const int32_t *delay, int *out, int count);

/* what a unit's own turn takes off its status timers (docs/ctb.md §4, §16). FF9's timers lose maxAtb / 4 in one
 * gauge's fill, but a turn in play is longer than the fill (the menu, the queue, the actions: the timers run on
 * through them): measured under the ATB at a normal player's pace, statuses last 0.47 of the turns one fill a turn
 * gives, so a turn is two fills' worth (CTB_TURN_FILLS). Doom and Gradual Petrify keep one fill a turn: their count
 * is FFX's 5 at equal Speed and Spirit (the review's choice), not FF9's 2-3. */
#define CTB_TURN_FILLS 2
static inline int32_t ctb_fill_time(int32_t maxAtb) { return maxAtb / 4; }
static inline int32_t ctb_turn_time(int32_t maxAtb) { return CTB_TURN_FILLS * (maxAtb / 4); }
static inline int32_t ctb_doom_time(int32_t maxAtb) { return maxAtb / 4; }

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
