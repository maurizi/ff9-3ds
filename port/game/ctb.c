/* Turn-based battles: FFX's CTB in place of FF9's Active Time Battle, with the options' BATTLES at TURNS (SET_CTB,
 * read when a battle starts). Design: docs/ctb.md. The arithmetic is ctb_core.c's; this is the game's side.
 *
 * The game's own steps give each turn: a party member's turn queues its menu (btlui_queueMenuUnit) as a full gauge
 * does, an enemy's fires its turn script (BTL_CMD_ENEMY_TURN). Nothing fills: btlui_updateMenu calls port_ctb_update
 * in place of btl_updateAtb (config/patches.txt), which waits until the turn and everything it set off (counters,
 * reactions, KO and Trance sequences) are over, sets the unit's next counter from its action's rank and counts its
 * statuses down by one turn, then gives the next turn. The unit-status update's timed block is off
 * (o0b_btl_isAtbRunning below), as these count in turns. Unit ATB values are kept as the gauge points the counter
 * stands for (a rank-3 turn a whole gauge), for anything that reads them; a value the game or a script wrote is read back as a counter (docs/ctb.md §8). */
#define M2CTX
#include "ovl_0b.h"
#include "port_settings.h"
#include "ctb_core.h"
#include <stdlib.h>

void port_log(const char *fmt, ...);

/* the game's, as linked (overlay names) */
u8 o0b_btl_isAtbRunning_game(void);
void o0b_btl_updateUnitStatus_game(BtlUnit *unit);
void o0b_btlui_init_game(void);
void o0b_btl_autoAttack(BtlUnit *unit);
void o0b_btlui_queueMenuUnit(BtlUnit *unit);
void o0b_btl_queueAutoCmd(BtlUnit *unit, s32 cmdNo, s32 subNo, s32 targets);
void o0b_btl_initDotTimer(BtlUnit *unit, s32 bitNo);
void o0b_btl_tickPoison(BtlUnit *unit);
void o0b_btl_tickVenomMp(BtlUnit *unit);
void o0b_btl_tickRegen(BtlUnit *unit);
void o0b_btl_spawnTickPopups(BtlUnit *unit);
void o0b_btl_spawnPopups(BtlUnit *unit);
void o0b_btl_killUnit(BtlUnit *unit);
s32 o0b_btl_hasEnemyFlag(BtlUnit *unit, s32 flag);
u8 o0b_btl_isCmdPending(BtlCmd *cmd);
u32 o0b_btl_addStatus(BtlUnit *unit, u32 status);
s32 o0b_btl_removeStatus(BtlUnit *unit, u32 status);
void o0b_btl_setCmd(BtlCmd *cmd, u32 cmdNo, s32 subNo, s32 targets, s32 targeting);
u16 o0b_btl_getUnitsWithStatus(u32, s32);
void o0b_btl_calcCmd(BtlUnit *, BtlUnit *, BtlCmd *, s32);
void o0b_btl_showMessage(u32, ...);
void o0b_btlui_closeMenu(void);

static int calib_started; static BtlCmd *calib_cmd; /* (the calibration's, below) */
static int eid_turns = -1; /* trance Dagger's eidolon: her turns until it comes again (-1: not counted yet) */
int port_ctb_on; /* this battle is turn-based (read by the patched btlui_updateMenu) */

#define CTB_RUN 0x100 /* (Run's rank: not one of the game's commands) */
#define NO_TURN (BTL_STATUS_KO | BTL_STATUS_PETRIFY | BTL_STATUS_STOP)
#define LOST_TURN (BTL_STATUS_VENOM | BTL_STATUS_SLEEP | BTL_STATUS_FREEZE)
#define STUCK_VSYNCS 600 /* an enemy turn that queues nothing for this long ends (a script that never chose) */

static struct {
    BtlUnit *unit;  /* the unit these are for (NULL: not seen yet) */
    int32_t counter;
    u32 status;     /* its statuses when last looked at */
    s16 mirror;     /* the ATB value last written for it (or last seen, for the unit whose turn it is) */
    int32_t pending; /* a script's fill held back until a party turn ends (-1: none), §8's cadence */
    u8 turned;      /* it has had a turn this battle */
    u8 party_since; /* party turns ended since its last turn began */
    u8 zeros;       /* script writes of 0 seen in a row (2 within HOLD_VSYNCS: held, no turns) */
    u8 air;         /* Jump: her airborne turns left (whole turns from FF9's jump timer) */
    long zero_at;   /* the vsync of the last of them */
    int32_t regen_t;     /* Regen: the time passed since the last turn began (counter points) */
    int32_t regen_frac; /* and the fraction of an HP it carries (ctb_regen_share) */
    s16 timers[16];      /* its status timers as CTB last left them (in turns): another value is FF9's, just set */
} st[CTB_UNITS];

