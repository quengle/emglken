/* quengle: scottfree and level9 read their files with stdio (fscanf, fgetc, fread, ftell), but emglken builds have
   no filesystem (FILESYSTEM=0): files come through remglk's glk streams, served by the host (host.js bocfelDialog).
   this header, force-included into their sources, reads a file whole through glk and hands back an fmemopen
   stream, so musl's stdio does the rest unchanged. read only (writes, c64decrunch's debug dump, just fail) unless
   QUENGLE_STDIO_WRITE */
#ifndef QUENGLE_STDIO_H
#define QUENGLE_STDIO_H

#include <stdio.h>
#include <stdlib.h>
#include "glk.h"
#include "glkstart.h"

static inline FILE *quengle_fopen(const char *name, const char *mode)
{
    frefid_t fref;
    strid_t s;
    size_t cap = 65536, len = 0;
    char *buf, *grown;
    FILE *f;

    if (mode[0] != 'r')
        return NULL;
    fref = glkunix_fileref_create_by_name_uncleaned(fileusage_Data | fileusage_BinaryMode, name, 0);
    if (!fref)
        return NULL;
    s = glk_fileref_does_file_exist(fref) ? glk_stream_open_file(fref, filemode_Read, 0) : NULL;
    glk_fileref_destroy(fref);
    if (!s || !(buf = malloc(cap))) {
        if (s) glk_stream_close(s, NULL);
        return NULL;
    }
    for (;;) {
        len += glk_get_buffer_stream(s, buf + len, (glui32)(cap - len));
        if (len < cap)
            break;
        if (!(grown = realloc(buf, cap * 2))) {
            free(buf);
            glk_stream_close(s, NULL);
            return NULL;
        }
        buf = grown;
        cap *= 2;
    }
    glk_stream_close(s, NULL);
    /* the buffer outlives the stream (fmemopen doesn't own it): a game file is opened once or twice per run */
    f = len ? fmemopen(buf, len, "rb") : NULL;
    if (!f)
        free(buf);
    return f;
}

#ifdef QUENGLE_STDIO_WRITE
/* writes too (agility's save files): the bytes collect in a memory stream and go to the glk stream when the file is
   closed. no glk call inside stdio's own callbacks, which asyncify can't unwind */
#define QUENGLE_MAX_WRITES 8
static struct { FILE *f; strid_t s; char *buf; size_t len; } quengle_writes[QUENGLE_MAX_WRITES];

/* a stdio stream over a glk file: read whole into memory, or written on fclose */
static inline FILE *quengle_glk_file(frefid_t fref, const char *mode)
{
    int i;
    if (mode[0] == 'r') {
        strid_t s = glk_fileref_does_file_exist(fref) ? glk_stream_open_file(fref, filemode_Read, 0) : NULL;
        size_t cap = 65536, len = 0;
        char *buf, *grown;
        FILE *f;
        if (!s || !(buf = malloc(cap))) {
            if (s) glk_stream_close(s, NULL);
            return NULL;
        }
        for (;;) {
            len += glk_get_buffer_stream(s, buf + len, (glui32)(cap - len));
            if (len < cap)
                break;
            if (!(grown = realloc(buf, cap * 2))) {
                free(buf);
                glk_stream_close(s, NULL);
                return NULL;
            }
            buf = grown;
            cap *= 2;
        }
        glk_stream_close(s, NULL);
        f = len ? fmemopen(buf, len, "rb") : NULL;
        if (!f)
            free(buf);
        return f;
    }
    for (i = 0; i < QUENGLE_MAX_WRITES && quengle_writes[i].f; i++)
        ;
    if (i == QUENGLE_MAX_WRITES)
        return NULL;
    quengle_writes[i].s = glk_stream_open_file(fref, filemode_Write, 0);
    if (!quengle_writes[i].s)
        return NULL;
    quengle_writes[i].f = open_memstream(&quengle_writes[i].buf, &quengle_writes[i].len);
    if (!quengle_writes[i].f) {
        glk_stream_close(quengle_writes[i].s, NULL);
        quengle_writes[i].s = NULL;
    }
    return quengle_writes[i].f;
}

static inline FILE *quengle_fopen_rw(const char *name, const char *mode)
{
    frefid_t fref;
    FILE *f;
    if (mode[0] == 'r')
        return quengle_fopen(name, mode);
    fref = glkunix_fileref_create_by_name_uncleaned(fileusage_Data | fileusage_BinaryMode, name, 0);
    if (!fref)
        return NULL;
    f = quengle_glk_file(fref, mode);
    glk_fileref_destroy(fref);
    return f;
}

static inline int quengle_fclose(FILE *f)
{
    int i, r;
    for (i = 0; i < QUENGLE_MAX_WRITES && quengle_writes[i].f != f; i++)
        ;
    r = fclose(f);
    if (i < QUENGLE_MAX_WRITES && f) {
        glk_put_buffer_stream(quengle_writes[i].s, quengle_writes[i].buf, (glui32)quengle_writes[i].len);
        glk_stream_close(quengle_writes[i].s, NULL);
        free(quengle_writes[i].buf);
        quengle_writes[i].f = NULL;
        quengle_writes[i].s = NULL;
        quengle_writes[i].buf = NULL;
        quengle_writes[i].len = 0;
    }
    return r;
}

#define fopen quengle_fopen_rw
#define fclose quengle_fclose
#else
#define fopen quengle_fopen
#endif

#endif
