/* quengle: the drawing side of level 9's line pictures (dlevel9/gint.c): lines, fills and colours as in the low
   resolution code of level 9's atari st driver (DRIVER.S, apache 2.0), 320 x 96 in four colours. v2 pictures are 128
   high (the spectrum's upper two thirds) */

#include <stdlib.h>
#include <string.h>

#include "gint.h"
#include "quengle-gint.h"

/* the st's levels (0-7) as 0-255 */
#define L(v) ((v) * 255 / 7 + ((v) * 255 % 7 > 3))
#define ST(r, g, b) (L(r) << 16 | L(g) << 8 | L(b))

const unsigned int quengle_gint_palette[12] = {
    /* the bbc's colours, by number (chgcol) */
    ST(0, 0, 0), ST(6, 0, 0), ST(0, 6, 0), ST(6, 6, 0), ST(0, 0, 5), ST(5, 3, 2), ST(0, 6, 6), ST(6, 6, 6),
    /* the logical colours' own, before any chgcol */
    ST(0, 0, 0), ST(0, 0, 4), ST(0, 4, 0), ST(0, 4, 4),
};

quengle_gint_screen_t quengle_gint_screen = { .height = 96, .colours = { 8, 9, 10, 11 } };

/* the pixel at x, y (y up from 1), or NULL where nothing may be drawn: off the screen, or not the option's colour */
static unsigned char *point(int x, int y, uint8_t option)
{
    unsigned char *p;
    if (x < 1 || x >= GINT_WIDTH || y < 1 || y > quengle_gint_screen.height) return NULL;
    p = &quengle_gint_screen.pixels[(quengle_gint_screen.height - y) * GINT_WIDTH + x];
    return !option || *p == (option & 3) ? p : NULL;
}

static int screen_x(int16_t x)
{
    return x >> 5;
}

static int screen_y(int16_t y)
{
    int t = y >> 5;
    if (quengle_gint_screen.height == 128) return t >> 2;
    return (t + (t >> 1)) >> 3;
}

void quengle_gint_line(uint8_t colour, uint8_t option, int16_t gx1, int16_t gy1, int16_t gx2, int16_t gy2)
{
    int x = screen_x(gx1), y = screen_y(gy1), dx = screen_x(gx2) - x, dy = screen_y(gy2) - y;
    int xdir = dx < 0 ? -1 : 1, ydir = dy < 0 ? -1 : 1;
    bool tall;
    int larger, smaller, test, left;
    dx = abs(dx);
    dy = abs(dy);
    tall = dy >= dx;
    larger = tall ? dy : dx;
    smaller = tall ? dx : dy;
    test = 2 * smaller - larger;
    for (left = larger + 1;;) {
        unsigned char *p = point(x, y, option);
        if (p) *p = colour & 3;
        if (--left == 0) break;
        if (test >= 0) {
            x += xdir;
            y += ydir;
            test -= 2 * (larger - smaller);
        } else {
            if (tall) y += ydir;
            else x += xdir;
            test += 2 * smaller;
        }
    }
}

void quengle_gint_fill(uint8_t colour, uint8_t option, int16_t gx, int16_t gy)
{
    /* each pixel is taken once, when it's drawn: with option 0 (anywhere) it would still count as fillable after */
    static short stack[GINT_WIDTH * GINT_HEIGHT][2];
    static bool taken[GINT_WIDTH * GINT_HEIGHT];
    static const int steps[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
    int count = 0, x = screen_x(gx), y = screen_y(gy), i;
    unsigned char *p = point(x, y, option);
    if (!p) return;
    memset(taken, 0, sizeof taken);
    for (;;) {
        *p = colour & 3;
        taken[p - quengle_gint_screen.pixels] = true;
        stack[count][0] = (short)x;
        stack[count++][1] = (short)y;
        for (;;) {
            /* on from the newest pixel with somewhere left to go */
            if (!count) return;
            x = stack[count - 1][0];
            y = stack[count - 1][1];
            for (i = 0; i < 4; i++) {
                p = point(x + steps[i][0], y + steps[i][1], option);
                if (p && !taken[p - quengle_gint_screen.pixels]) break;
            }
            if (i < 4) break;
            count--;
        }
        x += steps[i][0];
        y += steps[i][1];
    }
}

void quengle_gint_chgcol(uint8_t logical, uint8_t colour)
{
    quengle_gint_screen.colours[logical & 3] = colour & 7;
}

void quengle_gint_clg(void)
{
    memset(quengle_gint_screen.pixels, 0, sizeof quengle_gint_screen.pixels);
    quengle_gint_screen.drawn = false;
    quengle_gint_screen.changed = true;
}

void quengle_gint_finish(void)
{
    quengle_gint_screen.drawn = true;
    quengle_gint_screen.changed = true;
}

void quengle_gint_pack(unsigned char *saved)
{
    int i;
    memset(saved, 0, GINT_SAVED_SIZE);
    for (i = 0; i < GINT_WIDTH * GINT_HEIGHT; i++)
        saved[i / 4] |= (unsigned char)(quengle_gint_screen.pixels[i] << (i % 4 * 2));
    memcpy(saved + GINT_SAVED_SIZE - 4, quengle_gint_screen.colours, 4);
}

void quengle_gint_unpack(const unsigned char *saved)
{
    int i;
    for (i = 0; i < GINT_WIDTH * GINT_HEIGHT; i++)
        quengle_gint_screen.pixels[i] = saved[i / 4] >> (i % 4 * 2) & 3;
    for (i = 0; i < 4; i++) quengle_gint_screen.colours[i] = saved[GINT_SAVED_SIZE - 4 + i] % 12;
    quengle_gint_finish();
}
