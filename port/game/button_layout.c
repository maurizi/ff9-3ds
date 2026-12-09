/* The sword fight's two diamonds (the Prima Vista play, field 64 line 111: "enter the correct commands from the
 * following choices": the d-pad four times, each with one arm lit, and the four face buttons, each laid out as a
 * diamond). The only such text in the game: every release's FF9.IMG holds it once (twice where disc 2 repeats the
 * field), nothing else draws the four face buttons a line apart.
 *
 * Their places. The face buttons are the PS1's: triangle on top, square left, circle right, cross at the bottom. The
 * renderer draws each as the 3DS button the port gives it (cross A, circle B, triangle X, square Y: port/3ds/render.c),
 * so the diamond read X, Y, B, A from the top, round the other way from the console, whose A is on the right and B at
 * the bottom. The text is drawn from a copy with cross and circle swapped: A right, B bottom. Not in the Japanese
 * release, whose A is circle (port_buttons.h): its diamond reads X, Y, A, B already. Only the drawing: the text the
 * game keeps and advances through is its own, and the swap moves nothing.
 *
 * Their room. The renderer draws every button and d-pad icon as the system font's, 14 pixels (render.c ICON_PX),
 * centred on the game's 12 x 11; in these diamonds, whose icons touch at 12, each is drawn 2 pixels further from its
 * diamond's middle (pen_drawSprite) so they don't overlap.
 *
 * msg_drawText's call of msg_renderText takes the text through port_msg_text_layout and ends with
 * port_msg_text_layout_end (config/patches.txt); pen_drawSprite is wrapped (config/renames.txt). */
#define M2CTX
#include "ff9.h"
#include "port_textcode.h"

#define MAX_TEXT 2048

/* the bytes an escape code's argument takes (msg_renderText's); TEXT_CENTER's runs to the TEXT_END that closes its
 * width's sum (msg_measureLine): next() */
static int esc_args(unsigned c) {
    static const unsigned char args[0x60] = {[0x00] = 1, [0x01] = 1, [0x02] = 1, [0x03] = 4, [0x06] = 2, [0x07] = 2,
        [0x0E] = 1, [0x0F] = 1, [0x40] = 1, [0x41] = 1, [0x43] = 1, [0x44] = 1, [0x48] = 2, [0x49] = 1, [0x4A] = 1,
        [0x4B] = 1, [0x4C] = 1, [0x4D] = 1, [0x4E] = 1, [0x4F] = 2, [0x5F] = 6};
    if (c < 0x60) return args[c];
    return (c >= 0x68 && c < 0x70) || c == 0x70;
}

/* the code after the one at i */
static unsigned next(const u8 *t, unsigned i) {
    if (t[i] != TEXT_ESC) return i + (port_text_lead(t[i]) ? 2 : 1);
    const unsigned code = t[i + 1];
    i += 2 + (unsigned)esc_args(code);
    if (code == TEXT_CENTER)
        while (i < MAX_TEXT && t[i] != TEXT_END) i++; /* (the sum's codes, then its TEXT_END) */
    return code == TEXT_CENTER ? i + 1 : i;
}

/* the face button an escape code draws: 0 circle, 1 cross, 2 triangle, 3 square; else -1 (TEXT_BTN_* and TEXT_PAD_*,
 * both in that order) */
static int face(unsigned c) {
    if (c >= TEXT_BTN_CIRCLE && c <= TEXT_BTN_SQUARE) return (int)(c - TEXT_BTN_CIRCLE);
    if (c >= TEXT_PAD_BTN && c <= TEXT_PAD_BTN + 3) return (int)(c - TEXT_PAD_BTN);
    return -1;
}

/* Whether the text has a page holding each face button once, triangle a line above circle and square, cross a line
 * below them; with copy, each such page's cross and circle swapped there (the copy made if it isn't yet: *copied) */
static int diamonds(const u8 *text, u8 *copy, int *copied) {
    unsigned at[4] = {0}, line[4] = {0}, count[4] = {0}, lines = 0, i = 0;
    int found = 0;
    for (;;) {
        const int stop = i >= MAX_TEXT || text[i] == TEXT_END;
        const int brk = !stop && (text[i] == 0xFE || (text[i] == TEXT_ESC && text[i + 1] == 0x00)); /* (a page) */
        if (stop || brk) {
            if (count[0] == 1 && count[1] == 1 && count[2] == 1 && count[3] == 1 && line[0] == line[3] &&
                line[2] + 1 == line[0] && line[1] == line[0] + 1) {
                found = 1;
                if (copy) {
                    if (!*copied) {
                        unsigned e = 0;
                        while (e < MAX_TEXT && text[e] != TEXT_END) e = next(text, e);
                        __builtin_memcpy(copy, text, e < MAX_TEXT ? e + 1 : MAX_TEXT);
                        *copied = 1;
                    }
                    copy[at[0]] = text[at[1]], copy[at[1]] = text[at[0]];
                }
            }
            if (stop) break;
            __builtin_memset(count, 0, sizeof count);
            lines = 0;
        }
        if (text[i] == TEXT_NEWLINE) lines++;
        else if (text[i] == TEXT_ESC) {
            const int f = face(text[i + 1]);
            if (f >= 0) at[f] = i + 1, line[f] = lines, count[f]++;
        }
        i = next(text, i);
    }
    return found;
}

