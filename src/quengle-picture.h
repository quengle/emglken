/* quengle: pictures for our own glk front ends (dmagnetic, qlevel9): an indexed picture as a png image for the
   display, drawn scaled into a graphics window above the story */
#ifndef QUENGLE_PICTURE_H
#define QUENGLE_PICTURE_H

#include "glk.h"

typedef struct {
    winid_t window;              /* the graphics window, opened with the first picture */
    glui32 image, width, height; /* the picture showing: its image number (0: none), its size */
    glui32 proportion;           /* the window's share of the screen */
} quengle_picture_t;

/* the picture as an image for the display: one byte a pixel (a palette index), the palette as 0xRRGGBB. 0 on failure */
glui32 quengle_picture_image(const unsigned char *pixels, int width, int height, const glui32 *palette, int colours);
/* shows it in pic's window, opened above main if need be: scaled to fit, the window sized to it */
void quengle_picture_show(quengle_picture_t *pic, winid_t main, glui32 image, glui32 width, glui32 height);
/* again, after an arrange */
void quengle_picture_redraw(quengle_picture_t *pic);
/* pictures off: the window goes */
void quengle_picture_close(quengle_picture_t *pic);

#endif
