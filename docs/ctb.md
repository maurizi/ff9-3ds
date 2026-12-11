# Turn-based battles (CTB): design

Issue #6. An option that **replaces FF9's Active Time Battle with Final Fantasy X's Conditional Turn-Based
system**: no real time in battle, each unit's next turn set by its Speed and by the rank of what it just did, an Act
List that shows the coming turns and how a chosen action moves them, and every time-based rule converted to turns.
It is not an ATB that pauses (Memoria's "turn-based" speed): there is no gauge and no clock.

Status: **Phases 1-3 done** (the scheduler, statuses, ranks, Run, the option and the Config rows: §13; the scripted
encounters: §14; the HUD: §15); Phase 4 (hardware passes, the player path on the Old 3DS) next. The decisions taken on the design are in §12.

References: FFX's rules from the fandom pages *Final Fantasy X battle system*, *Rank (Final Fantasy X)*, *Final
Fantasy X statuses*, *Delay (Final Fantasy X)*, and the FFX-Info CTB notes. FF9's rules from the decomp sources cited
below (`decomp/src/ovl_0b/`). The per-encounter script audit is [ctb-script-audit.md](ctb-script-audit.md).

## 1. The option

- A row in the port's options (GAME page, `port/game/field_hud.c`): **BATTLES: ACTIVE / TURNS**, a new
  `SET_CTB` in `port/include/port_settings.h`, kept in `settings.cfg`.
- Read once when a battle starts (`btl_init`), kept for that battle: changing it mid-battle cannot mix the two.
- **Off**: every override below passes straight to the game's own function. The battle is the PS1's to the frame,
  HOLD TO RUN and the ATB bars included.
- **On**: the game's Config screen shows Battle Speed and Battle Style (Active/Wait) dimmed and unchangeable; their
  saved values are kept, so turning CTB off brings them back.

## 2. What FF9 does today (what gets replaced)

Two clocks, both counting down by `atbSpeed`:
- **The ATB** fills every vsync (60 Hz; 50 on PAL): `btl_updateAtb` (btlui.c:439), called from `btlui_updateMenu`.
  `atb += atbSpeed` up to `maxAtb = (60 - Speed) * 160` (btl_init.c). `atbSpeed` comes from the Battle Speed
  setting only (NTSC 8/10/14, PAL 10/12/16), times 3/2 with Haste, 2/3 with Slow. A full gauge opens the party
  member's menu (`btlui_queueMenuUnit`) or fires the enemy's turn script (`evt_battleTrigger(BTL_CMD_ENEMY_TURN)`).
- **Unit timers** run once per battle frame (the battle loop runs every 4th vsync, `vsyncMode = 4`):
  `btl_updateUnitStatus` (btl_status.c:320) subtracts `atbSpeed` from the timed statuses' timers, the
  Poison/Venom/Regen tick timers, Freya's Jump timer and Dagger's Trance eidolon timer.

Both stop together when `btl_isAtbRunning()` is false (Wait mode in a sub-menu, scripted scenes). A unit's command
finishing (`btl_finishCmd`, btl_cmd.c:881) empties its gauge; automatic commands (ids above 0x30: counters, Auto-Potion,
Return Magic, Trance, KO, Auto-Life...) do not.

## 3. The CTB model

**Time is counted in ATB points**, the gauge's own unit, so every FF9 quantity converts without tables.
- Each unit has a **counter**: the ATB points it still needs before its turn (`maxAtb - atb` in FF9's terms).
- The scheduler takes the smallest counter, subtracts it from every active unit, and gives the turn to the unit now
  at 0. **Ties**: party before enemies; the party in slot order, enemies in slot order. Only one unit has its turn at
  a time; the next turn starts once that unit's command and everything it set off (counters, Return Magic,
  Auto-Potion, KO and Trance sequences, enemy reactions) have finished.
- **Turn delay** after a unit acts: `(maxAtb + 4800) * rank / 3`: a rank-3 action costs one FF9 gauge and the time
  an action takes to play (`CTB_ACTION_TIME`, ctb_core.h). Under ATB a unit's gauge doesn't fill while its action
  waits and plays and everyone else's does, so a real turn is a gauge and an action, and Speed weighs less than the
  gauges alone say: a Speed-49 enemy against Speed 23 is 3.4 turns to one by the gauges, about 1.7 played (Prison
  Cage 302 under ATB on the PC host: 7 cage turns to 4 each of Zidane, Steiner and Garnet; the status calibration of
  §16 found the same, a turn about two gauges). A Speed-30 unit's rank 3 is 9600 points, a Speed-20 unit's 11200.
  Everything else that counts in gauges (starting gauges, a script's ATB writes, a revived unit's wait) is scaled
  the same way: a whole gauge is a whole rank-3 turn.
- **Haste** halves and **Slow** doubles the delay set after each action (FFX; FF9's own factors are 2/3 and 3/2).
  Slow landing also doubles the unit's current counter; Haste landing leaves it (FFX). Removing either affects the
  next delay only.
- **Starting counters** are FF9's own starting gauges converted: party and enemies `maxAtb - rand(maxAtb)` as
  `btl_init` rolls them; **preemptive**: party 1 (FF9 sets max - 1), enemies a full rank 3; **back attack**: the
  reverse. FF9's 75-frame freeze of the surprised side (`btlui_updateAtbFreeze`) becomes that full rank-3 start.
  Model parts with `atbSpeed = 0` (tentacles, stems) never get a counter, as they never fill.
- Units with no turns: KO, Petrify, Stop (counter frozen), Jump while airborne, `BTL_UNIT_ATB_ACTIVE` clear, and
  units a script holds (§8). Revived units start at a rank-3 delay (FFX); Petrify and Stop keep their counter.
- **Turn events**: *start of turn* (Regen heals every unit that has it, §4; Defend ends, Sleep/Freeze/Venom/Confuse/Berserk decide the turn),
  the action, *end of turn* (status timers and Poison/Venom count down, §4). A lost turn (Sleep, Freeze, Venom) still
  has both events and costs a rank-3 delay.
- **The menu**: a party member's turn opens the menu exactly as a full gauge does (`btlui_queueMenuUnit`), so the
  game's own command, list and target code runs. Nothing moves while it is open. Only the unit whose turn it is can
  be in the menu: the PS1's △ switch between ready members has nothing to switch to.
- **Enemies**: their turn fires the same script trigger the full gauge does (`BTL_CMD_ENEMY_TURN`, script tag 5);
  the script picks the command (op 0x38). A turn whose script queues nothing costs a rank-3 delay.

The **Act List** is the scheduler run forward on copies of the counters: the next N turns assuming every unit uses a
rank-3 action, and with a candidate action for the current unit, where that puts it. The same function checks the
scheduler: in test builds, every turn taken is compared with the list's prediction at the previous turn, after
known changes (Haste/Slow/Stop/KO/revives, script writes).

Implementation, through link-time overrides (`config/overrides.txt`) with `_game` wrappers as in
`port/game/boosters_battle.c`; each one passes through when CTB is off:

| function | CTB |
|---|---|
| `btl_updateAtb` (btlui.c:439) | the scheduler: gives the next turn through the game's own calls; keeps `unit->atb` = `maxAtb - counter` as a mirror for anything that reads it |
| `btl_isAtbRunning` (btlui.c:158) | true while combat runs and nothing is waiting on the scheduler, so `btl_processCmdQueue`'s gate (btl_cmd.c:430) and the game's other users behave; false inside the unit-status wrapper (below) |
| `btl_updateUnitStatus` (btl_status.c:320) | wrapped so its time-based block (DoT, eidolon, Jump, `btl_tickStatusTimers`) does not run; the rest (tint, KO, Confuse turning) does |
| `btl_finishCmd` (btl_cmd.c:881) | sets the rank delay, then the end-of-turn events |
| `btl_addStatus` / `btl_removeStatus` | Slow landing doubles the counter; Stop freezes it; revival sets rank 3 |
| `btl_setUnitAttr` / `btl_getUnitAttr`, `BTL_ATTR_ATB` (btl_attr.c:387) | script writes become counter writes (§8); reads keep the game's value |
| `btlui_pollEscape` (btlui.c:802), `btlui_updateAtbFreeze` (btlui.c:600) | off: escape is a command (§6); the freeze is the start counter |
| `btl_drawStatusCountdown` (btl_popup.c:500) | Doom/Gradual Petrify show turns left |

## 4. Statuses and other timers

FF9 sets each timed status's timer when it lands (`btl_addStatus`, btl_status.c:194) and counts it down by
`atbSpeed` every battle frame: in one gauge's fill a timer loses `maxAtb / 4` whatever the battle speed, Haste or
Slow. **CTB counts every status in its victim's own turns, exactly**: when a status lands, FF9's timer for that unit
(its scale, Spirit and Speed) is made a whole number of turns, `timer / (maxAtb / 4)` rounded (at least 1, times
the status's balance scale: `ctb_core.c`), and it goes down by exactly one at the end of each of the unit's own turns
(lost turns included, airborne Jump turns excluded). Spirit and Speed keep their roles; the count is exact. A status cast again on a unit that has it starts
over, as FF9's does (`btl_addStatus` sets its timer afresh; FFX's misses instead): CTB sees a timer it didn't leave
there and makes it turns the same way. Doom, Gradual Petrify and the untimed ones don't start over (FF9 skips them).
**Haste** halves the wait to the unit's next turn when it lands (FFX's: the turn comes sooner at once), as Slow
doubles it.

Durations, from the timer's scale on the disc (battle status table, `BTL_COMMON_STATUS_INFO`) and the formulas in
`btl_addStatus`, in the victim's turns:
- Group A, `timerScale * (60 - Spirit) * 8`: turns = `timerScale * (60 - Spr) / (5 * (60 - Spd))`.
- Group B, `timerScale * Spirit * 8`: turns = `timerScale * Spr / (5 * (60 - Spd))`.

| status | group | scale | Spd = Spr = 15 | 25 / 25 | 35 / 35 | Spd 25, Spr 15 | Spd 25, Spr 35 | Spd 40, Spr 25 |
|---|---|---|---|---|---|---|---|---|
| Poison | A | 30 | 6 | 6 | 6 | 7.7 | 4.3 | 10.5 |
| Sleep | A | 25 | 5 | 5 | 5 | 6.4 | 3.6 | 8.8 |
| Slow | A | 40 | 8 | 8 | 8 | 10.3 | 5.7 | 14 |
| Heat, Freeze | A | 20 | 4 | 4 | 4 | 5.1 | 2.9 | 7 |
| **Doom**, **Gradual Petrify** | A | 25 | **5** | **5** | **5** | 6.4 | 3.6 | 8.8 |
| Regen, Shell, Protect | B | 45 | 3 | 6.4 | 12.6 | 3.9 | 9 | 11.2 |
| Haste, Reflect | B | 40 | 2.7 | 5.7 | 11.2 | 3.4 | 8 | 10 |
| Float, Vanish | B | 30 | 2 | 4.3 | 8.4 | 2.6 | 6 | 7.5 |

(Rounded to the nearer whole turn: 5.7 lasts 6, 4.3 lasts 4. Mini has a scale but no timer, `BTL_STATUS_TIMED`
leaves it out.)

**Doom and Gradual Petrify** come out at FFX's 5 for a unit whose Speed equals its Spirit (most of the party, most
enemies within a few points), 4-6 for a typical spread. The count over the unit (`btl_drawStatusCountdown`) is the
turns left, exactly: the timer holds turns - 1 and `countdownStep` is 10.

