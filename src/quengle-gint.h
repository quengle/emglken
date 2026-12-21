/* quengle: the line drawings of level 9's 8-bit releases as an indexed picture (see quengle-gint.c) */
#ifndef QUENGLE_GINT_SCREEN_H
#define QUENGLE_GINT_SCREEN_H

#include <stdbool.h>

#define GINT_WIDTH 320
#define GINT_HEIGHT 128 /* at most: v3 / v4 pictures are 96 high, v2 128 */
#define GINT_SAVED_SIZE (GINT_WIDTH * GINT_HEIGHT / 4 + 4)

typedef struct {
    unsigned char pixels[GINT_WIDTH * GINT_HEIGHT]; /* logical colours 0-3, the top row first */
    int height;                                     /* the rows in use: 96 or 128 */
    unsigned char colours[4];                       /* what each looks like: an index into quengle_gint_palette */
    bool drawn;                                     /* a picture since the last clear */
    bool changed;                                   /* cleared or drawn since it was last shown */
} quengle_gint_screen_t;

extern quengle_gint_screen_t quengle_gint_screen;
extern const unsigned int quengle_gint_palette[12]; /* 0xRRGGBB */

/* for the autosave: four pixels a byte, then the colours */
void quengle_gint_pack(unsigned char *saved);
void quengle_gint_unpack(const unsigned char *saved);

#endif