static BtlUnit *cur;   /* the unit whose turn it is */
static int cur_rank;   /* the rank of what it did (0: nothing yet) */
static int cur_air;    /* the turn is a Jump's landing: no status turn */
static int cur_wait;   /* vsyncs the turn has waited with nothing queued */
static int in_status;  /* inside the unit-status update: its timed block is off */
static int run_req;    /* the RUN button (battle_ui.c) or L1 + R1 asked for Run */
static int started;    /* the first turn's counters are set */
static int cur_write;  /* a script's write to the turn's own unit during its turn (-1: none): applied at its end */
static long vsync_no;  /* port_ctb_update calls */
static BtlUnit *predicted; /* the Act List's next turn when the last one ended (the self-check, FF9_CTB_LOG) */
static int disturbed;  /* something the list can't foresee changed since (a script's write, a status, a KO) */
#define HOLD_VSYNCS 12  /* (battle scripts run each 4th vsync: a 0 written again within 3 of their frames is a hold) */

static int log_on(void) { /* (FF9_CTB_LOG: each turn in the log, for tests) */
    static int v = -1;
    if (v < 0) v = getenv("FF9_CTB_LOG") != NULL;
    return v;
}

static Battle *battle(void) { return g_gameState->gameData->ctx.battle; }
static int idx(BtlUnit *u) { return (int)(u - battle()->units); }
static int32_t max_atb(BtlUnit *u) { return u->max->maxAtb > 0 ? u->max->maxAtb : 1; }
/* FF9's gauge points still to fill (0..maxAtb) as a counter: a whole gauge is a rank-3 turn, the action's time with it
 * (CTB_ACTION_TIME), so a script's half gauge is half a turn and an empty one a whole */
static int32_t scaled(int32_t m, int32_t points) { return points <= 1 ? points : (int32_t)((int64_t)points * ctb_delay(m, 3, 0, 0) / m); }

/* ---- battle start: the option is taken for the battle (btlui_init runs once a battle, btl_main) ---- */
void o0b_btlui_init(void) {
    o0b_btlui_init_game();
    port_ctb_on = port_setting_get(SET_CTB) != 0;
    for (int i = 0; i < CTB_UNITS; i++) st[i].unit = NULL;
    cur = NULL;
    run_req = 0;
    started = 0;
    calib_started = 0, calib_cmd = NULL, eid_turns = -1;
}

/* ---- the game's ATB gate: with turns it is the battle's own switch (scripted scenes stop it), not the menu's
 * Wait mode; and off inside the unit-status update, whose timers count in turns here ---- */
u8 o0b_btl_isAtbRunning(void) {
    if (!port_ctb_on) return o0b_btl_isAtbRunning_game();
    return in_status ? 0 : g_btluiState.atbOn;
}

void o0b_btl_updateUnitStatus(BtlUnit *unit) {
    in_status = port_ctb_on;
    o0b_btl_updateUnitStatus_game(unit);
    in_status = 0;
}

/* the side a preemptive strike or back attack caught (btlui_getFrozenSide's: the BTL_UNIT_PARTY value), or 2 */
static int surprised(void) {
    s32 a = g_btlUi->ambush;
    return a == 0 ? 1 : a == 1 ? 0 : 2;
}

/* (FF9_CTB_ADD="UNIT:MASK,...": statuses added through the game's btl_addStatus as combat starts, for tests) */
static void test_statuses(void) {
    const char *t = getenv("FF9_CTB_TIMER"); /* (FF9_CTB_TIMER=SECONDS: the countdown started, for tests) */
    if (t) g_clock.timer.enabled = g_clock.timer.running = 1, g_clock.timer.remaining = g_clock.timer.initial = atoi(t) * 60;
    const char *e = getenv("FF9_CTB_ADD");
    while (e && *e) {
        char *end;
        long i = strtol(e, &end, 10);
        if (*end != ':') break;
        unsigned long mask = strtoul(end + 1, &end, 16);
        for (BtlUnit *u = battle()->unitList; u; u = u->next)
            if (idx(u) == i)
                for (int k = 0; k < 32; k++)
                    if (mask >> k & 1) o0b_btl_addStatus(u, 1u << k);
        e = *end == ',' ? end + 1 : end;
        if (!*end) break;
    }
}

/* a script's (or the game's) write of an ATB value, read as a counter (docs/ctb.md §8): maxAtb - value. 0 empties:
 * a full rank-3 wait, and written again and again it holds the unit (no turns). A fill (max or max - 1: act next)
 * of an enemy that has had a turn since the last party turn ended waits for the next one to end: an enemy re-filled
 * every frame (Hades, Tonberry, Ozma's re-arm, the last Garuda...) acts once after each party turn, not every turn. */
static void written(int i, BtlUnit *u, int32_t v) {
    disturbed = 1;
    int32_t m = max_atb(u), c = v >= m ? 0 : v <= 0 ? m : m - v;
    c = scaled(m, c);
    if (v <= 0) {
        st[i].zeros = vsync_no - st[i].zero_at <= HOLD_VSYNCS ? (u8)(st[i].zeros < 2 ? st[i].zeros + 1 : 2) : 1;
        st[i].zero_at = vsync_no;
        st[i].pending = -1;
        st[i].counter = c;
        return;
    }
    st[i].zeros = 0;
    if (c <= 1 && !(u->flags & BTL_UNIT_PARTY) && st[i].turned && !st[i].party_since) {
        st[i].pending = c;
        return;
    }
    st[i].pending = -1;
    st[i].counter = c;
}

static int held(int i) { return st[i].zeros >= 2 && vsync_no - st[i].zero_at <= HOLD_VSYNCS; }

