/* Turn-based battles: FFX's CTB in place of FF9's Active Time Battle, with the options' BATTLES at TURNS (SET_CTB,
 * read when a battle starts). Design: docs/ctb.md. The arithmetic is ctb_core.c's; this is the game's side.
 *
 * The game's own steps give each turn: a party member's turn queues its menu (btlui_queueMenuUnit) as a full gauge
 * does, an enemy's fires its turn script (BTL_CMD_ENEMY_TURN). Nothing fills: btlui_updateMenu calls port_ctb_update
 * in place of btl_updateAtb (config/patches.txt), which waits until the turn and everything it set off (counters,
 * reactions, KO and Trance sequences) are over, sets the unit's next counter from its action's rank and counts its
 * statuses down by one turn, then gives the next turn. The unit-status update's timed block is off
 * (o0b_btl_isAtbRunning below), as these count in turns. Unit ATB values are kept as maxAtb - counter, for anything
 * that reads them; a value the game or a script wrote is read back as a counter (docs/ctb.md §8). */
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
u8 o0b_btl_isCmdPending(BtlCmd *cmd);
u32 o0b_btl_addStatus(BtlUnit *unit, u32 status);
s32 o0b_btl_removeStatus(BtlUnit *unit, u32 status);
void o0b_btl_setCmd(BtlCmd *cmd, u32 cmdNo, s32 subNo, s32 targets, s32 targeting);
u16 o0b_btl_getUnitsWithStatus(u32, s32);
void o0b_btl_calcCmd(BtlUnit *, BtlUnit *, BtlCmd *, s32);
void o0b_btl_showMessage(u32, ...);
void o0b_btlui_closeMenu(void);

int port_ctb_on; /* this battle is turn-based (read by the patched btlui_updateMenu) */

#define CTB_RUN 0x100 /* (Run's rank: not one of the game's commands) */
#define NO_TURN (BTL_STATUS_KO | BTL_STATUS_PETRIFY | BTL_STATUS_STOP)
#define LOST_TURN (BTL_STATUS_VENOM | BTL_STATUS_SLEEP | BTL_STATUS_FREEZE)
#define STUCK_VSYNCS 600 /* an enemy turn that queues nothing for this long ends (a script that never chose) */

static struct {
    BtlUnit *unit;  /* the unit these are for (NULL: not seen yet) */
    int32_t counter;
    u32 status;     /* its statuses when last looked at */
    s16 mirror;     /* the ATB value last written for it */
} st[CTB_UNITS];

static BtlUnit *cur;   /* the unit whose turn it is */
static int cur_rank;   /* the rank of what it did (0: nothing yet) */
static int cur_air;    /* the turn is a Jump's landing: no status turn */
static int cur_wait;   /* vsyncs the turn has waited with nothing queued */
static int in_status;  /* inside the unit-status update: its timed block is off */
static int run_req;    /* the RUN button (battle_ui.c) or L1 + R1 asked for Run */
static int started;    /* the first turn's counters are set */

static int log_on(void) { /* (FF9_CTB_LOG: each turn in the log, for tests) */
    static int v = -1;
    if (v < 0) v = getenv("FF9_CTB_LOG") != NULL;
    return v;
}

static Battle *battle(void) { return g_gameState->gameData->ctx.battle; }
static int idx(BtlUnit *u) { return (int)(u - battle()->units); }
static int32_t max_atb(BtlUnit *u) { return u->max->maxAtb > 0 ? u->max->maxAtb : 1; }

