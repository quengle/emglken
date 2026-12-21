/* quengle: see quengle-picture.h */

#include <stdlib.h>
#include <string.h>

#include "quengle-picture.h"

glui32 quengle_add_image(const unsigned char *buf, glui32 len);

/* the picture's share of the screen's height at most, and at most this times its own size */
#define MAX_SHARE 40
#define MAX_SCALE 2.0

static glui32 crc32_of(const unsigned char *p, size_t n)
{
    static glui32 table[256];
    glui32 crc = 0xffffffffu;
    size_t i;
    if (!table[1])
        for (i = 0; i < 256; i++) {
            glui32 c = (glui32)i;
            int k;
            for (k = 0; k < 8; k++) c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
    for (i = 0; i < n; i++) crc = table[(crc ^ p[i]) & 0xff] ^ (crc >> 8);
    return ~crc;
}

static unsigned char *put32be(unsigned char *p, glui32 v)
{
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
    return p + 4;
}

/* an indexed png, uncompressed (stored deflate blocks): no zlib in the build, and the pictures are small */
static unsigned char *png_of(const unsigned char *pixels, int width, int height, const glui32 *palette, int colours,
                             glui32 *out_len)
{
    glui32 raw = (glui32)height * (glui32)(width + 1);
    glui32 blocks = (raw + 65534) / 65535;
    glui32 idat = 2 + raw + 5 * blocks + 4;
    glui32 size = 8 + (12 + 13) + (12 + (glui32)colours * 3) + (12 + idat) + 12;
    glui32 a = 1, b = 0, left;
    unsigned char *png, *p, *c;
    int x = -1, y = 0, i;

    if (raw == 0 || colours < 1 || colours > 256 || !(png = malloc(size))) return NULL;
    p = png;
    memcpy(p, "\x89PNG\r\n\x1a\n", 8);
    p += 8;

    p = put32be(p, 13);
    c = p;
    memcpy(p, "IHDR", 4);
    p = put32be(p + 4, (glui32)width);
    p = put32be(p, (glui32)height);
    *p++ = 8; /* bit depth */
    *p++ = 3; /* indexed */
    *p++ = 0;
    *p++ = 0;
    *p++ = 0;
    p = put32be(p, crc32_of(c, p - c));

    p = put32be(p, (glui32)colours * 3);
    c = p;
    memcpy(p, "PLTE", 4);
    p += 4;
    for (i = 0; i < colours; i++) {
        *p++ = (unsigned char)(palette[i] >> 16);
        *p++ = (unsigned char)(palette[i] >> 8);
        *p++ = (unsigned char)palette[i];
    }
    p = put32be(p, crc32_of(c, p - c));

    p = put32be(p, idat);
    c = p;
    memcpy(p, "IDAT", 4);
    p += 4;
    *p++ = 0x78;
    *p++ = 0x01;
    for (left = raw; left > 0;) {
        glui32 n = left < 65535 ? left : 65535;
        left -= n;
        *p++ = left ? 0 : 1;
        *p++ = (unsigned char)n;
        *p++ = (unsigned char)(n >> 8);
        *p++ = (unsigned char)~n;
        *p++ = (unsigned char)(~n >> 8);
        while (n--) {
            unsigned char v = x < 0 ? 0 : pixels[y * width + x];
            if (v >= colours) v = 0;
            if (++x == width) {
                x = -1;
                y++;
            }
            *p++ = v;
            a = (a + v) % 65521;
            b = (b + a) % 65521;
        }
    }
    p = put32be(p, (b << 16) | a);
    p = put32be(p, crc32_of(c, p - c));

    p = put32be(p, 0);
    c = p;
    memcpy(p, "IEND", 4);
    p = put32be(p + 4, crc32_of(c, 4));

    *out_len = (glui32)(p - png);
    return png;
}

glui32 quengle_picture_image(const unsigned char *pixels, int width, int height, const glui32 *palette, int colours)
{
    glui32 len, image;
    unsigned char *png;
    if (width <= 0 || height <= 0) return 0;
    png = png_of(pixels, width, height, palette, colours, &len);
    if (!png) return 0;
    image = quengle_add_image(png, len);
    free(png);
    return image;
}

void quengle_picture_redraw(quengle_picture_t *pic)
{
    glui32 window_width, window_height, total, wanted;
    double scale;
    int width, height;

    if (!pic->window || !pic->image || !pic->width || !pic->height) return;
    glk_window_get_size(pic->window, &window_width, &window_height);
    /* the screen's height, from the share the window has now */
    total = window_height * 100 / pic->proportion;
    scale = (double)window_width / pic->width;
    if (scale > MAX_SCALE) scale = MAX_SCALE;
    if ((double)total * MAX_SHARE / 100 / pic->height < scale) scale = (double)total * MAX_SHARE / 100 / pic->height;
    if (total > 0) {
        wanted = (glui32)((pic->height * scale * 100 + total - 1) / total);
        if (wanted < 1) wanted = 1;
        if (wanted != pic->proportion) {
            /* remglk sends no arrange event for our own change; it has the new size right away */
            pic->proportion = wanted;
            glk_window_set_arrangement(glk_window_get_parent(pic->window), winmethod_Above | winmethod_Proportional,
                                       pic->proportion, pic->window);
            glk_window_get_size(pic->window, &window_width, &window_height);
        }
    }
    if ((double)window_height / pic->height < scale) scale = (double)window_height / pic->height;
    width = (int)(pic->width * scale);
    height = (int)(pic->height * scale);
    glk_window_clear(pic->window);
    if (width > 0 && height > 0)
        glk_image_draw_scaled(pic->window, pic->image, ((int)window_width - width) / 2,
                              ((int)window_height - height) / 2, width, height);
}

void quengle_picture_show(quengle_picture_t *pic, winid_t main, glui32 image, glui32 width, glui32 height)
{
    if (!image) return;
    pic->image = image;
    pic->width = width;
    pic->height = height;
    if (!pic->window) {
        pic->proportion = MAX_SHARE;
        pic->window = glk_window_open(main, winmethod_Above | winmethod_Proportional, pic->proportion,
                                      wintype_Graphics, 0);
        if (!pic->window) return;
    }
    quengle_picture_redraw(pic);
}

void quengle_picture_close(quengle_picture_t *pic)
{
    pic->image = 0;
    if (pic->window) {
        glk_window_close(pic->window, NULL);
        pic->window = NULL;
    }
}
