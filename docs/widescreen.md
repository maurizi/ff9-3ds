# Widescreen top screen (issue #10)

The top screen is 400x240. Today it shows the PS1's 320-wide frame either scaled to the screen's height ("fit":
343x240 from a 320x224 field, filtered, so soft, with 28-pixel bars) or at 1:1 ("sharp": 40-pixel bars, and 8 or 11
lines top and bottom). Widescreen draws the scene itself 400 wide: real scene in the margins, nothing scaled.

## What the game assumes (surveyed 2026-12-12)

- One macro, `SCREEN_W 320` (decomp `include/res_ids.h:118`), plus `FLD_SCREEN_CX/CY` and `WM_SCREEN_CX`.
- **Framebuffers sit side by side** (`game_setScreenHeight`, `main/gamestate.c:71-123`): draw buffers at (0,0) and
  (320,0), 320 x h (224 field, 218 battle and world map). From x 640 on, VRAM holds the game's data (still images at
  0x280, effects at 0x300, font at 0x380, UI sheet at 0x3C0). A wider frame cannot be drawn in VRAM, or in the
  mirror, which is VRAM 1:1.
- **3D is projected by the GTE** with the game's OFX/OFY and H, and is not culled by screen x: battle models and the
  battle background (NCLIP and OT depth only), field models (`fld_collectVisibleModels` takes every actor). The GTE
  clamps SX/SY to -1024..1023, far outside 400.
- **World map** blocks are chosen by projecting cell outlines against `g_worldBlockCullRects` (x -30..350 or
  -10..330; `ovl_0c` data), capped at 16-17 blocks. The sky is a 3D mesh. `world_faces.c`'s `WF_CULL` drops faces
  with all x < 0.
- **Field backgrounds**: plain layers are culled at `tx < -15 || tx >= SCREEN_W` (`fldbg_drawOverlay`,
  tu_800B61A4.c:3084), loop/skew layers to their viewport. The scroll is clamped to centre limits made for a
  half-width of 160 (`fldbg_setScrollLimits`: `min+160`, `width-160`; the files' `BgCamera` limits are already
  centre values).
- **Fixed-width 2D**: fades follow `disp.w` (`fadeFlat_draw`); the battle tint is 8 tiles of 80x110; the encounter
  swirl, pause tiles and some battle effects use 320/160; battle effects copy and sample the displayed buffer
  (`btlfx_copyDisplayToDraw`, `btlfx_drawScreenGrid`, `fxm_captureScreen`).

## Memoria (the PC version's mod) for comparison

- Battles: frustum widened horizontally only. Most of its widescreen bugs were battle effects that assumed 4:3
  (full-screen quads, screen grabs and blur at 320): fixed one by one.
- Fields: a table of each field's background width; a field no wider than the screen is pillarboxed, one between
  320 and the screen width is widened to its own width. The script's scroll limits are pulled in by (W-320)/2.
- Scripted reveals: actors placed or walking "off screen" become visible in the margins. Memoria mostly forces 4:3
  for those moments rather than editing scripts: 29 entries keyed on field + scenario counter (+ map-index
  variable), 28 per-camera widths, a handful of script patches (field 2220's BGVPORT, NPC walk targets on 1550,
  1815, 1901, 2600, 2651; the Treno gates on 908/1908; field 103). Pop-ins in the margins are still its most
  reported widescreen bug (Memoria issues #1261, #879, #842).

## Status
- 2026-12-12: battles are wide (TOP SCREEN: WIDE). PC host (`--dump`, `FF9_SET=sharp=2`, passed into the container
  with `FF9DS_DOCKER_ARGS="-e FF9_SET=sharp=2"`) and the 3DS (Azahar: battle 336 at full speed). The world map:
  its block rectangles and the port's face cull widened (world_faces.c); seen in Azahar (on the host the displayed
  buffer there is the navigation map). Not yet: the fixed-width battle effects, fields.
