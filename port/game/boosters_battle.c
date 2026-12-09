/* The battle's boosters (the options pages' BOOSTERS rows: port_settings.h; the rest are boosters.c's). */
#define M2CTX
#include "ovl_0b.h"
#include "port_settings.h"

/* 9999: what a party member's command takes from an enemy's HP (btl_applyCalcResult's damage to the target; healing
 * goes another way, and so does the party's own HP). The command is the one being worked out: Battle.curCmd. */
void o0b_btl_damageHp_game(BtlUnit *unit, s32 damage, u8 hitMotion);
void o0b_btl_damageHp(BtlUnit *unit, s32 damage, u8 hitMotion) {
    Battle *b = g_gameState->gameData->ctx.battle;
    if (port_setting_get(SET_9999) && b && b->curCmd && b->curCmd->caster && (b->curCmd->caster->flags & BTL_UNIT_PARTY) &&
        !(unit->flags & BTL_UNIT_PARTY))
        damage = DAMAGE_MAX;
    o0b_btl_damageHp_game(unit, damage, hitMotion);
}

/* Battle assistance: the party's HP, MP and ATB kept full, and Trance for whoever can have it (as btl_gainTrance
 * gives it: the gauge full and the status added, under the same conditions). Each battle frame of the fight itself,
 * before the game's (battle_ui.c's btl_update). */
u32 o0b_btl_addStatus(BtlUnit *unit, u32 status);
void port_boosters_battle_step(void) {
    Battle *b = g_gameState->gameData->ctx.battle;
    if (!port_setting_get(SET_ASSIST) || !b || b->phase != BTL_PHASE_COMBAT) return;
    for (BtlUnit *u = b->unitList; u; u = u->next) {
        if (!(u->flags & BTL_UNIT_PARTY) || u->hp == 0 || (u->status & (BTL_STATUS_KO | BTL_STATUS_PETRIFY))) continue;
        u->hp = u->max->maxHp;
        u->mp = u->max->maxMp;
        extern int port_ctb_on;
        if (!port_ctb_on && u->atb < u->max->maxAtb) u->atb = u->max->maxAtb; /* (turn-based: no gauge to fill) */
        if ((u->flags & BTL_UNIT_TRANCE_ENABLED) && !(u->status & (BTL_STATUS_VENOM | BTL_STATUS_ZOMBIE | BTL_STATUS_STOP |
                                                                  BTL_STATUS_TRANCE | BTL_STATUS_FREEZE))) {
            u->trance = 0xFF;
            o0b_btl_addStatus(u, BTL_STATUS_TRANCE);
        }
    }
}

/* Fast mode's steps in a battle: the end of its frame (boosters.c). */
void port_fast_begin(int ok), port_fast_end(void);
void o0b_btl_endFrame(void);
void port_fast_btl_endFrame(void) { /* (called in place of the game's: config/patches.txt) */
    port_fast_begin(!(g_gameState->gameData->ctx.ovl65->flags & BTL_FLAG_NO_DRAW));
    o0b_btl_endFrame();
    port_fast_end();
}
