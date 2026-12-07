# Voice packs

FF9 has no voice acting. The 3DS port can play a recording for any dialogue line. The repository ships none.

## The PC release's voice mods (the builder)

Two fan projects voice the game for the PC release, through Memoria (its engine mod), both still in progress and
both up to Lindblum for now: **KupoMail** (nexusmods.com/finalfantasy9/mods/110) and **ECHO-S 9**
(tsunamods.com/echo-s-9). The builder can add either or both (the window's Voice acting boxes; on the command line
`--voice kupomail --voice echo-s9`, or `--voice FILE.7z` for an archive already downloaded). It fetches each one's
latest release itself, from where its makers publish it:

| pack | where the builder looks | its version |
|---|---|---|
| KupoMail | the Memoria mod catalog (`MemoriaCatalog.xml` on Memoria's `mod-catalog` branch), the source Memoria's own mod manager installs from | the catalog's Version and ReleaseDate |
| ECHO-S 9 | Tsunamods' download link (`download.tsunamods.com/?id=6`, the "Download Echo-S 9" button) | the file's date |

`ff9-3ds-builder --voices` prints both. Downloads are kept in `<output folder>/voice-mods/` (a second build reuses
them).

The web builder carries its own copies: publishing the page (`builder/web/build_site.py --voices`, CI) fetches each
pack's latest release as above and keeps the files the builder uses in a stored zip (`voice.prepare_web`: Pyodide
has no decoder for these 7z archives' BCJ filter; the release's version in its comment), the recordings in it
converted already (see The pack file: a browser decodes none), cut into parts of 95 MB at
most (GitHub Pages serves single files up to 100 MB) and listed in `voices.json` (name, makers' page, version, size,
parts). The page offers what it lists; the worker fetches a chosen pack's parts from the site itself (the makers'
sites don't let a page fetch from them) into one file of its storage, and the build reads it there (`convert` reads
a zip's files where they are). Both packs: about 735 MB of the site's 810.