- 2026-12-13: the 3DS draws a frame once, straight into its plane (below: direct), with its fast paths and runs; the
  planes take no VRAM of their own (the mirror's depth buffer, idle while wide); with wide off everything is as it was
  (VRAM free 358 KB, the screens' targets RGBA8). Old 3DS (the agent, `--quiet`): battle 336 and the world map at full
  speed wide as sharp; a forest encounter battle (disc1_world's) 2350-2385 ms a beat wide against 2006-2049 sharp: the
  battle background's polygons past the frame's edges are drawn now (the game culls them by nothing: before, the
  scissor dropped them before their texture lookup), 3251 batches a beat against 2227, the walk 35 ms against 25.
  That was not the margins: half the battle's polygons were drawn outside the plane, on the slow path (no runs into
  the mirror while wide). GetDrawEnv2 gave the game gp0_state's area and offset, the plane's, and the battle puts that
  packet after its UI list to have its scene's state back: replayed, the plane's area no longer lay in the frame. Only
  where the other core's walk had already gone that far when the game asked, so on the console and not in Azahar. Now
  it gives what the PS1 set (wide.c psx_wide_raw), and a walk paused and resumed, and the port's own drawing between
  (field_hud.c, rewards_top.c, the top screen's list), keep the wide state with gp0_state (gp0_save / gp0_restore).
  The same encounter on the Old 3DS: 2005 ms a beat wide, every scene polygon in the plane on the quick path.
- 2026-12-13: fields are wide (port/game/field_wide.c). The camera's scroll limits (centre values for a half-width of
  160) are pulled in by 40 and 8 while wide, a camera with less range than that held at its middle, so the view at a
  limit shows what the PS1's did there; the game's own values are put back when wide goes off, and a value the game
  sets meanwhile (fldbg_setScrollLimits, a load, fldbg_enableScrollLimits putting back what it saved) is taken as its
  own. The plain layers' tile cull is widened (config/patches.txt, port_fldwide_x/y). The margins outside the visible
  plain layers' extent, or outside what the PS1 could show at any scroll within the game's limits, are masked black
  (four TILEs at the front of the scene's OT, under the fade's; never inside the PS1's 320x224), from PS1 RAM only the
  BIOS used (PSX_PORT_PACKETS: the walk's 24-bit links reach it). Loop layers are culled to their viewports (by
  default the camera's whole image), so they need nothing. A field over a movie stays 320 wide (port_movie_recent).
  The 3DS's background runs and their copies (render.c bg_tile, bg_memo) draw into the plane as the decoder does
  (scene_target, scene_draws, runs_ok; a copy keyed on the wide pass, its cells in the frame's coordinates).
  Old 3DS (agent, `--quiet`), ms a beat sharp / wide: field 103 2005 / 2005, Lindblum 552 2005 / 2005, Lindblum 610
  2005 / 2010-2050: its crowd's models past the 320 columns are drawn now (the renderer left them before their texture
  lookup), each textured quad 12.3 us on average sharp against 17.2 wide at the same count. Measured further (the agent,
  packet timing and ctr_ko): 85200 primitives drawn a beat sharp, 120500 wide (the air cab's model in the left margin
  among them), some 10 us each on the game's thread; a quad knocked out at once still costs 5.5 us (the walk and
  dispatch: memory latency, the Old 3DS having no L2 cache), 1.4 of them tri_ctx and poly_plain. Prefetching the
  next packet in the walk changed nothing. No wide-only overhead worth having found: it is the content.
- 2026-12-13: actors in the margins (field_wide.c). Each field frame every actor's feet are projected as
  fld_drawModels projects them. One that appears or jumps, after the field's first 8 frames, where only the wide view
  sees it (its body outside the PS1's 320 columns) is held: not drawn while it stands there (fld_collectVisibleModels's
  list filtered, config/patches.txt), and once it moves that side's margin is covered by a black bar until it is in
  the PS1's columns (it walks in from the bar's edge as from the PS1's screen edge), the bar then sliding out over
  five frames. Actors present as a field begins are left alone: in nine of Memoria's fields at the sweep's story
  values every margin actor was one (field 103's jump-rope girls: ordinary NPCs the PS1 shows once it scrolls).
  Exits (an actor vanishing in a margin) are logged only (FF9_WIDE_LOG=1 on the host); FF9_WIDE_HOLD_ALL=1 and
  FF9_WIDE_TEST_BAR=N are host tests of the hold and the bar.
- 2026-12-13, compared with Memoria (a clone of Albeoris/Memoria, read for its approach; nothing of it is in this
  tree but the table of scenes below, as data). Memoria works scene by scene: whole scenes forced 4:3
  (NarrowMapList.RestrictedWidthScenesList: field, map index, story counter), per-camera and per-field widths, and in
  EventEngine.DoEventCode some 15 actors' start positions and 20 walk targets moved further out ("seen too soon",
  exits), a few actors made invisible at the screen's edge, field 2220's camera bounds; loop and parallax layers
  stretched or re-anchored in some 25 fields (its widths are 500 and more). Its cases came from play; ours
  are now taken as they are, as data (field_wide.c, applied while wide; the hooks: counted patches in event.c's ops):
  its forced-4:3 scenes (both margins black), its actors' start positions (ops 0x1D/0xBF: fields 1811, 1816, 1901,
  2105, 2173, 2211, 2600, 2651) and walk targets (0x23/0xA2: 1550, 1815, 1861, 1901, 2173; two of them hide the actor
  once at the edge), field 2220's camera bounds (0x1E) and field 103's NPCs left shown off the PS1's screen (0x93);
  its ultrawide-only ones left out. Keyed as Memoria keys them: field, story counter (h[0]), map index (h[1]), script
  (EvtObject.scriptIdx, its sid). The fixes are tested while wide only, from the setting itself (a field's setup
  runs before its first draw). Host, at Memoria's story values: 1811, 1816, 2105's starts and 1815's walk applied.
  (A generic rule tried before this, holding and barring actors in a margin, is gone.) Each entry was then tried at 400
  columns with tools/wide_scenes.py (the host: sharp, wide, wide with the fixes off; each actor's frames where only
  the wide view sees it, by script; a montage of the frames the fix changes): the side scenes in 1901 and 2173 start
  with map index 1, field 1550's with -1 (story 5300-5500). Kept where the actor stands in these margins unfixed and the
  fix takes it out (1816, 2105, 2173, 2211, 1815, 1861, 1550; field 2600's Dagger moved twice Memoria's distance, her
  head still in view at its -1985); left out where it never does (1811, 1901) or where the fix walked the actor into
  them (2651). Its 4:3 scenes: kept where actors stand in the margins (150, 352, 1602, 1807 at 8500, 2707) or the
  background is a movie (254, 1554, 2007, 2905); the other nine seen fine at 400 and left out. Field 2220's camera bounds left out too: the mask never shows what the PS1
  couldn't reach, and Memoria's bounds turned the room off the PS1's framing. The harness also found
  every field's fade-out wipe torn when wide: fixed (below). Its per-field widths need
  nothing here: the mask covers what lies outside the background or the PS1's reach; its stretched layers' fields
  (312, 805, 1108, 1651, 1660, 2251, 2600-2607, 2651, 2660, 2851, 2922, 2923) look whole at 400 wide.
- 2026-12-13: battle effects. The sweep's 156 spells played wide on the host (a dump every 20 frames, each scored for
  a seam at the PS1 frame's edges, plane columns 40 and 359): 46 had one. Most were washes and flashes made of upright
  untextured rectangles across the frame (8 tiles of 80x110 and the like), each short of the whole area, so not
  spread: an upright rectangle (a rect, or a quad of two x and two y values) with an edge on the area's edge now has
  that edge on the plane's (wide.c spread_xy; projected polygons are left as they are). 46 -> 14 spells. Left: screen
  grabs drawn back over the frame (ghosting, Doomsday's feedback blur, a summon's frozen picture), textured from VRAM,
  which holds the PS1's 320 columns only.
- 2026-12-13: screen grabs. The 14 left were nearly all one mechanism: the frame on screen drawn back over the one being
  drawn, scaled, as a grid of upright semi-transparent 15-bit quads sampling the other framebuffer (zoom and feedback
  blurs, summons: Ifrit, Atomos, Carbuncle, Ramuh, Ark, Leviathan, Doomsday, Roulette). A quad with an edge on the
  frame's edge is carried on into the margins from the source frame's plane at the quad's own scale (wide.c
  grab_margins; a new op, PsxWideOps.grab: the host's a loop, the 3DS's texture_for_drawn's two page passes reading
  wide_tex). And an upright textured rectangle exactly the frame's width or height is stretched to the plane's, as
  Memoria stretches its full-width faces. The host's sweep: 14 -> 9 spells, none new; left: Phoenix's fire, Madeen's
  streaks, a few single frames. On the 3DS, drawn wide, texture_for_drawn took gp0_state's area (the plane's) for the
  PS1's: the other frame's pages overlapped it, and the grab read a stale copy, in bands (Doomsday, wide only): now
  psx_wide_area. Old 3DS: the wide world map battle 2005 ms a beat; Doomsday's spell, short of full speed sharp too, at
  its heaviest beats 2251 / 2087 sharp and 2479 / 2194 / 2163 wide.
  Phoenix and Madeen, then: neither was a grab of a copy. Their box over the PS1's 320 columns was
  btlfx_drawRippleGrid's (rows of waved gradient quads at x = col * 320 / cols, additive glow bands): laid out from
  -40 to 360 while wide (a counted patch). Then btlfx_drawScreenGrid (49 modules: the frame on screen drawn back as a
  grid, turned, scaled, waved): a turned or waved grid whose texels span the whole frame is carried on past it
  (port/game/wide_grid.c, the function renamed): 40 texels a side and 12 above and below, in the grid's own cells,
  each corner through its transform and vertex function, sampling the shown frame's plane (a new op,
  PsxWideOps.grab4), drawn at the grid's ordering-table entry through a port marker. Upright grids stay grab_margins'.
  And an untextured quad with a side exactly on the area's edge and the sides meeting it along the other axis (Ark's
  veil, a column of trapezoids) has that side moved to the plane's edge (Dragon Breath's beam, clamped to the edge
  but slanted, is not). The sweep: 9 -> 6 spells, all one frame: four the same background pillar at the frame's
  edge, Phoenix's sparkles, Atomos's own backdrop ending above the frame. Azahar: Phoenix's glow across the top
  screen. Left: a strip of stale pixels in a battle's bottom margin (11 lines) in some effects' frames.
  Old 3DS, Phoenix's heaviest beats, ms: 2250 / 2335 / 2491 sharp, 2465 / 2624 / 2723 wide at first. The beat's log
  now counts batches begun by kind and target: wide added 2 x 1440 page-pass batches a beat. A grid's cells are drawn
  as one run (a batch per pass), the grab ops draw the right eye's plane only in 3D, and a grid wide_grid.c carries
  on no longer has its upright quads carried on by grab_margins too (psx_wide_grid_owns: they had both, the glow
  added twice): 1680 each. Then 2506 / 2531 / 2710. What is left is the picture: sharp, the spell already waits 674 ms
  a beat for the GPU (fill-bound, its additive layers), 718 wide over a quarter more pixels, and its packets take 13%
  longer (the ripple's bands 400 wide, the margins' strips).
  The bottom margin's strip: zoomed out, a grab's quads reach past the frame, and their parts there sample VRAM past
  it (below a battle's 218 lines, rows that aren't the picture): the PS1's drawing area cut them, the plane's doesn't.
  An upright grab quad is now drawn clipped to the part of it whose texels lie in its frame (wide.c grab_clip):
  Doomsday's frames with a strip on the host 20 -> 8, the rest the zoom's own content (the PS1's ghosted panels,
  carried below). Decided 2026-12-14: battles keep their full 240 lines (not letterboxed to 218), and the 11 lines
  above and below are drawn right.