/* (port/3ds/render.c: the renderer draws the icons larger; none on the PC: only the swap) */
__attribute__((weak)) int port_button_icons_larger(void) {
    return 0;
}

static int spread, faces_drawn, pending_arm; /* (the window being drawn has a diamond, the icons larger) */

unsigned char *port_msg_text_layout(void *window, unsigned char *text) {
    static u8 copy[MAX_TEXT];
    int copied = 0;
    (void)window;
#if VERSION_JP
    const int found = diamonds(text, NULL, &copied);
#else
    const int found = diamonds(text, copy, &copied);
#endif
    spread = found && port_button_icons_larger();
    faces_drawn = pending_arm = 0;
    return copied ? copy : text;
}

void port_msg_text_layout_end(void) {
    spread = 0;
}

/* each icon of a diamond SPREAD pixels further from its middle (the d-pad's arrow with its d-pad) */
#define SPREAD 2
void pen_drawSprite_game(s32 i);
void pen_drawSprite(s32 i) {
    const int is_face = i >= UI_SPRITE_CROSS && i <= UI_SPRITE_TRIANGLE, is_arm = i >= UI_SPRITE_DPAD_UP && i <= UI_SPRITE_DPAD_RIGHT;
    if (!spread || (!is_face && !is_arm && i != UI_SPRITE_DPAD)) {
        pen_drawSprite_game(i);
        return;
    }
    /* its place in its diamond: the face buttons in the text's order (top, left, right, bottom), a d-pad by its arm
     * (drawn just before it) */
    enum { TOP, LEFT, RIGHT, BOTTOM, MIDDLE };
    int role = MIDDLE;
    const int arm = is_arm ? i : i == UI_SPRITE_DPAD ? pending_arm : 0;
    if (is_face) role = faces_drawn < 4 ? faces_drawn : MIDDLE, faces_drawn++;
    else if (arm == UI_SPRITE_DPAD_UP) role = TOP;
    else if (arm == UI_SPRITE_DPAD_LEFT) role = LEFT;
    else if (arm == UI_SPRITE_DPAD_RIGHT) role = RIGHT;
    else if (arm == UI_SPRITE_DPAD_DOWN) role = BOTTOM;
    pending_arm = is_arm ? i : 0;
    const int dx = role == LEFT ? -SPREAD : role == RIGHT ? SPREAD : 0, dy = role == TOP ? -SPREAD : role == BOTTOM ? SPREAD : 0;
    pen_move(dx, dy);
    pen_drawSprite_game(i);
    pen_move(-dx, -dy);
}

/* ---- menu text's icons (text_buildBlock's codes: help, the Config screen, name entry, the card game's hints) ----
 * The renderer's icons are a pixel wider than the game's 12 each way (render.c ICON_PX), and the game's menu text puts
 * one icon right after another with no gap (x += its width): "L R" ran together, and Config's "Press [left][right]"
 * was two d-pads run into one. A d-pad pressed left right before one pressed right (or the other way) is drawn as one
 * d-pad with both arms lit (the 3DS's way to say left and right; TEXT_DPAD_LEFT_RIGHT), across the two's room; any
 * other icon followed straight away by another has ICON_GAP more after it.
 * text_buildBlock's call of text_buildCode goes through port_text_code (config/patches.txt), with the code's place in
 * the text. */
#define ICON_GAP 2
static int is_icon_code(unsigned c) {
    return (c >= TEXT_DPAD && c <= TEXT_DPAD_LEFT_RIGHT) || (c >= TEXT_PAD_BTN && c <= TEXT_PAD_BTN + 7);
}

u8 *text_buildCode(s32 x, s32 y, u32 *ot, s32 code, s32 *w, u8 *pkt);
s32 text_getCodeWidth(s32 code);
u8 *port_text_code(s32 x, s32 y, u32 *ot, const u8 *str, s32 *w, u8 *pkt) {
    static int skip_width = -1; /* (the second d-pad of a pair, already drawn: only its room) */
    const unsigned code = str[0], next = str[1] == TEXT_ESC ? str[2] : 0;
    if (skip_width >= 0) {
        *w = skip_width, skip_width = -1;
        return pkt;
    }
    if (port_button_icons_larger() &&
        ((code == TEXT_DPAD_LEFT && next == TEXT_DPAD_RIGHT) || (code == TEXT_DPAD_RIGHT && next == TEXT_DPAD_LEFT))) {
        const s32 w1 = text_getCodeWidth((s32)code), w2 = text_getCodeWidth((s32)next), one = text_getCodeWidth(TEXT_DPAD_LEFT_RIGHT);
        s32 dw;
        pkt = text_buildCode(x + (w1 + w2 - one) / 2, y, ot, TEXT_DPAD_LEFT_RIGHT, &dw, pkt);
        *w = w1, skip_width = w2;
        return pkt;
    }
    pkt = text_buildCode(x, y, ot, (s32)code, w, pkt);
    if (port_button_icons_larger() && is_icon_code(code) && is_icon_code(next)) *w += ICON_GAP;
    return pkt;
}
