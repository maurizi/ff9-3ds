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
 * Their size. The PS1's icons are 12 x 11; the 3DS's own glyphs, 23 or 24 pixels, shrunk to that were a blur. With the
 * renderer's larger icons (port_button_big: the system font's A, B, X, Y and d-pads, 16 pixels), the diamonds' icons
 * are drawn at that size (pen_drawSprite: the sprite's size set for the call, the pen where the larger icon goes and
 * back after), each diamond spread by a third (the icons the same distance apart, edge to edge, as the PS1's 12 pixel
 * ones), the two moved apart so the gap between them stays, and the window 4 pixels taller (msg_getLayout) with the
 * icons 2 lower in it. A d-pad with an arm lit is the 3DS glyph with that arm: the game's arrow sprite is drawn at the
 * larger size in the d-pad's place and the d-pad itself not.
 *
 * msg_drawText's call of msg_renderText takes the text through port_msg_text_layout and ends with
 * port_msg_text_layout_end (config/patches.txt); pen_drawSprite and msg_getLayout are wrapped (config/renames.txt). */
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

/* (port/3ds/render.c; none on the PC: the icons as they were, only the swap) */
__attribute__((weak)) int port_button_big(int *face_w, int *face_h, int *pad) {
    *face_w = *face_h = *pad = 0;
    return 0;
}

static int big, faces_drawn, pending_arm; /* (the window being drawn has a diamond, the renderer the icons) */

unsigned char *port_msg_text_layout(void *window, unsigned char *text) {
    static u8 copy[MAX_TEXT];
    int fw, fh, pad, copied = 0;
    (void)window;
#if VERSION_JP
    const int found = diamonds(text, NULL, &copied);
#else
    const int found = diamonds(text, copy, &copied);
#endif
    big = found && port_button_big(&fw, &fh, &pad);
    faces_drawn = pending_arm = 0;
    return copied ? copy : text;
}

void port_msg_text_layout_end(void) {
    big = 0;
}

WinLayout *msg_getLayout_game(s32 id, s32 *x, s32 *y, s32 *z);
WinLayout *msg_getLayout(s32 id, s32 *x, s32 *y, s32 *z) {
    WinLayout *l = msg_getLayout_game(id, x, y, z);
    int fw, fh, pad;
    const u8 *t = msg_drawText_msg(id);
    if (l && t && port_button_big(&fw, &fh, &pad) && diamonds(t, NULL, NULL)) l->h += 4;
    return l;
}

void pen_drawSprite_game(s32 i);
void pen_drawSprite(s32 i) {
    if (!big) {
        pen_drawSprite_game(i);
        return;
    }
    SpriteDef *d = &g_uiSprites[i];
    if (i >= UI_SPRITE_DPAD_UP && i <= UI_SPRITE_DPAD_RIGHT) { /* (an arm: the d-pad drawn after it shows it) */
        pending_arm = i;
        pen_move(d->w, 0); /* (as drawing it would move the pen) */
        return;
    }
    const int is_face = i >= UI_SPRITE_CROSS && i <= UI_SPRITE_TRIANGLE;
    if (!is_face && i != UI_SPRITE_DPAD) {
        pen_drawSprite_game(i);
        return;
    }
    int fw, fh, pad;
    port_button_big(&fw, &fh, &pad);
    /* the place in its diamond: the face buttons in the text's order (top, left, right, bottom), a d-pad by its arm */
    enum { TOP, LEFT, RIGHT, BOTTOM, MIDDLE };
    int role = MIDDLE;
    if (is_face) role = faces_drawn < 4 ? faces_drawn : MIDDLE, faces_drawn++;
    else if (pending_arm == UI_SPRITE_DPAD_UP) role = TOP;
    else if (pending_arm == UI_SPRITE_DPAD_LEFT) role = LEFT;
    else if (pending_arm == UI_SPRITE_DPAD_RIGHT) role = RIGHT;
    else if (pending_arm == UI_SPRITE_DPAD_DOWN) role = BOTTOM;
    const s32 drawn = is_face || !pending_arm ? i : pending_arm;
    pending_arm = 0;
    SpriteDef *s = &g_uiSprites[drawn];
    const u8 ow = s->w, oh = s->h, advance = d->w;
    const int W = is_face ? fw : pad, H = is_face ? fh : pad;
    /* centred on the PS1 icon's place, spread from its diamond's middle by a third of the PS1's distances (8 up and
     * down, 9 or 10 across: 3), the face buttons 5 to the right and the d-pads 5 to the left, 2 lower */
    int dx = (d->w - W) / 2 + (is_face ? 5 : -5), dy = (d->h - H - 1) / 2 + 2;
    dx += role == LEFT ? -3 : role == RIGHT ? 3 : 0;
    dy += role == TOP ? -3 : role == BOTTOM ? 3 : 0;
    s->w = (u8)W, s->h = (u8)H;
    pen_move(dx, dy);
    pen_drawSprite_game(drawn);
    pen_move(-dx - W + advance, -dy); /* (the pen as the PS1's icon leaves it) */
    s->w = ow, s->h = oh;
}
