# Battle scripts and the ATB: audit for the turn-based option

What every battle script does with the ATB gauge or with real time, for [ctb.md](ctb.md) §8. Every encounter on the
four NTSC-U discs (562 distinct) was scanned; **148** touch the gauge or the field countdown timer, and each one is in
exactly one row below (identical scripts grouped).

How it was made (re-runnable, nothing kept from the disc):
- each encounter bundle's event scripts disassembled with `decomp/tools/evtscript/evtdis.py`, with op 0x38 read as
  one byte (the tool's table says three: docs/decomp-requests.md F42; read as three, 7 encounters fail and 316-318,
  327 and part of 934 were missed);
- expressions turned to infix (`decomp/src_equiv/main/script_text.c` evt_runExpr: postfix, `0x79 n` battle var n,
  `0x29 p` unit property p, `0x2D` assignment to every unit in a mask, `0x2B` first unit's value); `BTL_ATTR_ATB` is
  property 0x28, `BTL_ATTR_MAX_ATB` 0x27, `BTL_ATTR_TERRA_HOMING` 0x4E; `EVT_SYSVAR_TIMER_SECONDS` 17 and
  `_ENABLED` 21;
- every write classified by reading its function, then a reachability pass over the loop functions (script
  locals starting at 0, flags they set followed, unknown conditions both ways) to catch writes reached on every pass.

Names: `bv1` the object's own unit, `party`/`enemies` the side masks (battle vars 2/3), `vd6_*` the object's
locals, `vd4_*`/`vd5_*`/`vdd_*`/`vde_*` shared script variables. `0x22 u= 1` (next to most fills) is a separate unit
flag. Party character ids (`party.0x42`) are quoted as the scripts use them, names tentative.

Patterns: **ONESHOT_START** fills or empties once near the start; **ONESHOT_EVENT** once when a condition first
holds; **EVENT_REACT** in a counter/react handler (once per hit or command); **CONTINUOUS_READY** re-filled every
frame while a condition holds (back-to-back turns in ATB); **HOLD_ZERO** held at 0 every frame; **TIMER** reads the
field countdown.

**Status:** handled by one rule for every encounter (ctb.md §8, §14): writes read as counters, repeated 0 as a hold,
repeated fills given once after each party turn. The table's "CTB mapping notes" were the starting point; §14 lists
the encounters played.

## Needing special care

- **Continuous refills** (would take every turn under CTB unless given a cadence): Hades 191 (all battle), Tonberry
  872-874 (all battle), Feather Circle / Garuda 102, 257, 260, 862, 863, 912 (once the last enemy alive), Ozma 57/211
  (max - 1 after each of its turns), Kraken 934 (full or half after each turn, by tentacles lost), Wyerd 23/24 (while
  shared `vd4_c8 & 7` is 3 or 4: unidentified, R42), Zorn & Thorn 74 (while powered up), Chimera 940/947/954/955
  (during its counter chain), Beatrix 4/73/299 (once beaten, until her turn ends the battle).
- **Held at 0**: Prison Cage 301 (the party and one cage while the other opens) and 302 (everyone, for frame-counted
  message steps: these must become a scripted pause).
- **Real time**: the countdown fights (Festival of the Hunt, Alexandria soldiers, Zorn & Thorn 74, Tantarian 930)
  and Prison Cage 302's frame counters.
- **ATB reads** (always 0xFFFFFF in the game): Ralvurahva 76 and Prison Cage 302 test `atb != maxAtb`, always true.
- **Turn commands from counter handlers**: Lamia 327 (op 0x38 level 3), Sand Golem 316-318.
- **Disassembly to recheck** before porting: Mimic 45/51 around 0x12a-0x13a; the switch (op 0x0B) targets of Prison
  Cage 301/302, Ozma, Kraken (the tool doesn't follow jump tables).

## The table

| ids | enemies | pattern(s) | what the script does (short, precise: function tag, condition, target) | CTB mapping notes |
|---|---|---|---|---|
| 4, 73, 299 | Beatrix | CONTINUOUS_READY | tag 1 loop: once own HP <= 10000 it latches `vd6_1f`; from then **every frame** own HP = maxHp and own fill. When `sys36 == bv1 && sys37` (her own turn, a valid living party target) it sets `vd6_1e`, STOP_COMBAT, plays scene E5[7], END 1. | Condition: from HP <= 10000 until her next turn starts (that turn ends the battle). In CTB: set her counter 0 once when HP <= 10000 (acts next); her turn then runs the scripted end. No cadence problem because the first turn ends it, but the refill must keep working if that turn is skipped (Stop/Sleep/Confuse on her): keep her at counter 0 rather than doing a one-shot. |
| 12, 13, 14, 20, 30, 31, 32, 33, 34, 35 | Mu, Zaghnol, Fang, Trick Sparrow (Festival of the Hunt) | TIMER | tag 1 loop: after start (RESUME), if `TIMER_ENABLED && !TIMER_SECONDS` -> STOP_COMBAT, END 3. Also `BATTLE_PHASE == 7` -> END 3. No ATB writes. | Real-time countdown runs during the battle. CTB has no real time: either keep the field timer ticking in real time (simplest, it only ends the battle) or charge it per turn/tick. Decide once for all timer groups. |
| 62, 63, 64, 930 | Soldier, Tantarian | TIMER | tag 1 loop (two textually different copies, same logic): if `TIMER_ENABLED && !TIMER_SECONDS` -> STOP_COMBAT, END 7. No ATB writes. | Same as Festival timer: needs a decision on real-time vs per-turn countdown. |
| 74 | Zorn & Thorn | TIMER, CONTINUOUS_READY, EVENT_REACT | entry 0 tag 1: timer hits 0 -> END 7. Entries 1/2 (Zorn, Thorn) tag 1: HP set to 65535 (real HP tracked in `vde_1`, END 7 when the damage exceeds it); then **every frame** own fill while own `0x45` is set (expression `bits(op0f(bv1.0x45))`; op0f semantics unverified, read as "flag non-zero" = powered-up state set by its AI). tag 7: when the partner performs command 13/14 (for Zorn) or 5/6 (for Thorn) both get `0x22=1`, own **empty**, and `vd5_1c/1d` latched; on the next damaging hit the latch shows message D0[24/25], clears `0x45`, `0x22=1`. | Continuous: while powered up (0x45) it is re-filled every frame -> in CTB it would act forever. Cadence: one turn right after the power-up (counter 0), then normal delay; the AI clears 0x45 after the Power attack. The react-empty = "full rank-3 delay". Timer: see timer rows. |
| 21 | Sealion + Black Waltz 1 | ONESHOT_START | entry 2 tag 1, guarded by `vd6_23`: after `sys40 & 8`, own fill once (also hides itself, sets HP thresholds). | counter 0 (acts next). |
| 23, 24 | Wyerd | CONTINUOUS_READY | tag 1 loop: every frame `vd6_1 = vd4_c8 & 7`; if 3 or 4 -> own fill. `vd4_c8` is never written in the excerpt (shared battle var; Mistodon reads bit 3 of it as a start flag). | Condition: `(vd4_c8 & 7) in {3,4}`. If that is a per-battle constant (start type), Wyerd acts back-to-back for the whole battle. Needs `vd4_c8` identified (decomp request). Suggested cadence: one Wyerd turn after each party turn while the condition holds. |
| 25, 172 | Jabberwock (Heavy/Aera) | ONESHOT_START | tag 1, first iteration (`vd6_3` guard): if `vd6_0 == 0` own fill once. (Later `vd6_1/vd6_2` only set `0x22`, no ATB.) | counter 0 (acts next). |
| 45, 51 | Mimic | EVENT_REACT | tag 6 counter: skipped for item 25/103, own bad statuses, or not alive. Countdown `vd2_0`; when it hits 0 it picks a random empty slot (nibble of `vdd_21` == 0) among `vdd_1a/1c/1e`, brings that Mimic in (decode garbled at 0x12a-0x13a: MOVE_XZ/ERR, probably an appear/spawn op) and **fills that other enemy's** ATB, marks the slot. At most 3 times (`vd2_0 = 255` when all slots used). | Target is another (newly appearing) unit: give it counter 0 (acts next). Disassembly is broken around the spawn: check the real op before porting. |
| 46, 708, 896, 897, 898, 899 | Malboro | ONESHOT_START | tag 1 (ends with return, runs once): after `sys40 & 8`, with 50% (`rand & 1`) own fill, `vd6_0 = 1`. | counter 0 (acts next) on a 50% roll. |
| 56, 60, 82, 89, 95, 96, 331 | Carrion Worm, Sand Scorpion/Seeker Bat, Axolotl | ONESHOT_EVENT | tag 1 loop: tracks the alive-enemy mask; on the frame it **changes** and equals `bv1` (it just became the last enemy) -> `0x22=1`, own fill. Three textually different copies (Carrion also sets an unused `vd6_21`), same logic. | counter 0 (acts next), once when it becomes the sole survivor (re-triggers only if the mask changes again, e.g. revive). |
| 102, 257, 260, 862, 863, 912 | Feather Circle (+ Trouble Tail), Garuda + Feather Circle | ONESHOT_EVENT then CONTINUOUS_READY | tag 1 loop: when it becomes the sole surviving enemy (mask edge as above) -> fill and latch `vd6_21 = 1`; afterwards **every frame** `if vd6_21 == 1` own fill. Never cleared. | Condition: from "last enemy alive" to battle end. In CTB it would act every turn forever. Cadence suggestion: counter 0 once, then one turn after each party turn (or rank 1 delay). |
| 57, 211 | Ozma | ONESHOT_START, CONTINUOUS_READY (per-turn re-arm) | tag 1: once after `sys40 & 16`: own = max-1. Loop: state `vd5_28` (0 -> 1 when `sys36 == bv1`, i.e. its turn starts; 1 -> 2 when its turn is over, setting own = **max-1**; 2 -> 1 on its next turn). So after **every** own turn it is re-armed to max-1. HP <= 10000 -> scene, END 1. | Start: "acts next after anyone already at 0". Re-arm after each turn: in CTB that is "acts next after anyone at 0" every time -> Ozma takes a turn after every other unit's turn (or back-to-back if nobody is at 0). Suggested cadence: one Ozma turn after each party turn (matches its ATB feel: acts as soon as its animation ends). |
| 76 | Ralvurahva | ONESHOT_EVENT | tag 1 loop: when HP <= 10000: every frame HP = maxHp (`vd6_22`); once (`vd6_23`): `0x22=1` and `if atb != maxAtb` -> own = max-1. The guard **reads `.atb`** (broken, 0xFFFFFF) so it is always true. | acts next after anyone already at 0, once. Port the guard as always-true. |
| 83, 294, 337 | Lani, Black Waltz 2, `<F913>`/Blank (Masked Man?) | ONESHOT_START | tag 1, guarded first run: after `sys40 & 8`, own = max-1 once. (294 also: scripted intro E5[13]; party mask snapshots; HP <= 10000 ends battle.) Three copies, same ATB logic. | acts next after anyone already at 0. |
| 114, 115, 914, 915 | Mistodon | ONESHOT_START (fill self, empty party) | tag 1, once (`vd6_1e`): if `vd4_c8 & 8`: own fill. After `sys40 & 16`, if `vd4_c8 & 8`: **empties** ATB of party members with char id 18 (`vdd_2c`) and 7/8 (`vdd_1e`) if alive. (Also halves 0x48/0x49 once when the party is 2 incl. char 18 — not ATB.) | Self: counter 0 (acts next). Those party members: full rank-3 delay. Condition `vd4_c8 & 8` unidentified (looks like a start-type flag: ambush). |
| 188, 189, 268, 636, 637, 641, 647, 216, 217, 652, 664, 668, 670, 751, 235, 239, 270, 682, 686, 687, 689, 841, 365, 367, 368, 595, 605, 606, 723, 631, 632 | Friendly monsters: Nymph, Yeti, Ladybug, Jabberwock, Garuda, Feather Circle ("None/Escape", "Give me an item") | ONESHOT_START, EVENT_REACT | Same script, differing only in the `vd4_c2` bit, item id and message numbers. tag 1 once: if not yet befriended (`vd4_c2` bit clear): HP = 65535 and own fill (else: message and END 7). tag 7: when given the wanted item (`sys28 == 14`, `sys29 == item`), `vd6_1--`; if more items still wanted: `0x22=1`, own fill, `vd6_a++` (asks again); last item: reward scene, END 1. Damaging it -> END 7; `vd6_0 >= 10` -> END 7. | Start: counter 0 (acts next: it asks for the item). React: counter 0 after each item given. No cadence issue. |
| 192, 193, 196, 197, 199, 251, 363, 364, 838 | Ghost, Mu (friendly) | ONESHOT_START | Same start as the friendly monsters (if `vd4_c2` bit clear: HP 65535, own fill once; else END 7). No ATB in their react handlers. | counter 0 (acts next). |
| 191 | Hades | ONESHOT_START, CONTINUOUS_READY | tag 1: the first pass (`!vd6_2`) plays the intro (messages if `vd4_c7 & 8`), RESUME; every later pass jumps straight to 0xaf: own **fill every frame** for the whole battle. HP <= 10000 -> scene, END 1. | Back-to-back actions all battle (Memoria issue 894 is this). Needs a cadence: one Hades turn after each party turn. |
| 296 | Black Waltz 3 | ONESHOT_START (fill self, empty party) | tag 1 once: own fill; after `sys40 & 16` empties the ATB of party members with char id 2 (`vdd_1a`), 0/1 (`vdd_18`), 7/8 (`vdd_1e`) if alive. HP <= 10000 -> scene, END 5. | Self: counter 0. Those party members: full rank-3 delay. |
| 301 | Prison Cage x2 (first fight) | ONESHOT_START (empty), ONESHOT_START (fill), HOLD_ZERO | entry 1 (cage A) tag 1 once: own **empty**. entry 2 (cage B) tag 1 once: message D0[77], own fill. Then loop `switch vd6_1` (5 cases; jump table not shown): one case **every frame** empties `party.atb` and cage A's ATB (`vdd_1a`); others advance `vd6_1` on `sys36 == bv1` (its turn starts) -> 2 and `sys36 != bv1` -> 4. | Hold zero: party and cage A, while cage B is in its opening state (until its scripted first turn, state advanced by its AI/turn): "no turns while held". Cage A empty = full rank-3 delay; cage B = counter 0. Need the jump-table targets to be exact about which state holds. |
| 302 | Prison Cage + Garnet cage (second fight) | ONESHOT_START, HOLD_ZERO, OTHER (frame-count states) | tag 0 init: **all enemies** fill, **party** empty. entry 1 tag 1: scripted state machine `vd6_3` (11 cases): state 0 empties `party.atb` every frame; state on `sys36 == vdd_21` (char 0/1's turn) -> 2; later states empty `party.atb` **and** `enemies.atb` every frame while showing messages D0[23..28], each advancing after a frame counter (`vde_5/7/d > 45`, `vde_9/b/f > 30` frames). In one state, if `!vd6_11` and `atb != maxAtb` (**reads `.atb`**, always true) own = max-1 every frame. Ends when `vd5_20` set -> END 1. | A timed tutorial-like sequence: everyone held at zero for N frames per message. In CTB: run it as a scripted pause (no turns for anyone while held), advance by frame count during the message, then the self max-1 state = "acts next after anyone at 0". Special care: frame counters are real-time. |
| 303 | Plant Brain | ONESHOT_EVENT (other unit) | entry 0 tag 1: when `vd5_18` set (by another script), once: STOP_COMBAT, resets a tentacle's HP, camera 9, **inserts** unit `vdd_31` (`insert=1`, `0x3c=65535`, `0x36=1`) and fills its ATB, messages, RESUME. | The inserted unit (probably the joining party member) gets counter 0 (acts next). |
| 334 | Bomb + `<F913>` | ONESHOT_START (empty), ONESHOT_START (max-1) | entry 1 (Bomb) once: own empty, untargetable. entry 2 once: own = max-1. | Bomb: full rank-3 delay (it is a scripted prop). Other: acts next after anyone already at 0. |
| 340, 575, 576, 591, 592 | Catoblepas | EVENT_REACT | tag 6 counter: (skipped for item 25/103) `vd6_1e--`; when it reaches 0: own **empty**, `0x22=1`, plays anim 38[4,4,0]. | Once per N-th hit: full rank-3 delay. |
| 464, 465, 467, 468, 475, 499, 502, 519 | Epitaph (Mirror) | EVENT_REACT (other unit), ONESHOT_EVENT (re-armable) | Same script; only the copied character differs (464 char 7/8, 465 10/11, 467 12, 468 3-6, 475 2, 499 13, 502 0/1, 519 9). entry 1 tag 7 when `sys28 == 53`: takes the next free mirror slot (`vdd_20/22/24` per `vdd_27` nibbles), makes it targetable, `0x36=1`, `0x3c=65535`, `0x22=1`, **fills that unit's** ATB. entry 2 (the mirror copy) tag 1: when flag `vd6_2` (set by its AI) is set and the copied member is gone -> `0x22=1`, own fill, clear flag; when `vd6_3` set and the member is present -> same. Both flags cleared when its own turn starts. | Spawned copy: counter 0 (acts next). Flag-driven fill = a queued extra turn: counter 0 once per flag set (the AI re-arms it, so cap at one per own turn). |
| 568, 925, 956 | Ash | ONESHOT_START, ONESHOT_EVENT (re-armable) | tag 1 once: own fill. Loop: when `vd6_21 == 2` (set by its AI) and not `statusHi & 32` -> `0x22=1`, own fill, `vd6_21 = 0`; waits on `sys36 == bv1` to clear `vd6_1f`. | Start: counter 0. Event: counter 0 per AI request (a follow-up action, e.g. after Doom); cap one per own turn. |
| 829, 830, 831, 832, 833, 919 | Gimme Cat | ONESHOT_START | tag 1 (returns): after `sys40 & 8`, own fill once. | counter 0 (acts next). |
| 835 | Zorn/Thorn (labels; terraHoming encounter) | ONESHOT_START (party, summon) | entry 0 tag 1 (returns): if party has char 10/11 (`vdd_22`): `vd4_c1=1`, messages D0[9]/[10] with waits, then `vdd_22.terraHoming u= enemies` (fills that party member's ATB and queues a summon on enemies), `vd4_c1=0`. | That party member: counter 0 with the summon queued as its next action. |
| 872, 873, 874 | Tonberry | CONTINUOUS_READY | tag 1: picks 1 of 4 positions (`vd5_1a`), the others remove themselves; **every frame for the whole battle** own fill (offset 0x336 is reached on every iteration). | Unconditional back-to-back actions. In CTB it would act forever: needs a cadence, e.g. one Tonberry turn after each party turn. |
| 878, 879, 880 | Veteran | ONESHOT_START | tag 1 (returns): own fill once. | counter 0 (acts next). |
| 923, 924, 953 | Veteran | ONESHOT_START | tag 1 (returns): with 2/3 chance (`rand % 3 != 0`) own fill once. | counter 0 on the roll. |
| 920, 921 | Yan (friendly) | ONESHOT_START | tag 1 once: unless already befriended (`vd4_c2 == 255`, or `ve4_630`) -> HP 65535, own fill. | counter 0 (acts next). |
| 933 | Tiamat | ONESHOT_START | tag 1 once: own = maxAtb / 2 (then intro, RESUME). Loop: party-wiped check -> defeat [34]. | half a rank-3 delay. |
| 934 | Kraken | OTHER (per-turn re-arm, conditional) | tag 1: sets 65535 pseudo-HP for body and tentacles; `vd5_1f` bit0/bit1 = right/left tentacle down. State `vd6_10`: 0 -> 1 when its turn starts; 1 -> 0 when the turn is over, then `switch vd5_1f` (4 cases): one case own fill, two cases own = maxAtb / 2, (presumably case 0 untouched; jump table not shown). | After each own turn: tentacles down -> counter 0 (both) or half a rank-3 delay (one). With both down this is Ozma-like back-to-back: cap it (one turn after each party turn). Verify the jump table. |
| 940, 947, 954, 955 | Chimera | EVENT_REACT, CONTINUOUS_READY | tag 6 counter (skipped for item 25/103 and commands 14/17/19/21/34, and 2/177): if `vd6_20 == 0`: remember attacker (`vde_1e = sys36`), `vd6_20 = 1`, `0x22=1`, own fill, anim. tag 1 loop: if the attacker is no longer valid -> `0x22=1`, `vd6_20 = 0`; **every frame** while `vd6_20 in {2,3}` (states set by its turn AI) own fill. | Counter: counter 0 (acts next) on being hit. Continuous while in state 2/3: a multi-step counter chain; in CTB cap it to one turn per state step (each AI step -> counter 0 once). |
| 941, 942, 943, 944 | Ragtime Mouse | ONESHOT_START (empty) | tag 1 once: after the quiz intro and question messages (`WAIT` 20/19/27/11 frames), own **empty**, RESUME. Rest is the answer handling (`vd5_20` states) and END 7. | full rank-3 delay (it never needs a turn; the quiz is answered by party commands). |
| 316, 317, 318 | Sand Golem (+ Core) | EVENT_REACT | tag 6 counter, the first time (`vd5_18`) its HP falls below the stored value: own **empty**, `0x22=1`, picks a command with op 0x38 level 4 (an enemy command from the counter), latches. Later hits on the Core answer with op 0x38 level 0. | Empty = full rank-3 delay. A command chosen from a counter handler is free (as FF9 queues it outside the gauge). |
| 327 | Lamia | EVENT_REACT | tag 6 counter (not for items 25/103, commands 14/17/19/21/34, or 2/177): every n-th hit a counter command (op 0x38 level 1); otherwise 1 in 3, with MP >= 24: own **fill** and op 0x38 **level 3 (its turn command) from the counter handler**. | The turn command chosen in the counter is taken at once as a free action, and the fill gives it the next turn too: counter 0. Check in play that it is not two turns in a row too often. |
| 934 (counter) | Kraken | EVENT_REACT | besides the loop row above: tag 6 counter tracks which tentacles fell below thresholds (`vd5_1f`, `vd6_12/13`) and, once (`vd6_11`), fills its own ATB and acts. | counter 0. |

## Frame-timed logic (second pass)

Real time can also reach a battle script through `WAIT n` (n battle frames), counters a loop function steps once a
frame, and the system variables. Every function of every encounter was scanned for these (one-frame waits, the loops'
polling, left out):
- **System variables**: only the countdown (17, 21) measures time; play time (20) is read by no battle script, and no
  battle variable (32-42, `btl_getBattleVar`) counts frames.
- **Turn functions** (tag 5) have no WAITs at all, so an enemy's choice never waits on time (and never runs into
  ctb.c's 600-vsync limit for a turn that queues nothing).
- **Frame counters** compared against a threshold, 47 functions: almost all are first-pass guards (`vd6_0 == 1`: the
  intro ran) or search loops (Ragtime Mouse's question picking, Necron's and Ozma's shuffles). The frame timers among
  them: Prison Cage 302's message steps (30/45 frames each, while everyone is held: a scripted pause, as in FF9) and
  Plant Brain 303's 6-10 frames before it reacts to its guest's low HP (a debounce).
- **Long WAITs** in loop functions, 45 encounters: message and animation pacing inside scripted sequences (intros,
  power-ups, endings, between STOP_COMBAT and RESUME: no turns run then), e.g. Valia Pira's opening power-ups, Hades',
  Lich's, Kraken's, Tiamat's and Maliris' intros, the Ragtime Mouse quiz, Bomb 334's explosion scene once it has grown
  (its growing is its "Grow" turn command), Terra Homing's messages before the summon.
- **Wyerd's `vd4_c8`** (R42) is global variable 0xC8, written only by Wyerd's own encounters (23, 24): a count of
  Wyerd battles (each one's init steps it 0 -> 1 -> 2 -> 3, 4 -> 5). In the third one (3) its turn uses ability 4,
  then 5 (4), each stepping it; while 3 or 4 its gauge is refilled every frame. So it opens that fight with both
  specials: under CTB too (the two Wyerds' fills, before either has had a turn, are given at once).

No enemy does something every n seconds: nothing frame-timed needs converting to turns beyond the countdown timer.