- 2026-12-14: those 11 lines (and the side margins' last seams), each case traced to its primitives on the host:
  - A grab polygon (15-bit, sampling a frame) is cut on each axis where its texture coordinate follows its screen
    coordinate on that axis alone: upright quads, and sheared ones (Phoenix's heat haze sampled frame rows 196-224: a
    grey and black bar below the frame); triangles too. The parts cut away, as far as the source's plane reaches, are
    drawn from that plane a PS1 triangle at a time (wide.c grab_rest, PsxWideOps.grab4: opaque grabs too on the
    3DS). A turned one sampling past its frame, which no rectangle cuts, is drawn whole from the plane.
  - A grab polygon wholly outside the PS1's drawing area is not drawn: the PS1 drew none of it, and its neighbours
    reaching the edge carry the picture on (a grid's row below the 218 lines went over them again: an additive white
    strip, s046).
  - The host's grab ops ignored the GPU's mask bits: Atomos sets set_mask, so its feedback copy blends additively in
    the frame (each pixel written gets bit 15) and was an opaque, fading copy in the margins (a black top band).
    They honour set_mask/check_mask, as the 3DS's did.
  - An untextured upright rectangle reaching past the area's edge is spread too, not only one ending on it (s191's
    flash: tiles laid out over 220 lines, a grey band under them).
  - wide_grid.c carries on upright grids as well as turned ones, and grids within 16 texels of the whole frame
    (Madeen's zoom blur takes 6..314 x 2..222, scaled up: its margins were left with the frame before, a turned box
    outline). Its lattice stops at what the source plane holds. The grid's own cells are drawn from the plane too,
    the rasterizer its extension cells use (else a dashed line along the seam between them: s191).
  - A large textured rectangle (64+ each way) crossing the area's top or bottom edge and ending inside the margin is
    drawn as a quad stretched to the plane's edge (Madeen's smoke ends at row 224: a dark band in the last 4 lines).
  Host, 156 spells, a stricter detector (a step or line in the margins' rows and columns against the frame's own
  row-to-row change; the host's HP panel and menus masked, as the 3DS draws them on their own layer), every
  high-scoring frame looked at: none left but scenery ending (Ark's corridor) and the two below. Azahar (the 3DS's
  direct path), s191, Madeen, Doomsday, s046, Phoenix, Atomos: the same detector's frames all clean. Old 3DS,
  Phoenix's heaviest beats, ms: 2517 / 2431 / 2337 sharp, 2752 / 2531 / 2492 wide (as before these changes).
  Console only (seen by the user on the Old 3DS, Azahar draws it): a black wedge in the battle arena's floor at the
  screen's right edge. The planes share a 1024-wide render target (plane 1 at x 512), and the PICA200 doesn't clip
  x and y: a ground triangle 123 pixels past plane 1's right edge (target x 1035) was dropped whole. The same
  ground with the commit before this work: the same wedge (it predates these changes). A scene polygon with a corner
  past target x +-1024 is now cut to its scissor in software (render.c clip_tris, perspective-correct with depth);
  corners left of the target or below it are drawn by the GPU as they are, and the check comes after the scissor's
  cull (checked first, it sent the summon's far-off polygons down the slow path: Phoenix 4-5% slower). Old 3DS:
  the wedge gone in every captured frame; Phoenix's heaviest beats 2734-2766 / 2567-2631 / 2574-2593 ms.
  Ark's Earth (s064, the planet shot: fx_17d_1_drawTexGrid, a 256 x 240 picture laid out as 4 x 4 quads 384 wide,
  its centre panning from x 150 to 190 over the shot) left 17 black columns on the right at the start and up to 37
  on the left at the end. Decided (user): zoomed. A 10% zoom can't cover both ends without slowing the pan; while wide
  its quads are zoomed 1.175 about (227, 112) (port_wide_ark_earth, a counted patch on the call), the least that
  covers the plane on every frame with the pan carried along as a zoomed camera's would be. Host, Azahar and the Old
  3DS: every Earth frame covered edge to edge.
  Phoenix's corners (the wedges noted earlier as its turned feedback's; traced, two other causes): its flame swirl,
  two textured cones turning round the summon seen down their axis, ended inside the wide view's corners (straight-
  edged dark wedges turning there; 4:3 shows none): while wide the cones are 1.25 as wide across (patches; 1.2 left a
  corner wedge at 1892). And its glow fan (fxm_drawRadialScreenGrid, an additive self-copy in 4 rings, waved) kept
  its texels to the PS1's frame: in the margins it stretched the edge column (straight edges where a quad's clamp
  began) and read the rows below 218 (a darker patch and a seam along a ring, bottom corners, the ring stage). While
  wide the fan is drawn from the shown frame's plane instead (wide_grid.c port_wide_radial_grid, through grab4 with
  each corner's colour: grab4 takes gouraud now), its texels the margins' where they lie. With the game's clamps it
  draws what the game's fan does (mean difference under 0.5); unclamped, the ring's continuation in the margins
  feeds the glow, so the ring stage's halo differs a little from 4:3's inside the frame too (the wider picture's own,
  not a seam). The host's grab triangles also take the top-left rule now (shared edges drawn twice were bright dashes
  under additive blending; the 3DS's GPU already had it). Host, Azahar, Old 3DS: the ring stage and swirl clean at
  every corner; Phoenix's heaviest beats 2780 / 2817 ms (2734-2863 before). Flare's fan (fx_07d, radius 119 round
  the target) stays inside the picture: unchanged.