The real FF9 turn cycle is longer than a gauge's fill (the menu, the queue, the animations run the timers too): §16
measured statuses lasting about half as many turns in ATB play. That is real time, which CTB takes out; the counts
stay one fill a turn, and balance for turn-based play is set by the scales in `ctb_core.c` (§16).

**Damage and healing over time**: each has a per-turn amount, what FF9's ticks (maxHP/16 every `tickScale * base` of
their timer, `btl_initDotTimer`) would give in one turn's fill at the unit's stats, rounded (at least 1), times the
balance scale: Poison `maxHP * (60 - Spd) / (16 * Spr)` (8.75% at 25/25), Venom half that to HP and MP, Regen
`maxHP * (60 - Spd) / (16 * (60 - Spr))` (6.25% at 25/25).
- **Poison and Venom**: that amount at the end of the victim's own turn (FFX's timing, lost turns too); they can KO,
  as in FF9.
- **Regen** (and Auto-Regen), as FFX's: at the start of *every* unit's turn, the share of the per-turn amount that
  the time passed since the last turn makes in the regen'd unit's own rank-3 turn (`ctb_regen_share`; Haste doubles
  the rate and Slow halves it, as FF9's timers run at the gauge's speed). Fractions of an HP carry to the next turn,
  so over a turn of its own the unit gets the per-turn amount exactly, in small heals after each turn instead of one
  in five or more. FFX's formula is `ticks passed * maxHP / 256 + 100`; the time part is about FF9's rate already
  (6.25% a turn at 25/25), and the flat +100 is left out: FF9 hands Regen out early, at a few hundred max HP. No
  heal while KO, Petrified, Stopped or in the air; time without Regen counts for nothing. The status still lasts its
  count of the unit's own turns.

