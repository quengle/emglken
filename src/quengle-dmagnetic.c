/* quengle: a glk front end for dMagnetic2 (thomas dettbarn's magnetic scrolls interpreter, BSD-2, the dmagnetic2
   submodule: quengle's fork, branch jb/quengle), in place of magnetic 2.3's (karlsson et al., GPL-2) and its glk
   port. the game's text goes to a buffer window, its headline (the room's name) to a one-line status window, its
   pictures as png images to a graphics window above the text. the engine runs as magnetic 2.3 does (its random
   timing and its count of what's carried), so walkthroughs made there play the same. autosave and continue: the
   engine's state at each line of input; undo from the same snapshots. saves the game names go to the player's
   saves folder */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

#include "glk.h"
#include "glkstart.h"
#include "dMagnetic2_errorcodes.h"
#include "dMagnetic2_engine.h"
#include "dMagnetic2_graphics.h"
#include "quengle-picture.h"

#define READ_CHUNK 65536
#define UNDO_DEPTH 8
/* the engine's picture numbers that aren't one (dMagnetic2_engine_linea.h) */
#define NO_PICTURE -1
#define PICTURE_NAME -2

static const char *autosave_path = "/autosave/dmagnetic.sav";
static const char autosave_magic[8] = "QDMAG002";

static char *game_path;
static unsigned char *mag, *gfx;
static glui32 mag_size, gfx_size;
static void *engine, *graphics;

static winid_t main_window, status_window;
static char status_text[256];
/* the game's title (the page's -title): the status line until the game gives one, and always in magnetic windows
   games (version 4), whose headlines magnetic 2.3 left out too */
static char *game_title;
static int game_version;

/* the picture showing and its window */
static quengle_picture_t picture;
static tdMagnetic2_canvas_small canvas;

/* each turn's state, taken where the game waits for a line: put back, it asks again */
static int state_size;
static unsigned char *undo[UNDO_DEPTH];
static int undo_count, undo_next;
static int continued;
/* magnetic windows games (version 4) start with pictures off: a fresh start types GRAPHICS first, and its reply
   is cut. the game keeps the setting: saves and continues have it, and GRAPHICS typed again turns them off */
static int graphics_fed, swallow_output;
/* the random generator's state before that GRAPHICS: put back after it, so the game's random events run as from a
   start without it, as on the original, where nobody typed it */
static unsigned int random_before_graphics;
static int graphics_random_saved;

/* -seed n (test runs): the engine seeded as the native walkthrough harnesses seed it, so their routes carry over */
static unsigned int fixed_seed;

glkunix_argumentlist_t glkunix_arguments[] = {
    { "-title", glkunix_arg_ValueFollows, "-title: the game's title, for the status line" },
    { "-seed", glkunix_arg_NumberValue, "-seed NUM: fixed random seed (test runs)" },
    { "", glkunix_arg_ValueFollows, "filename: the game's .mag file" },
    { NULL, glkunix_arg_End, NULL }
};