/* a party turn has ended: the held-back fills are given */
static void party_turn_ended(void) {
    for (int i = 0; i < CTB_UNITS; i++) {
        if (!st[i].unit) continue;
        if (st[i].party_since < 255) st[i].party_since++;
        if (st[i].pending >= 0) {
            if (st[i].pending < st[i].counter) st[i].counter = st[i].pending;
            st[i].pending = -1;
        }
    }
}

/* ---- the units' state: new units, and what the game or a script changed since the last look ---- */
static void sync(void) {
    Battle *b = battle();
    for (BtlUnit *u = b->unitList; u; u = u->next) {
        int i = idx(u);
        if (i < 0 || i >= CTB_UNITS) continue;
        int32_t m = max_atb(u);
        if (st[i].unit != u) { /* (FF9's starting gauge, as btl_init rolled it; a surprised side waits a full turn) */
            st[i].unit = u;
            st[i].counter = scaled(m, u->atb >= m ? 0 : m - u->atb);
            if (!started && (int)(u->flags & BTL_UNIT_PARTY) == surprised()) st[i].counter = ctb_delay(m, 3, 0, 0);
            st[i].status = u->status;
            st[i].mirror = u->atb;
            st[i].pending = -1, st[i].turned = 0, st[i].party_since = 0, st[i].zeros = 0;
            st[i].regen_t = 0, st[i].regen_frac = 0;
            for (int k = 0; k < 16; k++) st[i].timers[k] = INT16_MIN; /* (any timed status it came with: FF9's timer) */
            if (log_on())
                port_log("ctb: unit %d enters: flags %08x (targetable %d hidden %d atb active %d) atbSpeed %d hp %d status %08x\n", i,
                         (unsigned)u->flags, (u->flags & BTL_UNIT_TARGETABLE) != 0, (u->flags & BTL_UNIT_HIDDEN) != 0,
                         (u->flags >> BTL_UNIT_ATB_ACTIVE_BIT) & 1, u->atbSpeed, u->hp, (unsigned)u->status);
            continue;
        }
        u32 was = st[i].status, now = u->status, added = now & ~was;
        if ((was ^ now) & (NO_TURN | LOST_TURN | BTL_STATUS_HASTE | BTL_STATUS_SLOW | BTL_STATUS_JUMP)) disturbed = 1;
        if ((was & BTL_STATUS_KO) && !(now & BTL_STATUS_KO)) st[i].counter = ctb_delay(m, 3, 0, 0); /* (revived: a normal turn's wait) */
        if (added & BTL_STATUS_SLOW) st[i].counter *= 2;                        /* (FFX: Slow doubles the wait) */
        if (added & BTL_STATUS_HASTE) st[i].counter /= 2;                       /* (FFX: Haste halves it) */
        /* (a timed status lands: FF9's timer for it made its whole number of turns, kept as turns - 1 in the timer, so
         * it ends at the end of its last turn (the timer below 0) and the Doom/Gradual Petrify number, timer * 10 /
         * countdownStep + 1, shows the turns left. Cast again on a unit that has it, btl_addStatus sets FF9's timer
         * afresh without a new status bit: a timer CTB didn't leave there is that, made turns the same way) */
        for (int k = 0; k < 16; k++) {
            u32 bit = BTL_STATUS_POISON << k;
            if (bit == BTL_STATUS_JUMP) {
                if (added & bit) {
                    int n = ctb_turns(u->statusTimers[k], m, 16 + k);
                    if (log_on()) port_log("ctb: unit %d status bit %d lands: %d turns\n", i, 16 + k, n);
                    st[i].air = (u8)(n > 255 ? 255 : n);
                }
                continue;
            }
            if (!(now & bit & BTL_STATUS_TIMED)) continue;
            if (!(added & bit) && u->statusTimers[k] == st[i].timers[k]) continue;
            int n = ctb_turns(u->statusTimers[k], m, 16 + k);
            if (log_on()) port_log("ctb: unit %d status bit %d %s: %d turns\n", i, 16 + k, added & bit ? "lands" : "cast again", n);
            st[i].timers[k] = u->statusTimers[k] = (s16)(n - 1);
        }
        if (now & (BTL_STATUS_DOOM | BTL_STATUS_GRADUAL_PETRIFY)) u->countdownStep = 10;
        st[i].status = now;
        if (u->atb == st[i].mirror) continue;
        if (u == cur) { /* (the turn's own unit: kept for the turn's end; the game's own empty when it acts is not one) */
            cur_write = u->atb > 0 ? u->atb : -1;
            st[i].mirror = u->atb;
        } else written(i, u, u->atb);
    }
    if (!started) test_statuses();
    started = 1;
}

static void mirror(void) {
    for (BtlUnit *u = battle()->unitList; u; u = u->next) {
        int i = idx(u);
        if (i < 0 || i >= CTB_UNITS || st[i].unit != u) continue;
        if (u != cur) {
            int32_t m = max_atb(u), v = m - (int32_t)((int64_t)st[i].counter * m / ctb_delay(m, 3, 0, 0)); /* (in gauge points) */
            u->atb = (s16)(v < 1 ? 1 : v); /* (never 0: a script's 0 must show as a write) */
        }
        st[i].mirror = u->atb;
    }
}