The other statuses:
- **Sleep, Freeze**: the turn comes and is lost (rank-3 delay); a physical hit wakes / shatters as in FF9.
- **Venom**: every turn is lost; it never runs out (FF9: no timer).
- **Stop**: no turns and no timers while it lasts (FF9: the gauge and timers stop); FF9 gives it no timer, so it
  lasts until cured.
- **Heat**: as FF9, acting while heated is KO; the turn still comes.
- **Confuse, Berserk**: the turn is taken automatically (`btl_autoAttack`, as FF9 does on a full gauge).
- **Silence, Blind, Zombie, Trouble, Confuse, Berserk**: no timer in FF9, none here (FFX counts some of them).
- **Defend**: lasts until the unit's next turn (FF9 removes it at the next command).
- **Jump** (`(60 - Spr) * 4 * 10`): Freya's airtime is that timer in her whole turns (`(60 - Spr) / (60 - Spd)`
  rounded, at least 1: 1 at equal stats); her turns in the air pass, the last one is her landing (Spear), and in
  Trance she takes off again with it. Her airborne turns are not turns for her statuses.
- **Dagger's Trance eidolon** (`(60 - Spr) * 200` per summon, btl_finishCmd): the same conversion, made her whole
  turns (5 at equal stats); it comes at the end of the last, as the free command it is.
- **Trance gauge**: no time involved (it fills on damage and empties per action); unchanged.
- **Automatic commands** (Counter, Return Magic, Auto-Potion, Charge!, Cover, Auto-Life, enemy counters and
  reactions): free, as in FF9; they don't move anyone's counter. Auto-Life's revival sets a rank-3 delay.

## 5. Ranks

FFX's scale: 1 instant (Escape, weapon change), 2 quick (Item, Defend, Cheer, Focus), 3 normal (Attack, most
spells), 4 slow (Haste, Holy, the Breaks), 5 and up heavy (Flare 5, Ultima 6). Proposed for FF9 (a table in
`port/game/ctb_ranks.c`, ability id → rank, 3 when absent):

