/* Voice acting in battle (the voice pack in use, port/3ds/voice.c; docs/voice-packs.md):
 * - its battle lines: Memoria's VoicePlayer.PlayBattleVoice, a recording battle/<battle>/va_<n> for text n of the
 *   battle's text table when the top banner shows it (an enemy's line or attack name, btlseq_opShowName; an event
 *   script's, EVT_OP_BTL_BANNER), keyed (10000 + battle, n) as voice_hook.c's field lines;
 * - its battle cries: Memoria's BattleVoice, rules the builder compiles from the mod's BattleVoiceEffects.txt
 *   (builder/ff9builder/voice_rules.py has the format), each a moment, speakers, a priority, a condition and recordings
 *   to pick from (never the last one played twice running, as Memoria). The moments, where the PS1 has them:
 *     battle start: the party has faded in (Battle.phase leaves BTL_PHASE_INTRO); victory pose: BTL_PHASE_EXIT with
 *     the scene's victory poses; game over / defeated: BTL_PHASE_EXIT_DEFEAT (BTL_SCENE_NO_GAMEOVER: defeated);
 *     command performed: btl_startCmdEffect; hit effect (the caster's) and hit (the target's: dodged, missed, healed,
 *     damaged, else ability, as SBattleCalculator picks): after each btl_applyCalcResult; status added / removed: a
 *     unit's BtlUnit.status bits changing from one frame to the next.
 *   The condition's values are Memoria's NCalc parameters, from the PS1's own structures: Memoria keeps the PS1's
 *   numbers (ability, item and command ids, BtlCalc.flags = BattleCalcFlags, the popup bits = CalcFlag, the status
 *   bits = BattleStatus). A value Memoria wouldn't have there (a command's outside a command, a target's outside an
 *   act) fails the condition, as Memoria's NCalc throws and skips the rule.
 * One recording plays at a time: a line takes over from anything, a cry waits for a line to end and replaces only a
 * cry of no higher priority (Memoria lets each speaker talk at once on its own). Nothing here touches the game's own
 * state or random numbers. */
#define M2CTX
#include "ovl_0b.h"
typedef long long s64;
#include "port_settings.h"

void port_log(const char *fmt, ...);
/* (the 3DS's voice.c; voice_hook.c has the PC build's, which has no packs) */
unsigned ctr_voice_find(unsigned bank, unsigned message, const char *suffix);
void ctr_voice_play(unsigned h);
int ctr_voice_busy(void);
__attribute__((weak)) void *ctr_voice_section(int pack, int which, unsigned *size) { (void)pack, (void)which, (void)size; return 0; }
void *malloc(unsigned long);
void free(void *);

#define CRY_BANK 0xFFFF
enum { K_INOUT, K_ACT, K_HITTED, K_STATUS };
enum { M_BATTLE_START = 1, M_GAME_OVER, M_DEFEATED, M_VICTORY_POSE, M_VICTORY, M_FLEE, M_INTERRUPTED, M_ENEMY_ESCAPE,
       M_COMMAND_PERFORM, M_COMMAND_INPUT, M_HIT_EFFECT, M_COVER, M_DAMAGED, M_HEALED, M_ABILITY, M_DODGED, M_MISSED,
       M_ADDED, M_REMOVED, M_USED };
#define NONE 255 /* CharacterId.NONE */

typedef struct {
    u8 kind, moment;
    s8 status;
    u8 nspk;
    s32 priority;
    u8 ncries;
    const u8 *spk, *cond; /* {u8 character, u8 0, s16 battle, s16 model} each; the condition (0 bytes: true) */
    const u16 *cries;
    u16 condlen;
    s16 last; /* the recording played last time */
} Rule;

static u8 *blob;
static Rule *rules;
static int nrules, loaded, loaded_pack, in_battle;
static u8 last_phase;
static u32 last_status[8];
static int have_status;
static u8 stolen = 0xFF; /* the item a Steal took in the command being worked out (btl_addItem) */
/* the recording playing: 1 a line, 2 a cry (its priority and speakers' unit bits) */
static int cur_kind, cur_prio;
static u16 cur_units;
static u32 rng = 0x9E3779B9u;

