/* PS1 address space on the DS.
 *
 * PS1 data lives in psx_ram[], a 2 MB image of PS1 RAM: every data symbol of every binary (linker-script
 * assignments in build/gen/psx_syms.ld), every hard-coded address (PSX_ADDR) and the overlay slots resolve into
 * it at their original offsets, so named and literal accesses to the same memory agree. Code is native ARM and
 * is not in the image.
 *
 * Hardware addresses: the scratchpad (0x1F800000-0x1F8003FF) maps to psx_scratchpad (DTCM on the DS), the SPU
 * registers (0x1F801C00-0x1F801FFF) to the emulated register file.
 */
#ifndef PSX_MEM_H
#define PSX_MEM_H

#define PSX_RAM_SIZE 0x200000

extern unsigned char psx_ram[PSX_RAM_SIZE];
extern unsigned char psx_scratchpad[0x400];
extern unsigned short psx_spu_regs[0x200];
void psx_load_low_ram(void);

/* Packets of the port's own linked into the game's ordering tables need memory the walk's 24-bit links reach: PS1
 * RAM that only the BIOS used (0x2000-0xFFFF; mem.c: the DS keeps SPU RAM there, where this isn't used). 256 bytes:
 * field_wide.c's margin masks. */
#define PSX_PORT_PACKETS (psx_ram + 0xFF00)
#define PSX_PORT_PACKETS_SIZE 0x100

/* KSEG0/KUSEG address (0x80xxxxxx / 0x00xxxxxx) -> pointer into psx_ram, as an integer like the literal was. */
#define PSX_ADDR(a) ((unsigned int)psx_ram + ((unsigned int)(a) & (PSX_RAM_SIZE - 1)))

/* GPU ordering-table links retain only the low 24 bits of a native address.
 * Game code that follows one on the CPU must restore the arena's high byte,
 * as the GPU walker does; applying PSX_ADDR would use the wrong arena offset. */
#define PSX_OT_PTR(a) ((unsigned int *)(((unsigned int)psx_ram & 0xFF000000u) | ((unsigned int)(a) & 0xFFFFFFu)))

/* An OT slot the game is about to link into, outside the frame's main table (fldmdl_drawMesh's depth isn't
 * clamped, in the original asm either: d2_f1750). The PS1 writes the link over whatever follows the table, a packet
 * the walk never reaches; there a ModelObj's model pointer took a KUSEG packet address, which the PS1 reads through
 * its RAM mirror and the port can't. The port leaves the packet unlinked (drawn the same: not at all). */
extern unsigned int *psx_main_ot, psx_main_ot_n;
/* (against the scene's two ordering tables, the double buffer's: both are known once cleared, by ClearOTag or
 * ClearOTagR (a movie background's field clears its pair forward: against the last ClearOTagR'd table alone, every
 * model link into the other buffer's looked outside, and the models were drawn on every other movie frame only)) */
extern unsigned int *psx_big_ot[2], psx_big_ot_n[2];
#define PSX_OT_OUTSIDE(s) (psx_big_ot_n[0] && \
                           (unsigned int)((const unsigned int *)(s) - psx_big_ot[0]) >= psx_big_ot_n[0] && \
                           (!psx_big_ot_n[1] || (unsigned int)((const unsigned int *)(s) - psx_big_ot[1]) >= psx_big_ot_n[1]))

/* A pointer the game passes to a library call that is really a small PS1 address (KUSEG, below 2 MB): Square's
 * code sometimes passes a constant where a pointer is expected (CdControlB(CdlSetmode, (u8 *)0x80, 0) in
 * cd_init), which on the PS1 reads that physical address. Map such values into psx_ram. */
#define PSX_PTR(p) ((unsigned int)(p) < PSX_RAM_SIZE ? (void *)(psx_ram + (unsigned int)(p)) : (void *)(p))

/* A pointer the original game dereferences while NULL: PS1 low RAM is valid
 * for reads and writes. Evaluate calls/expressions once, retaining their type. */
#define PSX_NZ(p) ({ __typeof__(p) __port_psx_nz_ptr = (p); \
    __port_psx_nz_ptr ? __port_psx_nz_ptr : (__typeof__(p))(void *)psx_ram; })

/* 0x1F80xxxx hardware address -> scratchpad or SPU register file (anything else traps in psx_hw_bad). */
unsigned int psx_hw_bad(unsigned int a);
#define PSX_HW(a) \
    ((unsigned int)(a) < 0x1F800400 ? (unsigned int)psx_scratchpad + ((unsigned int)(a) & 0x3FF) \
     : ((unsigned int)(a) & 0xFFFFFC00) == 0x1F801C00 ? (unsigned int)psx_spu_regs + ((unsigned int)(a) & 0x3FF) \
     : psx_hw_bad(a))

#endif