static int airborne(BtlUnit *u) { return (u->status & BTL_STATUS_JUMP) != 0; }

/* whether a unit takes turns now (its counter runs) */
static int can_turn(BtlUnit *u) {
    if (u->hp == 0 || (u->status & NO_TURN) || u->atbSpeed <= 0) return 0; /* (model parts never fill) */
    if (airborne(u)) return 1; /* (Freya in the air: her landing is her turn) */
    if (u->cmdIssued || u->inMenuQueue) return 0;
    return (u->flags >> BTL_UNIT_ATB_ACTIVE_BIT) & 1;
}

/* a command the queue would run (processCmdQueue skips those of petrified, stopped... casters) */
static int queue_busy(Battle *b) {
    for (BtlCmd *c = b->cmdQueue.next; c; c = c->next) {
        BtlUnit *w = c->caster;
        if (c->cmdNo < BTL_CMD_KO && c->cmdNo != BTL_CMD_ESCAPE && c->cmdNo != BTL_CMD_REBIRTH_FLAME && w &&
            (w->status & (BTL_STATUS_PETRIFY | BTL_STATUS_VENOM | BTL_STATUS_STOP | BTL_STATUS_FREEZE)))
            continue;
        if (c->cmdNo == BTL_CMD_TRANCE_EIDOLON && w && (w->status & BTL_STATUS_KO)) continue;
        return 1;
    }
    return 0;
}

static int busy(Battle *b) {
    return b->curCmd != NULL || queue_busy(b) || g_btlUi->menuState != BTLUI_MENU_NONE || g_btlUi->queueCount;
}

BtlUnit *port_ctb_current(void) { return port_ctb_on ? cur : NULL; }

/* ---- the Act List (ctb_hud.c): the coming turns from the counters, every unit's next one a rank-3 delay after its
 * last; the unit whose turn it is first, its next turn after the action highlighted in its menu (pv: that action's
 * rank, and what it does to its targets' turns). out gets up to n units; *self (if given) the index of the current
 * unit's next turn, -1 if not in the list. ---- */
int port_ctb_forecast(BtlUnit **out, int n, const CtbPreview *pv, int *self) {
    Battle *b = battle();
    if (self) *self = -1;
    if (!port_ctb_on || !started || b->phase != BTL_PHASE_COMBAT || n <= 0) return 0;
    CtbSlot s[CTB_UNITS] = {0};
    int32_t d[CTB_UNITS] = {0};
    for (BtlUnit *u = b->unitList; u; u = u->next) {
        int i = idx(u);
        if (i < 0 || i >= CTB_UNITS || st[i].unit != u) continue;
        int haste = (u->status & BTL_STATUS_HASTE) != 0, slow = (u->status & BTL_STATUS_SLOW) != 0;
        int ready = u == cur || (can_turn(u) && !held(i));
        int32_t c = st[i].counter, m = max_atb(u);
        if (cur && (cur->flags & BTL_UNIT_PARTY) && st[i].pending >= 0 && st[i].pending < c) c = st[i].pending;
        if (pv && (pv->targets & u->unitBit)) {
            if (pv->effect == CTB_PV_HASTE) haste = 1;
            else if (pv->effect == CTB_PV_SLOW && !slow) slow = 1, c *= 2;
            else if (pv->effect == CTB_PV_STOP) ready = 0;
        }
        d[i] = ctb_delay(m, 3, haste, slow);
        if (u == cur) c = ctb_delay(m, pv && pv->rank ? pv->rank : cur_rank && cur_rank != CTB_RUN ? cur_rank : 3, haste, slow);
        s[i] = (CtbSlot){c, (uint8_t)ready, (uint8_t)(u->flags & BTL_UNIT_PARTY), (uint8_t)i};
    }
    int k = 0, order[16];
    if (cur) out[k++] = cur;
    if (n - k > 16) n = 16 + k;
    int got = ctb_forecast(s, CTB_UNITS, d, order, n - k);
    for (int j = 0; j < got; j++) {
        BtlUnit *u = st[order[j]].unit;
        if (self && *self < 0 && cur && u == cur) *self = k;
        out[k++] = u;
    }
    return k;
}

/* the scheduler's state in the log, every unit's (the Act List's self-check, ctb_hud.c: any build, sdmc:/3ds/ff9/log.txt) */
void port_ctb_dump(void) {
    Battle *b = battle();
    port_log("ctb: state at vsync %ld: cur %d rank %d wait %d write %d\n", vsync_no, cur ? idx(cur) : -1, cur_rank, cur_wait, cur_write);
    for (BtlUnit *u = b->unitList; u; u = u->next) {
        int i = idx(u);
        if (i < 0 || i >= CTB_UNITS || st[i].unit != u) continue;
        port_log("ctb:  unit %d flags %08x status %08x hp %d maxAtb %d counter %d pending %d ready %d held %d zeros %d "
                 "cmdIssued %d menuQueue %d party_since %d\n", i, (unsigned)u->flags, (unsigned)u->status, u->hp,
                 (int)max_atb(u), (int)st[i].counter, (int)st[i].pending, can_turn(u), held(i), st[i].zeros,
                 u->cmdIssued, u->inMenuQueue, st[i].party_since);
    }
}