- 2026-12-14: enemy attacks. The sweep's 518 enemy attacks (tools/sweep.py's enemies set: each encounter's
  enemy_cast=K) played wide on the host, a dump every 20 frames, scored as the spells were; the top and bottom lines
  measured in the outer 28 columns a side only (the host draws the battle's menus, banner and HP panel into the
  frame: they scored as bands), and each frame searched for a line across a margin alone. Every high score looked at.
  Two defects, both fixed: encounter 57's meteor (attack 2) zooms the frame's middle (texels 20..300 scaled 1.125 to
  2.5..317.5): an upright grid drawn over the whole frame is now carried on too (wide_grid.c, its drawn extent, not
  only its texels), a hard-edged untinted box before. And encounter 937's attack 5: a star of its field a pixel or
  two wide at the area's edge was stretched across the margin as a 40-pixel line (Azahar too): an upright rectangle
  only touching the edge from inside is spread now only when 8 or more across (wide.c spread_xy, WASH). Host,
  Azahar, Old 3DS: both clean. 26 attacks never played (the encounter's enemy never acts with them:
  e0022_a00, e0067_a00/02, e0161_a00/02, e0174_a02, e0201_a00/01, e0244_a00, e0308_a00/02/03, e0525_a09/16,
  e0627_a00/03-08/10/12, e0920_a00/08/09): not seen wide.
