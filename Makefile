# ff9-3ds: FF9 (PS1, NTSC-U) on the Nintendo 3DS, built from the ff9-decomp C source in decomp/.
# Build targets run in the container: tools/docker.sh make [3ds|pc]
#
#   make / make 3ds   build/ff9.3dsx      3DS homebrew executable (devkitARM, libctru, citro3d); with any option
#                                         below, build/ff9-test.3dsx instead
#   make 3ds-full     build/ff9-full.3dsx the same with your discs packed inside (one file to copy; never share it)
#   make cia          build/ff9.cia       installable title (cia-full: with your discs; never share it)
#   make pc           build/pc/ff9ds      32-bit Linux host build of the same game code and port layer: fast
#                                         iteration, gdb, frame dumps, lockstep comparison with PCSX-Redux
#   AUTOPRESS="..."   3DS: scripted presses, as the PC's --press ("CROSS@2500,UP@2900+3")
#   AUTOTOUCH="..."  3DS: scripted taps on the bottom screen ("X,Y@FRAME ...")
#   TEST_NAME="..."  a test build's name in the Homebrew Launcher ("FF9 TEST: ...")
#   DUAL=1           3DS: the scene drawn by the software rasteriser too, each dump with both pictures (tools/sweep.py)
#   PXWATCH=x,y,f0,f1  with DUAL=1: the primitives that change the reference's pixel (x, y) in VBlanks f0..f1, logged
#   HAZARD=1         3DS: log CPU writes to what the frame the GPU may still be drawing uses ("hazard: ..."):
#                    on hardware they change that frame; an emulator draws at once, so this is how to see them there
#   SCENARIO=path     3DS: boot straight into a scenario (docs/scenario-testing.md)
#   PROFILE=1         3DS: frame-time and per-category timers on the bottom screen
#   PROFILE=3         3DS: PROFILE=1 and the sound voices' timers (steady, event): ~2 ms more on an Old 3DS's sound thread
#   DUMP_AT=N         3DS: at frame N write the VRAM mirror, shadow and textures to sdmc:/3ds/ff9/dump/
#   AZAHAR=1          3DS: a build for the emulator, where its arithmetic is not the console's (the dither's stage:
#                     render.c ctr_render_init); tools/sweep.py emu builds with it
#   SOFT=1            3DS: the software renderer, copied to the top screen by the CPU (reference)
#   VOICELOG=1        3DS: log each dialogue line shown (its voice-pack id) and each recording played
#   CLEARCHECK=1      3DS: each drawing-area clear the CPU's VRAM copy takes over (render.c clear_cpu) compared with the
#                     GPU's pixels, differences logged
#   AGENT=ip[:port]   3DS: the hardware test agent: takes jobs (scenario, presses, captures) from tools/hwrun.py on
#                     that PC, sends back the log and frames, starts itself again (docs/hardware-harness.md)

DECOMP   := decomp
# The game version (decomp docs/versions.md): us (NTSC-U 1.0 and 1.1), or PAL es / it / de / fr / en, or jp (Japanese). Another version than us
# builds into build/<VERSION>/.
VERSION  ?= us
PAL_VERSIONS := es it de fr en
BUILD    := $(if $(filter us,$(VERSION)),build,build/$(VERSION))
export FF9_VERSION := $(VERSION)
GEN      := $(BUILD)/gen
PYTHON   := python3
,        := ,