static u32 rand32(void) {
    rng ^= rng << 13, rng ^= rng >> 17, rng ^= rng << 5;
    return rng;
}

extern unsigned char psx_ram[];
static int ram_ok(const void *p, unsigned size) { /* (as battle_ui.c's) */
    const unsigned char *b = (const unsigned char *)p;
    return b >= psx_ram + 0x10000 && b <= psx_ram + 0x200000 && size <= (unsigned)(psx_ram + 0x200000 - b);
}

/* the battle, once it is set up: GameData.ctx.battle isn't one while the battle loads (the mode is already the
 * battle's: a field's leftovers there faulted on an Old 3DS walking unitList), so not before btl_main has started the
 * battle UI (BTL_FLAG_UI_STARTED) */
static Battle *battle(void) {
    if (!g_gameState || g_gameState->mode != GS_MODE_BATTLE || !g_gameState->gameData) return 0;
    Battle *b = g_gameState->gameData->ctx.battle;
    if (!ram_ok(b, sizeof *b) || !(b->flags & BTL_FLAG_UI_STARTED)) return 0;
    int n = 0;
    for (BtlUnit *u = b->unitList; u; u = u->next)
        if (u < b->units || u >= b->units + 8 || ++n > 8) return 0; /* (the list links the battle's own units) */
    return b;
}

/* the pack in use (VOICE PACK's choice, 0 none): its rules are the ones loaded */
static int pack_now(void) { return port_setting_get(SET_VOICES) ? port_setting_get(SET_VOICEPACK) : 0; }

static void load(void) {
    unsigned n = 0;
    loaded = 1, loaded_pack = pack_now();
    blob = ctr_voice_section(0, 1, &n);
    if (!blob || n < 8 || __builtin_memcmp(blob, "FF9R", 4)) return;
    int count = blob[4] | blob[5] << 8;
    rules = malloc(sizeof *rules * (unsigned)count);
    if (!rules) return;
    const u8 *p = blob + 8, *end = blob + n;
    for (nrules = 0; nrules < count && p + 12 <= end; nrules++) {
        Rule *r = &rules[nrules];
        r->kind = p[0], r->moment = p[1], r->status = (s8)p[2], r->nspk = p[3];
        r->priority = (s32)(p[4] | p[5] << 8 | p[6] << 16 | (u32)p[7] << 24);
        r->ncries = p[8], r->condlen = (u16)(p[10] | p[11] << 8);
        r->spk = p + 12;
        r->cries = (const u16 *)(r->spk + 6 * r->nspk);
        r->cond = (const u8 *)(r->cries + r->ncries);
        r->last = -1;
        p = r->cond + r->condlen;
    }
    port_log("voice: %d battle cry rules\n", nrules);
}

static void unload(void) {
    free(rules), free(blob);
    rules = 0, blob = 0, nrules = 0, loaded = 0;
}

/* ---- units ---- */
static int char_index(BtlUnit *u) { /* Memoria's CharacterId: the stat class (Cinna, Marcus, Blank, Beatrix 8-11) */
    if (!(u->flags & BTL_UNIT_PARTY)) return NONE;
    Character *c = g_gameState->gameData->characters + BTL_UNIT_INDEX(u->flags);
    return chr_getClass(c->info.b.row);
}

static int speaker_is(const u8 *s, BtlUnit *u) {
    if (s[0] != NONE) return (u->flags & BTL_UNIT_PARTY) && char_index(u) == s[0];
    if (u->flags & BTL_UNIT_PARTY) return 0;
    s16 b = (s16)(s[2] | s[3] << 8), m = (s16)(s[4] | s[5] << 8);
    return (m < 0 || u->modelId == (u16)m) && (b < 0 || b == g_gameState->gameData->battleId);
}

static BtlUnit *find_speaker(const u8 *s) {
    Battle *b = battle();
    for (BtlUnit *u = b ? b->unitList : 0; u; u = u->next)
        if (speaker_is(s, u)) return u;
    return 0;
}

/* Memoria's BattleSpeaker.CheckCanSpeak: shown, not under a status that keeps it quiet (but the moment's own), and
 * not saying something of the same or higher priority */