- 2026-12-14: the opening dark room (field 50, before the candle). Its darkness is a background layer drawn in
  front of the scene, every tile subtracting, 480x320 with the lit hole, moved by the script with Zidane: it covers
  the PS1's screen wherever he goes, but as the camera scrolled its edge came into the wide view (the right edge at
  x 331, the top at -4) and the room showed unlit past it, a lit strip at the sides and top. A visible layer whose
  every tile subtracts and which covers the PS1's whole screen this frame is now a limit of the margins' mask
  (field_wide.c): past its edge the margins are black, as its own edge is. Of the sweep's 818 fields, the screen-
  covering see-through layers (82 in 50 fields) were logged: all additive but this kind, the telescope's (field
  606, a darkness with a round hole exactly the PS1's 320 columns: its margins black now, as the 4:3 view). The
  additive ones end where the margins' mask does (the PS1's reach) or past the view. Host (the candle scenario and
  the real New Game path, Zidane walked into every corner: no frame with a lit edge but his own light at the
  bottom) and Azahar; the lit room after the candle unchanged. Old 3DS not run (the console was in use).
- 2026-12-14: Alexandria's slowdowns wide (user: a new game, Vivi walking). Old 3DS, Vivi walked 40 s in each of
  fields 100-117 (quiet jobs, ms a beat of 120 VBlanks, 2005 full speed): the slow ones were field 103 (the square:
  2080-2444 wide, ~2005 sharp; the runs of 105, 109, 110 slow only once Vivi walked into it) and 107 (2000-2692 wide,
  1978-2393 sharp). Field 103: Memoria's fix (its NPCs, uids 6-17, kept shown where the script hides them off the
  PS1's screen) kept the whole crowd drawn every frame, far past the wide view too: 1800 model groups a beat against
  780-900 (and a log line each time the script hid one, thousands a minute to the card). Now each hide is let through
  when the NPC stands past the wide view (a body 16 wide each side): host, every NPC hidden lay outside x -56..376,
  every one shown inside; the groups 780-961. Console: 1964-2140 after the beat that loads it (2225-2275, as sharp's
  2207-2233). Background runs: a field's layers were redrawn tile by tile in every frame the camera moved (0 replays
  of 120 a beat while walking); a run whose tiles all moved by the same amount (every tile within the scissor before
  and after) is now drawn from its copy, moved (render.c bg_memo_same, ctr_sw_bgshift): 85-104 replays a beat at
  103, frames identical in Azahar (fields 103 and 107, 257 frames each, on against off). Field 107 (2000-2799
  wide): its windmill and right-hand NPCs in the margin are a third more polygons (1330 drawn a frame against 1000),
  and what tipped it over was the bottom screen's HUD: 645 ms of every beat (5.4 ms a VBlank, every field, both
  modes; the HUD left out, 107 wide ran at full speed). Its map follows the player, so the HUD's packets changed each
  walking frame and the whole screen was drawn again (10 ms, every other VBlank); the partial redraw took sprites and
  tiles only. Now it takes polygons and lines too (their vertices' box; 512 changed packets at most), leaves those
  outside the changed rectangle out of the walk, the map's packets are padded to the most it has used in the field
  (triangles coming and going moved every later packet), and the clock's blinking colons stay sprites (the font's
  blank cell while off) so the list keeps its length (field_hud.c). The HUD 645 -> ~140 ms a beat, no full redraws
  while walking. Old 3DS, quiet: 107 wide 1984-2122 (one 2261 as Vivi walks back in from 100), 107 sharp
  1985-2097, 103 wide 1968-2038 after its loading beat; 100, 111 full speed; 117 2065-2172 (sharp, measured in the
  sweep: 2132-2163). The bottom screen checked on the console: the map's mark moves without traces, the colons
  blink.
