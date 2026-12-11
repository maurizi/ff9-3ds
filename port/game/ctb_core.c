/* Turn-based battles: the scheduler's arithmetic and the rank table (ctb_core.h; docs/ctb.md §3 and §5). No game
 * headers: the command and ability ids are the game's (decomp/include/ff9_ids.h, the game's own text). */
#include "ctb_core.h"

static int before(const CtbSlot *a, int ia, const CtbSlot *b, int ib) {
    if (a->counter != b->counter) return a->counter < b->counter;
    if (a->party != b->party) return a->party > b->party;
    if (a->order != b->order) return a->order < b->order;
    return ia < ib;
}

int ctb_pick(CtbSlot *s, int n) {
    int best = -1;
    for (int i = 0; i < n; i++)
        if (s[i].ready && (best < 0 || before(&s[i], i, &s[best], best))) best = i;
    if (best < 0) return -1;
    int32_t t = s[best].counter > 0 ? s[best].counter : 0;
    for (int i = 0; i < n; i++)
        if (s[i].ready) s[i].counter = s[i].counter > t ? s[i].counter - t : 0;
    return best;
}

int32_t ctb_delay(int32_t maxAtb, int rank, int haste, int slow) {
    int32_t d = (maxAtb + CTB_ACTION_TIME) * rank / 3;
    if (haste && !slow) d /= 2;
    else if (slow && !haste) d *= 2;
    return d > 0 ? d : 1;
}

int ctb_forecast(const CtbSlot *s, int n, const int32_t *delay, int *out, int count) {
    CtbSlot c[CTB_UNITS];
    if (n > CTB_UNITS) n = CTB_UNITS;
    for (int i = 0; i < n; i++) c[i] = s[i];
    int k = 0;
    while (k < count) {
        int i = ctb_pick(c, n);
        if (i < 0) break;
        out[k++] = i;
        c[i].counter = delay[i];
    }
    return k;
}

/* ---- balance (docs/ctb.md §4): every status's duration and the per-turn amounts, as a fraction of FF9's rates in
 * turns. 1/1 is FF9's own. Change these to rebalance for turns. ---- */
static const struct { uint8_t num, den; } duration_scale[32] = {
    [16] = {1, 1}, /* Poison */
    [17] = {1, 1}, /* Sleep */
    [18] = {1, 1}, /* Regen */
    [19] = {1, 1}, /* Haste */
    [20] = {1, 1}, /* Slow */
    [21] = {1, 1}, /* Float */
    [22] = {1, 1}, /* Shell */
    [23] = {1, 1}, /* Protect */
    [24] = {1, 1}, /* Heat */
    [25] = {1, 1}, /* Freeze */
    [26] = {1, 1}, /* Vanish */
    [27] = {1, 1}, /* Doom */
    [29] = {1, 1}, /* Reflect */
    [30] = {1, 1}, /* Jump (her airtime) */
    [31] = {1, 1}, /* Gradual Petrify */
};
static const struct { uint8_t num, den; } dot_scale[32] = {
    [1] = {1, 1},  /* Venom, HP and MP */
    [16] = {1, 1}, /* Poison */
    [18] = {1, 1}, /* Regen */
};

int ctb_turns(int32_t timer, int32_t maxAtb, int bit) {
    int32_t fill = ctb_fill_time(maxAtb);
    int num = 1, den = 1;
    if (bit >= 0 && bit < 32 && duration_scale[bit].den) num = duration_scale[bit].num, den = duration_scale[bit].den;
    if (fill <= 0 || timer <= 0) return 1;
    int64_t t = (int64_t)timer * num * 2 / ((int64_t)fill * den); /* (twice: rounded to the nearer whole turn) */
    int n = (int)((t + 1) / 2);
    return n > 0 ? n : 1;
}

int ctb_dot(int max, int32_t maxAtb, int tickScale, int base, int bit) {
    if (max <= 0) return 0;
    int num = 1, den = 1;
    if (bit >= 0 && bit < 32 && dot_scale[bit].den) num = dot_scale[bit].num, den = dot_scale[bit].den;
    int64_t per = (int64_t)16 * (tickScale > 0 ? tickScale : 1) * (base > 0 ? base : 1) * den;
    int64_t v = ((int64_t)max * ctb_fill_time(maxAtb) * num + per / 2) / per;
    return v > 0 ? (int)v : 1;
}

int ctb_regen_share(int perTurn, int32_t elapsed, int32_t turnTime, int32_t *frac) {
    if (perTurn <= 0 || elapsed <= 0 || turnTime <= 0) return 0;
    int64_t v = ((int64_t)perTurn * elapsed * 65536 + turnTime / 2) / turnTime + *frac; /* (to the nearer 1/65536) */
    int n = (int)((v + 32768) >> 16);                                                 /* (and to the nearer HP) */
    *frac = (int32_t)(v - (int64_t)n * 65536);
    return n;
}

int ctb_run_rolls(int32_t maxAtb, int atbSpeed, int holdFrames) {
    int per = atbSpeed * (holdFrames + 1);
    int r = per > 0 ? (int)(maxAtb / 3 / per) : 1;
    return r > 0 ? r : 1;
}