/* ---- the end of a unit's own turn: its statuses lose one turn (FF9's timers less maxAtb / 4, §4) ---- */
/* Poison and Venom at the end of the unit's turn: once a turn, what FF9's ticks would in a turn's fill at its stats
 * (ctb_dot; btl_tickPoison / btl_tickVenomMp / btl_tickRegen's effects, with that amount). Regen as FFX's: at the
 * start of every unit's turn, that per-turn amount's share for the time passed (ctb_regen_share) */
static int dot_amount(BtlUnit *u, int bit, int max) {
    int base = bit == BTL_STATUS_REGEN_BIT ? (60 - u->spirit) * 4 : u->spirit * 4; /* (btl_initDotTimer's) */
    return ctb_dot(max, max_atb(u), battle()->statusInfo[bit].tickScale, base, bit);
}
static void poison_turn(BtlUnit *u, int venom) {
    if (u->status & BTL_STATUS_PETRIFY) return;
    int dmg = dot_amount(u, venom ? BTL_STATUS_VENOM_BIT : BTL_STATUS_POISON_BIT, u->max->maxHp);
    if (dmg < u->hp) u->hp = (u16)(u->hp - dmg);
    else o0b_btl_killUnit(u);
    u->tickDamage = (s16)dmg;
    u->tickFlags |= BTL_TICK_POISON;
    if (venom) {
        int md = dot_amount(u, BTL_STATUS_VENOM_BIT, u->max->maxMp);
        u->mp = (s16)(md < u->mp ? u->mp - md : 0);
        u->tickMpDamage = (s16)md;
        u->tickFlags |= BTL_TICK_VENOM_MP;
    }
    if (log_on()) port_log("ctb: unit %d %s -%d hp\n", idx(u), venom ? "venom" : "poison", dmg);
    o0b_btl_spawnTickPopups(u);
}
static void regen_all(void) {
    for (BtlUnit *u = battle()->unitList; u; u = u->next) {
        int i = idx(u);
        if (i < 0 || i >= CTB_UNITS || st[i].unit != u) continue;
        int32_t t = st[i].regen_t;
        st[i].regen_t = 0;
        if (u->hp == 0 || (u->status & (BTL_STATUS_PETRIFY | BTL_STATUS_KO | BTL_STATUS_STOP)) || airborne(u) ||
            !((u->status | u->autoStatus) & BTL_STATUS_REGEN)) {
            st[i].regen_frac = 0; /* (time without Regen counts for nothing) */
            continue;
        }
        int per = dot_amount(u, BTL_STATUS_REGEN_BIT, u->max->maxHp);
        int32_t turn = ctb_delay(max_atb(u), 3, (u->status & BTL_STATUS_HASTE) != 0, (u->status & BTL_STATUS_SLOW) != 0);
        int amount = ctb_regen_share(per, t, turn, &st[i].regen_frac);
        if (amount <= 0) continue;
        if ((u->status & BTL_STATUS_ZOMBIE) || o0b_btl_hasEnemyFlag(u, BTL_ENEMY_UNDEAD)) { /* (it hurts the undead) */
            u->tickFlags |= BTL_TICK_REGEN_HURTS;
            if (amount < u->hp) u->hp = (u16)(u->hp - amount);
            else o0b_btl_killUnit(u);
        } else u->hp = (u16)(u->hp + amount < u->max->maxHp ? u->hp + amount : u->max->maxHp);
        u->tickHeal = (s16)amount;
        u->tickFlags |= BTL_TICK_REGEN;
        if (log_on()) port_log("ctb: unit %d regen +%d hp (%d of %d a turn)\n", i, amount, (int)t, (int)turn);
        o0b_btl_spawnTickPopups(u);
    }
}

static void status_turn(BtlUnit *u) {
    Battle *b = battle();
    if (u->status & BTL_STATUS_VENOM) poison_turn(u, 1);
    else if (u->status & BTL_STATUS_POISON) poison_turn(u, 0);
    /* trance Dagger's eidolon follow-up: FF9's timer for it made her whole turns; it comes at the end of the last */
    if ((u->status & BTL_STATUS_TRANCE) && BTL_UNIT_INDEX(u->flags) == CHR_DAGGER && (b->cmdFlags & BTL_CMDF_EIDOLON_TIMER) &&
        !(b->cmdFlags & BTL_CMDF_EIDOLON_QUEUED)) {
        if (eid_turns < 0) eid_turns = ctb_turns(b->eidolonTimer, max_atb(u), -1);
        if (--eid_turns <= 0) {
            o0b_btl_setCmd(u->delayedCmd, BTL_CMD_TRANCE_EIDOLON, b->eidolonAbility, o0b_btl_getUnitsWithStatus(1, 0), 8);
            b->cmdFlags |= BTL_CMDF_EIDOLON_QUEUED;
            eid_turns = -1; /* (counted again from the timer btl_finishCmd sets after it) */
        }
    }
    /* the timed statuses: one turn less each (their timers hold turns - 1: landing, in sync) */
    for (int i = 0; i < 16; i++) {
        u32 bit = BTL_STATUS_POISON << i;
        if (!(u->status & bit & BTL_STATUS_TIMED) || bit == BTL_STATUS_JUMP) continue;
        int k = idx(u);
        if (k >= 0 && k < CTB_UNITS) st[k].timers[i] = (s16)(u->statusTimers[i] - 1);
        if (--u->statusTimers[i] >= 0) continue;
        if (bit == BTL_STATUS_GRADUAL_PETRIFY) {
            if (!o0b_btl_isCmdPending(u->koCmd) && o0b_btl_addStatus(u, BTL_STATUS_PETRIFY) != 2) {
                o0b_btl_removeStatus(u, BTL_STATUS_GRADUAL_PETRIFY);
                u->popupFlags |= BTL_POPUP_MISS;
                o0b_btl_spawnPopups(u);
            }
        } else if (bit == BTL_STATUS_DOOM) {
            o0b_btl_addStatus(u, BTL_STATUS_KO);
            o0b_btl_spawnPopups(u);
        } else o0b_btl_removeStatus(u, bit);
    }
}