- 2026-12-24: the auto-save's SAVING (field_hud.c port_saving_label) sat at the PS1 frame's corner, 40 columns in;
  placed at the wide screen's, it lay under the mask in a field no wider than the PS1's (Prima Vista's 52, 53, 100)
  and was not shown. It is placed from the right edge the mask leaves (port_wide_shown_right) where that edge comes
  furthest in as the camera moves, and kept there while shown: per layer its edge at the camera's wide scroll limits
  while it follows the player (a parallax layer moving scrollX/256 of the scroll), at a script's pan target during
  a pan, where it is with the camera held. Host sweep of every field for edges that move: 1057 (360 to 320 walking
  right) and 1153 (to 336) predicted as reached; a held camera (60, 705, 760, 2855) predicted as it stays. Field
  1153's pan with SAVING up: the label stays put while the mask comes in. Host and Azahar (field 53).
- 2026-12-15: a scene's camera pan (user's video: the Prima Vista hallway, field 54, Ruby's scene). The script pans
  with EVT_OP_BG_SCROLL_TO to x 256 of the camera's 160..272; fldbg_scrollTo takes no scroll limits, so wide the right
  24 columns lay past the background's art and were masked black. port_wide_scroll_to (config/patches.txt) holds a
  pan's target within the wide limits (the PS1's, pulled in by 40 and 8) when it lies within the PS1's: the PS1's
  320x224 stays wholly on screen, the margins on art. Checked on the host and in Azahar through the whole scene.