#define CANNOT_SPEAK (BTL_STATUS_PETRIFY | BTL_STATUS_VENOM | BTL_STATUS_SILENCE | BTL_STATUS_KO | BTL_STATUS_STOP | \
                      BTL_STATUS_SLEEP | BTL_STATUS_FREEZE | BTL_STATUS_JUMP)
static int can_speak(BtlUnit *u, int priority, u32 except) {
    if ((u->flags & BTL_UNIT_HIDDEN) && !((except & BTL_STATUS_JUMP) && (u->status & BTL_STATUS_JUMP))) return 0;
    if (u->status & CANNOT_SPEAK & ~except) return 0;
    if (cur_kind && ctr_voice_busy() && (cur_units & u->unitBit) && priority <= cur_prio) return 0;
    return 1;
}

static int speakers_all(const Rule *r, BtlUnit *exc_unit, u32 except) {
    for (int i = 0; i < r->nspk; i++) {
        BtlUnit *u = find_speaker(r->spk + 6 * i);
        if (!u || !can_speak(u, r->priority, (!exc_unit || exc_unit == u) ? except : 0)) return 0;
    }
    return 1;
}

/* ---- conditions ---- */
typedef struct {
    BtlUnit *self, *target, *caster;
    int has_target, has_caster;
    BtlCmd *cmd;
    BtlCalc *calc;
} Ctx;

static s64 unit_var(BtlUnit *u, int f, int *ok) {
    if (!u) return 0; /* (InitializeExpressionNullableUnit: zeros) */
    Battle *b = battle();
    switch (f) {
    case 0: return u->hp;
    case 1: return u->max->maxHp;
    case 2: return u->mp;
    case 3: return u->max->maxMp;
    case 4: return (u->status & BTL_STATUS_TRANCE) != 0;
    case 5: return u->status;
    case 6: return BTL_UNIT_ROW(u->flags);
    case 7: return (u->flags & BTL_UNIT_PARTY) != 0;
    case 8: return char_index(u);
    case 9: return u->modelId;
    case 10: {
        if (u->flags & BTL_UNIT_PARTY) return 0;
        int n = 0;
        for (int i = 0; i < 4; i++) n += b->enemies[BTL_UNIT_INDEX(u->flags)].steal.b[i] != ITEM_NONE;
        return n;
    }
    case 11: return 1; /* (Name: compared to '' only) */
    case 12: return u->level;
    case 13: return u->unitBit;
    case 14: return u->trance;
    }
    *ok = 0;
    return 0;
}

static s64 cmd_var(BtlCmd *c, int f, int *ok) {
    int item = c->cmdNo == 14 || c->cmdNo == 51; /* (BattleCommandId Item, AutoPotion) */
    int party = c->caster && (c->caster->flags & BTL_UNIT_PARTY);
    switch (f) {
    case 0: return c->cmdNo;
    case 1: /* btl_util.GetCommandMainActionIndex */
        if (!party || item) return 0;
        if (c->cmdNo == 15) return 190; /* Throw */
        if (c->cmdNo == 56) return 180; /* SysEscape: Flee2 */
        if (c->cmdNo == 50 || (c->cmdNo >= 60 && c->cmdNo <= 62)) return 0;
        return c->subNo;
    case 2: return c->subNo;
    case 3: return party && (item || c->cmdNo == 15) ? c->subNo : ITEM_NONE;
    case 4: return c->ability ? c->ability->effect : 0;
    case 5: return c->info.b.targeting & 1;
    case 6: return c->info.b.dodged;
    case 7: return c->info.b.covered;
    case 8: return __builtin_popcount((u16)c->targets);
    }
    *ok = 0;
    return 0;
}

static s64 fail(int *ok) {
    *ok = 0;
    return 0;
}