static void end_turn(BtlUnit *u, int rank) {
    int i = idx(u);
    if (!cur_air && u->hp != 0 && !(u->status & (BTL_STATUS_KO | BTL_STATUS_PETRIFY))) status_turn(u);
    if (log_on()) port_log("ctb: end unit %d rank %d%s hp %d status %08x doom %d left\n", i, rank ? rank : 3, cur_air ? " (airborne)" : "",
                           u->hp, (unsigned)u->status, u->statusTimers[BTL_STATUS_DOOM_BIT - 16] + 1);
    cur = NULL;
    if (i >= 0 && i < CTB_UNITS) {
        st[i].counter = ctb_delay(max_atb(u), rank ? rank : 3, (u->status & BTL_STATUS_HASTE) != 0, (u->status & BTL_STATUS_SLOW) != 0);
        if (cur_write > 0) written(i, u, cur_write); /* (a script set its next turn during this one: Ozma, Kraken) */
        st[i].mirror = u->atb;
    }
    cur_write = -1;
    if (u->flags & BTL_UNIT_PARTY) party_turn_ended();
    BtlUnit *next[1];
    predicted = port_ctb_forecast(next, 1, NULL, NULL) ? next[0] : NULL, disturbed = 0;
}

/* ---- Run (rank 1): FF9's escape rolls, as many as holding L1 + R1 for that long makes (docs/ctb.md §6) ---- */
void port_ctb_run(void) { run_req = 1; }

static void try_run(Battle *b) {
    run_req = 0;
    if (log_on()) port_log("ctb: run asked: menu %d cmdUnit %d escape %x scene %x\n", g_btlUi->menuState,
                           g_btlUi->cmdUnit == cur, b->cmdFlags & BTL_CMDF_ESCAPE, (unsigned)b->scene.flags);
    if (!cur || !(cur->flags & BTL_UNIT_PARTY) || g_btlUi->menuState != BTLUI_MENU_CMD || g_btlUi->cmdUnit != cur) return;
    if (b->cmdFlags & BTL_CMDF_ESCAPE) return;
    if (!(b->scene.flags & BTL_SCENE_CAN_ESCAPE)) {
        o0b_btl_showMessage(BTL_MSG_CANT_ESCAPE);
        return;
    }
    o0b_btlui_closeMenu();
    for (int n = ctb_run_rolls(max_atb(cur), BTL_ATB_SPEED_NORMAL, BTLUI_ESCAPE_HOLD_FRAMES); n > 0 && !(b->cmdFlags & BTL_CMDF_ESCAPE); n--)
        o0b_btl_calcCmd(0, 0, 0, BTL_FORMULA_FLEE);
    cur_rank = CTB_RUN;
}

/* ---- each vsync of the battle's menus, in place of btl_updateAtb ---- */
static void start_turn(BtlUnit *u) {
    int i = idx(u);
    if (log_on() && predicted && !disturbed && predicted != u)
        port_log("ctb: act list predicted unit %d, unit %d took the turn\n", idx(predicted), i);
    predicted = NULL;
    if (log_on()) {
        if (g_clock.timer.enabled) port_log("ctb: timer %d frames left at vsync %d\n", (int)g_clock.timer.remaining, (int)vsync_no);
        port_log("ctb: turn unit %d (%s) hp %d status %08x |", i, u->flags & BTL_UNIT_PARTY ? "party" : "enemy", u->hp, (unsigned)u->status);
        for (int k = 0; k < CTB_UNITS; k++)
            if (st[k].unit) port_log(" %d:%d", k, (int)st[k].counter);
        port_log("\n");
    }
    cur = u, cur_rank = 0, cur_wait = 0, cur_air = airborne(u), cur_write = -1;
    u->atb = max_atb(u);
    if (i >= 0 && i < CTB_UNITS) st[i].counter = 0, st[i].mirror = u->atb, st[i].turned = 1, st[i].party_since = 0, st[i].pending = -1;
    regen_all(); /* (Regen at the start of every turn, FFX's) */
    if (cur_air && i >= 0 && i < CTB_UNITS && st[i].air > 1) { /* (still in the air: a turn of her airtime passes) */
        st[i].air--;
        end_turn(u, 3);
        return;
    }
    if (cur_air) { /* (the landing: btl_updateUnitStatus's, at her turn instead of on a timer) */
        if (!(battle()->cmdFlags & BTL_CMDF_SPEAR))
            o0b_btl_queueAutoCmd(u, u->delayedCmd->cmdNo == BTL_CMD_JUMP ? BTL_CMD_SPEAR : BTL_CMD_SPEAR_TRANCE,
                                 u->delayedCmd->cmdNo == BTL_CMD_JUMP ? ABIL_SPEAR : ABIL_SPEAR_TRANCE, (u16)u->delayedCmd->targets);
        return;
    }
    if (u->status & LOST_TURN) { /* (asleep, frozen, Venom: the turn comes and goes) */
        end_turn(u, 3);
        return;
    }
    if (u->flags & BTL_UNIT_PARTY) {
        if (u->status & (BTL_STATUS_CONFUSE | BTL_STATUS_BERSERK)) {
            u->cmdIssued = 1;
            o0b_btl_autoAttack(u);
        } else o0b_btlui_queueMenuUnit(u);
    } else if (evt_battleTrigger(BTL_CMD_ENEMY_TURN, u->unitBit, 0, 0) != 0) {
        u->cmdIssued = 1;
    } else {
        if (log_on()) port_log("ctb: unit %d's turn trigger ran nothing\n", i);
        end_turn(u, 3); /* (no turn script: nothing to do) */
    }
}