- 2026-12-13: the encounter swirl (swirl_update, boosters.c's wrapper) copies the frame on screen into the next and
  turns it over the PS1's 320 columns; the copy carried the margins along unturned, the world map frozen beside it
  (and blocky sky from its blur). While it runs wide every plane's margins are black (psx_wide_margins_black): it ends
  in black. Host and Azahar, disc 1's world map encounter. Not yet: scripted reveals
  (actors placed or walking in the margins: Memoria's list), script-set screen viewports (field 2220's BGVPORT).

## Design

### Renderer: wide planes (port/psx/wide.c, psx_wide.h)
- A plane per framebuffer (two), 400x240, the frame's (0,0) at (40, (240 - h) / 2). The decoder's backend is wrapped:
  a primitive drawn into a frame (its drawing area inside the frame PutDrawEnv set) is drawn as before, into VRAM (the
  mirror), and again into the plane, shifted, with the area's edges that are the frame's moved to the plane's. So
  VRAM keeps the PS1's frame exactly (screen grabs, the swirl, readbacks see what they always did) and the plane
  gets the scene past the frame's edges. An untextured primitive across the whole area (clears, fades, tints) is
  stretched across the plane.
- Fills, VRAM copies and loads touching a frame (gpu.c) are repeated in its plane: a copy between frames with the
  margins its edges reach (the battle's display-to-draw copy in strips).
- Host: the software renderer draws the second pass into a 1024-wide buffer (dvram in softgpu.c); `--dump` writes
  the plane.
- 3DS (ops.once, "direct"): a frame is drawn once, into its plane alone. While the drawing area GP0 E3/E4 set lies in
  the frame PutDrawEnv began, gp0_state's area and offset are the plane's (wide.c direct_apply; gp0.c tells it of
  each E3-E5; what the PS1 set is psx_wide_area, the shift psx_wide_dx/dy), so the decoder and the renderer's own
  walks of the packets (poly1, the world map's chains, runs) put every primitive in the plane as they put it in the
  frame. emit sends what it would have sent elsewhere (the battle's windows to their layers, the top screen's list)
  there unshifted; the pointing hand is noted unshifted. The mirror's copy of the frame is made from the plane
  (wide_sync: the plane's middle blitted over it) only when something reads it: a readback, a page sampled, a copy, a
  display of the mirror, wide going off. Untextured primitives across the area are spread across the plane
  (psx_wide_spread, in poly_k too).
- 3DS memory: one 1024x256 RGBA5551 target per eye, plane k at x 512k, in the mirror's 1 MB depth buffer (left eye's
  in its upper half, right eye's in its lower), which only runs use and runs into the mirror stop while wide
  (wide_live, until the depth buffer is cleared after wide went off). The left eye's planes' depth buffer is the
  lower half (the right eye's target): runs into the planes in 2D only (stereo is a New 3DS's, with time to spare).
  The same width as the mirror's depth buffer on purpose: Azahar tracks surfaces by address, and a 512-wide depth
  buffer inside the 1024-wide one failed its checks (the world map, "Region owner has invalid regions").
- The present draws the shown frame's plane 1:1 (and the menu snapshot is taken from it); the stereo floating window
  masks its outer edges as before.
- Costs: on the host every primitive in a frame is drawn twice. On the 3DS once, its CPU cost the same as sharp's
  (Old 3DS-calibrated Azahar, battle 336: 6.5 ms busy a VBlank, the walk 4.1 against 4.0); the GPU fills 400x240
  instead of 320x218; what is newly visible is drawn (the world map's walk 10.8 ms against 8.4, more blocks).

### Per mode
1. **Battles**: wide by the target alone (no x culling). Then the fixed-width effects: the tint tiles, flashes,
   ripple grid and screen grabs, found by playing the effect list (`tools/sweep.py`'s battle side).
2. **World map**: widen `g_worldBlockCullRects` (data in the overlay: patched after it loads), `WF_CULL`, and check
   the block cap (16-17 of 20 slots) still covers the wider view.
3. **Fields**, per field, only where the background is wider than 320 (or taller than 224): the plain-layer cull
   widened, the scroll limits pulled in by 40 (centred when the background is narrower than 400), the rest
   pillarboxed. Then the scripted-reveal list (Memoria's entries, plus a debug log of actors shown, hidden or
   moved while in the margins to find the ones it lacks).
4. **Menus**: the top screen's snapshot of the scene is taken from the wide target, so it is wide too; the port's own
   top views over it (item list, Equip's model, Status) are already drawn in 400x240 and can use the margins.
   **Card game**: its top view is the port's own (tm_ui.c, 400x240 over black): laid out for the width.
   **Movies**: 4:3 centred (they are 320 wide).

### Option
TOP SCREEN gets a third value, WIDE (FIT, SHARP, WIDE), default WIDE once fields and their scripted reveals are done.

## Scale (decided 2026-12-12)
1:1 everywhere: 400x240 of PS1 pixels, nothing scaled or filtered. Battles and the world map show about 25% more
width and 10% more height than the PS1 (at the PS1's size, so about 10% smaller than "fit"); fields show more where
their backgrounds have it.