static s64 var(const Ctx *x, int id, int *ok) {
    GameData *g = g_gameState->gameData;
    Battle *b = battle();
    if (id < 0x20) return unit_var(x->self, id, ok);
    if (id < 0x40) return x->has_target ? unit_var(x->target, id - 0x20, ok) : fail(ok);
    if (id < 0x60) return x->has_caster ? unit_var(x->caster, id - 0x40, ok) : fail(ok);
    if (id < 0x70) return x->cmd ? cmd_var(x->cmd, id - 0x60, ok) : fail(ok);
    if (id < 0x80) {
        if (!x->calc) return fail(ok);
        switch (id - 0x70) {
        case 0: return x->calc->targetResult;
        case 1: return x->calc->flags;
        case 2: return stolen;
        case 3: return x->calc->targetHpChange;
        case 4: return x->calc->targetMpChange;
        case 5: return x->calc->casterResult;
        }
        return fail(ok);
    }
    switch (id - 0x80) {
    case 0: return g->battleId;
    case 1: return g->fieldId;
    case 2: return g_evtGlobalVars.h[0];
    case 3: return 0; /* (IsFriendlyBattle: the world map's friendly monsters, none before Lindblum) */
    case 4: case 5: {
        int n = 0, party = id - 0x80 == 4;
        for (BtlUnit *u = b->unitList; u; u = u->next) n += ((u->flags & BTL_UNIT_PARTY) != 0) == party;
        return n;
    }
    case 6: return NONE; /* (VictoryFocusIndex: who the victory camera shows; not known here: anyone) */
    case 7: return g->gil;
    case 9: return (b->scene.flags & BTL_SCENE_AMBUSH) == BTL_AMBUSH_PREEMPTIVE;
    case 10: return (b->scene.flags & BTL_SCENE_AMBUSH) == BTL_AMBUSH_BACK;
    }
    return fail(ok);
}

static const u8 *skip(const u8 *p) {
    u8 op = *p++;
    if (op == 0x01) return p + 8;
    if (op == 0x02) return p + 1;
    if (op == 0x03) return p;
    if (op >= 0x10 && op < 0x20) return skip(p);
    if (op >= 0x20 && op < 0x40) return skip(skip(p));
    if (op == 0x40) {
        int n = p[1];
        p += 2;
        while (n--) p = skip(p);
        return p;
    }
    return p;
}

static s64 eval(const Ctx *x, const u8 **pp, int *ok) {
    const u8 *p = *pp;
    u8 op = *p++;
    s64 a = 0, b2;
    if (op == 0x01) {
        for (int i = 7; i >= 0; i--) a = a << 8 | p[i];
        *pp = p + 8;
        return a;
    }
    if (op == 0x02) { *pp = p + 1; return var(x, p[0], ok); }
    if (op == 0x03) { *pp = p; *ok = 0; return 0; }
    if (op >= 0x10 && op < 0x20) {
        *pp = p;
        a = eval(x, pp, ok);
        return op == 0x10 ? !a : op == 0x11 ? -a : ~a;
    }
    if (op == 0x40) {
        int f = p[0], n = p[1];
        s64 v[8] = {0};
        *pp = p + 2;
        for (int i = 0; i < n; i++) {
            s64 t = eval(x, pp, ok);
            if (i < 8) v[i] = t;
        }
        switch (f) {
        case 0: return v[0];
        case 1: { /* IsCharacterInParty */
            Battle *bt = battle();
            for (BtlUnit *u = bt->unitList; u; u = u->next)
                if ((u->flags & BTL_UNIT_PARTY) && char_index(u) == v[0]) return 1;
            return 0;
        }
        case 2: { /* CheckAnyStatus */
            s64 m = 0;
            for (int i = 1; i < n && i < 8; i++) m |= v[i];
            return (v[0] & m) != 0;
        }
        case 3: return v[1] > v[0] ? v[0] + (s64)(rand32() % (u32)(v[1] - v[0])) : v[0]; /* GetRandom [a, b) */
        case 4: case 5: {
            s64 r = v[0];
            for (int i = 1; i < n && i < 8; i++) r = f == 4 ? (v[i] < r ? v[i] : r) : (v[i] > r ? v[i] : r);
            return r;
        }
        }
        *ok = 0;
        return 0;
    }
    /* two operands */
    *pp = p;
    a = eval(x, pp, ok);
    if (op == 0x30 || op == 0x31) { /* && || stop early, as NCalc's */
        if (*ok && (op == 0x30 ? !a : a)) { *pp = skip(*pp); return op == 0x31; }
        b2 = eval(x, pp, ok);
        return b2 != 0;
    }
    b2 = eval(x, pp, ok);
    switch (op) {
    case 0x20: return a + b2;
    case 0x21: return a - b2;
    case 0x22: return a * b2;
    case 0x23: if (!b2) { *ok = 0; return 0; } return a / b2;
    case 0x24: if (!b2) { *ok = 0; return 0; } return a % b2;
    case 0x25: return a & b2;
    case 0x26: return a | b2;
    case 0x27: return a ^ b2;
    case 0x28: return a << (b2 & 63);
    case 0x29: return a >> (b2 & 63);
    case 0x2A: return a == b2;
    case 0x2B: return a != b2;
    case 0x2C: return a < b2;
    case 0x2D: return a <= b2;
    case 0x2E: return a > b2;
    case 0x2F: return a >= b2;
    }
    *ok = 0;
    return 0;
}