static int turn_done(Battle *b) {
    BtlUnit *u = cur;
    int listed = 0;
    for (BtlUnit *v = b->unitList; v; v = v->next) listed |= v == u;
    if (!listed) return 1;
    if (b->curCmd && b->curCmd->caster == u && b->curCmd->cmdNo < BTL_CMD_TABLE_COUNT && !cur_rank)
    {
        cur_rank = ctb_rank(b->curCmd->cmdNo, b->curCmd->subNo);
        if (log_on()) port_log("ctb: unit %d acts: command %d ability %d rank %d\n", idx(u), b->curCmd->cmdNo, b->curCmd->subNo, cur_rank);
    }
    if (busy(b) || u->inMenuQueue) {
        cur_wait = 0;
        return 0;
    }
    if (!u->cmdIssued || airborne(u) || (u->status & NO_TURN) || u->hp == 0) return 1;
    if (!(u->flags & BTL_UNIT_PARTY) && ++cur_wait >= STUCK_VSYNCS) { /* (an enemy turn that chose nothing) */
        port_log("ctb: enemy %d's turn queued nothing for %d vsyncs: ended\n", idx(u), STUCK_VSYNCS);
        u->cmdIssued = 0;
        return 1;
    }
    return 0;
}

void port_ctb_update(void) {
    Battle *b = battle();
    vsync_no++;
    if (log_on()) { /* (every command as it starts, the automatic ones too: counters, reactions, KO) */
        static BtlCmd *seen;
        if (b->curCmd != seen && b->curCmd && b->curCmd->caster)
            port_log("ctb: command %d ability %d by unit %d starts%s\n", b->curCmd->cmdNo, b->curCmd->subNo,
                     idx(b->curCmd->caster), b->curCmd->caster == cur ? " (its turn)" : "");
        seen = b->curCmd;
    }
    if (!g_btluiState.atbOn || b->phase != BTL_PHASE_COMBAT) return; /* (a scripted stop: no turns, as no gauge fills) */
    sync();
    static int run_held; /* (L1 + R1: Run once per press) */
    int now = (g_padHeld & (BTN_L1 | BTN_R1)) == (BTN_L1 | BTN_R1);
    if (cur && cur->flags & BTL_UNIT_PARTY && ((now && !run_held) || run_req)) try_run(b);
    run_held = now, run_req = 0;
    if (!(b->cmdFlags & BTL_CMDF_EIDOLON_TIMER)) eid_turns = -1;
    if (cur && turn_done(b)) end_turn(cur, cur_rank == CTB_RUN ? 1 : cur_rank);
    if (!cur && !busy(b) && !(b->cmdFlags & BTL_CMDF_ESCAPE)) {
        CtbSlot s[CTB_UNITS] = {0};
        for (BtlUnit *u = b->unitList; u; u = u->next) {
            int i = idx(u);
            if (i < 0 || i >= CTB_UNITS || st[i].unit != u) continue;
            s[i] = (CtbSlot){st[i].counter, (uint8_t)(can_turn(u) && !held(i)), (uint8_t)(u->flags & BTL_UNIT_PARTY), (uint8_t)i};
        }
        /* (a script holding units at 0, Prison Cage 302's message steps: the ones it doesn't hold take no turn before
         * their time, their counters running down at their gauge's rate as FF9's would fill; without this the one
         * unit left free took turn after turn while the rest waited) */
        int holding = 0, due = 0;
        for (BtlUnit *u = b->unitList; u; u = u->next) {
            int k = idx(u);
            if (k >= 0 && k < CTB_UNITS && st[k].unit == u && can_turn(u) && held(k)) holding = 1;
        }
        if (holding)
            for (int k = 0; k < CTB_UNITS; k++) {
                if (!s[k].ready) continue;
                BtlUnit *u = st[k].unit;
                int32_t step = scaled(max_atb(u), u->atbSpeed > 0 ? u->atbSpeed : 1);
                st[k].counter = s[k].counter = s[k].counter > step ? s[k].counter - step : 0;
                st[k].regen_t += step;
                if (!s[k].counter) due = 1;
            }
        int i = !holding || due ? ctb_pick(s, CTB_UNITS) : -1;
        if (i >= 0) {
            int32_t t = st[i].counter > 0 ? st[i].counter : 0; /* (the time to this turn: Regen's) */
            for (int k = 0; k < CTB_UNITS; k++) {
                if (st[k].unit) st[k].regen_t += t;
                if (s[k].ready) st[k].counter = s[k].counter;
            }
            start_turn(st[i].unit);
        }
    }
    mirror();
    void port_ctb_scroll_input(void);
    port_ctb_scroll_input(); /* (the Act List's L / R, ctb_hud.c) */
    void port_ctb_preview_log(void);
    if (log_on()) port_ctb_preview_log();
    if (log_on()) { /* (the Act List's order each time it changes) */
        static int last[8], nlast = -1;
        BtlUnit *fl[8];
        int fn = port_ctb_forecast(fl, 8, NULL, NULL), same = fn == nlast;
        for (int k = 0; k < fn && same; k++) same = last[k] == idx(fl[k]);
        if (!same) {
            port_log("ctb: act list at vsync %ld:", vsync_no);
            for (int k = 0; k < fn; k++) port_log(" %d", last[k] = idx(fl[k]));
            port_log("%s\n", cur ? "" : " (between turns)");
            nlast = fn;
        }
    }
}

