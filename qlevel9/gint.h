// quengle: level 9's line drawings (gint.c), and what the front end draws for them

#ifndef QUENGLE_GINT_H
#define QUENGLE_GINT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// the picture data, looked for from start up to end. false, and no pictures, when there is none
bool gint_setpictures(const uint8_t *start, const uint8_t *end);
// the front end's: a game's picture file, when its own data has no pictures (the archers: gamedat1.pic)
bool quengle_gint_file(const uint8_t **start, const uint8_t **end);
void gint_clearg(void);
// a v2 game's pictures (size 0 works differently)
extern bool gint_v2;
void gint_picture(uint16_t number);

// the front end's: x and y in GINT's coordinates (y up); option 0 draws anywhere, else only where the colour there
// is option & 3
void quengle_gint_line(uint8_t colour, uint8_t option, int16_t x1, int16_t y1, int16_t x2, int16_t y2);
void quengle_gint_fill(uint8_t colour, uint8_t option, int16_t x, int16_t y);
void quengle_gint_chgcol(uint8_t logical, uint8_t colour);
void quengle_gint_clg(void);
void quengle_gint_finish(void);

#endif