static int holds(const Rule *r, const Ctx *x) {
    if (!r->condlen) return 1;
    const u8 *p = r->cond;
    int ok = 1;
    s64 v = eval(x, &p, &ok);
    return ok && v;
}

/* ---- playing ---- */
static void play_rule(Rule *r) {
    int n = r->ncries, i = 0;
    if (n > 1) { /* (any but the last one played, as PlayVoiceEffect) */
        if (r->last >= 0 && r->last < n) {
            i = (int)(rand32() % (u32)(n - 1));
            if (i >= r->last) i++;
        } else i = (int)(rand32() % (u32)n);
    }
    r->last = (s16)i;
    unsigned h = r->cries[i] == 0xFFFF ? 0 : ctr_voice_find(CRY_BANK, r->cries[i], "");
#ifdef PORT_VOICE_LOG
    if (!h) port_log("voice: rule %d: recording %u not in the pack\n", (int)(r - rules), r->cries[i]);
#endif
    if (!h) return;
    cur_units = 0;
    for (int k = 0; k < r->nspk; k++) {
        BtlUnit *u = find_speaker(r->spk + 6 * k);
        if (u) cur_units |= u->unitBit;
    }
    cur_kind = 2, cur_prio = r->priority;
#ifdef PORT_VOICE_LOG
    port_log("voice: battle cry %u (rule %d, moment %d), frame %ld\n", r->cries[i], (int)(r - rules), r->moment, VSync(-1));
#endif
    ctr_voice_play(h);
}

/* the moment's rules that apply: those of the highest priority, one picked at random (Memoria's Trigger*) */
static void trigger(int kind, int moment, int status, BtlUnit *who, Ctx *x) {
    if (loaded && loaded_pack != pack_now()) unload(); /* (another pack picked in the battle: its own rules and cries) */
    if (!loaded) load();
    if (!nrules || (cur_kind == 1 && ctr_voice_busy())) return; /* (a line isn't interrupted by a cry) */
    Rule *pick[16];
    int n = 0, best = -0x7FFFFFFF - 1;
    u32 except = kind == K_INOUT && (moment == M_GAME_OVER || moment == M_DEFEATED) ? BTL_STATUS_KO : 0;
#ifdef PORT_VOICE_LOG
    int seen = 0, spk = 0, cond = 0;
    if (kind == K_INOUT) port_log("voice: battle moment %d (phase %d)\n", moment, battle() ? battle()->phase : -1);
#endif
    for (int i = 0; i < nrules; i++) {
        Rule *r = &rules[i];
        if (r->kind != kind || r->moment != moment || r->priority < best) continue;
#ifdef PORT_VOICE_LOG
        seen++;
        if (kind == K_INOUT && !speakers_all(r, 0, except)) {
            BtlUnit *u = find_speaker(r->spk);
            port_log("voice:  rule %d: speaker %s (status %08x flags %08x)\n", i, u ? "can't speak" : "absent",
                     u ? (unsigned)u->status : 0u, u ? (unsigned)u->flags : 0u);
        }
#endif
        if (kind == K_STATUS) {
            if (r->status != status) continue;
            except = moment != M_REMOVED ? 1u << status : 0;
            if (!speakers_all(r, who, 1u << status)) continue;
        } else if (!speakers_all(r, 0, except)) continue;
        if (kind == K_INOUT) {
            x->self = find_speaker(r->spk);
        } else {
            if (!speaker_is(r->spk, who) || !can_speak(who, r->priority, kind == K_STATUS ? except : 0)) continue;
            x->self = who;
        }
#ifdef PORT_VOICE_LOG
        spk++;
#endif
        if (!holds(r, x)) continue;
#ifdef PORT_VOICE_LOG
        cond++;
#endif
        if (r->priority > best) best = r->priority, n = 0;
        if (n < 16) pick[n++] = r;
    }
#ifdef PORT_VOICE_LOG
    if (kind == K_INOUT) port_log("voice: moment %d: %d rules, %d with speakers, %d hold\n", moment, seen, spk, cond);
#endif
    if (n) play_rule(pick[rand32() % (u32)n]);
}