### Other releases
The recordings are English, and every release can have them: the text stays the release's own. A recording is named
by its line's number in the English text, and a few areas number their lines differently in other languages (a line
one hasn't, two in another order): Memoria's `UniversalTextId` says how, per text zone and language, against a
universal numbering (`memoria_ids.TEXT_ZONES`, generated from it). `builder/ff9builder/voice_lang.py` takes each field
line US -> universal -> the release's language (a line the language hasn't is left out). The PS1's releases number
their text as the PC release's languages do: on the seven releases' disc 1 every area of the table but three has the
count it gives for its language (French and Italian zone 23 and Italian zone 4 don't), and every area outside it has
one count in all of them (but zone 908: French and Japanese have four more). So an area of the table is checked
against the discs' own count and left unvoiced when it differs. Checked by text too: Spanish zone 47's line 513 is the
innkeeper's line US 500 is. Battle lines and cries keep their numbers. The mod's own scenes (its scripts are the
English release's, its text English) are left out, and with them the name entry skip.

On the 3DS, OPTIONS > VOICES:
- VOICE PACK: off, KupoMail or ECHO-S 9 ("ECHO S 9": the label font has no hyphen); a pack the build hasn't is
  shown engraved and can't be picked. A choice of a pack the build hasn't (settings.cfg from another build) reads as
  the one it has.
- VOLUME: the recordings' volume (0: none looked for).
- MOD SCENES: the pack's own scenes (below); dim when the pack has none, kept as it is with VOICE PACK off.
- AUTO ADVANCE: a voiced line's box closes once its recording has played to its end, unless it asks a question or the
  script holds it (both mods' Memoria setting `AutoDismissDialogAfterCompletion`; on by default). It does what Cross
  does to the window (`msg_input`: `waitFrames = 1`), after the text is out. A window that ignores Cross (`TEXT_HOLD`)
  whose script closes it on a press it reads itself (field 150, Blank's and Zidane's lines together) gets that press
  instead, while the player hasn't control: a Confirm for the scripts when a script reads the pad
  (`EVT_EXPR_PAD_PRESSED`, `port_script_pad_pressed`), as Memoria's `WaitAndDismiss` does.
With no pack in the build VOICE PACK's row says so, and the others are dim.

A field shows the scenes of the pack the options name when it is loaded, until another field is: a change made in
the middle of a scene (the log's OPTIONS, the menu's) shows from the next field on, and meanwhile another pack's
recordings aren't played over the first's lines. A field the game returns to after a battle or its menu resumes its
objects where they were in its script, so it must get that same script back; text the game shows points into the
pack's section, which is kept for the session once read (`port/game/voice_scenes.c`). A change in a battle takes
the new pack's cries at once (`port/game/battle_voice.c`).

### How a recording finds its line
A mod's recording is `StreamingAssets/Assets/Resources/Sounds/Voices/US/<zone>/va_<n>` (`.akb.bytes`: Ogg Vorbis
after Square's AKB2 header; or `.ogg`): line n of the PC release's field text zone `<zone>`, and
`battle/<battle>/va_<n>`, line n of a battle's text (Memoria's `VoicePlayer.PlayFieldZoneDialogAudio` /
`PlayBattleVoice`).
- A PS1 field's text is its area's (`fld_findAreaItem`: the `DB_AREA` item of `GameData.fieldAreaId`), and the areas
  are the PC release's zones (Memoria's `EventEngineUtils.eventIDToMESID`; field 70, the new game's, is zone 2, the
  decomp's `NEW_GAME_AREA`).
- The line numbers are the PS1's message numbers. Checked on both mods' recordings: in every zone each recording's
  length follows the word count of the PS1 message of its number (correlation 0.55-0.91), and nothing for the
  renumberings tried (one PC line per run of PS1 messages that read on into the next, or the order of the `.mes` text
  files the mods ship).
- With MOD SCENES off, the lines a mod adds with its own event scripts aren't shown (numbers past the area's messages),
  and lines it rewrote play their recording over the PS1's text.

### A line's variants
A recording can have a suffix, a variant Memoria plays in place of the line's own (`port/game/voice_hook.c` tries the
names in Memoria's order, by the convention of the Memoria the pack was made for):
- one object of several saying the same line: `_ID<uid>` (Memoria since 2024: KupoMail), `_<uid>` (2023: ECHO-S 9);
  the speaker is the actor the window's balloon is on (`EvtObject.balloonWindow`), else the actor running the script;
- a line in pages (`TEXT_PAGE`, `TEXT_WAIT_PAGE`): `_P<page>` (`_<page>` in 2023) for each page as it shows;
- a question's answers: the line's name and `_<answer>` (its number among all the answers, hidden ones too:
  `msg_getChoiceIndex`), played as the cursor comes onto one once the line itself is over (in 2023 an answer cut the
  line short);
- the Festival of the Hunt's scores (area 276, story 3171-3179, messages 540-547): `_taken_<n>` when a contestant
  takes the lead, `_held_<n>` when the same one scores again (n counting each; Memoria keeps the counts in event
  variables 510-525, the port in its own memory).
Speaker names (`_<name>`) aren't used by either mod and aren't tried.

### Battles
- Lines: `battle/<battle>/va_<n>` is text n of the battle's text table (`Battle.work->texts`), played when the top
  banner shows it (`btl_setBanner` / `btl_setBannerAt`, wrapped: an enemy's line or attack name from
  `btlseq_opShowName`, an event script's `EVT_OP_BTL_BANNER`); the text's number is found from its address. Keyed
  (10000 + battle, n).
- Cries: `BattleVoiceEffects.txt`, Memoria's `BattleVoice` rules (KupoMail 276 that the builder keeps, ECHO-S 9 213),
  compiled by `builder/ff9builder/voice_rules.py` (the format is in its docstring) and run by
  `port/game/battle_voice.c`. A rule: a moment, speakers (a party member by Memoria's `CharacterId`, the PS1's stat
  class: Cinna, Marcus, Blank and Beatrix 8-11; or an enemy by battle and Memoria `GEO` model), a priority, an NCalc
  condition and recordings to pick from (not the last one played twice running). Moments on the PS1: battle start
  (`Battle.phase` leaves `BTL_PHASE_INTRO`), victory pose (`BTL_PHASE_EXIT` with the scene's poses), game over or
  defeated (`BTL_PHASE_EXIT_DEFEAT`, `BTL_SCENE_NO_GAMEOVER`), command performed (`btl_startCmdEffect`, wrapped), hit
  effect and hit (after each `btl_applyCalcResult`: a counted patch, its callers being in its own file), status added
  or removed (`BtlUnit.status` changing between frames). The condition's values are Memoria's NCalc parameters taken
  from the PS1's structures: Memoria keeps the PS1's numbers (ability, item, command and status ids; `BattleCalcFlags`
  is `BtlCalc.flags`, `CalcFlag` the popup bits). Memoria's names come from its source
  (`builder/ff9builder/memoria_ids.py`, `tools/gen_memoria_ids.py`); a name it doesn't know (KupoMail's
  `EnemyAbilityId_*`, `BattleAbilityId_1000Needles`...) fails the condition when evaluated, as Memoria's NCalc throws.
  One recording plays at a time: a battle line takes over, a cry waits for a line and replaces only a cry of no higher
  priority (Memoria lets each speaker talk at once on its own).

### The pack file
The builder writes each pack into the program as `voice-<pack>.bin` (`builder/ff9builder/voice.py`): `"FF9VOICE"`,
u32 3, u32 count, the pack's name and version (32 bytes each), u32 convention (1: Memoria's 2023 names, 2: its
current ones), the rules' and the scenes' offset and size, 3 spare words; then count entries `{u32 bank << 16 |
message, u32 offset, u32 size, char suffix[20]}` sorted by key and suffix (bank 0xFFFF: the battle cries, by their
names' sorted order), the recordings, the rules, the scenes.

The recordings are converted to IMA ADPCM (`builder/ff9builder/voice_codec.py`): "FF9I", u32 rate, u32 frames, u16
channels (1), u16 block bytes, then the blocks as a WAV file's IMA ADPCM data has them, mono at the recording's own
rate. The mods' recordings are Ogg Vorbis at about 240 kbps, and decoding them took the Old 3DS's game core a fifth of
its time or more: in the heaviest scenes it doesn't have that (the cargo ship after the cockpit, field 502, on the
console 2026-12-01: the voices broke up with the decoder below the game; above it, the game ran up to 16% slow and the
music crackled). ADPCM costs it next to nothing (no gaps there, the game and music as with voices off), and the pack
is a fifth smaller (KupoMail 495 MB as Vorbis, 393 MB converted). libsndfile (the `soundfile` package, which the
desktop builder bundles) decodes the Vorbis and encodes the ADPCM, about 200 times faster than real time: KupoMail's
conversion takes about a minute and a quarter. The web builder's copies are converted when its site is built.
`port/3ds/voice.c` still plays a version 2 pack (Vorbis, decoded with devkitPro's Tremor `libvorbisidec`).

### The mods' own scenes (OPTIONS > VOICES > MOD SCENES)
A mod also changes some scenes: it rewrites lines, adds a few, and edits field scripts to show them and to wait for
its recordings. With MOD SCENES on (the default, when the pack in use has scenes), the program runs those fields'
scripts and shows those areas' text as the mod has them, so what is on screen is what the actors say
(`builder/ff9builder/voice_scripts.py`, `port/game/voice_scenes.c`). With it off, the PS1's scenes, with the
recordings of the lines they share.
- Scripts: the PC release's field scripts (`.../eventengine/eventbinary/field/us/<name>.eb.bytes`) are the PS1's own
  format; where no one changed them they are the PS1's byte for byte (ECHO-S 9 ships 817: 794 identical). A file is
  paired with its field by Memoria's `FF9DBAll.EventDB` (`memoria_fields.py`); the builder keeps the ones that
  differ from the PS1's: KupoMail 17, ECHO-S 9 23 (longer and added WAITs, added message ops, ECHO-S 9 some added
  functions). Every opcode in them is one the PS1's scripts use.
- Text: a zone's `.mes` (`FF9_Data/embeddedasset/text/us/field/<zone>.mes`) is numbered as Memoria's
  `FF9TextTool.ExtractSentense` reads it (`[TXID=n]` sets the next number, each `[STRT=` starts a line), which is the
  PS1 area's message numbering (ECHO-S 9's untouched 42.mes: 152 lines for the PS1's 152). A line the mod left alone
  keeps the PS1's bytes; one it changed or added is converted from Memoria's tags to the PS1's codes, a table read off
  the 23 321 lines both mods leave as the PS1 has them (tags such as `[TAIL=UPRF]` 5A, `[ZDNE]` 10, `[TEXT=a,b]`
  06, `[PCHC=n,c]` 07 n c+1, `[CHOO]` 08, `[TIME=-1]` 09, `[TIME=n]` 01, `[MOVE=18,0]` 71, colours 20-27), its
  window measured with the PS1's font as the game measures it (1 + the glyph's advance a character, tabs 18; names,
  numbers and answers in `TEXT_LINE_WIDTHS` groups): converted, those 23 321 come back as the PS1's bytes, and their
  widths as the PS1's for 23 274 (the rest: hand-placed icons and buttons). Text tables (`[TBLE=`) and anything the
  table can't say keep the PS1's line.