# The decomp's binaries: main + the FF9.IMG dir-0 code overlays.
OVLS     := $(shell awk '/^[0-9a-f]/ {print $$1}' $(DECOMP)/config/overlays.$(VERSION).txt)
# Battle effect modules (FF9.IMG dir 13) built natively; the rest run in the effect VM (port/game/effect_bridge.c).
# Only complete C (no INCLUDE_ASM) is used (tools/ff9sym.py native_fxmods); the build needs no disc.
FXNATIVE ?= $(notdir $(wildcard $(DECOMP)/src/fxmod/fx_*))
export FXNATIVE
FXMODS   := $(foreach m,$(FXNATIVE),$(if $(wildcard $(DECOMP)/src/fxmod/$(m)/*.c),\
              $(if $(shell grep -l INCLUDE_ASM $(DECOMP)/src/fxmod/$(m)/*.c),,$(m))))
BINS     := main $(addprefix ovl_,$(OVLS)) $(FXMODS)

# Decomp C, as paths relative to decomp/ without .c, in priority order (the link keeps the first definition):
#   src/<bin>/*.c              matched C
#   src_equiv/<bin>/*.c        port-only equivalents of asm routines (weak)
#   docs/wip/<bin>_<addr>.c    near-miss drafts of the last non-matching functions (weak, lowest priority)
src_of    = $(patsubst $(DECOMP)/%.c,%,$(wildcard $(DECOMP)/src/$(1)/*.c) $(wildcard $(DECOMP)/src/fxmod/$(1)/*.c) \
                                        $(wildcard $(DECOMP)/src_equiv/$(1)/*.c))
wip_bin   = $(patsubst %_$(lastword $(subst _, ,$(1))),%,$(1))
bin_of    = $(if $(filter docs/wip/%,$(1)),$(call wip_bin,$(notdir $(1))),$(if $(filter src/fxmod/%,$(1)),$(word 3,$(subst /, ,$(1))),$(word 2,$(subst /, ,$(1)))))
WIP_SRCS  := $(foreach f,$(patsubst $(DECOMP)/%.c,%,$(wildcard $(DECOMP)/docs/wip/*_[0-9A-F]*.c)),\
                 $(if $(filter $(call wip_bin,$(notdir $(f))),$(BINS)),$(f)))
DECOMP_SRCS := $(foreach b,$(BINS),$(call src_of,$(b))) $(WIP_SRCS)
# the effect modules' sources, all and per module (per module: fx_srcs_of)
FX_SRCS   := $(foreach f,$(DECOMP_SRCS),$(if $(filter fx_%,$(call bin_of,$(f))),$(f)))
fx_srcs_of = $(foreach f,$(FX_SRCS),$(if $(filter $(1),$(call bin_of,$(f))),$(f)))
weak_src  = $(filter src_equiv/% docs/wip/%,$(1))
header_of = $(if $(filter main,$(1)),ff9.h,$(if $(filter fx_%,$(1)),btlfx_mod.h,$(1).h))

# The save screen's file list: 99 files, not a card's 15 (port/psx/card.c keeps them in seven card files). The
# count sizes the screen's state (decomp include/ovl_39.h SAVE_FILES), so the header is compiled from a copy with
# that one line changed, found before the decomp's own (docs/decomp-requests.md R40 asks for an #ifndef there).
SAVE_FILES := 99
GEN_HDRS  := $(GEN)/include/ovl_39.h
PORT_HDRS := $(wildcard port/include/*.h) $(GEN_HDRS)
# (port/game/ compiles against the decomp's headers: a decomp update that changes a layout rebuilds them)
DECOMP_HDRS := $(wildcard $(DECOMP)/include/*.h)
# window_tween.c reimplemented func_80063118 before the decomp matched it; only its PSX comparison test uses it now.
PSX_SRCS  := $(filter-out port/game/window_tween.c,$(wildcard port/psx/*.c port/game/*.c))

# Each release's own place on the 3DS, so two can be installed side by side (their memory cards differ): the SD
# folder sdmc:/3ds/<SD_NAME> (its full build <SD_NAME>-full.3dsx) and the CIA's title id
SD_NAME       := ff9$(if $(filter us,$(VERSION)),,-$(VERSION))
UNIQUE_ID_us  := 0xF9F93
UNIQUE_ID_es  := 0xF9F94
UNIQUE_ID_it  := 0xF9F95
UNIQUE_ID_de  := 0xF9F96
UNIQUE_ID_fr  := 0xF9F97
UNIQUE_ID_en  := 0xF9F98
UNIQUE_ID_jp  := 0xF9F99
UNIQUE_ID     := $(UNIQUE_ID_$(VERSION))
# The version, for the decomp C and the port code that reads its headers: PAL content at 60 Hz (PAL_TV 0), and the
# C of every function (NON_MATCHING: a version's asm-only functions in their C)
VERSION_DEFS  := -DVERSION_$(shell echo $(VERSION) | tr a-z A-Z)=1 $(if $(filter $(PAL_VERSIONS),$(VERSION)),-DVERSION_PAL=1) \
                 -DPAL_TV=0 -DNON_MATCHING -DFF9_VERSION='"$(VERSION)"' -DFF9_BUILD_DIR='"$(BUILD)"' \
                 -DFF9_SD_NAME='"$(SD_NAME)"'
# PS1 semantics: signed char, no strict aliasing, wrapping overflow; K&R-era C (gcc 2.8) needs gnu89 + permissive.
DECOMP_CFLAGS := -std=gnu89 -fpermissive -O2 -g -fsigned-char -fno-strict-aliasing -fwrapv \
                 -fno-delete-null-pointer-checks -fno-builtin-memcpy -ffunction-sections -fdata-sections -w \
                 -I$(GEN)/include -I$(DECOMP)/include -Iport/include -include port_prelude.h \
                 $(VERSION_DEFS) \
                 $(addprefix -I,$(wildcard $(DECOMP)/src_equiv/*/)) # their "../src_equiv.h" resolves from here
PORT_CFLAGS   := -std=gnu17 -O2 -g -fno-strict-aliasing -Wall -Wextra -Wno-unused-parameter -Wno-builtin-declaration-mismatch -ffunction-sections -fdata-sections \
                 -Iport/include -I$(GEN)/include -I$(DECOMP)/include $(VERSION_DEFS)

# port/game/ includes the decomp's headers, whose inline helpers call functions declared only for other binaries
GAME_CFLAGS   := -Wno-error=implicit-function-declaration -Wno-implicit-function-declaration

.PHONY: all 3ds pc decomp-objs extract clean FORCE
.SECONDARY:

$(GEN)/include/ovl_39.h: $(DECOMP)/include/ovl_39.h Makefile
	@mkdir -p $(dir $@)
	@test "$$(grep -c '^#define SAVE_FILES   15 ' $<)" = 1 || { echo "$<: SAVE_FILES is not where the Makefile expects it"; exit 1; }
	@sed 's/^#define SAVE_FILES   15 /#define SAVE_FILES   $(SAVE_FILES) /' $< > $@

all: 3ds

# --- shared front half: portified sources and the generated link data ----------------------------------------
# tools/portify.py adapts each decomp file into build/portified/ (MIPS padding out, PS1 addresses mapped).
$(BUILD)/portified/%.c: $(DECOMP)/%.c tools/portify.py config/addr_plain.txt config/patches.txt
	@mkdir -p $(dir $@)
	@$(PYTHON) tools/portify.py $< $@ --report $@.addr.txt

# gen_link.py writes the PS1 data symbol addresses, the overlay namespace maps, the resident-overlay trampolines
# (ARM and x86), the overlay and effect module tables, the native index and linkinfo.json, from the decomp's
# committed configs and the ARM objects: no disc. Both targets share them.
# The native effect module list: rewritten only when it changes, so gen_link reruns exactly then.
$(GEN)/fxmods.list: FORCE
	@mkdir -p $(GEN)
	@echo '$(FXMODS)' | cmp -s - $@ || echo '$(FXMODS)' > $@
FORCE:
$(GEN)/stamp: $(addprefix $(BUILD)/3ds/obj/,$(addsuffix .o,$(DECOMP_SRCS))) tools/gen_link.py tools/ff9sym.py \
              $(wildcard config/xrefs.txt config/raw_data.txt) $(GEN)/fxmods.list
	@mkdir -p $(GEN)
	@GEN=$(GEN) $(PYTHON) tools/gen_link.py $(BUILD)/3ds/obj
	@touch $@
$(GEN)/%.s: $(GEN)/stamp ;
$(GEN)/psx_syms_port.ld: $(wildcard port/*/*.c port/*/*.h) tools/gen_link.py
	@mkdir -p $(GEN)
	@$(PYTHON) tools/gen_link.py --port-syms $@
$(GEN)/linkinfo.json: $(GEN)/stamp ;

# The relocation tables (tools/gen_relocs.py): the half of the link that needs the disc, from the decomp's split of
# it. The builder (builder/) makes them on a player's machine; here they go beside the disc pack: in the full
# builds' romfs, and build/psxrel.bin for the PC (sdmc:/3ds/ff9/psxrel.bin for a 3DS without a full build). Made
# when the decomp has been split (make extract), as both targets need them to run.
HAVE_SPLIT := $(wildcard $(DECOMP)/asm/$(VERSION)/main)
$(BUILD)/psxrel.bin: $(GEN)/stamp tools/gen_relocs.py tools/psxlink.py tools/ff9sym.py
	@echo "RELS $@"
	@DECOMP=$(DECOMP) $(PYTHON) tools/gen_relocs.py $(GEN)/linkinfo.json $@ $(GEN)/relocs_report.txt
relocs: $(BUILD)/psxrel.bin
.PHONY: relocs

# --- per-target back half ------------------------------------------------------------------------------------
# $(1) target, $(2) compiler, $(3) objcopy, $(4) arch flags, $(5) port platform dir, $(6) trampoline flavour,
# $(7) link flags, $(8) libs
define target_rules
$(1)_DIR      := $(BUILD)/$(1)
$(1)_DOBJS    := $$(addprefix $$($(1)_DIR)/obj/,$$(addsuffix .o,$(DECOMP_SRCS)))
$(1)_NSOBJS   := $$(patsubst $$($(1)_DIR)/obj/%,$$($(1)_DIR)/nsobj/%,$$($(1)_DOBJS))
$(1)_GENOBJS  := $$($(1)_DIR)/gen/tramp_$(6).o
$(1)_PORTOBJS := $$(patsubst port/%.c,$$($(1)_DIR)/port/%.o,$(PSX_SRCS) $$(wildcard port/$(5)/*.c))
$(1)_LINK     := $$($(1)_NSOBJS) $$($(1)_GENOBJS) $$($(1)_PORTOBJS) $$($(1)_EXTRAOBJS)
# With $(1)_FXOVL the effect modules' code stays out of the executable (loaded from SD: effect_native.c)
$(1)_FXOBJS   := $$(if $$($(1)_FXOVL),$$(addprefix $$($(1)_DIR)/nsobj/,$$(addsuffix .o,$(FX_SRCS))))
$(1)_MAINLINK := $$(filter-out $$($(1)_FXOBJS),$$($(1)_LINK))

$$($(1)_DIR)/obj/%.o: $(BUILD)/portified/%.c $(PORT_HDRS)
	@mkdir -p $$(dir $$@)
	@echo "CC   [$(1)] $$*"
	@$(2) $(4) $(DECOMP_CFLAGS) $$(DECOMP_OPT_$(1)_$$(call bin_of,$$*)) \
		$$(if $$(filter $(DECOMP_GTE_BINS),$$(call bin_of,$$*)),$$(DECOMP_GTE_$(1))) -DPORT_HEADER='"$$(call header_of,$$(call bin_of,$$*))"' \
		-DPORT_BIN_$$(call bin_of,$$*) -c $$< -o $$@ $$(if $$(filter docs/wip/%,$$*),2> $$@.log || \
		{ echo "draft $$* doesn't compile against current headers (skipped, see $$@.log)"; \
		  echo "" | $(2) $(4) -x c -c - -o $$@; })

# src_equiv/ is weakened first, so a matched src/ definition of the same function always wins; then overlay
# functions get their namespace prefix and cross-binary references are pointed at the right overlay; last, the
# functions the port wraps are renamed in their defining object (config/renames.txt) and the ones it replaces
# (config/overrides.txt) are weakened.
$$($(1)_DIR)/nsobj/%.o: $$($(1)_DIR)/obj/%.o $(GEN)/stamp config/overrides.txt config/renames.txt
	@mkdir -p $$(dir $$@)
	@$(3) $$(if $$(call weak_src,$$*),--weaken) $$< $$@.tmp
	@$(3) --redefine-syms=$(GEN)/redefine_$$(call bin_of,$$*).txt $$@.tmp $$@.tmp2
	@$(3) $$(shell awk '$$$$1 == "$$*" { printf "--redefine-sym %s=%s ", $$$$2, $$$$3 }' config/renames.txt) $$@.tmp2 $$@.tmp
	@$(3) --weaken-symbols=config/overrides.txt $$@.tmp $$@ \
		$$(if $$($(1)_FXOVL),$$(if $$(filter ovl_%,$$(call bin_of,$$*)),&& $(3) --prefix-alloc-sections=.psxovl_$$(patsubst ovl_%,%,$$(call bin_of,$$*)) $$@))
	@rm -f $$@.tmp $$@.tmp2

$$($(1)_DIR)/gen/%.o: $(GEN)/%.s
	@mkdir -p $$(dir $$@)
	@$(2) $(4) -c $$< -o $$@

$$($(1)_DIR)/port/%.o: port/%.c $(PORT_HDRS) $(DECOMP_HDRS)
	@mkdir -p $$(dir $$@)
	@echo "CC   [$(1)] port/$$*"
	@$(2) $(4) $(PORT_CFLAGS) $$(PORT_EXTRA_$(1)) $$(PORT_ARCH_$(1)_$$*) $$(if $$(filter game/%,$$*),$(GAME_CFLAGS)) -c $$< -o $$@

# Two-phase link: the first pass lists what is still undefined; gen_stubs.py turns those into stubs that stop
# with their name (the to-do list is $$($(1)_DIR)/stubs.txt).
$$($(1)_DIR)/stubs.c: $$($(1)_LINK) tools/gen_stubs.py $(GEN)/psx_syms_port.ld
	@$(2) $(4) -o $$($(1)_DIR)/scan.elf $$($(1)_LINK) $(GEN)/psx_syms.ld $(GEN)/psx_syms_port.ld $(7) -Wl,--warn-unresolved-symbols \
		-Wl,--start-group $(8) -Wl,--end-group 2> $$($(1)_DIR)/scan.log || true
	@$(PYTHON) tools/gen_stubs.py $$($(1)_DIR)/scan.log $$@

$$($(1)_DIR)/stubs.o: $$($(1)_DIR)/stubs.c
	@$(2) $(4) $(PORT_CFLAGS) $$(PORT_EXTRA_$(1)) -w -c $$< -o $$@

# With $(1)_FXOVL: the main executable keeps what the modules use (fx_extern.ld) and gets a new build id each
# link (fxid.s), which the module pack carries so a stale pack is refused.
$$($(1)_DIR)/fx_extern.ld: $$($(1)_FXOBJS) tools/fx_extern.py port/include/ovl0b_layout.h
	@$(PYTHON) tools/fx_extern.py $$(subst gcc,nm,$(2)) $$@ $$($(1)_FXOBJS)

$$($(1)_DIR)/ff9ds.elf: $$($(1)_LINK) $$($(1)_DIR)/stubs.o $(GEN)/psx_syms_port.ld $$(if $$($(1)_FXOVL),$$($(1)_DIR)/fx_extern.ld)
	@echo "LD   $$@"
	$$(if $$($(1)_FXOVL),@$(PYTHON) tools/fx_extern.py --build-id $$($(1)_DIR)/fxid.s && $(2) $(4) -c $$($(1)_DIR)/fxid.s -o $$($(1)_DIR)/fxid.o)
	@$(2) $(4) -o $$@ $$($(1)_MAINLINK) $$($(1)_DIR)/stubs.o $$(if $$($(1)_FXOVL),$$($(1)_DIR)/fxid.o $$($(1)_DIR)/fx_extern.ld) \
		$(GEN)/psx_syms.ld $(GEN)/psx_syms_port.ld $(7) -Wl,-Map,$$($(1)_DIR)/ff9ds.map -Wl,--start-group $(8) -Wl,--end-group \
		2> $$($(1)_DIR)/link.log; status=$$$$?; grep -v "allocated section .\.\(psx\|itcm\)ovl_.* not in segment" $$($(1)_DIR)/link.log >&2; \
		exit $$$$status
endef
# --- 3DS: devkitARM + libctru + citro3d, ARM11 MPCore (ARMv6K, VFPv2) ---------------------------------------
# ARM state throughout: ARMv6's Thumb is Thumb-1 (no hardware divide either way), and ARM code is faster on the
# ARM11. 3dsx relocations are word relocations only (-mword-relocations: no movw/movt pairs).
DEVKITPRO ?= /opt/devkitpro
CTRULIB   := $(DEVKITPRO)/libctru
CTR_ARCH  := -D__3DS__ -DPORT_3DS '-DPORT_HOT_ANCHOR(n)=__attribute__((aligned(4096),patchable_function_entry(n,n)))' '-DPORT_HOT_PRIM=__attribute__((section(".text")))' -DPORT_GTE_DEPTH -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft -marm -mword-relocations
PORT_EXTRA_3ds := -DPORT_DISC_PACK -DPORT_SPU_WORKER -DPORT_BG_RUNS -I$(DEVKITPRO)/portlibs/3ds/include -I$(DEVKITPRO)/portlibs/3ds/include/opus -I$(CTRULIB)/include \
                  $(if $(AUTOPRESS),-DPORT_AUTOPRESS='"$(AUTOPRESS)"') $(if $(SCENARIO),-DPORT_SCENARIO='"$(SCENARIO)"') \
                  $(if $(filter 1 3,$(PROFILE)),-DPORT_PROFILE) $(if $(filter 3,$(PROFILE)),-DPORT_PROFILE_VOICES) $(if $(filter 1,$(SOFT)),-DPORT_SOFT_PRESENT) $(if $(DUMP_AT),-DPORT_DUMP_AT=$(DUMP_AT)) $(if $(DUMP_EVERY),-DPORT_DUMP_EVERY=$(DUMP_EVERY)) $(if $(LOGUI_AT),-DPORT_LOGUI_AT=$(LOGUI_AT)) $(if $(PROBE_AT),-DPORT_PROBE_AT=$(PROBE_AT)) $(if $(filter 1,$(SPUSYNC)),-DPORT_SPU_SYNC) $(if $(filter 1,$(VOICELOG)),-DPORT_VOICE_LOG) $(if $(AUTOTOUCH),-DPORT_AUTOTOUCH='"$(AUTOTOUCH)"') $(if $(filter 1,$(NOOVERLAP)),-DPORT_NO_OVERLAP) $(if $(filter 1,$(HAZARD)),-DPORT_HAZARD) $(if $(filter 1,$(DUAL)),-DPORT_DUAL) $(if $(filter 1,$(AZAHAR)),-DPORT_AZAHAR) $(if $(PXWATCH),-DPORT_PXWATCH=$(PXWATCH)) $(if $(filter 1,$(CLEARCHECK)),-DPORT_CLEAR_CHECK) -I$(BUILD)/3ds/shaders $(if $(AGENT),-DPORT_AGENT='"$(AGENT)"') -I$(BUILD)/3ds/shaders
# The world map's vertex pass in 32-bit arithmetic (exact but for overflows the game doesn't reach; the DS port's)
PORT_ARCH_3ds_game/world_verts := -DPORT_GTE_APPROX
# Vertex shaders (PICA200 assembly, picasso) are embedded as binaries.
SHADERS := $(wildcard port/3ds/*.v.pica)
$(BUILD)/3ds/shaders/%.shbin: port/3ds/%.v.pica
	@mkdir -p $(dir $@)
	@echo "PICA $<"
	@picasso -o $@ $<
$(BUILD)/3ds/shaders/%_shbin.o: $(BUILD)/3ds/shaders/%.shbin
	@cd $(dir $@) && bin2s -a 4 -H $*_shbin.h $(notdir $<) > $*_shbin.s && arm-none-eabi-gcc $(CTR_ARCH) -c $*_shbin.s -o $(notdir $@)
3ds_EXTRAOBJS := $(patsubst port/3ds/%.v.pica,$(BUILD)/3ds/shaders/%_shbin.o,$(SHADERS))

$(eval $(call target_rules,3ds,arm-none-eabi-gcc,arm-none-eabi-objcopy,$(CTR_ARCH),3ds,arm,\
	port/3ds/ram_window.ld -specs=3dsx.specs -L$(CTRULIB)/lib -L$(DEVKITPRO)/portlibs/3ds/lib -Wl$(,)--gc-sections$(,)--wrap=GX_BindQueue,-lopusfile -lopus -lvorbisidec -logg -lcitro3d -lctru -lm))

# Changing a runtime option must rebuild the port objects even when sources are unchanged.
.PHONY: FORCE_3DS_CONFIG
$(BUILD)/3ds/runtime-config: FORCE_3DS_CONFIG
	@mkdir -p $(dir $@)
	@printf '%s\n' '$(AUTOPRESS)' '$(SCENARIO)' '$(PROFILE)' '$(SOFT)' '$(DUMP_AT)' '$(LOGUI_AT)' '$(AUTOTOUCH)' '$(PROBE_AT)' '$(DUMP_EVERY)' '$(SPUSYNC)' '$(VOICELOG)' '$(NOOVERLAP)' '$(HAZARD)' '$(DUAL)' '$(CLEARCHECK)' '$(AGENT)' '$(AZAHAR)' '$(PXWATCH)' > $@.tmp
	@cmp -s $@.tmp $@ || cp $@.tmp $@
	@rm -f $@.tmp
$(3ds_PORTOBJS): $(BUILD)/3ds/runtime-config $(3ds_EXTRAOBJS)

APP_TITLE  := Final Fantasy IX 3DS
APP_DESC   := Final Fantasy IX 3DS
APP_AUTHOR :=
$(BUILD)/3ds/icon.png: tools/make_icon.py
	@$(PYTHON) tools/make_icon.py $@
$(BUILD)/ff9.smdh: $(BUILD)/3ds/icon.png
	@smdhtool --create "$(APP_TITLE)" "$(APP_DESC)" "$(APP_AUTHOR)" $< $@
# A build with any test option (scripted input, a scenario, dumps, timers...) is build/ff9-test.3dsx, never
# build/ff9.3dsx: that one is always the game as a player gets it.
TEST_OPTS := $(strip $(AGENT)$(AZAHAR)$(PXWATCH)$(HAZARD)$(DUAL)$(NOOVERLAP)$(AUTOPRESS)$(AUTOTOUCH)$(SCENARIO)$(PROFILE)$(SOFT)$(DUMP_AT)$(DUMP_EVERY)$(LOGUI_AT)$(PROBE_AT)$(SPUSYNC)$(VOICELOG)$(CLEARCHECK))
OUT_3DSX := $(if $(TEST_OPTS),$(BUILD)/ff9-test.3dsx,$(BUILD)/ff9.3dsx)
# (a test build's own name in the Homebrew Launcher, never the game's: TEST_NAME="..." says which)
TEST_NAME ?= $(if $(AGENT),agent for $(AGENT),test build)
$(BUILD)/ff9-test.smdh: $(BUILD)/3ds/icon.png FORCE
	@smdhtool --create "FF9 TEST: $(TEST_NAME)" "Test build, not the game" "$(APP_AUTHOR)" $< $@
OUT_SMDH := $(if $(TEST_OPTS),$(BUILD)/ff9-test.smdh,$(BUILD)/ff9.smdh)
$(OUT_3DSX): $(BUILD)/3ds/ff9ds.elf $(OUT_SMDH)
	@echo "3DSX $@"
	@3dsxtool $< $@ --smdh=$(OUT_SMDH)

3ds: $(OUT_3DSX) $(if $(HAVE_SPLIT),$(BUILD)/psxrel.bin)

# One file with the game's data inside (build/ff9-full.3dsx: your discs packed into its romfs, read before the SD
# card's). For your own console only: it holds Square Enix's data; never distribute it or commit it.
# the field event scripts' argument layouts (port/game/field_map.c walks the scripts' functions)
$(GEN)/evt_ops.h: tools/gen_evt_ops.py $(DECOMP)/tools/evtscript/optab.json
	@mkdir -p $(dir $@)
	@$(PYTHON) tools/gen_evt_ops.py $(DECOMP)/tools/evtscript/optab.json $@
$(foreach t,3ds pc,$(BUILD)/$(t)/port/game/field_map.o): $(GEN)/evt_ops.h

# CIA (installed to the HOME Menu): build/ff9.cia is the program only (it reads the disc pack from the card as the 3dsx
# does); build/ff9-full.cia also holds your discs (personal use only: never distribute it). makerom and bannertool
# are in the build container (tools/docker/Dockerfile).
MAKEROM    ?= makerom
BANNERTOOL ?= bannertool
$(BUILD)/banner.png $(BUILD)/banner.wav &: tools/make_banner.py
	@$(PYTHON) tools/make_banner.py $(BUILD)/banner.png $(BUILD)/banner.wav
# The banner: bannertool's flat one is the model and sound that tools/banner3d.py puts the title in; the builder adds
# the heroes from the user's discs (and replaces the icon).
$(BUILD)/banner-flat.bnr: $(BUILD)/banner.png $(BUILD)/banner.wav
	@$(BANNERTOOL) makebanner -i $(BUILD)/banner.png -a $(BUILD)/banner.wav -o $@ >/dev/null
$(BUILD)/ff9.bnr: $(BUILD)/banner-flat.bnr tools/banner3d.py
	@$(PYTHON) tools/banner3d.py --title $< $@
$(BUILD)/ff9.cia: $(BUILD)/3ds/ff9ds.elf $(BUILD)/ff9.smdh $(BUILD)/ff9.bnr config/ff9.rsf
	@echo "CIA  $@"
	@mkdir -p $(BUILD)/romfs-none
	@$(MAKEROM) -f cia -o $@ -elf $< -rsf config/ff9.rsf -icon $(BUILD)/ff9.smdh -banner $(BUILD)/ff9.bnr -target t \
		-DAPP_ROMFS=$(BUILD)/romfs-none -DAPP_UNIQUE_ID=$(UNIQUE_ID)
$(BUILD)/ff9-full.cia: $(BUILD)/3ds/ff9ds.elf $(BUILD)/ff9.smdh $(BUILD)/ff9.bnr config/ff9.rsf $(BUILD)/discs.bin $(BUILD)/maps.bin $(BUILD)/psxrel.bin
	@echo "CIA  $@ (with the disc pack)"
	@rm -rf $(BUILD)/romfs && mkdir -p $(BUILD)/romfs && ln -f $(BUILD)/discs.bin $(BUILD)/romfs/discs.bin \
		&& ln -f $(BUILD)/maps.bin $(BUILD)/romfs/maps.bin && cp $(BUILD)/psxrel.bin $(BUILD)/romfs/psxrel.bin
	@$(MAKEROM) -f cia -o $@ -elf $< -rsf config/ff9.rsf -icon $(BUILD)/ff9.smdh -banner $(BUILD)/ff9.bnr -target t \
		-DAPP_ROMFS=$(BUILD)/romfs -DAPP_UNIQUE_ID=$(UNIQUE_ID)
cia: $(BUILD)/ff9.cia

# What the builder (builder/) bundles: the program as a .3dsx and a .cia, and linkinfo.json (what its relocation tables
# are made from). None of it needs or holds the game's data: CI builds it from a clean checkout (.github/workflows).
# the builder's program for this release: build/payload/, another release's in build/payload/<VERSION>/
PAYLOAD  := build/payload$(if $(filter us,$(VERSION)),,/$(VERSION))
payload: $(BUILD)/ff9.3dsx $(BUILD)/ff9.cia $(GEN)/linkinfo.json
	@mkdir -p $(PAYLOAD) && cp $^ $(PAYLOAD)/
	@echo "PAYLOAD $(PAYLOAD)"
.PHONY: payload
cia-full: $(BUILD)/ff9-full.cia
# an installable title is always the player build
$(if $(and $(TEST_OPTS),$(filter cia cia-full payload $(BUILD)/ff9.cia $(BUILD)/ff9-full.cia,$(MAKECMDGOALS))),\
  $(error make cia / cia-full / payload take no test options (they build the game as a player gets it)))
.PHONY: cia cia-full 3ds-full

# The bottom screen's field maps, baked from your discs (tools/bake_maps.py over the decomp's offline field reader,
# decomp/tools/field_maps.py: R39); packed beside the discs in the full builds (without it the game builds each map
# as a field loads). Never share the output.
$(BUILD)/maps.bin: tools/bake_maps.py $(DECOMP)/tools/field_maps.py
	@echo "MAPS $@"
	@$(PYTHON) tools/bake_maps.py --decomp $(DECOMP) --img disks/$(VERSION) --out $@
maps: $(BUILD)/maps.bin
.PHONY: maps

$(BUILD)/discs.bin: tools/pack_discs.py
	@echo "PACK $@"
	@$(PYTHON) tools/pack_discs.py --img disks/$(VERSION) --out $@
$(BUILD)/ff9-full.3dsx: $(BUILD)/3ds/ff9ds.elf $(OUT_SMDH) $(BUILD)/discs.bin $(BUILD)/maps.bin $(BUILD)/psxrel.bin
	@echo "3DSX $@ (with the disc pack)"
	@rm -rf $(BUILD)/romfs && mkdir -p $(BUILD)/romfs && ln -f $(BUILD)/discs.bin $(BUILD)/romfs/discs.bin \
		&& ln -f $(BUILD)/maps.bin $(BUILD)/romfs/maps.bin && cp $(BUILD)/psxrel.bin $(BUILD)/romfs/psxrel.bin
	@3dsxtool $< $@ --smdh=$(OUT_SMDH) --romfs=$(BUILD)/romfs # (a test build's name too: TEST_NAME)
3ds-full: $(BUILD)/ff9-full.3dsx

# --- PC host build -----------------------------------------------------------------------------------------
# 32-bit, non-PIE: psx_ram is mapped at a fixed address (port/pc/platform.c), so OT links rebuild as on the 3DS.
PC_ARCH  := -m32 -malign-double -fno-pie
PORT_EXTRA_pc := -DPORT_DISC_PACK -DNUI_DEBUG -DPORT_GP0_PROBE
PORT_ARCH_pc_psx/softgpu := $(if $(filter 1,$(RASTER_REFERENCE)),-DPORT_SOFTGPU_REFERENCE)
$(eval $(call target_rules,pc,gcc,objcopy,$(PC_ARCH),pc,x86,-no-pie -Wl$(,)-z$(,)noexecstack -Wl$(,)--defsym=psx_ram=0x02000000,-lm))
pc: $(BUILD)/pc/ff9ds $(if $(HAVE_SPLIT),$(BUILD)/psxrel.bin)
$(BUILD)/pc/ff9ds: $(BUILD)/pc/ff9ds.elf
	@cp $< $@

decomp-objs: $(3ds_DOBJS)

# --- disc data (host) ----------------------------------------------------------------------------------------
# Needs the four disc images in disks/$(VERSION)/raw/ ("FF9 CD1.img" ... as in the decomp). The decomp's split only needs
# the exe and the code overlays; they are copied into the submodule, whose container can't follow links.
extract:
	$(MAKE) -C $(DECOMP) extract extract-img extract-ovl DISC_DIR=$(CURDIR)/disks/$(VERSION)/raw
	cd $(DECOMP) && tools/docker.sh make split VERSION=$(VERSION)

clean:
	rm -rf $(BUILD)

include mk/host-tests.mk
