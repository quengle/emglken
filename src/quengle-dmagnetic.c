/* quengle: a glk front end for dMagnetic (thomas dettbarn's magnetic scrolls interpreter, BSD-2, in dmagnetic/),
   in place of magnetic 2.3's (karlsson et al., GPL-2) and its glk port. the game's text goes to a buffer window,
   its headline (the room's name) to a one-line status window, its pictures as png images to a graphics window
   above the text. autosave and continue: the vm and the a-line state at each line of input; undo from the same
   snapshots. saves the game names go to the player's saves folder */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

#include "glk.h"
#include "glkstart.h"
#include "dMagnetic.h"
#include "vm68k_datatypes.h"

glui32 quengle_add_image(const unsigned char *buf, glui32 len);

#define ALIGNMENT 64
#define READ_CHUNK 65536
/* the picture's share of the screen's height at most, and at most this times its own size */
#define MAX_SHARE 40
#define MAX_SCALE 2.0
#define UNDO_DEPTH 8

static const char *autosave_path = "/autosave/dmagnetic.sav";
static const char autosave_magic[8] = "QDMAG001";

static char *game_path;
static unsigned char *mag, *gfx;
static glui32 mag_size, gfx_size;
static void *engine;

static winid_t main_window, status_window, graphics_window;
static char status_text[256];
/* the game's title (the page's -title): the status line until the game gives one, and always in magnetic windows
   games (version 4), whose headlines magnetic 2.3 left out too */
static char *game_title;
static int game_version;

/* the picture showing: its png's image number, size; the graphics window's share of the screen */
static glui32 image, image_width, image_height, proportion;

/* each turn's state: the vm (pc back on the instruction that asked for input) and the a-line state */
typedef struct {
    unsigned char *vm;
    unsigned char *linea;
} snapshot_t;
static int vm_size, linea_size;
static snapshot_t undo[UNDO_DEPTH];
static int undo_count, undo_next;
static int continued;
/* an undo waits for the input instruction to finish: it writes registers after asking, even when nothing was read */
static const snapshot_t *undo_pending;
/* magnetic windows games (version 4) start with pictures off: a fresh start types GRAPHICS first, and its reply
   is cut. the game keeps the setting: saves and continues have it, and GRAPHICS typed again turns them off */
static int graphics_fed, swallow_output;

glkunix_argumentlist_t glkunix_arguments[] = {
    { "-title", glkunix_arg_ValueFollows, "-title: the game's title, for the status line" },
    { "", glkunix_arg_ValueFollows, "filename: the game's .mag file" },
    { NULL, glkunix_arg_End, NULL }
};

int glkunix_startup_code(glkunix_startup_t *data)
{
    int i;
    for (i = 1; i < data->argc; i++) {
        if (strcmp(data->argv[i], "-title") == 0 && i + 1 < data->argc) game_title = data->argv[++i];
        else game_path = data->argv[i];
    }
    return game_path != NULL;
}

/* a whole file through glk: the game and its pictures come from the page, not a file system */
static unsigned char *read_file(const char *path, glui32 *size)
{
    strid_t s = glkunix_stream_open_pathname((char *)path, FALSE, 0);
    unsigned char *buf = NULL;
    glui32 len = 0, cap = 0, n;
    if (!s) return NULL;
    do {
        if (cap - len < READ_CHUNK) {
            unsigned char *more = realloc(buf, cap + READ_CHUNK);
            if (!more) { free(buf); glk_stream_close(s, NULL); return NULL; }
            buf = more;
            cap += READ_CHUNK;
        }
        n = glk_get_buffer_stream(s, (char *)buf + len, cap - len);
        len += n;
    } while (n > 0);
    glk_stream_close(s, NULL);
    *size = len;
    return buf;
}

static char *sibling_path(const char *ext)
{
    size_t n = strlen(game_path);
    const char *dot = strrchr(game_path, '.'), *slash = strrchr(game_path, '/');
    char *path;
    if (dot && (!slash || dot > slash)) n = (size_t)(dot - game_path);
    path = malloc(n + strlen(ext) + 1);
    if (!path) return NULL;
    memcpy(path, game_path, n);
    strcpy(path + n, ext);
    return path;
}

/* ---- status line */