- A line a mod adds for PC players about itself or Memoria (KupoMail's zone 2 line 0, a thank-you; ECHO-S 9's zone 2
  lines 367 and 384, on Memoria's audio settings; its field 50 script shows 367) is left empty and closes itself.
- No name entry: in a field showing a pack's scenes the name entry screen isn't opened; the character takes the
  story's default name (`chr_setDefaultName`, `port/game/menu_defer.c`, before anything of the screen is drawn), the
  mods' Memoria setting `DisableNameChoice` (the recordings say the default names). Without a pack, or with MOD
  SCENES off, the screen is the PS1's.
- A mod's script can show a message its text hasn't (KupoMail's field 502, 298-301; ECHO-S 9's, 299): Memoria shows
  an empty window while the recording plays. Such a line is an empty one that closes itself after its recording's
  length (`TEXT_WAIT_CLOSE`), in the script's frameless window.

The pack's scenes section: `"FF9SCENE"`, u32 1, u32 scripts, u32 areas, then `{u32 id, u32 offset, u32 size}` for
each (scripts by field, areas by area; offsets from the section's start) and the data, each 4-byte aligned. On the
3DS, `evt_loadScripts` and `evt_init` (wrapped, `config/renames.txt`) get a copy of the mod's script for a field the
pack has one for, and `msg_init` (wrapped) points `g_msgTable` at the mod's text of the field's area. A change of
pack or of the option takes effect at the next field. The PC build has no packs: `FF9_VOICE_SCENES=FILE` loads a
section from a file (a test's).

## A pack of one's own (the SD card)

Used when the build has no pack:

```
sdmc:/3ds/ff9/voice/pack.txt              (any content: marks the pack as present; checked once)
sdmc:/3ds/ff9/voice/<bank>/<message>.opus (one file per voiced line)
```

- **message**: the line's number in its text bank, the u16 the event script passes to its message opcodes
  (`MsgWindow.msgId`).
- **bank**: which text bank holds the line:

| where | bank |
|---|---|
| a field | the field's area (`GameData.fieldAreaId`: the opening's fields are area 2, Dali's 47) |
| a battle | 10000 + the battle's id (`GameData.battleId`) |
| the world map | 20000 |
| anything else | 30000 + the game's mode |

A file is Ogg Opus, mono or stereo, at any bitrate (32-48 kbit/s mono suits speech).

## Playing
Lines with no recording play nothing. A recording plays on its own DSP channel to its end, as in Memoria (its
Dialog.cs and VoicePlayer.cs, with the mods' `StopVoiceWhenDialogDismissed = 1`), unless the player dismisses its window
(Cross, or the menu's close-all) or the window asked a question. A window the script closes (`msg_close`, the close-all
opcode) or gives another line leaves its voice playing, the window's next line on another channel; a pause in the text
before it closes the window or turns its page (`TEXT_WAIT_CLOSE` / `TEXT_WAIT_PAGE`) lasts until the voice has ended.
In the scenes Memoria's `HoldDialogUntilSoundEnds` names (the canary play on the stage, the ending, Cid and Baku
against the Silver Dragons, Alexander's chant, Kuja at Mount Gulug), the script's close itself waits for the voice,
and the script with it (`config/patches.txt`, `port_voice_hold_close`).
Stopping at every close cut lines short in the cutscenes that close their windows on a timer (the cargo ship's cockpit,
2026-12-06).

## Finding a line's id

Build with `VOICELOG=1` and play to the line: the log (`sdmc:/3ds/ff9/log.txt`) gets one entry per line shown,

```
voice: line 2/34 (window 2)          (area 2, message 34: "Sure is dark...")
```

and, for each recording, whether it played to its end or was cut off. `tests/scenarios` fixtures (`SCENARIO=`) reach
a field directly.

## How it works
`port/game/voice_hook.c` wraps `msg_open` (`config/renames.txt`), which every dialogue window opens through, and
`msg_close` / `msg_resetWindows` (the script's closes), and watches the voiced window each frame for its close, its
timed pauses, its pages and its answers.
`port/3ds/voice.c` reads the recording whole and decodes it (IMA ADPCM; Tremor for a version 2 pack, libopusfile for
the SD card's) on one thread for all the windows' lines (each window's on its own channel), six 85 ms buffers ahead of
the DSP: on a New 3DS on core 2, on an Old 3DS on core 0 below the game, above it while a line's first buffers decode.
