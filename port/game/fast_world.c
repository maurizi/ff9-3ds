/* Fast mode's steps on the world map: the end of its frame (boosters.c). Not during the swirl into a battle
 * (WM_MAP_NO_TRANSITION clear) or on the full-screen map. */
#define M2CTX
#include "ovl_0c.h"

void port_fast_begin(int ok), port_fast_end(void);
void o0c_wm_endFrame(void);
void port_fast_wm_endFrame(void) { /* (called in place of the game's: config/patches.txt) */
    u32 f = g_gameState->gameData->ctx.world->flags;
    port_fast_begin((f & WM_MAP_NO_TRANSITION) && !(f & WM_MAP_NAVI_SCREEN));
    o0c_wm_endFrame();
    port_fast_end();
}