/* ---- battle start: the option is taken for the battle (btlui_init runs once a battle, btl_main) ---- */
void o0b_btlui_init(void) {
    o0b_btlui_init_game();
    port_ctb_on = port_setting_get(SET_CTB) != 0;
    for (int i = 0; i < CTB_UNITS; i++) st[i].unit = NULL;
    cur = NULL;
    run_req = 0;
    started = 0;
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

/* ---- the units' state: new units, and what the game or a script changed since the last look ---- */
static void sync(void) {
    Battle *b = battle();
    for (BtlUnit *u = b->unitList; u; u = u->next) {
        int i = idx(u);
        if (i < 0 || i >= CTB_UNITS) continue;
        int32_t m = max_atb(u);
        if (st[i].unit != u) { /* (FF9's starting gauge, as btl_init rolled it; a surprised side waits a full turn) */
            st[i].unit = u;
            st[i].counter = u->atb >= m ? 0 : m - u->atb;
            if (!started && (int)(u->flags & BTL_UNIT_PARTY) == surprised()) st[i].counter = m;
            st[i].status = u->status;
            st[i].mirror = u->atb;
            continue;
        }
        u32 was = st[i].status, now = u->status, added = now & ~was;
        if ((was & BTL_STATUS_KO) && !(now & BTL_STATUS_KO)) st[i].counter = m; /* (revived: a normal turn's wait) */
        if (added & BTL_STATUS_SLOW) st[i].counter *= 2;                        /* (FFX: Slow doubles the wait) */
        /* (a timed status counts its turns: it ends at the turn end that takes its timer below 0, so one landing
         * at exactly n turns' worth lasts n; the Doom/Gradual Petrify number shows turns left) */
        for (int k = 0; k < 16; k++)
            if (added & BTL_STATUS_TIMED & (BTL_STATUS_POISON << k)) u->statusTimers[k] -= 1;
        if (now & (BTL_STATUS_DOOM | BTL_STATUS_GRADUAL_PETRIFY)) u->countdownStep = (s16)(ctb_turn_time(m) * 10);
        st[i].status = now;
        if (u != cur && u->atb != st[i].mirror) /* (written: by a script, or the game's own cancels) */
            st[i].counter = u->atb >= m ? 0 : u->atb <= 0 ? m : m - u->atb;
    }
    if (!started) test_statuses();
    started = 1;
}

static void mirror(void) {
    for (BtlUnit *u = battle()->unitList; u; u = u->next) {
        int i = idx(u);
        if (i < 0 || i >= CTB_UNITS || st[i].unit != u) continue;
        if (u != cur) {
            int32_t m = max_atb(u), v = m - st[i].counter;
            u->atb = (s16)(v < 0 ? 0 : v);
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

/* ---- the end of a unit's own turn: its statuses lose one turn (FF9's timers less maxAtb / 4, §4) ---- */
static void dot(BtlUnit *u, int k, int bit, int32_t t) {
    s16 *timer = &u->dotTimers[k];
    *timer = (s16)(*timer - t);
    if (*timer > 0) return;
    s16 rest = *timer;
    o0b_btl_initDotTimer(u, bit);
    *timer = (s16)(*timer + rest); /* (FF9's ticks per gauge, at most one a turn: */
    if (*timer <= 0) *timer = 1;   /* a faster rate ticks every turn) */
    if (bit == BTL_STATUS_REGEN_BIT) o0b_btl_tickRegen(u);
    else {
        o0b_btl_tickPoison(u);
        if (bit == BTL_STATUS_VENOM_BIT) o0b_btl_tickVenomMp(u);
    }
    o0b_btl_spawnTickPopups(u);
}

static void status_turn(BtlUnit *u) {
    Battle *b = battle();
    int32_t t = ctb_turn_time(max_atb(u));
    if (u->status & BTL_STATUS_VENOM) dot(u, 0, BTL_STATUS_VENOM_BIT, t);
    if (u->status & BTL_STATUS_POISON) dot(u, 1, BTL_STATUS_POISON_BIT, t);
    if ((u->status | u->autoStatus) & BTL_STATUS_REGEN) dot(u, 2, BTL_STATUS_REGEN_BIT, t);
    /* trance Dagger's eidolon follow-up (btl_updateUnitStatus's, counted in her turns) */
    if ((u->status & BTL_STATUS_TRANCE) && BTL_UNIT_INDEX(u->flags) == CHR_DAGGER && (b->cmdFlags & BTL_CMDF_EIDOLON_TIMER) &&
        !(b->cmdFlags & BTL_CMDF_EIDOLON_QUEUED)) {
        b->eidolonTimer = (s16)(b->eidolonTimer - t);
        if (b->eidolonTimer <= 0) {
            o0b_btl_setCmd(u->delayedCmd, BTL_CMD_TRANCE_EIDOLON, b->eidolonAbility, o0b_btl_getUnitsWithStatus(1, 0), 8);
            b->cmdFlags |= BTL_CMDF_EIDOLON_QUEUED;
        }
    }
    /* the timed statuses (btl_tickStatusTimers, by a turn) */
    for (int i = 0; i < 16; i++) {
        u32 bit = BTL_STATUS_POISON << i;
        if (!(u->status & bit & BTL_STATUS_TIMED) || bit == BTL_STATUS_JUMP) continue; /* (Jump's is her airtime: turns, here) */
        u->statusTimers[i] = (s16)(u->statusTimers[i] - t);
        if (u->statusTimers[i] >= 0) continue;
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
    if (log_on()) port_log("ctb: end unit %d rank %d%s hp %d status %08x doom %d poison %d\n", i, rank ? rank : 3, cur_air ? " (landing)" : "",
                           u->hp, (unsigned)u->status, u->statusTimers[BTL_STATUS_DOOM_BIT - 16], u->dotTimers[1]);
    if (i >= 0 && i < CTB_UNITS)
        st[i].counter = ctb_delay(max_atb(u), rank ? rank : 3, (u->status & BTL_STATUS_HASTE) != 0, (u->status & BTL_STATUS_SLOW) != 0);
    cur = NULL;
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
    for (int n = ctb_run_rolls(max_atb(cur)); n > 0 && !(b->cmdFlags & BTL_CMDF_ESCAPE); n--)
        o0b_btl_calcCmd(0, 0, 0, BTL_FORMULA_FLEE);
    cur_rank = CTB_RUN;
}

/* ---- each vsync of the battle's menus, in place of btl_updateAtb ---- */
static void start_turn(BtlUnit *u) {
    int i = idx(u);
    if (log_on()) {
        port_log("ctb: turn unit %d (%s) hp %d status %08x |", i, u->flags & BTL_UNIT_PARTY ? "party" : "enemy", u->hp, (unsigned)u->status);
        for (int k = 0; k < CTB_UNITS; k++)
            if (st[k].unit) port_log(" %d:%d", k, (int)st[k].counter);
        port_log("\n");
    }
    cur = u, cur_rank = 0, cur_wait = 0, cur_air = airborne(u);
    u->atb = max_atb(u);
    if (i >= 0 && i < CTB_UNITS) st[i].counter = 0;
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
    } else end_turn(u, 3); /* (no turn script: nothing to do) */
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
    if (!g_btluiState.atbOn || b->phase != BTL_PHASE_COMBAT) return; /* (a scripted stop: no turns, as no gauge fills) */
    sync();
    static int held; /* (L1 + R1: Run once per press) */
    int now = (g_padHeld & (BTN_L1 | BTN_R1)) == (BTN_L1 | BTN_R1);
    if (cur && cur->flags & BTL_UNIT_PARTY && ((now && !held) || run_req)) try_run(b);
    held = now, run_req = 0;
    if (cur && turn_done(b)) end_turn(cur, cur_rank == CTB_RUN ? 1 : cur_rank);
    if (!cur && !busy(b) && !(b->cmdFlags & BTL_CMDF_ESCAPE)) {
        CtbSlot s[CTB_UNITS] = {0};
        for (BtlUnit *u = b->unitList; u; u = u->next) {
            int i = idx(u);
            if (i < 0 || i >= CTB_UNITS || st[i].unit != u) continue;
            s[i] = (CtbSlot){st[i].counter, (uint8_t)can_turn(u), (uint8_t)(u->flags & BTL_UNIT_PARTY), (uint8_t)i};
        }
        int i = ctb_pick(s, CTB_UNITS);
        if (i >= 0) {
            for (int k = 0; k < CTB_UNITS; k++)
                if (s[k].ready) st[k].counter = s[k].counter;
            start_turn(st[i].unit);
        }
    }
    mirror();
}