| rank | commands and abilities |
|---|---|
| 1 | Change, Run (§6) |
| 2 | Item, Defend, Focus, Skill: Flee, Detect, What's That!?, Annoy; Blu Mag: Angel's Snack |
| 3 | Attack, Steal (Mug), Jump (take-off), Eat, Cook, Throw; Wht Mag: Cure, Cura, Life, Scan, Panacea, Stona, Esuna, Shell, Protect, Silence, Mini, Reflect, Confuse, Berserk, Blind, Float, Dispel, Might, Jewel, Regen; Blk Mag: Fire, Fira, Blizzard, Blizzara, Thunder, Thundara, Sleep, Slow, Poison, Bio, Osmose, Drain, Demi, Water; Blu Mag: Goblin Punch, LV3 Def-less, Aqua Breath, Matra Magic, Limit Glove, 1,000 Needles, Pumpkin Head, Frog Drop, White Wind, Vanish, Frost, Mustard Bomb, Magic Hammer; Skill: Soul Blade, Lucky Seven, Thievery; Flair/Elan: Chakra, Spare Change, No Mercy, Aura, Curse, Revive, Demi Shock; Dragon: Lancer, Reis's Wind, White Draw, Luna; Dyne: Free Energy, Tidal Flame; Swd Art: Darkside, Minus Strike; Swd Mag: as the spell; Dbl Wht/Dbl Blk (FFX's Doublecast: fixed 3) |
| 4 | Haste, Curaga, Full-Life, Holy, Firaga, Blizzaga, Thundaga, Stop, Death, Break, Comet; Blu Mag: LV5 Death, LV4 Holy, Doom, Roulette, Mighty Guard, Bad Breath, Night, Twister, Earth Shake, Auto-Life; Skill: Sacrifice; Flair/Elan: Countdown; Dragon: Dragon Breath, Six Dragons, Cherry Blossom, Dragon's Crest; Dyne: Scoop Art, Shift Break; Swd Art: Iai Strike, Power/Armor/Mental/Magic Break, Charge!, Thunder Slash; summons: Shiva, Ifrit, Ramuh, Carbuncle |
| 5 | Flare, Meteor, Doomsday; Dyne: Stellar Circle 5, Meo Twister; Swd Art: Stock Break, Climhazzard, Shock; summons: Atomos, Odin, Leviathan, Fenrir, Phoenix |
| 6 | Dyne: Solution 9, Grand Lethal; summons: Bahamut, Ark, Madeen |

- Swd Mag uses the spell's rank (Swd Mag Flare 5). Seiken (Steiner and Beatrix guest) the Swd Art's.
- Trance abilities (Dyne, Elan, Dbl Wht/Blk, Seiken) keep their base ability's rank: Trance's own speed is that
  it acts more powerfully per turn, as in FF9.
