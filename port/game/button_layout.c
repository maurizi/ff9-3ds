/* The face buttons drawn as the pad has them, in the 3DS's places. A message that shows the four face buttons as a
 * diamond has the PS1's: triangle on top, square left, circle right, cross at the bottom (the Prima Vista play's sword
 * fight, field 64 line 111: "enter the correct commands from the following choices", the d-pad beside it). The
 * renderer draws each as the 3DS button the port gives it (cross A, circle B, triangle X, square Y:
 * port/3ds/render.c), so the diamond read X, Y, B, A from the top, round the other way from the console, whose A is on
 * the right and B at the bottom. Such a message is drawn from a copy with cross and circle swapped: A right, B bottom.
 * Only the drawing: the text the game keeps and advances through is its own, and the swap moves nothing.
 *
 * msg_drawText's call of msg_renderText takes the text through port_msg_text_layout (config/patches.txt). */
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

/* A page holding each face button once, triangle a line above circle and square, cross a line below them: the
 * diamond (the sword fight's: triangle alone on its line, square and circle either side of the d-pad's left and right,
 * cross alone under them; d-pad codes and pen moves between) */
unsigned char *port_msg_text_layout(void *window, unsigned char *text) {
    static u8 copy[MAX_TEXT];
    (void)window;
    unsigned at[4] = {0}, line[4] = {0}, count[4] = {0}, lines = 0, i = 0;
    int swapped = 0;
    for (;;) {
        const int stop = i >= MAX_TEXT || text[i] == TEXT_END;
        const int brk = !stop && (text[i] == 0xFE || (text[i] == TEXT_ESC && text[i + 1] == 0x00)); /* (a page) */
        if (stop || brk) {
            if (count[0] == 1 && count[1] == 1 && count[2] == 1 && count[3] == 1 && line[0] == line[3] &&
                line[2] + 1 == line[0] && line[1] == line[0] + 1) {
                if (!swapped) {
                    unsigned e = 0;
                    while (e < MAX_TEXT && text[e] != TEXT_END) e = next(text, e);
                    __builtin_memcpy(copy, text, e < MAX_TEXT ? e + 1 : MAX_TEXT);
                    swapped = 1;
                }
                copy[at[0]] = text[at[1]], copy[at[1]] = text[at[0]];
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
    return swapped ? copy : text;
}