/* ---- the hooks ---- */
/* after each btl_applyCalcResult (config/patches.txt): the caster's hit effect, then the target's hit */
void port_bv_calc(BtlCalc *calc) {
    if (!battle() || !calc || !calc->caster || !calc->target) return;
    BtlCmd *cmd = (BtlCmd *)calc->cmd; /* (BtlCalc8: the BtlCmd, as the formulas see it) */
    Battle *b = battle();
    BtlUnit *first = 0;
    for (BtlUnit *u = b->unitList; u && cmd; u = u->next)
        if (cmd->targets & u->unitBit) { first = u; break; }
    Ctx x = {.target = first, .has_target = 1, .cmd = cmd, .calc = calc};
    trigger(K_ACT, M_HIT_EFFECT, -1, calc->caster, &x);
    int m = M_ABILITY;
    if (cmd && cmd->info.b.dodged) m = M_DODGED;
    else if (calc->flags & BTL_CALC_MISS) m = M_MISSED;
    else if (calc->targetResult & (BTL_POPUP_HEAL | BTL_POPUP_MP_HEAL)) m = M_HEALED;
    else if (calc->targetResult & (BTL_POPUP_HP | BTL_POPUP_MP)) m = M_DAMAGED;
    Ctx y = {.caster = calc->caster, .has_caster = 1, .cmd = cmd, .calc = calc};
    trigger(K_HITTED, m, -1, calc->target, &y);
    stolen = 0xFF;
}

/* the command performed: its effect starts */
void o0b_btl_startCmdEffect_game(BtlCmd *cmd);
void o0b_btl_startCmdEffect(BtlCmd *cmd) {
    stolen = 0xFF;
    if (battle() && cmd && cmd->caster) {
        BtlUnit *first = 0;
        for (BtlUnit *u = battle()->unitList; u; u = u->next)
            if (cmd->targets & u->unitBit) { first = u; break; }
        Ctx x = {.target = first, .has_target = 1, .cmd = cmd};
        trigger(K_ACT, M_COMMAND_PERFORM, -1, cmd->caster, &x);
    }
    o0b_btl_startCmdEffect_game(cmd);
}

/* an item given: a Steal's (ItemSteal) */
void o0b_btl_addItem_game(s32 itemId);
void o0b_btl_addItem(s32 itemId) {
    stolen = (u8)itemId;
    o0b_btl_addItem_game(itemId);
}

/* the banner's text: when it is one of the battle's texts, its recording (battle/<battle>/va_<n>) */
static void banner_line(s32 text) {
    Battle *b = battle();
    if (!b || !text || !b->work || !b->work->texts) return;
    const u8 *t = (const u8 *)b->work->texts, *p = (const u8 *)text;
    s32 count = *(const s32 *)t;
    const u32 *ofs = (const u32 *)(t + 4);
    if (p < t + 4 || count <= 0 || count > 2048) return;
    u32 rel = (u32)(p - (t + 4));
    for (int i = 0; i < count; i++) {
        if ((ofs[i] & 0xFFFF) != rel) continue;
        unsigned h = ctr_voice_find(10000u + g_gameState->gameData->battleId, (unsigned)i, "");
#ifdef PORT_VOICE_LOG
        port_log("voice: battle line %u/%d%s\n", 10000u + g_gameState->gameData->battleId, i, h ? "" : " (none)");
#endif
        if (h) cur_kind = 1, cur_units = 0, ctr_voice_play(h);
        return;
    }
}
/* (the banner up now already shows this text: a script that sets it again while it is up only keeps it there, as the
 * bomb's growth lines in the Steiner fight (battle 334) every 40 frames or so: its line plays once, not restarted) */