- **Enemies**: rank 3 for every ability, with per-encounter overrides where the audit (§8) or play finds a fight
  that needs it (a boss's big attack taking it longer to come back, for instance).
- **Dbl Wht/Dbl Blk** at a fixed 3 lets two -ga spells cost one normal turn (FFX's Doublecast does the same); the
  alternative is the higher of the two spells' ranks (§12).

## 6. Escaping

FF9's escape is holding L1+R1: every 62nd vsync (`BTLUI_ESCAPE_HOLD_FRAMES`) one roll of `btl_rollFlee` (about
12.5% between equal levels), while time runs. CTB has no running time, so escape becomes a **Run** command:
- A rank-1 command (a button next to DEFEND and CHANGE; L1+R1 picks it as before). It makes as many of FF9's rolls
  as a rank-1 delay of the runner would have taken at the normal battle speed: `maxAtb / 3 / (10 * 62)`, about 3 at
  Speed 25 (~33% between equal levels), 4 at Speed 15. Fights that can't be escaped say so as before
  (`btl_tryEscape`).
- Zidane's Skill Flee stays the sure escape it is, at rank 2.
- The rolls come from the release's own constants (`BTL_ATB_SPEED_NORMAL`, `BTLUI_ESCAPE_HOLD_FRAMES`). Every
  release runs at 60 Hz in the port (`PAL_TV 0`: PAL's 50 Hz clocks and ATB steps are the decomp's `#if PAL_TV`), so
  PAL's are NTSC's.

## 7. Battle HUD

**Top screen: the Act List**, as FFX's: a framed column in the top screen's top-right corner, over the battle, five
square rows (the portraits' shape), scrolled with L / R (first designed as a strip in the 28-pixel margin beside the picture, then a
column of large slots over its edge: the play-tester's review asked for FFX's).
- Party slots are the battle portraits (`BTL_COMMON_PORTRAITS`, the cards' faces). Enemy slots are FFX-style plain
  tiles with the enemy's name shortened and a letter when there are several of a kind (GOBLN A / B), the same letter
  as on the targeting buttons. Bosses get the same tiles: Tetra Master card art exists for too few of them (Ozma,
  Hades, Tantarian, Ash; no Black Waltz, Beatrix, Kuja or Necron) to be worth a second style.
- **Previews in the strip**: with a command, spell, item or target highlighted, a ghost of the current unit's slot
  shows where it lands; Haste, Slow or Stop on a target moves or removes that target's slots; Dagger's eidolon has
  its own slot.
- The strip sits at screen depth in 3D (no parallax), outside the masked edge.
- Nothing else changes on top: the scene, the ability banner, the target hand, the game's ready marker, damage
  numbers. The Doom and Gradual Petrify numbers over a unit count its turns.

**Bottom screen** (`port/game/battle_ui.c`), small changes only:
- HOLD TO RUN becomes a **RUN** button with DEFEND and CHANGE (the top band keeps PAUSE and fast-forward).
- The cards lose the ATB bar; the Trance bar takes its place. No turn counts on the cards.
- Tapping another ready member's card (the PS1's △) is gone; the card of the unit whose turn it is stays marked.
- Lists keep their 6 rows; the target panel is unchanged apart from the enemy letters.
- `docs/ui-design.md`'s Battle section is updated with it.

## 8. Battle scripts

Enemy AI is event script; scripts see the ATB through the unit property `BTL_ATTR_ATB` (0x28) and use real time
through `WAIT` and the field countdown timer. The full per-encounter audit is [ctb-script-audit.md](ctb-script-audit.md);
the rules:

**ATB writes** (`btl_setUnitAttr`), mapped through `counter = maxAtb - value`, which is exact in ATB points:
- `atb = maxAtb` ("act now": preemptive turns, friendly monsters, reactions): counter 0, its turn comes next.
- `atb = maxAtb - 1` (Ozma, Lani, Ralvurahva, Black Waltz 2, Blank): counter 1, next after anyone already at 0.
- `atb = maxAtb / 2` (Tiamat, Kraken): half a rank-3 delay.
- `atb = 0` (Zorn & Thorn on a hit, Catoblepas, Sand Golem, Ragtime Mouse; Black Waltz 3 and Mistodon on some
  party members at the start): a full rank-3 delay.
- **Held at 0 every frame** (Prison Cage 301 and 302): no turns while held; the counter resumes from a rank-3 delay
  when released. While a script holds anyone, the units it leaves free get no turn before their time: their counters
  run down at their gauges' rate each frame, as FF9's gauges fill (302 holds everyone but the cage through its
  messages: without this the cage took two extra turns before Zidane's first; with it the first ten turns are ATB's). 302 holds everyone through message steps it counts in frames: a scripted pause.
- **Re-filled every frame while a condition holds**: Hades 191 and Tonberry 872-874 all battle; Feather Circle /
  Garuda once the last enemy alive; Ozma and Kraken after each of their turns; Wyerd, Zorn & Thorn 74, Chimera in
  some states; Beatrix 4/73/299 once beaten (her next turn ends the fight). In ATB the unit acts back to back as fast
  as its animations allow, the party's gauges still filling during those animations. In CTB a counter held at 0 would
  take every turn, so a fill gets a cadence: an enemy filled again before a party turn has ended since its own last
  turn waits for the next party turn to end, then acts. It acts once after each party turn (in ATB the party fills
  roughly once in the time of one or two enemy animations). One rule for every encounter, no per-encounter tables.
- **Event fills** (friendly monsters asking again, the last enemy alive, Epitaph and Ash follow-ups, Chimera and Lamia
  counters): counter 0, under the same cadence (a fill made during a party's turn, a counter or an item given, is
  given when that turn ends).
- **Turn commands from a counter handler** (op 0x38 level 3, Lamia 327): taken at once as a free action, as FF9
  queues them outside the gauge.
- **Reads** of `BTL_ATTR_ATB` return 0xFFFFFF in the game (btl_getUnitAttr has no case for it); scripts that test it
  (Prison Cage 302, Ralvurahva 76) keep getting that value.
- `BTL_ATTR_TERRA_HOMING` (Zorn & Thorn 835): fills the gauge and queues the summon: counter 0.

**Real time in scripts**:
- `WAIT n` in a loop counts battle frames. Animation and camera waits are not turns and stay as they are. Waits that
  pace the AI (an enemy that does something every n frames) are listed in the audit; they become turns.
- **The field countdown timer** (`EVT_SYSVAR_TIMER_SECONDS`/`_ENABLED`): Festival of the Hunt (12-14, 20, 30-35),
  Alexandria's soldiers (62-64), Zorn & Thorn 74, Tantarian 930. Its seconds keep running in battle on the PS1,
  menus included. With CTB it runs only while an action plays: time spent choosing costs nothing, the actions'
  length still does (the Festival's score depends on how many fights fit in the time). Checked per fight in Phase 2.
- **Scripted phases** (`BTL_SETVAR_STOP_COMBAT`, `EVT_GB_BATTLE_NO_HUD`): the scheduler gives no turns while combat is
  stopped, as the gauges don't fill; the counters carry over when combat resumes.

## 9. Supporting abilities and items

- **Auto-Haste / Auto-Regen / Auto-Float / Auto-Reflect / Auto-Life** (permanent statuses, no timers): unchanged.
- **Alert** (no back attacks), **Initiative** (more preemptive strikes): unchanged, they act on the encounter roll.
- **Counter, Eye 4 Eye, Return Magic, Auto-Potion, Cover**: free, as FF9 (§4).
- **Chemist, Clear Headed, Insomniac...**: no timing involved.
- Items that cast timed statuses use §4's conversion; Phoenix Down revives with a rank-3 delay.

## 10. Testing

- PC host unit tests of the scheduler (`tests/` or a `--ctb-test` mode): ties, Haste/Slow, Stop, revives, script
  writes, start counters, status countdowns and DoT against the formulas above.
- The Act List self-check (§3) in every test build: a turn that doesn't match the prediction is logged.
- The calibration in §4 (statuses' real life in turns under ATB, PC host).
- Scenario runs (`docs/scenario-testing.md`) of the scripted fights: Prison Cage 301/302, Black Waltz 2/3 294/296,
  Zorn & Thorn 74/835, Hades 191, Ozma 57/211, Lani 83, Ralvurahva 76, Tiamat/Kraken 933/934, Mistodon, Ragtime
  Mouse, the friendly monsters, Festival of the Hunt, Beatrix 4/73/299, Blank 337, preemptive and back attacks, Jump
  in Trance, the eidolon, Dbl Wht/Blk, counters.
- With the option off: the existing battle scenarios must give the same frames as before (it is the PS1's battle).
- Then the real player path (New Game / Continue) in Azahar and on the Old 3DS.

## 11. Phases

0. **This design**, the rank table, the script audit. (now)
1. **Scheduler and statuses**: the option, the overrides of §3, the §4 conversions, ranks, Run, unit tests, the
   calibration.
2. **Scripted encounters**: the §8 mappings, the continuous-ready cadences, the countdown timer, scenario runs.
3. **HUD**: the Act List strip and previews, the bottom-screen changes, the Config rows dimmed, docs.
4. **Emulator and hardware passes**, the real player path.

## 12. Decisions

Taken with the design review (2026-12-09):
1. **Doom / Gradual Petrify**: the conversion of §4 (5 turns at equal Speed and Spirit), not a fixed 5.
2. **Haste / Slow**: FFX's halve/double.
3. **Dbl Wht / Dbl Blk**: fixed rank 3.
4. **Run**: rank 1, about a third of a turn's worth of FF9's flee rolls.
5. **The countdown timer**: runs only while actions play.
6. **Ranks**: the table of §5 as it stands; moved by play testing.
7. **Act List**: no portraits for enemies, bosses included (plain FFX-style tiles).

## 13. Phase 1 as built

- `port/game/ctb_core.c`: the scheduler's arithmetic and the rank table, no game headers; `make test-ctb`
  (`tests/ctb/ctb_test.c`) checks picks and ties, delays, Haste/Slow, the Speed ratio over 60 turns, ranks, Doom's 5
  turns for Speed 10-50 and Run's rolls.
- `port/game/ctb.c`: the game's side. Hooks: `btlui_updateMenu`'s `btl_updateAtb` and `btlui_pollEscape` calls
  (config/patches.txt); `btlui_init` (the option latched), `btl_isAtbRunning` and `btl_updateUnitStatus` (renames.txt).
  Nothing else of the game is replaced: Slow landing, revivals, new units and script ATB writes are seen by comparing
  each unit's statuses and ATB with the last look, each vsync.
- A turn ends once the unit's command and everything queued after it are done (no current command, nothing runnable in
  the queue, no menu up). An enemy turn whose script queues nothing for 600 vsyncs ends (logged).
- Statuses: as §4 (exact turns since §16's revision). Jump's
  timer is not a status timer here: her airtime is one turn, and her landing (Spear) is that turn.
- Run: L1 + R1 (once per press) or the RUN button, during the unit's command menu. A fight that can't be escaped says
  so and the turn stays.
- The Config screen: ATB and Battle Speed dim (titles and choices grey; Battle Speed's Slow/Fast words are the
  game's) and Left/Right/taps leave them, while the option is TURNS.
- The option: a sixth options page, BATTLE (settings.cfg `battle_turns`), so the others keep their numbers.
- Verified on the PC host (`FF9_CTB_LOG=1` logs every turn, `FF9_CTB_ADD="UNIT:MASK,..."` adds statuses through
  `btl_addStatus` when combat starts): `tests/scenarios/ctb_disc1_basic.cfg` and others: turn order against the
  counters, Doom KO on the 5th turn, Poison, Regen, Haste (delay halved, gone after 4 turns), Slow (counter doubled on
  landing, delays doubled), Sleep (5 lost turns), Stop (counter frozen, no turns), KO (frozen), Freya's Jump and
  landing, Run (escapes from 67, "Can't escape!" from 21 and 30), the Masked Man (336) to its scripted end. With the
  option off, a battle scenario plays through to its rewards as before. In Azahar: the 3DS build's CTB battle.
- Not done yet: the calibration of §4 (FF9's real turn cycle under ATB); Dagger's Trance eidolon (written, not
  played); the Act List self-check (with the strip, Phase 3); every script mapping beyond `counter = maxAtb - atb`
  (Phase 2).

## 14. Phase 2 as built

- **Script writes**, all through one function (`written` in `port/game/ctb.c`), from the ATB value seen each vsync:
  - a value v: counter `maxAtb - v` (max: 0, max - 1: 1, max / 2: half a rank-3 delay);
  - 0: a full rank-3 delay; 0 again within 12 vsyncs (three of the scripts' battle frames) is a **hold**: the unit
    takes no turns while it lasts (Prison Cage 301/302). The units' ATB mirror is never 0, so a script's 0 always shows;
  - a fill (counter 0 or 1) of an enemy that has had a turn with no party turn ended since: kept until the next party
    turn ends (the cadence of §8). A later empty cancels it (Lamia's turn command from a counter empties her gauge when
    it ends, as in FF9);
  - writes to the unit whose turn it is (Ozma's and Kraken's re-arm when their turn is over) are kept and applied when
    the turn ends, after its rank delay; the game's own empty at the end of the command is not one.
- **The countdown timer** keeps its time while no command is being performed in combat (`port_ctb_timer_frozen`,
  around `game_updateTimer` in field_hud.c): choosing costs nothing. Play time still counts.
- **Battle assistance** (booster): its "ATB kept full" is off with turns (it would give the party every turn).
- **Test knobs**: `FF9_CTB_TIMER=SECONDS` starts the countdown when combat starts; the turn log shows the time left.
- **Played on the PC host** with turns on (synthetic parties, Cross every 30 frames, `FF9_CTB_LOG=1`), no hangs:
  Sealion/Black Waltz 1 (21), Beatrix (4), Festival (12), Wyerd (23), Ozma (57, 211), soldiers (62), Zorn & Thorn (74,
  835), Lani (83), Feather Circle (102), Mistodon (114), Hades (191), Black Waltz 2/3 (294, 296), Prison Cage (301, 302),
  Sand Golem (316), Lamia (327), Bomb (334), Catoblepas (340), Mimic (45), Malboro (46), Epitaph (464), Ash (568),
  Tonberry (872), Tiamat (933), Kraken (934), Chimera (940), Ragtime Mouse (941). Hades and Tonberry act once after each
  party turn; longer enemy runs seen are their own speed (Speed 50 bosses: a rank-3 delay of 1600 against the party's
  4000-6400) or a party mostly KO. Prison Cage 302's hold: the party and the second cage wait while the first cage
  acts, until the script's message steps (counted in frames) let them go, as its lone gauge would fill in FF9.
- **The countdown**: on a 100-second timer, the 228 vsyncs between two party turns cost it 152 frames (the menu's
  time free), an enemy turn's 556 vsyncs 544.
- **The rest, with fixtures that reach them** (all with turns on, no hangs):
  - friendly monster Nymph 188 on disc 2 (on disc 1 its background isn't on the disc): it asks first; Zidane gives
    item 254 (`cast=14,254,0,16`: `cast=` takes an item id for the Item command), a rank-2 turn; its react fill comes
    right after his turn; after the last item its reward scene and END;
  - Ralvurahva 76: at HP <= 10000 its one-shot max - 1 gives it the next turn, then the scripted end (the fixture's
    return field 2054 isn't on disc 2: after the battle only);
  - Ozma 57/211 (level 99, Battle Assist, Shell and Protect through `FF9_CTB_ADD`): its re-arm after each turn waits
    for the party's turn; longer runs are its Speed (1600 delays) with most of the party down. Its first Doomsday
    wipes an unequipped party: the same under ATB;
  - Kraken 934 with both tentacles at 1 HP (`enemy_hp.1/2=1`, Vivi's Thundaga on all through `cast=`): with both down
    it re-arms after every turn and acts once after each party turn, never twice in a row;
  - Terra Homing 835 with Eiko (`preset.0=6` on slot 6, which holds Marcus at story 10000): her message, the summon,
    the fight's story end, without a turn given (the script queues it);
  - Wyerd 23 at its third fight (`event.200=2`): both specials at once, as in ATB.
- **Frame-timed script logic**: audited (ctb-script-audit.md, "Frame-timed logic"): only the countdown timer counts
  real time in a way that matters; the rest is pacing inside scripted scenes.

## 15. Phase 3 as built

- **The Act List** (`port/game/ctb_hud.c`), drawn into the top screen's UI list (field_hud.c `top_draw`, battle mode)
  each frame of combat with turns on:
  - a framed panel 8 pixels in from the top screen's top-right corner, the game's window box (win_drawBox: on the Old
    3DS its tiled edges and fill dropped out every fourth VBlank, the renderer's VRAM-copy check leaking from the
    battle's list into the top screen's and reading a texture-windowed sprite's raw coordinates: fixed in render.c): five rows of 26x26 (75% of the portraits' size, the play-tester's)
    pixels from 16 turns ahead, scrolled with L / R alone (repeat as the game's lists; in the command menu or between
    turns, the target window keeps them as ONE / ALL; L + R is Run), back to the top at each turn; the game's scroll
    arrows (UI_SPRITE_SCROLL_UP/DOWN) where turns are hidden;
  - enemy units hidden or untargetable left out of the list (their turns still run, unseen, as in FF9: the Masked
    Man's fight has two such units, one acting);
  - `port_ctb_forecast` (ctb.c): the turn now, then the scheduler run forward on copies of the counters, every
    unit's next turn a rank-3 delay (Haste, Slow) after its last; held-back fills counted in once a party member is
    choosing; held, stopped or KO units out;
  - party rows: the portrait's whole 32x32 face at 24 pixels, smoothed (the card's own HUD image and slot), on dark blue (a band of
    the face cut off too much: the play-tester's review); enemy rows: the name's first 4 letters, the letter under
    them, in the small font on FFX's red;
  - while targeting, FF9's hand (its target cursor, ui_drawHand) from the left at each turn of the unit(s) aimed at
    (the turn now has its white frame: no second marker);
  - the preview: in the command menu the highlighted command (its single ability: Attack, Defend, Change...), in a
    list the ability under the cursor, while targeting the chosen one and the units marked; its rank places the
    member's own next slot (framed yellow), and Haste, Slow and Stop on the marked units change theirs. Items rank 2.
- **Bottom screen** (`battle_ui.c`): RUN, a tap (once per touch) that runs the member's Run (ctb.c); the cards
  without the ATB bar, the Trance bar where it was; the enemies' target buttons with the letters (same function as
  the tiles, `port_ctb_enemy_letter`).
- **The self-check** (FF9_CTB_LOG): when a turn ends the list's next unit is kept; at the next turn a different unit
  is logged unless something it can't foresee happened between (a script's write, a status that changes turns, a KO).
  0 differences in 214 turns over six fights (21, 191, 302, 327, 74, 872). `FF9_CTB_LOG` also logs the preview
  each time it changes (any build: the PC host draws no top screen): Vivi's Focus (rank 2) moves her next turn from
  4th to 3rd.
- **Seen in Azahar** (3DS test builds): the strip in a fight (Sealion and Black Waltz 1), the tiles, the turn now and
  the preview frame; the Tonberries' A / B / C on tiles and target buttons; the FFX-style panel, its scroll (R1 / L1;
  `FF9_CTB_LOG` logs it); RUN; the cards.
- **The player's path**: a random battle from the disc 1 world map with turns on, to its rewards and back to the map
  (PC host).
- Not done yet: Haste/Slow/Stop previews seen in play (written, not exercised: the test parties have no Haste).
- **Old 3DS** (2026-12-09, the hardware agent, `--quiet`): Sealion and Black Waltz 1 (21), Cross every 30 frames, 3600
  frames, with the option on and off: both at full speed (median 2006 ms a 120-frame beat, the same one slow beat of
  2239 at the battle's start in both). The presents take more with turns on in the fight's second half, 700-800 ms a
  beat against 400-470 (about 2.5 ms a frame): the top screen's UI list the Act List needs each frame. Not yet tried:
  a heavier fight (summons, several enemies) where that could cost frames.

## 16. Calibration, and the follow-ups of the review (2026-12-09)

- **Statuses against real ATB play.** With the option off and `FF9_CTB_CALIB=1`, ctb.c counts each unit's own turns
  while the statuses `FF9_CTB_ADD` lays on it last, laying each again when it ends; logged against the turns CTB gives.
  Sealion and Black Waltz 1 (21), the party Defending (`cast=4,179`), Active mode, Cross every 30 / 90 / 180 frames,
  40 000 frames, 78 samples each: they lasted **0.49 / 0.47 / 0.36** of those turns (the menu, the queue and the
  animations run FF9's timers too). A first answer halved the turns to match; the review found that too short and
  the "about" wrong for a turn-based game.
- **Exact turns** (the review's model): every timed status a whole number of its victim's own turns, from FF9's
  formula at its stats, one less at the end of each; Poison, Venom and Regen once a turn with the amount FF9's rate
  gives a turn (§4); the eidolon's interval and Jump's airtime in whole turns. Balance for turns: the scales in
  `ctb_core.c` (`duration_scale`, `dot_scale`), all 1/1 (FF9's) for now. Checked under the option (`FF9_CTB_LOG`
  logs each landing's count and each tick): Doom 5 (4, 3, 2, 1, KO at the 5th), Haste 4, Regen 5 with exactly 5 heals
  of +28, Poison 6 with exactly 6 of -34. `make test-ctb` checks the counts and amounts.
- **Japanese**: the Act List's enemy rows show as much of the name as fits, drawn and measured by the game's own text
  code (`fit_name`: whole characters, two-byte codes from the font's `extCode` and the kanji font's `codeBase`), any
  release's: トンベ (トンベリ) A / B / C, in the JP build in Azahar.
- **PAL**: the port runs every release at 60 Hz with the decomp's `PAL_TV 0` (Makefile `VERSION_DEFS`): PAL's 50 Hz
  clocks and ATB steps are NTSC's there. Run's rolls take the release's own `BTL_ATB_SPEED_NORMAL` and
  `BTLUI_ESCAPE_HOLD_FRAMES`.
- **Decomp**: R42 updated with what the port found (Wyerd's count, `EVT_GB_BATTLE_AI_FLAGS`, `BTL_GETVAR_LOAD_FLAGS`);
  R42 and F42 handed to a decomp session.