int glkunix_startup_code(glkunix_startup_t *data)
{
    int i;
    for (i = 1; i < data->argc; i++) {
        if (strcmp(data->argv[i], "-title") == 0 && i + 1 < data->argc) game_title = data->argv[++i];
        else if (strcmp(data->argv[i], "-seed") == 0 && i + 1 < data->argc) fixed_seed = (unsigned int)atol(data->argv[++i]);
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

static unsigned char *put32be(unsigned char *p, glui32 v)
{
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
    return p + 4;
}

/* the picture the engine names now: by number before version 4, by name from then. none: the window goes */
static void picture_update(void)
{
    glui32 palette[DMAGNETIC2_GRAPHICS_MAX_COLORS];
    int num, i, animated = 0;
    char *name = NULL;
    dMagnetic2_engine_get_picture_num(engine, &num);
    if (num == PICTURE_NAME) dMagnetic2_engine_get_picture_name(engine, &name);
    if (num == NO_PICTURE || (num == PICTURE_NAME && (!name || !name[0]))) {
        quengle_picture_close(&picture);
        return;
    }
    if (!graphics || !glk_gestalt(gestalt_Graphics, 0)) return;
    canvas.flags = 0;
    if (num == PICTURE_NAME) {
        /* a magnetic windows animation: its first frame */
        if (dMagnetic2_graphics_decode_by_picname(graphics, name, &canvas, NULL, &animated) != DMAGNETIC2_OK) return;
    } else if (dMagnetic2_graphics_decode_by_picnum(graphics, num, &canvas, NULL) != DMAGNETIC2_OK) {
        return;
    }
    if (!(canvas.flags & DMAGNETIC2_GRAPHICS_RENDER_FLAG_VALID) || canvas.width <= 0 || canvas.height <= 0) return;
    /* 10 bits a channel */
    for (i = 0; i < DMAGNETIC2_GRAPHICS_MAX_COLORS; i++)
        palette[i] = (glui32)(DMAGNETIC2_PICTURE_GET_RED(canvas.rgb[i]) * 255 / DMAGNETIC2_PICTURE_RGB_CHANNEL_MASK) << 16
                   | (glui32)(DMAGNETIC2_PICTURE_GET_GREEN(canvas.rgb[i]) * 255 / DMAGNETIC2_PICTURE_RGB_CHANNEL_MASK) << 8
                   | (glui32)(DMAGNETIC2_PICTURE_GET_BLUE(canvas.rgb[i]) * 255 / DMAGNETIC2_PICTURE_RGB_CHANNEL_MASK);
    for (i = 0; i < canvas.width * canvas.height; i++) canvas.pixels[i] &= 0x0f;
    quengle_picture_show(&picture, main_window, quengle_picture_image(canvas.pixels, canvas.width, canvas.height,
                         palette, DMAGNETIC2_GRAPHICS_MAX_COLORS), (glui32)canvas.width, (glui32)canvas.height);
}

/* ---- text */

/* line breaks in a row so far, the typed line's own included: never more than one blank line (the games print
   several, magnetic 2.3 let one through) */
static int newlines = 1;

/* a ">" ending the text so far: held until more text or the wait for a line, so a note of ours that the game's
   last command brings (a window it opened) goes above the prompt, not after it */
static int prompt_held;

static void put_char(strid_t s, char c)
{
    if (c == '\n') {
        if (newlines >= 2) return;
        newlines++;
    } else {
        newlines = 0;
    }
    glk_put_char_stream(s, (unsigned char)c);
}

static void prompt_flush(void)
{
    if (!prompt_held) return;
    prompt_held = 0;
    put_char(glk_window_get_stream(main_window), '>');
}

static void text_put(const char *text)
{
    strid_t s = glk_window_get_stream(main_window);
    if (*text) prompt_flush();
    for (; *text; text++) {
        if (*text == '>' && text[1] == 0) {
            prompt_held = 1;
            break;
        }
        put_char(s, *text);
    }
}

/* the windows magnetic windows opens (hints, items, map, compass) aren't here: the game's command gets an answer,
   as magnetic 2.3 gives one without them */
static void window_request(void)
{
    int which;
    dMagnetic2_engine_get_window_request(engine, &which);
    int held = prompt_held;
    prompt_held = 0;
    text_put(which == 4 ? "[The hints are under Documents on the game's page.]\n" : "[This function is not supported.]\n");
    /* the game's prompt after it, on a line of its own as after any answer */
    if (held) text_put("\n>");
}

/* ---- autosave, continue, undo */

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

static void autosave(const unsigned char *state)
{
    strid_t s = autosave_stream(filemode_Write);
    if (!s) return;
    glk_put_buffer_stream(s, (char *)autosave_magic, 8);
    put32(s, (glui32)state_size);
    glk_put_buffer_stream(s, (char *)state, state_size);
    glk_stream_close(s, NULL);
}

/* 1 when the game continues from the autosave. one that doesn't fit this build is ignored */
static int autosave_restore(void)
{
    unsigned char *state = malloc(state_size);
    glui32 size;
    char magic[8];
    int ok = 0;
    strid_t s = autosave_stream(filemode_Read);
    if (s && state && glk_get_buffer_stream(s, magic, 8) == 8 && memcmp(magic, autosave_magic, 8) == 0
        && get32(s, &size) && size == (glui32)state_size
        && glk_get_buffer_stream(s, (char *)state, size) == size
        && dMagnetic2_engine_set_state(engine, state_size, state) == DMAGNETIC2_OK) {
        ok = 1;
    }
    if (s) glk_stream_close(s, NULL);
    free(state);
    /* the picture up then: the replayed screen's copy names an image this session doesn't have */
    if (ok) picture_update();
    return ok;
}

static int is_undo(const char *line, glui32 len)
{
    while (len && (line[len - 1] == ' ' || line[len - 1] == '\n')) len--;
    while (len && line[0] == ' ') { line++; len--; }
    return len == 4 && (line[0] | 0x20) == 'u' && (line[1] | 0x20) == 'n' && (line[2] | 0x20) == 'd'
        && (line[3] | 0x20) == 'o';
}

/* the game waits for a line: the player's, or GRAPHICS at a magnetic windows start, or undo puts an earlier turn
   back (which waits again) */
static void input(void)
{
    static char line[256];
    event_t ev;
    unsigned char *now;
    int used;

    prompt_flush();
    swallow_output = 0;
    if (graphics_random_saved) {
        graphics_random_saved = 0;
        dMagnetic2_engine_set_random_seed(engine, random_before_graphics);
    }
    if (!graphics_fed) {
        graphics_fed = 1;
        if (!continued && game_version >= 4 && gfx_size) {
            dMagnetic2_engine_get_random_seed(engine, &random_before_graphics);
            graphics_random_saved = 1;
            swallow_output = 1;
            dMagnetic2_engine_new_input(engine, 9, "graphics\n", &used);
            return;
        }
    }

    now = undo[undo_next];
    if (now && dMagnetic2_engine_get_state(engine, &state_size, now) == DMAGNETIC2_OK) {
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
                quengle_picture_redraw(&picture);
            }
        } while (ev.type != evtype_LineInput);
        if (!is_undo(line, ev.val1)) break;
        /* the turn before this one: this turn's snapshot is the newest */
        if (undo_count < 2) {
            glk_put_string_stream(glk_window_get_stream(main_window), "You can't undo any further.\n\n>");
            continue;
        }
        /* the turn before: its wait asks again, and snapshots it into the same slot */
        undo_count -= 2;
        undo_next = (undo_next + UNDO_DEPTH - 2) % UNDO_DEPTH;
        dMagnetic2_engine_set_state(engine, state_size, undo[undo_next]);
        picture_update();
        glk_put_string_stream(glk_window_get_stream(main_window), "The last move is undone.\n\n>");
        return;
    }
    newlines = 1;
    line[ev.val1] = '\n';
    dMagnetic2_engine_new_input(engine, (int)ev.val1 + 1, line, &used);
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

static void save_or_load(int saving)
{
    unsigned char *data;
    char *name;
    int len;
    strid_t s;
    dMagnetic2_engine_get_gamedata(engine, &data, &len);
    dMagnetic2_engine_get_filename(engine, &name);
    s = save_stream(name, saving ? filemode_Write : filemode_Read);
    if (!s) return;
    if (saving) glk_put_buffer_stream(s, (char *)data, (glui32)len);
    else glk_get_buffer_stream(s, (char *)data, (glui32)len);
    glk_stream_close(s, NULL);
}

/* ---- the run */

/* from the page's crypto.getRandomValues (emscripten's getentropy): the page seeds it for a run that has to play
   the same each time (a random-seed setting, test runs) */
static unsigned int page_seed(void)
{
    unsigned int seed = 0;
    if (fixed_seed) return fixed_seed;
    getentropy(&seed, sizeof seed);
    seed &= 0x7fffffff;
    return seed ? seed : 1;
}

static int engine_start(void)
{
    int bytes, i;
    if (!engine) {
        if (dMagnetic2_engine_get_size(&bytes) != DMAGNETIC2_OK || !(engine = malloc(bytes))) return 0;
    }
    if (dMagnetic2_engine_init(engine) != DMAGNETIC2_OK || dMagnetic2_engine_set_mag(engine, mag) != DMAGNETIC2_OK)
        return 0;
    dMagnetic2_engine_set_random_seed(engine, page_seed());
    /* as magnetic 2.3 runs them: walkthroughs made there play the same */
    dMagnetic2_engine_set_random_per_char(engine, 1);
    dMagnetic2_engine_set_carried_as_magnetic23(engine, 1);
    game_version = mag[13];
    if (dMagnetic2_engine_get_state(engine, &state_size, NULL) != DMAGNETIC2_OK) return 0;
    for (i = 0; i < UNDO_DEPTH; i++)
        if (!undo[i] && !(undo[i] = malloc(state_size))) return 0;
    return 1;
}

static void graphics_start(void)
{
    int bytes;
    if (!gfx_size || dMagnetic2_graphics_getsize(&bytes) != DMAGNETIC2_OK || !(graphics = malloc(bytes))) return;
    if (dMagnetic2_graphics_init(graphics) != DMAGNETIC2_OK
        || dMagnetic2_graphics_set_gfx(graphics, gfx, (int)gfx_size) != DMAGNETIC2_OK) {
        free(graphics);
        graphics = NULL;
    }
}

void glk_main(void)
{
    char *gfx_path;
    unsigned int status;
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
    graphics_start();

    if (!engine_start()) {
        glk_put_string("The game couldn't be started.\n");
        return;
    }
    continued = autosave_restore();
    status_draw();

    for (;;) {
        result = dMagnetic2_engine_process(engine, 0, &status);
        if (status & DMAGNETIC2_ENGINE_STATUS_NEW_TITLE) {
            char *title;
            dMagnetic2_engine_get_title(engine, &title);
            if (title[0] && strcmp(title, status_text) != 0) {
                snprintf(status_text, sizeof status_text, "%s", title);
                status_draw();
            }
        }
        if (status & DMAGNETIC2_ENGINE_STATUS_NEW_TEXT) {
            char *text;
            dMagnetic2_engine_get_text(engine, &text);
            if (text[0] && !swallow_output) text_put(text);
        }
        if (status & (DMAGNETIC2_ENGINE_STATUS_NEW_PICTURE_NUM | DMAGNETIC2_ENGINE_STATUS_NEW_PICTURE_NAME))
            picture_update();
        if (status & DMAGNETIC2_ENGINE_STATUS_WINDOW) window_request();
        if (status & (DMAGNETIC2_ENGINE_STATUS_SAVE | DMAGNETIC2_ENGINE_STATUS_LOAD))
            save_or_load((status & DMAGNETIC2_ENGINE_STATUS_SAVE) != 0);
        if (result != DMAGNETIC2_OK) {
            prompt_flush();
            glk_put_string_stream(glk_window_get_stream(main_window), "\n[The game stopped: an instruction this interpreter doesn't know.]\n");
            break;
        }
        if (status & DMAGNETIC2_ENGINE_STATUS_QUIT) {
            prompt_flush();
            break;
        }
        if (status & DMAGNETIC2_ENGINE_STATUS_RESTART) {
            glk_window_clear(main_window);
            status_text[0] = 0;
            status_draw();
            quengle_picture_close(&picture);
            undo_count = 0;
            /* a restarted game is a fresh start: its pictures off again */
            graphics_fed = 0;
            continued = 0;
            newlines = 1;
            if (!engine_start()) break;
            continue;
        }
        if (status & DMAGNETIC2_ENGINE_STATUS_WAITING_FOR_INPUT) input();
    }
}