static int showing(s32 text) {
    if (!text || !g_btlBanner.active) return 0;
    const u8 *a = &g_btlBanner.text, *b = (const u8 *)text;
    for (int i = 0; i < 256; i++) {
        if (a[i] != b[i]) return 0;
        if (b[i] == TEXT_END) return 1;
    }
    return 0;
}
/* (a text the script set again within two seconds of its last set: the same showing going on, though another banner
 * came up between, as Prison Cage 302's message steps, set every frame, with the cage's attack name shown over them:
 * its line isn't started again) */
static int again(s32 text) {
    static struct { s32 text; long at; } seen[4];
    static int next;
    long now = VSync(-1);
    int r = 0;
    for (int i = 0; i < 4; i++)
        if (seen[i].text == text && now - seen[i].at <= 120) { seen[i].at = now; r = 1; }
    if (!r) seen[next].text = text, seen[next].at = now, next = (next + 1) & 3;
    return r;
}
void o0b_btl_setBanner_game(s32 text, s32 priority);
void o0b_btl_setBanner(s32 text, s32 priority) {
    int rep = again(text), shown = priority >= g_btlBanner.priority && !showing(text) && !rep; /* (one of lower priority doesn't replace the banner) */
    o0b_btl_setBanner_game(text, priority);
    if (shown) banner_line(text);
}
void o0b_btl_setBannerAt_game(s32 text, s32 priority);
void o0b_btl_setBannerAt(s32 text, s32 priority) {
    int rep = again(text), shown = priority >= g_btlBanner.priority && !showing(text) && !rep;
    o0b_btl_setBannerAt_game(text, priority);
    if (shown) banner_line(text);
}

/* each frame (voice_hook.c's port_voice_poll): the battle's start and end, and the statuses that changed */
void port_battle_voice_poll(void) {
    Battle *b = battle();
    if (!b) {
        if (in_battle) unload(), in_battle = 0, have_status = 0;
        return;
    }
    if (!in_battle) { /* (first seen set up: maybe already past the intro) */
        in_battle = 1, last_phase = b->phase, rng ^= (u32)b->tick * 2654435761u;
        if (b->phase > BTL_PHASE_INTRO && b->phase <= BTL_PHASE_COMBAT) last_phase = BTL_PHASE_INTRO;
    }
    if (cur_kind && !ctr_voice_busy()) cur_kind = 0;
    Ctx x = {0};
    if (b->phase != last_phase) {
        u8 was = last_phase;
        last_phase = b->phase;
        if (was == BTL_PHASE_INTRO) trigger(K_INOUT, M_BATTLE_START, -1, 0, &x);
        if (b->phase == BTL_PHASE_EXIT && (b->scene.flags & BTL_SCENE_VICTORY)) trigger(K_INOUT, M_VICTORY_POSE, -1, 0, &x);
        if (b->phase == BTL_PHASE_EXIT_DEFEAT)
            trigger(K_INOUT, (b->scene.flags & BTL_SCENE_NO_GAMEOVER) ? M_DEFEATED : M_GAME_OVER, -1, 0, &x);
    }
    if (b->phase < BTL_PHASE_ENTRANCE) return;
    int i = 0;
    for (BtlUnit *u = b->unitList; u && i < 8; u = u->next, i++) {
        int slot = BTL_UNIT_SLOT(u->flags);
        u32 now = u->status, was = have_status ? last_status[slot] : now;
        last_status[slot] = now;
        for (int bit = 0; bit < 32 && now != was; bit++) {
            u32 m = 1u << bit;
            if ((now & m) && !(was & m)) trigger(K_STATUS, M_ADDED, bit, u, &x);
            else if (!(now & m) && (was & m)) trigger(K_STATUS, M_REMOVED, bit, u, &x);
        }
    }
    have_status = 1;
}