/* ---- ranks (docs/ctb.md §5) ---- */
enum { /* BTL_CMD_* (ff9_ids.h) */
    CMD_DEFEND = 0x04, CMD_FLEE = 0x05, CMD_CHANGE = 0x07, CMD_FOCUS = 0x0D, CMD_ITEM = 0x0E, CMD_THROW = 0x0F,
    CMD_DBL_WHT = 0x15, CMD_DBL_BLK = 0x17, CMD_ENEMY_TURN = 0x2F,
};

/* action abilities 0x00-0xBF (the menu's ability names): rank, 0 for the normal 3 */
static const uint8_t ability_rank[0xC0] = {
    /* Wht Mag / Blk Mag */
    [0x03] = 4, /* Curaga */
    [0x06] = 4, /* Full-Life */
    [0x0D] = 4, /* Haste */
    [0x18] = 4, /* Holy */
    [0x1B] = 4, /* Firaga */
    [0x1F] = 4, /* Blizzaga */
    [0x23] = 4, /* Thundaga */
    [0x24] = 4, /* Stop */
    [0x2A] = 4, /* Comet */
    [0x2B] = 4, /* Death */
    [0x2C] = 4, /* Break */
    [0x2E] = 5, /* Meteor */
    [0x2F] = 5, /* Flare */
    [0x30] = 5, /* Doomsday */
    /* summons (0x31-0x4A, with Swd Mag's spells between them) */
    [0x31] = 4, /* Shiva */
    [0x33] = 4, /* Ifrit */
    [0x35] = 4, /* Ramuh */
    [0x36] = 4, /* Swd Mag Firaga */
    [0x37] = 5, /* Atomos */
    [0x3A] = 5, /* Odin */
    [0x3B] = 4, /* Swd Mag Blizzaga */
    [0x3C] = 5, /* Leviathan */
    [0x3E] = 6, /* Bahamut */
    [0x40] = 6, /* Ark */
    [0x41] = 4, /* Swd Mag Thundaga */
    [0x42] = 5, [0x43] = 5, /* Fenrir */
    [0x44] = 4, [0x45] = 4, [0x46] = 4, [0x47] = 4, /* Carbuncle */
    [0x48] = 5, /* Phoenix */
    [0x4A] = 6, /* Madeen */
    /* Blu Mag */
    [0x4E] = 4, /* LV5 Death */
    [0x4F] = 4, /* LV4 Holy */
    [0x51] = 4, /* Doom */
    [0x52] = 4, /* Roulette */
    [0x54] = 4, /* Mighty Guard */
    [0x56] = 4, /* Bad Breath */
    [0x5A] = 4, /* Night */
    [0x5B] = 4, /* Twister */
    [0x5C] = 4, /* Earth Shake */
    [0x5D] = 2, /* Angel's Snack */
    [0x64] = 4, /* Auto-Life */
    /* Skill */
    [0x65] = 2, /* Flee */
    [0x66] = 2, /* Detect */
    [0x67] = 2, /* What's That!? */
    [0x69] = 2, /* Annoy */
    [0x6A] = 4, /* Sacrifice */
    /* Dyne */
    [0x6F] = 4, /* Scoop Art */
    [0x70] = 4, /* Shift Break */
    [0x71] = 5, /* Stellar Circle 5 */
    [0x72] = 5, /* Meo Twister */
    [0x73] = 6, /* Solution 9 */
    [0x74] = 6, /* Grand Lethal */
    /* Dragon */
    [0x77] = 4, /* Dragon Breath */
    [0x7A] = 4, /* Six Dragons */
    [0x7B] = 4, /* Cherry Blossom */
    [0x7C] = 4, /* Dragon's Crest */
    /* Flair / Elan */
    [0x84] = 4, [0x8C] = 4, /* Countdown */
    /* Swd Art */
    [0x8F] = 4, /* Iai Strike */
    [0x90] = 4, [0x91] = 4, [0x92] = 4, [0x93] = 4, /* Power, Armor, Mental, Magic Break */
    [0x94] = 4, /* Charge! */
    [0x95] = 4, /* Thunder Slash */
    [0x96] = 5, /* Stock Break */
    [0x97] = 5, /* Climhazzard */
    [0x98] = 5, /* Shock */
    /* commands' own abilities */
    [0xB3] = 2, /* Defend */
    [0xB6] = 1, /* Change */
    [0xBC] = 2, /* Focus */
    [0xBD] = 5, /* Swd Mag Flare */
    [0xBF] = 5, /* Swd Mag Doomsday */
};

int ctb_rank(int cmdNo, int subNo) {
    switch (cmdNo) {
    case CMD_CHANGE: return 1;
    case CMD_DEFEND: case CMD_FOCUS: case CMD_ITEM: case CMD_FLEE: return 2;
    case CMD_THROW: return 3;
    case CMD_DBL_WHT: case CMD_DBL_BLK: return 3; /* (FFX's Doublecast: two spells, one normal turn) */
    case CMD_ENEMY_TURN: return 3; /* (enemies: per encounter where a fight needs it, docs/ctb.md §5) */
    }
    if (subNo >= 0 && subNo < 0xC0 && ability_rank[subNo]) return ability_rank[subNo];
    return 3;
}
