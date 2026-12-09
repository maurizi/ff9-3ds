/* The Config screen by touch, directly: a tap on a row's left or right option sets that row's setting as Left/Right
 * would (the cursor put on the row, the game's menuConfig_setOption: choices take that side, sliders step that way);
 * a tap on the Controller or Battle Control row's name opens its window (Cross). Rows 0x14 apart from y 0x2A, the two
 * options from x 8 + CONFIG_CHOICE_X, CONFIG_CHOICE_W apart (JP 0x60) (menuConfig_drawRows, menuConfig_drawChoice). */
#define M2CTX
#include "ovl_34.h"
#include "port_buttons.h"

void o34_menuConfig_setOption(u8 v);

/* a tap at (x, y) in the frame's coordinates: 1 with a press in *press, -1 taken, 0 not here */
int port_config_tap(int x, int y, unsigned *press) {
    if (!g_menuScreen.active || g_menuScreen.screen != MENU_SCREEN_CONFIG) return 0;
    MenuList *l = &s_menuConfig.list;
    if (s_menuConfig.editing || s_menuConfig.sliderDir || l->scroll || fade_isBusy()) return -1;
    int row = (y - 0x2A) / 0x14;
    if (y < 0x2A || row >= l->visibleRows || l->top + row >= l->count || x < 8 || x >= 8 + 0x12C) return -1;
    l->cursor = (u8)row;
    int item = l->top + row;
    int port_config_row_locked(void);
    if (x >= 8 + CONFIG_CHOICE_X - 8 && port_config_row_locked()) return -1; /* (turn-based battles: below) */
    if (x >= 8 + CONFIG_CHOICE_X - 8) { /* an option: the left one or the right one */
        o34_menuConfig_setOption(x >= 8 + CONFIG_CHOICE_X + CONFIG_CHOICE_W - 8);
        return -1;
    }
    if (item == CONFIG_ROW_CONTROLLER || item == CONFIG_ROW_BTL_CONTROL) { *press = PORT_PAD_CONFIRM; return 1; }
    snd_playSe(SE_CURSOR);
    return -1;
}

/* Turn-based battles (the options' BATTLES at TURNS, ctb.c): the Config screen's Battle Style (Active / Wait) and
 * Battle Speed rows have nothing to set, so they are drawn dim (as Vibration is without a vibration pad) and Left /
 * Right / a tap leave them as they are. Their values are kept for battles with the ATB. */
#include "port_settings.h"
void o34_menuConfig_drawAtbRow_game(RECT *rect, s32 otz);
void o34_menuConfig_drawBattleSpeedRow_game(RECT *rect, s32 otz);
void o34_menuConfig_drawSliderRow(RECT *rect, s32 otz, s32 value, s32 maxValue, s32 item);
void o34_menuConfig_drawChoice(RECT *rect, s32 otz, s32 sel, s32 item);
void o34_menuConfig_drawSmallText(s32 x, s32 y, s32 otz, u8 *str, s32 pal);
void o34_menuConfig_drawText(s32 x, s32 y, s32 otz, s32 str, s32 pal);
#define DIM 2 /* (the text palette menuConfig_drawVibrationRow dims with) */

int port_config_row_locked(void) {
    int row = s_menuConfig.list.top + s_menuConfig.list.cursor;
    return port_setting_get(SET_CTB) && (row == CONFIG_ROW_ATB || row == CONFIG_ROW_BTL_SPEED);
}

void o34_menuConfig_drawAtbRow(RECT *rect, s32 otz) {
    if (!port_setting_get(SET_CTB)) {
        o34_menuConfig_drawAtbRow_game(rect, otz);
        return;
    }
#if VERSION_JP
    o34_menuConfig_drawSmallText(rect->x + CONFIG_ROW_TITLE_X, rect->y + CONFIG_ROW_TEXT_Y, otz, s_menuConfigRowText[CONFIG_ROW_ATB].title, DIM);
#else
    o34_menuConfig_drawText(rect->x + CONFIG_ROW_TITLE_X, rect->y + CONFIG_ROW_TEXT_Y, otz, s_menuConfigRowText[CONFIG_ROW_ATB].title, DIM);
#endif
    o34_menuConfig_drawChoice(rect, otz, DIM, CONFIG_ROW_ATB); /* (neither lit) */
}

void o34_menuConfig_drawBattleSpeedRow(RECT *rect, s32 otz) {
    if (!port_setting_get(SET_CTB)) {
        o34_menuConfig_drawBattleSpeedRow_game(rect, otz);
        return;
    }
#if VERSION_JP
    o34_menuConfig_drawSmallText(rect->x + CONFIG_ROW_TITLE_X, rect->y + CONFIG_ROW_TEXT_Y, otz, s_menuConfigRowText[CONFIG_ROW_BTL_SPEED].title, DIM);
#else
    o34_menuConfig_drawText(rect->x + CONFIG_ROW_TITLE_X, rect->y + CONFIG_ROW_TEXT_Y, otz, s_menuConfigRowText[CONFIG_ROW_BTL_SPEED].title, DIM);
#endif
    o34_menuConfig_drawSliderRow(rect, otz, (g_gameState->config >> CFG_SHIFT_BTL_SPEED) & CFG_SPEED_MASK, CFG_BTL_SPEED_MAX, CONFIG_ROW_BTL_SPEED);
}
