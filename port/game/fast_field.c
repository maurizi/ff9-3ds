/* Fast mode's steps in a field: the end of its frame (boosters.c). */
#define M2CTX
#include "ovl_0a.h"

void port_fast_begin(int ok), port_fast_end(void);
void o0a_fld_endFrame_game(void);
void o0a_fld_endFrame(void) {
    port_fast_begin(!(g_gameState->gameData->ctx.field->flags & (FLD_MAP_NO_DISPENV | FLD_MAP_NO_DRAW | FLD_MAP_CLEAR_ONLY)));
    o0a_fld_endFrame_game();
    port_fast_end();
}