static void status_draw(void)
{
    glui32 width, height;
    if (!status_window) return;
    glk_window_get_size(status_window, &width, &height);
    glk_window_clear(status_window);
    if (!height) return;
    glk_window_move_cursor(status_window, 1, 0);
    if (game_version >= 4 || !status_text[0]) {
        if (game_title) glk_put_string_stream(glk_window_get_stream(status_window), game_title);
        return;
    }
    /* the game's tab: the score, at the right */
    {
        const char *tab = strchr(status_text, '\t');
        strid_t s = glk_window_get_stream(status_window);
        if (!tab) {
            glk_put_string_stream(s, status_text);
        } else {
            glk_put_buffer_stream(s, status_text, (glui32)(tab - status_text));
            glk_window_move_cursor(status_window, width > 11 ? width - 11 : 0, 0);
            glk_put_string_stream(s, (char *)tab + 1);
        }
    }
}

/* ---- pictures */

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
static unsigned char *png_of(const tdMagneticPicture *pic, glui32 *out_len)
{
    int width = pic->width, height = pic->height;
    glui32 raw = (glui32)height * (glui32)(width + 1);
    glui32 blocks = (raw + 65534) / 65535;
    glui32 idat = 2 + raw + 5 * blocks + 4;
    glui32 size = 8 + (12 + 13) + (12 + 16 * 3) + (12 + idat) + 12;
    glui32 a = 1, b = 0, left, i;
    unsigned char *png, *p, *c;
    int x = -1, y = 0;

    if (raw == 0 || !(png = malloc(size))) return NULL;
    p = png;
    memcpy(p, "\x89PNG\r\n\x1a\n", 8);
    p += 8;

    p = put32be(p, 13);
    c = p;
    memcpy(p, "IHDR", 4);
    p = put32be(p + 4, (glui32)width);
    p = put32be(p, (glui32)height);
    *p++ = 8;   /* bit depth */
    *p++ = 3;   /* indexed */
    *p++ = 0;
    *p++ = 0;
    *p++ = 0;
    p = put32be(p, crc32_of(c, p - c));

    p = put32be(p, 16 * 3);
    c = p;
    memcpy(p, "PLTE", 4);
    p += 4;
    for (i = 0; i < 16; i++) {
        /* 10 bits a channel */
        *p++ = (unsigned char)(PICTURE_GET_RED(pic->palette[i]) * 255 / PICTURE_MAX_RGB_VALUE);
        *p++ = (unsigned char)(PICTURE_GET_GREEN(pic->palette[i]) * 255 / PICTURE_MAX_RGB_VALUE);
        *p++ = (unsigned char)(PICTURE_GET_BLUE(pic->palette[i]) * 255 / PICTURE_MAX_RGB_VALUE);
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
            unsigned char v = x < 0 ? 0 : (unsigned char)(pic->pixels[y * width + x] & 0x0f);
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

/* scaled to fit, centered; the window is sized to the picture, at most MAX_SHARE of the screen */
static void graphics_draw(void)
{
    glui32 window_width, window_height, total, wanted;
    double scale;
    int width, height;

    if (!image || !image_width || !image_height) return;
    if (!graphics_window) {
        proportion = MAX_SHARE;
        graphics_window = glk_window_open(main_window, winmethod_Above | winmethod_Proportional, proportion,
                                          wintype_Graphics, 0);
        if (!graphics_window) return;
    }
    glk_window_get_size(graphics_window, &window_width, &window_height);
    /* the screen's height, from the share the window has now */
    total = window_height * 100 / proportion;
    scale = (double)window_width / image_width;
    if (scale > MAX_SCALE) scale = MAX_SCALE;
    if ((double)total * MAX_SHARE / 100 / image_height < scale) scale = (double)total * MAX_SHARE / 100 / image_height;
    if (total > 0) {
        wanted = (glui32)((image_height * scale * 100 + total - 1) / total);
        if (wanted < 1) wanted = 1;
        if (wanted != proportion) {
            /* remglk sends no arrange event for our own change; it has the new size right away */
            proportion = wanted;
            glk_window_set_arrangement(glk_window_get_parent(graphics_window),
                                       winmethod_Above | winmethod_Proportional, proportion, graphics_window);
            glk_window_get_size(graphics_window, &window_width, &window_height);
        }
    }
    if ((double)window_height / image_height < scale) scale = (double)window_height / image_height;
    width = (int)(image_width * scale);
    height = (int)(image_height * scale);
    glk_window_clear(graphics_window);
    if (width > 0 && height > 0)
        glk_image_draw_scaled(graphics_window, image, ((int)window_width - width) / 2,
                              ((int)window_height - height) / 2, width, height);
}

static int cb_picture(void *context, tdMagneticPicture *pic, char *picname, int mode)
{
    glui32 len;
    unsigned char *png;
    (void)context;
    (void)picname;
    (void)mode;
    if (!pic || mode == 0) {
        /* the game turned pictures off */
        image = 0;
        if (graphics_window) {
            glk_window_close(graphics_window, NULL);
            graphics_window = NULL;
        }
        return 0;
    }
    if (!glk_gestalt(gestalt_Graphics, 0) || pic->width <= 0 || pic->height <= 0) return 0;
    png = png_of(pic, &len);
    if (!png) return 0;
    image = quengle_add_image(png, len);
    free(png);
    image_width = (glui32)pic->width;
    image_height = (glui32)pic->height;
    graphics_draw();
    return 0;
}

/* ---- text */

/* line breaks in a row so far, the typed line's own included: never more than one blank line (the games print
   several, magnetic 2.3 let one through) */
static int newlines = 1;

static void text_put(const char *text)
{
    strid_t s = glk_window_get_stream(main_window);
    for (; *text; text++) {
        if (*text == '\n') {
            if (newlines >= 2) continue;
            newlines++;
        } else {
            newlines = 0;
        }
        glk_put_char_stream(s, (unsigned char)*text);
    }
}

static int cb_output(void *context, char *headline, char *text, char *picname)
{
    (void)context;
    (void)picname;
    if (headline && headline[0] && strcmp(headline, status_text) != 0) {
        snprintf(status_text, sizeof status_text, "%s", headline);
        status_draw();
    }
    if (text && text[0] && !swallow_output) text_put(text);
    return 0;
}

/* ---- autosave, continue, undo */

static int state_sizes(void)
{
    void *p;
    if (dMagnetic_getVM(engine, &p, &vm_size) != DMAGNETIC_OK) return 0;
    if (dMagnetic_quengle_getLineAState(engine, &p, &linea_size) != DMAGNETIC_OK) return 0;
    return vm_size > 0 && linea_size > 0;
}

/* the state now, the vm's pc back on the instruction asking for input: put back, it asks again */
static void state_take(snapshot_t *snap)
{
    void *vm, *linea;
    int n;
    if (!snap->vm) snap->vm = malloc(vm_size);
    if (!snap->linea) snap->linea = malloc(linea_size);
    if (!snap->vm || !snap->linea) return;
    dMagnetic_getVM(engine, &vm, &n);
    memcpy(snap->vm, vm, vm_size);
    ((tVM68k *)snap->vm)->pcr -= 2;
    dMagnetic_quengle_getLineAState(engine, &linea, &n);
    memcpy(snap->linea, linea, linea_size);
}

static void state_put(const snapshot_t *snap)
{
    void *vm, *linea;
    int n;
    dMagnetic_getVM(engine, &vm, &n);
    memcpy(vm, snap->vm, vm_size);
    dMagnetic_quengle_getLineAState(engine, &linea, &n);
    memcpy(linea, snap->linea, linea_size);
}

static strid_t autosave_stream(glui32 mode)
{
    frefid_t fref = glkunix_fileref_create_by_name_uncleaned(fileusage_SavedGame | fileusage_BinaryMode,
                                                             (char *)autosave_path, 0);
    strid_t s = NULL;
    if (!fref) return NULL;
    if (mode == filemode_Write || glk_fileref_does_file_exist(fref)) s = glk_stream_open_file(fref, mode, 0);
    glk_fileref_destroy(fref);
    return s;
}

static void put32(strid_t s, glui32 v)
{
    unsigned char b[4];
    put32be(b, v);
    glk_put_buffer_stream(s, (char *)b, 4);
}

static int get32(strid_t s, glui32 *v)
{
    unsigned char b[4];
    if (glk_get_buffer_stream(s, (char *)b, 4) != 4) return 0;
    *v = ((glui32)b[0] << 24) | ((glui32)b[1] << 16) | ((glui32)b[2] << 8) | b[3];
    return 1;
}

static void autosave(const snapshot_t *snap)
{
    strid_t s = autosave_stream(filemode_Write);
    if (!s) return;
    glk_put_buffer_stream(s, (char *)autosave_magic, 8);
    put32(s, (glui32)vm_size);
    glk_put_buffer_stream(s, (char *)snap->vm, vm_size);
    put32(s, (glui32)linea_size);
    glk_put_buffer_stream(s, (char *)snap->linea, linea_size);
    put32(s, image ? 1 : 0);
    glk_stream_close(s, NULL);
}

/* 1 when the game continues from the autosave. one that doesn't fit this build is ignored */
static int autosave_restore(void)
{
    snapshot_t snap = { NULL, NULL };
    glui32 size, shown = 0;
    char magic[8];
    int ok = 0;
    strid_t s = autosave_stream(filemode_Read);
    if (!s) return 0;
    snap.vm = malloc(vm_size);
    snap.linea = malloc(linea_size);
    if (snap.vm && snap.linea && glk_get_buffer_stream(s, magic, 8) == 8 && memcmp(magic, autosave_magic, 8) == 0
        && get32(s, &size) && size == (glui32)vm_size && glk_get_buffer_stream(s, (char *)snap.vm, size) == size
        && get32(s, &size) && size == (glui32)linea_size
        && glk_get_buffer_stream(s, (char *)snap.linea, size) == size && get32(s, &shown)) {
        state_put(&snap);
        ok = 1;
    }
    glk_stream_close(s, NULL);
    free(snap.vm);
    free(snap.linea);
    /* the picture up then: the replayed screen's copy names an image this session doesn't have */
    if (ok && shown) dMagnetic_quengle_redrawPicture(engine);
    return ok;
}

static int is_undo(const char *line, glui32 len)
{
    while (len && (line[len - 1] == ' ' || line[len - 1] == '\n')) len--;
    while (len && line[0] == ' ') { line++; len--; }
    return len == 4 && (line[0] | 0x20) == 'u' && (line[1] | 0x20) == 'n' && (line[2] | 0x20) == 'd'
        && (line[3] | 0x20) == 'o';
}

static int cb_input(void *context, int *len, char *string)
{
    static char line[256];
    event_t ev;
    snapshot_t *now;
    (void)context;

    swallow_output = 0;
    if (!graphics_fed) {
        graphics_fed = 1;
        if (!continued && game_version >= 4 && gfx_size) {
            strcpy(string, "graphics\n");
            *len = (int)strlen(string);
            swallow_output = 1;
            return 0;
        }
    }

    now = &undo[undo_next];
    state_take(now);
    if (now->vm && now->linea) {
        autosave(now);
        undo_next = (undo_next + 1) % UNDO_DEPTH;
        if (undo_count < UNDO_DEPTH) undo_count++;
    }

    for (;;) {
        glk_request_line_event(main_window, line, sizeof line - 2, 0);
        do {
            glk_select(&ev);
            if (ev.type == evtype_Arrange) {
                status_draw();
                graphics_draw();
            }
        } while (ev.type != evtype_LineInput);
        if (!is_undo(line, ev.val1)) break;
        /* the turn before this one: this turn's snapshot is the newest */
        if (undo_count < 2) {
            glk_put_string_stream(glk_window_get_stream(main_window), "You can't undo any further.\n\n>");
            continue;
        }
        /* the turn before: the next ask snapshots it again, into the same slot */
        undo_count -= 2;
        undo_next = (undo_next + UNDO_DEPTH - 2) % UNDO_DEPTH;
        undo_pending = &undo[undo_next];
        glk_put_string_stream(glk_window_get_stream(main_window), "The last move is undone.\n\n>");
        /* nothing read; then the run loop puts the vm back on the instruction that asked, that turn */
        *len = 0;
        return 0;
    }
    newlines = 1;
    line[ev.val1] = '\n';
    line[ev.val1 + 1] = 0;
    *len = (int)ev.val1 + 1;
    memcpy(string, line, (size_t)*len + 1);
    return 0;
}

/* ---- saves the game asks for */

/* a name the game asked for (it prompts in its own text) is a save in the player's saves folder: the host maps
   /quengle/save/ onto it. path separators can't escape it */
static strid_t save_stream(const char *name, glui32 mode)
{
    char path[256];
    frefid_t fref;
    strid_t s = NULL;
    int i, n;
    if (name && name[0]) {
        n = snprintf(path, sizeof path, "/quengle/save/%s", name);
        for (i = (int)sizeof "/quengle/save/" - 1; i < n && path[i]; i++)
            if (path[i] == '/' || path[i] == '\\') path[i] = '_';
        fref = glkunix_fileref_create_by_name_uncleaned(fileusage_SavedGame | fileusage_BinaryMode, path, 0);
    } else {
        fref = glk_fileref_create_by_prompt(fileusage_SavedGame | fileusage_BinaryMode, mode, 0);
    }
    if (!fref) return NULL;
    if (mode == filemode_Write || glk_fileref_does_file_exist(fref)) s = glk_stream_open_file(fref, mode, 0);
    glk_fileref_destroy(fref);
    return s;
}

static int cb_save(void *context, char *filename, void *ptr, int len)
{
    strid_t s = save_stream(filename, filemode_Write);
    (void)context;
    if (!s) return -1;
    glk_put_buffer_stream(s, ptr, (glui32)len);
    glk_stream_close(s, NULL);
    return 0;
}

static int cb_load(void *context, char *filename, void *ptr, int len)
{
    strid_t s = save_stream(filename, filemode_Read);
    glui32 n;
    (void)context;
    if (!s) return -1;
    n = glk_get_buffer_stream(s, ptr, (glui32)len);
    glk_stream_close(s, NULL);
    return n == (glui32)len ? 0 : -1;
}

/* ---- the run */

/* from the page's crypto.getRandomValues (emscripten's getentropy): the page seeds it for a run that has to play
   the same each time (a random-seed setting, test runs) */
static unsigned int page_seed(void)
{
    unsigned int seed = 0;
    getentropy(&seed, sizeof seed);
    seed &= 0x7fffffff;
    return seed ? seed : 1;
}

static int engine_start(void)
{
    int bytes;
    /* dMagnetic keeps pointers into the game's bytes and changes them: a fresh copy for each start */
    static unsigned char *mag_copy;
    if (!engine) {
        if (dMagnetic_getsize(&bytes, ALIGNMENT) != DMAGNETIC_OK || !(engine = malloc(bytes))) return 0;
    }
    if (!mag_copy && !(mag_copy = malloc(mag_size))) return 0;
    memcpy(mag_copy, mag, mag_size);
    if (dMagnetic_init(engine, ALIGNMENT, mag_copy, (int)mag_size, gfx, (int)gfx_size) != DMAGNETIC_OK) return 0;
    dMagnetic_configrandom(engine, 0, page_seed());
    dMagnetic_getGameVersion(engine, &game_version);
    dMagnetic_setCBnewOutput(engine, cb_output, NULL);
    dMagnetic_setCBinputString(engine, cb_input, NULL);
    dMagnetic_setCBdrawPicture(engine, cb_picture, NULL);
    dMagnetic_setCBsaveGame(engine, cb_save, NULL);
    dMagnetic_setCBloadGame(engine, cb_load, NULL);
    return state_sizes();
}

void glk_main(void)
{
    char *gfx_path;
    int result;

    main_window = glk_window_open(0, 0, 0, wintype_TextBuffer, 0);
    if (!main_window) return;
    glk_set_window(main_window);
    status_window = glk_window_open(main_window, winmethod_Above | winmethod_Fixed, 1, wintype_TextGrid, 0);

    mag = game_path ? read_file(game_path, &mag_size) : NULL;
    if (!mag || mag_size < 42 || memcmp(mag, "MaSc", 4) != 0) {
        glk_put_string("This isn't a Magnetic Scrolls game file.\n");
        return;
    }
    gfx_path = sibling_path(".gfx");
    if (gfx_path) gfx = read_file(gfx_path, &gfx_size);
    free(gfx_path);
    if (!gfx) gfx_size = 0;

    if (!engine_start()) {
        glk_put_string("The game couldn't be started.\n");
        return;
    }
    continued = autosave_restore();
    status_draw();

    for (;;) {
        do {
            result = dMagnetic_singleStep(engine);
            if (undo_pending) {
                state_put(undo_pending);
                undo_pending = NULL;
            }
        } while (result == DMAGNETIC_OK);
        if (result != DMAGNETIC_OK_RESTART) break;
        glk_window_clear(main_window);
        status_text[0] = 0;
        status_draw();
        image = 0;
        if (graphics_window) {
            glk_window_close(graphics_window, NULL);
            graphics_window = NULL;
        }
        undo_count = 0;
        /* a restarted game is a fresh start: its pictures off again */
        graphics_fed = 0;
        continued = 0;
        newlines = 1;
        if (!engine_start()) break;
    }
    if (result == DMAGNETIC_NOK_UNKNOWN_INSTRUCTION)
        glk_put_string_stream(glk_window_get_stream(main_window), "\n[The game stopped: an instruction this interpreter doesn't know.]\n");
}