/* ---- the field countdown timer in a battle (Festival of the Hunt, Alexandria's soldiers, Zorn & Thorn, Tantarian):
 * it runs only while an action plays, so choosing costs no time and the actions' length still does (§8). Called
 * around game_updateTimer (field_hud.c) ---- */
int port_ctb_timer_frozen(void) {
    if (!port_ctb_on || g_gameState->mode != GS_MODE_BATTLE) return 0;
    Battle *b = battle();
    return b && b->phase == BTL_PHASE_COMBAT && b->curCmd == NULL;
}

/* ---- the calibration (docs/ctb.md §4, §16): in a battle with the ATB (the option off) and FF9_CTB_CALIB set, how
 * many of their own turns the statuses FF9_CTB_ADD lays on the units really last, against what the turn conversion
 * gives them; each one laid again when it ends, for more samples. Logged: "calib: ..." ---- */
static struct { u32 status; int32_t predicted[16]; int turns[16]; } calib[CTB_UNITS];
static int calib_on = -1;
static u32 calib_mask(int i) {
    const char *e = getenv("FF9_CTB_ADD");
    while (e && *e) {
        char *end;
        long k = strtol(e, &end, 10);
        if (*end != ':') break;
        unsigned long m = strtoul(end + 1, &end, 16);
        if (k == i) return (u32)m;
        e = *end == ',' ? end + 1 : end;
        if (!*end) break;
    }
    return 0;
}
static void calib_lay(BtlUnit *u, int i, u32 bits) {
    for (int k = 0; k < 16; k++) {
        u32 bit = BTL_STATUS_POISON << k;
        if (!(bits & bit)) continue;
        o0b_btl_addStatus(u, bit);
        calib[i].predicted[k] = ctb_turns(u->statusTimers[k], max_atb(u), 16 + k); /* (the turns ctb.c gives it) */
        calib[i].turns[k] = 0;
    }
}
void port_ctb_calib(void) {
    if (calib_on < 0) calib_on = getenv("FF9_CTB_CALIB") != NULL;
    Battle *b = battle();
    if (!calib_on || b->phase != BTL_PHASE_COMBAT) return;
    if (!calib_started) {
        calib_started = 1;
        for (BtlUnit *u = b->unitList; u; u = u->next) {
            int i = idx(u);
            if (i < 0 || i >= CTB_UNITS) continue;
            calib[i].status = calib_mask(i) & BTL_STATUS_TIMED;
            calib_lay(u, i, calib[i].status);
        }
    }
    BtlCmd *c = b->curCmd; /* (a unit's own command starting: one of its turns) */
    if (c && c != calib_cmd && c->caster && c->cmdNo < BTL_CMD_TABLE_COUNT) {
        int i = idx(c->caster);
        if (i >= 0 && i < CTB_UNITS)
            for (int k = 0; k < 16; k++) calib[i].turns[k]++;
    }
    calib_cmd = c;
    for (BtlUnit *u = b->unitList; u; u = u->next) {
        int i = idx(u);
        if (i < 0 || i >= CTB_UNITS || u->hp == 0) continue;
        for (int k = 0; k < 16; k++) {
            u32 bit = BTL_STATUS_POISON << k;
            if (!(calib[i].status & bit) || (u->status & bit)) continue;
            port_log("calib: unit %d status bit %d lasted %d turns (CTB: %d) speed %d spirit %d\n", i, 16 + k,
                     calib[i].turns[k], (int)calib[i].predicted[k], u->speed, u->spirit);
            calib_lay(u, i, bit);
        }
    }
}
