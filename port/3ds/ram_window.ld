/* PSX RAM in one 16 MB window. The game's OT links are 24-bit, and the walk rebuilds each one as
 * (psx_ram & 0xFF000000) | link (port/psx/gpu.c link_ptr, psx_mem.h PSX_OT_PTR): with psx_ram across a 16 MB
 * boundary, every link into its upper part would point 16 MB off, a crash as soon as anything is drawn. psx_ram is
 * a bss array in the program's image (port/3ds/platform.c), so a larger program moves it up: the link fails instead.
 * (The port's own marker arrays, field_bg.c bg_mk and world_faces.c wf_chains, check the window themselves and are
 * simply not used outside it.) */
ASSERT((psx_ram >> 24) == ((psx_ram + 0x200000 - 1) >> 24),
       "psx_ram crosses a 16 MB boundary: the game's 24-bit OT links can't reach all of it (port/3ds/ram_window.ld)");
