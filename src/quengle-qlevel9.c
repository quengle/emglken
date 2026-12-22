/* quengle: a glk driver for level 9's own interpreter (qlevel9/: int.c, stint.c, pcint.c, a c translation of level 9
   computing's 68000 a-code interpreter, apache 2.0, from github.com/MikeTheTechie/Level9-Public l9dev). it stands in
   for l9dev's terminal driver.c: the interpreter calls driver(code, buffer) for its input and output. v3 and v4 game
   data (gamedat1.dat …), with the pictures of the pc releases (n.PIC beside the game: pc1 plain, pc2 compressed),
   those of the 8-bit disks (c64)
   and the line drawings of the 8-bit ones (gint.c, quengle-gint.c). v2 games run in our own int2.c.
   autosave: the game's place (quengle_place: its workspace, all a level 9 save holds, and where it runs) at each line
   it asks for and at a wait for a key; a continue starts there. undo is the games' own (oops: ram save and ram
   restore, kept here in memory) */

#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

#include "glk.h"
#include "glkstart.h"
#include "int.h"
#include "int2.h"
#include "quengle-gint.h"
#include "quengle-picture.h"

/* the interpreter's memory (l9dev's compramsize); its ram saves (oops) sit at the end, below autorunsize */
#define autorunsize 32000
/* a key poll waits this long for a key, as level 9's own did (1/50 s): long walks (go to) can be stopped */
#define POLL_MS 20
/* this many polls in a row are a wait */
#define WAIT_POLLS 5

static const char *autosave_path = "/autosave/qlevel9.sav";
static const char autosave_magic[8] = "QL9PLACE";

/* what driver.c defines that the interpreter uses */
void *endmemory = NULL;
uint16_t randomseed = 0;
uint16_t setrandomseed = 0;
bool inputnoecho = false;
bool autorun = false;
bool demo = false;
bool executingcommandfile = false;
bool nextpart = false;
int OutputDevice = 2;
/* defined by l9dev's other programs (int.c's own main is left out: EMBEDINT) */
uint8_t *startfile = NULL;
bool splitdata = false;
bool i8086 = false;

static winid_t main_window;
static char *game_path;
/* the picture showing (its number: the autosave's, for a continue) */
static quengle_picture_t shown;
static int picture_number;
/* int.c's: pictures on (the games' words / pictures commands) */
extern uint8_t textmode;
/* a line drawing showing */
static int drawing_shown;
static unsigned char drawing[GINT_SAVED_SIZE];

static struct _place place;
/* a wait for a key: the polls since the game last printed or got one, and whether it's saved */
static int idle_polls;

/* -seed n (test runs): the engine's seed, random numbers and clock fixed as the native walkthrough harnesses fix them, so
   a route planned there plays the same in the app. 0: from the page */
static uint16_t fixed_seed;

glkunix_argumentlist_t glkunix_arguments[] = {
    { "-seed", glkunix_arg_NumberValue, "-seed NUM: fixed random seed (test runs)" },
    { "", glkunix_arg_ValueFollows, "filename: the game's data (gamedat1.dat …)" },
    { NULL, glkunix_arg_End, NULL }
};

int glkunix_startup_code(glkunix_startup_t *data)
{
    int i = 1;
    if (data->argc > 3 && !strcmp(data->argv[1], "-seed")) {
        fixed_seed = (uint16_t)atoi(data->argv[2]);
        i = 3;
    }
    if (data->argc <= i) return FALSE;
    /* chainprog writes the next part's number into the name: a copy of our own */
    game_path = strdup(data->argv[i]);
    return game_path != NULL;
}

/* ---- output */

static void put_char(char c)
{
    idle_polls = 0;
    if (c == lf || c == cr) glk_put_char_stream(glk_window_get_stream(main_window), '\n');
    else if ((unsigned char)c >= ' ') glk_put_char_stream(glk_window_get_stream(main_window), (unsigned char)c);
}

void prs(char const *fmt, ...)
{
    char text[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    for (char *p = text; *p; p++) put_char(*p);
}

/* ---- line drawings */

/* what the game has drawn since the last input, all at once: it clears, then draws one picture or more */
static void show_drawing(void)
{
    static unsigned char pixels[(GINT_WIDTH - 1) * GINT_HEIGHT];
    glui32 palette[4];
    int i;
    if (!quengle_gint_screen.changed) return;
    quengle_gint_screen.changed = false;
    if (!glk_gestalt(gestalt_Graphics, 0)) return;
    if (!quengle_gint_screen.drawn) {
        /* cleared, nothing drawn: a place without a picture. (a pc release's picture isn't ours to close) */
        if (drawing_shown) quengle_picture_close(&shown);
        drawing_shown = 0;
        return;
    }
    /* without the leftmost column, which nothing draws in */
    for (i = 0; i < quengle_gint_screen.height; i++)
        memcpy(pixels + i * (GINT_WIDTH - 1), quengle_gint_screen.pixels + i * GINT_WIDTH + 1, GINT_WIDTH - 1);
    for (i = 0; i < 4; i++) palette[i] = quengle_gint_palette[quengle_gint_screen.colours[i]];
    quengle_picture_show(&shown, main_window,
                         quengle_picture_image(pixels, GINT_WIDTH - 1, quengle_gint_screen.height, palette, 4), GINT_WIDTH - 1,
                         (glui32)quengle_gint_screen.height);
    drawing_shown = 1;
}

/* ---- keys */

/* a key, waiting at most ms (0: as long as it takes); 0 when none came */
static char get_key(glui32 ms)
{
    event_t ev;
    show_drawing();
    glk_request_char_event(main_window);
    if (ms) glk_request_timer_events(ms);
    for (;;) {
        glk_select(&ev);
        if (ev.type == evtype_CharInput) break;
        if (ev.type == evtype_Arrange) quengle_picture_redraw(&shown);
        if (ev.type == evtype_Timer) {
            glk_request_timer_events(0);
            glk_cancel_char_event(main_window);
            return 0;
        }
    }
    if (ms) glk_request_timer_events(0);
    idle_polls = 0;
    if (ev.val1 == keycode_Return) return cr;
    if (ev.val1 == keycode_Delete) return 8;
    return ev.val1 < 256 ? (char)ev.val1 : 0;
}

char osrdch()
{
    return get_key(0);
}

char waitkey()
{
    char c = 0;
    while (!(c = osrdch()));
    return c;
}

/* ---- autosave */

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

/* the part the game is on: the digit before ".dat" in the name chainprog patches. any other name (a snapshot's):
   one part */
static char current_part(void)
{
    size_t n = strlen(game_path);
    char c = n >= 5 ? game_path[n - 5] : '1';
    return c >= '1' && c <= '9' ? c : '1';
}

/* the games keep every move for oops, a hundred or more, in numbered slots of the interpreter's memory: the last
   ones go into the autosave, as what's different from the place's workspace */
#define KEPT_MOVES 32
static int moves[KEPT_MOVES], move_count; /* slots, the oldest first */
static struct _workspace kept[KEPT_MOVES];
static int kept_waiting; /* read from an autosave, not yet back in the slots */
extern void *startramsavearea;

static struct _workspace *move_slot(int n)
{
    return (struct _workspace *)startramsavearea + n;
}

static void moves_back(void)
{
    int i;
    if (!kept_waiting) return;
    kept_waiting = 0;
    for (i = 0; i < move_count; i++) *move_slot(moves[i]) = kept[i];
}

static void move_kept(int slot)
{
    int i, n = 0;
    for (i = 0; i < move_count; i++)
        if (moves[i] != slot) moves[n++] = moves[i];
    if (n == KEPT_MOVES) memmove(moves, moves + 1, --n * sizeof *moves);
    moves[n++] = slot;
    move_count = n;
}

static void put16(strid_t s, int v)
{
    glk_put_char_stream(s, (unsigned char)(v >> 8));
    glk_put_char_stream(s, (unsigned char)v);
}

static int get16(strid_t s)
{
    int hi = glk_get_char_stream(s), lo = glk_get_char_stream(s);
    return hi < 0 || lo < 0 ? -1 : hi << 8 | lo;
}

static void write_moves(strid_t s)
{
    const unsigned char *now = (unsigned char *)&place.workspace;
    int i, at, n;
    put16(s, move_count);
    for (i = 0; i < move_count; i++) {
        const unsigned char *then = (unsigned char *)move_slot(moves[i]);
        for (at = n = 0; at < (int)sizeof place.workspace; at++) n += then[at] != now[at];
        put16(s, moves[i]);
        put16(s, n);
        for (at = 0; at < (int)sizeof place.workspace; at++)
            if (then[at] != now[at]) {
                put16(s, at);
                glk_put_char_stream(s, then[at]);
            }
    }
}

static bool read_moves(strid_t s)
{
    int i, count = get16(s);
    if (count < 0 || count > KEPT_MOVES) return false;
    for (i = 0; i < count; i++) {
        int slot = get16(s), n = get16(s);
        if (slot < 0 || slot > 255 || n < 0) return false;
        moves[i] = slot;
        kept[i] = place.workspace;
        while (n--) {
            int at = get16(s), byte = glk_get_char_stream(s);
            if (at < 0 || at >= (int)sizeof place.workspace || byte < 0) return false;
            ((unsigned char *)&kept[i])[at] = (unsigned char)byte;
        }
    }
    move_count = count;
    kept_waiting = 1;
    return true;
}

static void autosave(void)
{
    strid_t s;
    int number = shown.image && !drawing_shown ? picture_number : 0;
    moves_back();
    if (!quengle_place(&place) || !(s = autosave_stream(filemode_Write))) return;
    glk_put_buffer_stream(s, (char *)autosave_magic, 8);
    glk_put_char_stream(s, (unsigned char)current_part());
    glk_put_buffer_stream(s, (char *)&place, sizeof place);
    write_moves(s);
    glk_put_char_stream(s, number >> 8);
    glk_put_char_stream(s, number & 0xff);
    glk_put_char_stream(s, (unsigned char)drawing_shown);
    if (drawing_shown) {
        quengle_gint_pack(drawing);
        glk_put_buffer_stream(s, (char *)drawing, sizeof drawing);
    }
    glk_stream_close(s, NULL);
}

static void show_picture(int number);

/* the saved place, its part named into game_path and its picture shown; false if there's none or it doesn't fit */
static bool autosave_read(void)
{
    char magic[8];
    int part = 0, hi = 0, lo = 0, drawn = 0;
    strid_t s = autosave_stream(filemode_Read);
    bool ok;
    if (!s) return false;
    ok = glk_get_buffer_stream(s, magic, 8) == 8 && memcmp(magic, autosave_magic, 8) == 0
        && (part = glk_get_char_stream(s)) >= '1' && part <= '9'
        && glk_get_buffer_stream(s, (char *)&place, sizeof place) == sizeof place && place.gosubs < quengle_maxdepth
        && read_moves(s)
        && (hi = glk_get_char_stream(s)) >= 0 && (lo = glk_get_char_stream(s)) >= 0
        && (drawn = glk_get_char_stream(s)) >= 0
        && (!drawn || glk_get_buffer_stream(s, (char *)drawing, sizeof drawing) == sizeof drawing);
    glk_stream_close(s, NULL);
    if (!ok) {
        move_count = kept_waiting = 0;
        return false;
    }
    if (part != current_part()) game_path[strlen(game_path) - 5] = (char)part;
    if (hi << 8 | lo) show_picture(hi << 8 | lo);
    if (drawn) quengle_gint_unpack(drawing);
    return true;
}

/* the game's random seed, from the page's crypto.getRandomValues (emscripten's getentropy): fixed for runs that must
   repeat. the page's first 4 bytes are passed over: level 9 games' seeded runs (the walkthroughs, a player's chosen
   seed) were made with the seed in the next 2, where the earlier front end took it */
static uint16_t page_seed(void)
{
    uint32_t skipped;
    uint16_t seed = 0;
    if (fixed_seed) return fixed_seed;
    getentropy(&skipped, sizeof skipped);
    getentropy(&seed, sizeof seed);
    return seed;
}

/* ---- pictures */

/* a whole file beside the game, by its name */
static unsigned char *read_beside(const char *name, glui32 *size)
{
    const char *slash = strrchr(game_path, '/');
    size_t dir = slash ? (size_t)(slash - game_path + 1) : 0;
    char path[512];
    strid_t s;
    unsigned char *buf = NULL;
    glui32 len = 0, cap = 0, n;
    if (dir + strlen(name) >= sizeof path) return NULL;
    memcpy(path, game_path, dir);
    strcpy(path + dir, name);
    if (!(s = glkunix_stream_open_pathname(path, FALSE, 0))) return NULL;
    do {
        if (cap - len < 16384) {
            unsigned char *more = realloc(buf, cap + 65536);
            if (!more) { free(buf); glk_stream_close(s, NULL); return NULL; }
            buf = more;
            cap += 65536;
        }
        n = glk_get_buffer_stream(s, (char *)buf + len, cap - len);
        len += n;
    } while (n > 0);
    glk_stream_close(s, NULL);
    *size = len;
    return buf;
}

/* <the game's name>.pic beside it. one part's at a time */
bool quengle_gint_file(const uint8_t **start, const uint8_t **end)
{
    static unsigned char *file;
    const char *slash = strrchr(game_path, '/'), *name = slash ? slash + 1 : game_path, *dot = strrchr(name, '.');
    char wanted[256];
    glui32 size;
    snprintf(wanted, sizeof wanted, "%.*s.pic", (int)(dot ? dot - name : (long)strlen(name)), name);
    free(file);
    if (!(file = read_beside(wanted, &size))) return false;
    *start = file;
    *end = file + size;
    return true;
}

/* pc1: a plain picture. length, width, height (little-endian words), 16 ega colours (6 bits: rgbRGB), a zero byte,
   then two pixels a byte, the left one in the high nibble. row y starts at byte y * width / 2 (rounded down), at
   its high nibble: with an odd width, a row's last pixel and the next row's first share a byte */
static unsigned char *decode_pc1(const unsigned char *d, glui32 size, int *w, int *h, glui32 *palette)
{
    int width = d[2] | d[3] << 8, height = d[4] | d[5] << 8, i, x, y;
    unsigned char *pixels;
    if (width <= 0 || height <= 0 || 23 + ((glui32)width * height + 1) / 2 > size) return NULL;
    for (i = 0; i < 16; i++) {
        int v = d[6 + i];
        int r = ((v >> 2) & 1) * 2 + ((v >> 5) & 1), g = ((v >> 1) & 1) * 2 + ((v >> 4) & 1);
        int b = (v & 1) * 2 + ((v >> 3) & 1);
        palette[i] = (glui32)(r * 85) << 16 | (glui32)(g * 85) << 8 | (glui32)(b * 85);
    }
    if (!(pixels = malloc((size_t)width * height))) return NULL;
    for (y = 0; y < height; y++)
        for (x = 0; x < width; x++) {
            unsigned char b = d[23 + (y * width) / 2 + x / 2];
            pixels[y * width + x] = x % 2 ? b & 0x0f : b >> 4;
        }
    *w = width;
    *h = height;
    return pixels;
}

/* pc2: level 9's compressed pictures (lars nielsen's, decomp.s in level 9's sources). after the length and the type
   (ffff): 16 colours (0x0RGB, 3 bits a channel), width, height (big-endian), the first pixel; a 16 x 16 table of each
   colour's likeliest next ones, huffman code lengths (16) and decodings (256); then the data. each pixel is the
   previous one's next likeliest, by a huffman-coded rank (an escape, ff, brings a plain 4-bit one) */
static unsigned char *decode_pc2(const unsigned char *d, glui32 size, int *w, int *h, glui32 *palette)
{
    int width = d[36] << 8 | d[37], height = d[38] << 8 | d[39], i, k;
    const unsigned char *next = d + 42, *lengths = d + 298, *decodes = d + 314;
    glui32 pos = 570, buffer, shifts = 7;
    unsigned char last = d[40], *pixels;
#define GRAB() (pos < size ? d[pos++] : (pos++, 0))
#define SHIFT(n) for (k = 0; k < (n); k++) { buffer >>= 1; if (shifts-- == 0) { buffer |= (glui32)GRAB() << 8; shifts = 7; } }
    if (size < 570 || width <= 0 || height <= 0) return NULL;
    for (i = 0; i < 16; i++) {
        int v = d[4 + 2 * i] << 8 | d[5 + 2 * i];
        palette[i] = (glui32)((((v >> 8) & 7) * 255 + 3) / 7) << 16 | (glui32)((((v >> 4) & 7) * 255 + 3) / 7) << 8
                   | (glui32)(((v & 7) * 255 + 3) / 7);
    }
    if (!(pixels = malloc((size_t)width * height))) return NULL;
    buffer = GRAB();
    buffer |= (glui32)GRAB() << 8;
    for (i = 0; i < width * height; i++) {
        unsigned char rank = decodes[buffer & 0xff];
        if (rank == 0xff) {
            SHIFT(8);
            rank = buffer & 0x0f;
            SHIFT(4);
        } else {
            SHIFT(lengths[rank & 0x0f]);
        }
        last = next[(last & 0x0f) << 4 | (rank & 0x0f)];
        pixels[i] = last & 0x0f;
    }
#undef GRAB
#undef SHIFT
    *w = width;
    *h = height;
    return pixels;
}

/* pc1's length is its header and pixels exactly. (pc2's type word, ffff, isn't to be relied on: level 9's own
   decoder never looks at it, and some pictures have another) */
static int is_pc1(const unsigned char *d)
{
    glui32 width = d[2] | d[3] << 8, height = d[4] | d[5] << 8;
    return (glui32)(d[0] | d[1] << 8) == 23 + (width * height + 1) / 2;
}

/* st: an atari st's screen memory. 16 colours (0x0RGB, 3 bits a channel), two zero bytes and a row's bytes over two,
   the same for the rows, which bits of the last two words are used (a picture can be narrower than its rows); then
   groups of 16 pixels as four words, one bit plane each */
#define ST_HEADER 44

static int is_st(const unsigned char *d, glui32 size)
{
    glui32 words = d[34] << 8 | d[35], rows = d[38] << 8 | d[39];
    return size > ST_HEADER && !(d[32] | d[33] | d[36] | d[37]) && words && words % 4 == 0 && words <= 80 && rows
        && rows <= 200 && size >= ST_HEADER + words * 2 * rows;
}

static unsigned char *decode_st(const unsigned char *d, int *w, int *h, glui32 *palette)
{
    int words = d[34] << 8 | d[35], height = d[38] << 8 | d[39], full = words * 4, width = full, i, x, y;
    int last = d[42] << 8 | d[43];
    unsigned char *pixels;
    /* the last word's unused bits, at its end */
    for (i = 0; i < 15 && !(last >> i & 1); i++) width--;
    for (i = 0; i < 16; i++) {
        int v = d[2 * i] << 8 | d[2 * i + 1];
        palette[i] = (glui32)((((v >> 8) & 7) * 255 + 3) / 7) << 16 | (glui32)((((v >> 4) & 7) * 255 + 3) / 7) << 8
                   | (glui32)(((v & 7) * 255 + 3) / 7);
    }
    if (!(pixels = malloc((size_t)width * height))) return NULL;
    for (y = 0; y < height; y++)
        for (x = 0; x < width; x++) {
            const unsigned char *group = d + ST_HEADER + y * words * 2 + x / 16 * 8;
            int plane, colour = 0;
            for (plane = 0; plane < 4; plane++)
                colour |= (group[plane * 2 + x % 16 / 8] >> (7 - x % 8) & 1) << plane;
            pixels[y * width + x] = (unsigned char)colour;
        }
    *w = width;
    *h = height;
    return pixels;
}

static glui32 be16(const unsigned char *d) { return (glui32)d[0] << 8 | d[1]; }

/* a file's size when it may be padded to a disk's records */
static int is_size(glui32 size, glui32 wanted) { return size >= wanted && size < wanted + 512; }

/* mac: width and height (four bytes each), which bits of the last word are used, then a bit a pixel, 1 white */
#define MAC_HEADER 10

static int is_mac(const unsigned char *d, glui32 size)
{
    glui32 width = be16(d + 2), height = be16(d + 6);
    return !be16(d) && !be16(d + 4) && width && width <= 512 && height && height <= 342
        && is_size(size, MAC_HEADER + (width + 7) / 8 * height);
}

static unsigned char *decode_mac(const unsigned char *d, int *w, int *h, glui32 *palette)
{
    int width = (int)be16(d + 2), height = (int)be16(d + 6), row = (width + 7) / 8, x, y;
    unsigned char *pixels = malloc((size_t)width * height);
    if (!pixels) return NULL;
    palette[0] = 0;
    palette[1] = 0xffffff;
    for (y = 0; y < height; y++)
        for (x = 0; x < width; x++)
            pixels[y * width + x] = d[MAC_HEADER + y * row + x / 8] >> (7 - x % 8) & 1;
    *w = width;
    *h = height;
    return pixels;
}

/* amiga: 32 colours (0x0RGB, 4 bits a channel), width and height (four bytes each), then five bit planes, one after
   the other. a few widths aren't whole bytes: their rows stop at the last whole one */
#define AMIGA_HEADER 72
#define AMIGA_COLOURS 32
#define AMIGA_PLANES 5

static int is_amiga(const unsigned char *d, glui32 size)
{
    glui32 width, height, planes, i;
    if (size <= AMIGA_HEADER) return 0;
    for (i = 0; i < AMIGA_COLOURS; i++)
        if (d[2 * i] & 0xf0) return 0;
    width = be16(d + 66);
    height = be16(d + 70);
    planes = width / 8 * height * AMIGA_PLANES;
    /* some copies' files end early: drawn as far as they go */
    return !be16(d + 64) && !be16(d + 68) && width >= 8 && width <= 320 && height && height <= 256
        && size > AMIGA_HEADER + planes / 2 && size < AMIGA_HEADER + planes + 512;
}

static unsigned char *decode_amiga(const unsigned char *d, glui32 size, int *w, int *h, glui32 *palette)
{
    int row = (int)be16(d + 66) / 8, width = row * 8, height = (int)be16(d + 70), i, x, y, plane;
    unsigned char *pixels = calloc((size_t)width, height);
    if (!pixels) return NULL;
    for (i = 0; i < AMIGA_COLOURS; i++) {
        glui32 v = be16(d + 2 * i);
        palette[i] = (v >> 8 & 15) * 17 << 16 | (v >> 4 & 15) * 17 << 8 | (v & 15) * 17;
    }
    for (plane = 0; plane < AMIGA_PLANES; plane++)
        for (y = 0; y < height; y++)
            for (x = 0; x < width; x++) {
                glui32 at = AMIGA_HEADER + (plane * height + y) * row + x / 8;
                if (at < size) pixels[y * width + x] |= (d[at] >> (7 - x % 8) & 1) << plane;
            }
    *w = width;
    *h = height;
    return pixels;
}

/* c64: the 8-bit releases' pictures (on the spectrum's and the bbc's disks too), a commodore 64's multicolour screen:
   40 x 17 cells of 8 rows with four double-width pixels each, then a byte for each cell with two of its colours, then
   half a byte with the third; the last two bytes start with the background's */
#define C64_COLUMNS 40
#define C64_ROWS 17
#define C64_CELLS (C64_COLUMNS * C64_ROWS)
#define C64_SIZE (C64_CELLS * 8 + C64_CELLS + C64_CELLS / 2 + 2)

static unsigned char *decode_c64(const unsigned char *d, int *w, int *h, glui32 *palette)
{
    static const glui32 colours[16] = {
        0x000000, 0xffffff, 0x883932, 0x67b6bd, 0x8b3f96, 0x55a049, 0x40318d, 0xbfce72,
        0x8b5429, 0x574200, 0xb86962, 0x505050, 0x787878, 0x94e089, 0x7869c4, 0x9f9f9f
    };
    int width = C64_COLUMNS * 8, cell, row, x;
    unsigned char *pixels = malloc((size_t)width * C64_ROWS * 8);
    if (!pixels) return NULL;
    memcpy(palette, colours, sizeof colours);
    for (cell = 0; cell < C64_CELLS; cell++) {
        unsigned char two = d[C64_CELLS * 8 + cell], third = d[C64_CELLS * 9 + cell / 2];
        unsigned char in[4];
        in[0] = d[C64_SIZE - 2] & 0x0f;
        in[1] = two >> 4;
        in[2] = two & 0x0f;
        in[3] = cell % 2 ? third & 0x0f : third >> 4;
        for (row = 0; row < 8; row++) {
            unsigned char *to = pixels + (cell / C64_COLUMNS * 8 + row) * width + cell % C64_COLUMNS * 8;
            for (x = 0; x < 8; x++) to[x] = in[d[cell * 8 + row] >> (6 - x / 2 * 2) & 3];
        }
    }
    *w = width;
    *h = C64_ROWS * 8;
    return pixels;
}

/* pc2's header holds up: 16 colours of 3 bits a channel, a size that fits the screen, a first pixel */
static int is_pc2(const unsigned char *d, glui32 size)
{
    int width, height, i;
    if (size < 570) return 0;
    for (i = 0; i < 16; i++)
        if ((d[4 + 2 * i] & 0xf8) | (d[5 + 2 * i] & 0x88)) return 0;
    width = d[36] << 8 | d[37];
    height = d[38] << 8 | d[39];
    return width > 0 && width <= 320 && height > 0 && height <= 200 && d[40] < 16;
}

/* the 128 bytes a spectrum +3 or an amstrad puts before a file, if they're still there: the +3's by its name, the
   amstrad's by the sum of its first 67 */
static glui32 disk_header(const unsigned char *d, glui32 size)
{
    glui32 sum = 0, i;
    if (size <= 128) return 0;
    if (!memcmp(d, "PLUS3DOS", 8)) return 128;
    for (i = 0; i < 67; i++) sum += d[i];
    return sum && sum == ((glui32)d[67] | (glui32)d[68] << 8) ? 128 : 0;
}

/* where a c64 file's picture starts: after a disk's header, or the address it loads at. whole, or padded to the disk's
   blocks (up to 1K). -1: another size */
static int c64_start(const unsigned char *d, glui32 size)
{
    glui32 header = disk_header(d, size);
    if (size == C64_SIZE + 2) return 2;
    return size >= header + C64_SIZE && size < header + C64_SIZE + 1024 ? (int)header : -1;
}

/* the machines' own names for picture n: pc; st, amiga and mac; squeezed st; bbc; c64 */
static unsigned char *read_picture(int number, glui32 *size)
{
    static const char *const names[] = { "%d.PIC", "%d", "%d.SQU", "P.Pic%d", "PIC%d" };
    char name[24];
    unsigned char *d;
    size_t i;
    for (i = 0; i < sizeof names / sizeof *names; i++) {
        snprintf(name, sizeof name, names[i], number);
        if ((d = read_beside(name, size))) return d;
    }
    /* the +3's: all but the first in one file, in order */
    if (number >= 2 && (d = read_beside("ALLPICS.PIC", size))) {
        glui32 start = disk_header(d, *size) + (glui32)(number - 2) * C64_SIZE;
        if (*size >= start + C64_SIZE) {
            memmove(d, d + start, C64_SIZE);
            *size = C64_SIZE;
            return d;
        }
        free(d);
    }
    return NULL;
}

static unsigned char *decode_picture(const unsigned char *d, glui32 size, int *w, int *h, glui32 *palette)
{
    int start;
    if (size <= 40) return NULL;
    if (is_pc1(d)) return decode_pc1(d, size, w, h, palette);
    if (is_mac(d, size)) return decode_mac(d, w, h, palette);
    if (is_amiga(d, size)) return decode_amiga(d, size, w, h, palette);
    if (is_st(d, size)) return decode_st(d, w, h, palette);
    if (is_pc2(d, size)) return decode_pc2(d, size, w, h, palette);
    /* nothing but its size to know it by, and a pc picture can have that too */
    return (start = c64_start(d, size)) >= 0 ? decode_c64(d + start, w, h, palette) : NULL;
}

static void show_picture(int number)
{
    glui32 size, palette[AMIGA_COLOURS] = { 0 };
    unsigned char *d, *pixels;
    int w = 0, h = 0;
    if (!glk_gestalt(gestalt_Graphics, 0)) return;
    if (!(d = read_picture(number, &size))) return;
    pixels = decode_picture(d, size, &w, &h, palette);
    free(d);
    if (!pixels) return;
    picture_number = number;
    drawing_shown = 0;
    quengle_picture_show(&shown, main_window, quengle_picture_image(pixels, w, h, palette, AMIGA_COLOURS), (glui32)w,
                         (glui32)h);
    free(pixels);
}

/* ---- line input */

/* "x" alone as the first word means examine here, as players expect: the games match it to xyzzy */
static void expand_x(char *line)
{
    char *p = line;
    while (*p == ' ') p++;
    if ((p[0] == 'x' || p[0] == 'X') && (p[1] == 0 || p[1] == ' ')) {
        char rest[480];
        snprintf(rest, sizeof rest, "examine%s", p + 1);
        strcpy(p, rest);
    }
}

static void input_line(char *buffer)
{
    /* room for "examine" after the longest line (the game's own buffer takes 500) */
    static char line[512];
    event_t ev;
    show_drawing();
    autosave();
    glk_request_line_event(main_window, line, 240, 0);
    do {
        glk_select(&ev);
        if (ev.type == evtype_Arrange) quengle_picture_redraw(&shown);
    } while (ev.type != evtype_LineInput);
    line[ev.val1] = 0;
    expand_x(line);
    strcpy(buffer, line);
}

/* ---- files */

/* the name in a file control block: inline, a pointer (0x80 then the pointer), or none (ask) */
static char *fcb_name(struct _fcb *fcb)
{
    char *f = fcb->filename;
    if (*f & 0x80) {
        char *name;
        memcpy(&name, f + 1, sizeof name);
        return name;
    }
    return f;
}

static strid_t fcb_stream(struct _fcb *fcb, glui32 mode)
{
    char *name = fcb_name(fcb);
    frefid_t fref;
    strid_t s;
    if (*name) return mode == filemode_Read ? glkunix_stream_open_pathname(name, FALSE, 0) : NULL;
    fref = glk_fileref_create_by_prompt(fileusage_SavedGame | fileusage_BinaryMode, mode, 0);
    if (!fref) return NULL;
    s = mode == filemode_Write || glk_fileref_does_file_exist(fref) ? glk_stream_open_file(fref, mode, 0) : NULL;
    glk_fileref_destroy(fref);
    return s;
}

/* a saved game: the variables and lists as a level 9 save has them (v3 / v4), as they are or in a save of the level9
   interpreter (quengle's before this one): sixteen bytes first, "109L" and the like, then the 256 variables, 2K of
   lists, and what that interpreter adds. true: into workspace-shaped memory */
#define LEVEL9_SAVE_SIZE 4880

static bool saved_workspace(const unsigned char *d, glui32 size, struct _workspace *to)
{
    if (size == LEVEL9_SAVE_SIZE && memcmp(d, "109L", 4) == 0 && (d[8] | d[9] << 8) == listareasize) d += 16;
    else if (size != sizeof *to) return false;
    memcpy(to, d, sizeof *to);
    return true;
}

static const char not_a_save[] = "That isn't a saved game of this interpreter.\n";

/* ---- v2 games (int2.c): the whole state is at hand at each input, so a continue goes straight back to it */

static const char autosave2_magic[8] = "QL9V2PLC";
static const char save2_magic[8] = "QL9V2SAV";

static void autosave2(void)
{
    strid_t s = autosave_stream(filemode_Write);
    if (!s) return;
    glk_put_buffer_stream(s, (char *)autosave2_magic, 8);
    glk_put_buffer_stream(s, (char *)&v2_state, sizeof v2_state);
    glk_put_char_stream(s, textmode);
    glk_put_char_stream(s, (unsigned char)drawing_shown);
    if (drawing_shown) {
        quengle_gint_pack(drawing);
        glk_put_buffer_stream(s, (char *)drawing, sizeof drawing);
    }
    glk_stream_close(s, NULL);
}

static bool autosave2_read(void)
{
    static v2_state_t state;
    char magic[8];
    int mode, drawn;
    bool ok = false;
    strid_t s = autosave_stream(filemode_Read);
    if (!s) return false;
    if (glk_get_buffer_stream(s, magic, 8) == 8 && memcmp(magic, autosave2_magic, 8) == 0
        && glk_get_buffer_stream(s, (char *)&state, sizeof state) == sizeof state && state.depth <= V2_STACK
        && (mode = glk_get_char_stream(s)) >= 0 && (drawn = glk_get_char_stream(s)) >= 0
        && (!drawn || glk_get_buffer_stream(s, (char *)drawing, sizeof drawing) == sizeof drawing)) {
        v2_state = state;
        textmode = (uint8_t)mode;
        if (drawn) quengle_gint_unpack(drawing);
        ok = true;
    }
    glk_stream_close(s, NULL);
    return ok;
}

void v2_input(char *line, size_t size)
{
    static char typed[512];
    event_t ev;
    show_drawing();
    autosave2();
    glk_request_line_event(main_window, typed, 240, 0);
    do {
        glk_select(&ev);
        if (ev.type == evtype_Arrange) quengle_picture_redraw(&shown);
    } while (ev.type != evtype_LineInput);
    /* a copy with room for "examine" */
    typed[ev.val1] = 0;
    expand_x(typed);
    snprintf(line, size, "%s", typed);
}

void v2_print(char c)
{
    put_char(c);
}

void v2_textmode(void)
{
    driver(settextdcode, NULL);
}

static strid_t save2_stream(glui32 mode)
{
    frefid_t fref = glk_fileref_create_by_prompt(fileusage_SavedGame | fileusage_BinaryMode, mode, 0);
    strid_t s = NULL;
    if (!fref) return NULL;
    if (mode == filemode_Write || glk_fileref_does_file_exist(fref)) s = glk_stream_open_file(fref, mode, 0);
    glk_fileref_destroy(fref);
    return s;
}

/* the variables and lists, as the original's */
void v2_save(void)
{
    strid_t s = save2_stream(filemode_Write);
    if (!s) return;
    glk_put_buffer_stream(s, (char *)save2_magic, 8);
    glk_put_buffer_stream(s, (char *)v2_state.memory, sizeof v2_state.memory);
    glk_stream_close(s, NULL);
}

bool v2_restore(void)
{
    static unsigned char d[LEVEL9_SAVE_SIZE + 1];
    struct _workspace old;
    glui32 size;
    strid_t s = save2_stream(filemode_Read);
    if (!s) return false;
    size = glk_get_buffer_stream(s, (char *)d, sizeof d);
    glk_stream_close(s, NULL);
    if (size == 8 + sizeof v2_state.memory && memcmp(d, save2_magic, 8) == 0) {
        memcpy(v2_state.memory, d + 8, sizeof v2_state.memory);
        return true;
    }
    if (size == LEVEL9_SAVE_SIZE && saved_workspace(d, size, &old)) {
        /* its variables count from 0 */
        memcpy(v2_state.memory, old.vartable + 1, V2_LISTS);
        memcpy(v2_state.memory + V2_LISTS, old.vartable + 256, listareasize);
        return true;
    }
    prs(not_a_save);
    return false;
}

/* whether the game is a v2 one, and then its whole run */
static bool run_v2(void)
{
    static uint8_t data[0x30000];
    strid_t s = glkunix_stream_open_pathname(game_path, FALSE, 0);
    glui32 n;
    if (!s) return false;
    n = glk_get_buffer_stream(s, (char *)data, sizeof data);
    glk_stream_close(s, NULL);
    if (!v2_load(data, n)) return false;
    quengle_gint_screen.height = 128;
    if (autosave2_read()) {
        v2_run(true);
    } else {
        v2_state.seed = page_seed();
        v2_run(false);
    }
    show_drawing();
    return true;
}

static void load_file(struct _fcb *fcb)
{
    strid_t s = fcb_stream(fcb, filemode_Read);
    glui32 n;
    if (!*fcb_name(fcb)) {
        /* a saved game. none picked, or not one: the game goes on where it was (a failure would restart it) */
        static unsigned char d[LEVEL9_SAVE_SIZE + 1];
        if (s) {
            n = glk_get_buffer_stream(s, (char *)d, sizeof d);
            glk_stream_close(s, NULL);
            if (!saved_workspace(d, n, fcb->start)) prs(not_a_save);
        }
        *(char *)fcb = 0;
        return;
    }
    if (!s) {
        prs("Can't find file on disk.\n");
        *(char *)fcb = 1;
        return;
    }
    /* a later part: its text a paragraph of its own, not run on from the last one's "press ENTER." */
    static bool part_loaded;
    if (part_loaded) prs("\n\n");
    part_loaded = true;
    n = glk_get_buffer_stream(s, fcb->start, 0x30000);
    glk_stream_close(s, NULL);
    fcb->end = (uint8_t *)fcb->start + n;
    *(char *)fcb = 0;
}

static void save_file(struct _fcb *fcb)
{
    strid_t s = fcb_stream(fcb, filemode_Write);
    if (!s) {
        *(char *)fcb = 1;
        return;
    }
    glk_put_buffer_stream(s, fcb->start, (glui32)((uint8_t *)fcb->end - (uint8_t *)fcb->start));
    glk_stream_close(s, NULL);
    *(char *)fcb = 0;
}

/* ---- the driver */

static bool initram(void **buffer)
{
    if ((uint8_t *)buffer[2] + ((uint8_t *)buffer[1] - (uint8_t *)buffer[0]) > (uint8_t *)endmemory - autorunsize) {
        *(uint8_t *)buffer = 0xff;
        return false;
    }
    return true;
}

static void calcchecksum(struct _fcb *area)
{
    int length = (int)((uint8_t *)area->end - (uint8_t *)area->start) + 1;
    uint8_t sum = 0, *p = area->start;
    while (length-- > 0) sum += *p++;
    *(uint8_t *)area = sum;
}

void returntogem()
{
    glk_exit();
}

static void closedown(void)
{
    char c;
    prs("\nDo you really want to leave the game? ");
    do c = (char)toupper(osrdch()); while (c != 'Y' && c != 'N');
    if (c == 'Y') returntogem();
}

void driver(int code, void *buffer)
{
    switch (code) {
    case checksumdcode:
        calcchecksum(buffer);
        break;
    case oswrchdcode:
        put_char(*(char *)buffer);
        break;
    case osrdchdcode:
        /* a poll: a key if one's pressed now. polled again and again with nothing printed, the game waits for one (a
           menu): a place to continue at */
        if (++idle_polls == WAIT_POLLS) {
            show_drawing();
            autosave();
        }
        *(char *)buffer = get_key(POLL_MS);
        break;
    case inputlinedcode:
        input_line(buffer);
        break;
    case savedcode:
        save_file(buffer);
        break;
    case loaddcode:
        load_file(buffer);
        break;
    case returntoosdcode:
        closedown();
        break;
    case randomnumberdcode: {
        /* from the page's crypto.getRandomValues (emscripten's getentropy): seeded for runs that must repeat */
        uint16_t r = fixed_seed;
        if (!r) getentropy(&r, sizeof r);
        *(uint16_t *)buffer = r ? r : 1;
        break;
    }
    case getclockdcode: {
        glktimeval_t t;
        /* some games take randomness from the clock (adrian mole's diary): stopped in a seeded test run */
        if (fixed_seed) {
            *(uint32_t *)buffer = 0;
            break;
        }
        glk_current_time(&t);
        *(uint32_t *)buffer = (uint32_t)(t.low_sec * 50 + t.microsec / 20000);
        break;
    }
    case ramsavedcode: {
        void **b = buffer;
        if (initram(b)) {
            moves_back();
            memcpy(b[2], b[0], (uint8_t *)b[1] - (uint8_t *)b[0]);
            move_kept((int)((struct _workspace *)b[2] - move_slot(0)));
            *(uint8_t *)buffer = 0;
        }
        break;
    }
    case ramloaddcode: {
        void **b = buffer;
        if (initram(b)) {
            moves_back();
            memcpy(b[0], b[2], (uint8_t *)b[1] - (uint8_t *)b[0]);
            *(uint8_t *)buffer = 0;
        }
        break;
    }
    case lenslokdisplaydcode: {
        char *b = buffer;
        prs("\nThe code is: [%c%c]\n", b[0], b[1]);
        break;
    }
    case displayhirescode: {
        /* the picture's number (big-endian), then where on the original's screen: shown at once */
        unsigned char *b = buffer;
        show_picture(b[0] << 8 | b[1]);
        break;
    }
    case settextdcode:
        /* pictures off (the words command) */
        quengle_picture_close(&shown);
        drawing_shown = 0;
        quengle_gint_screen.changed = false;
        break;
    case testhirescode:
        *(uint16_t *)buffer = 0; /* the picture's done */
        break;
    default:
        /* init and the like: nothing to do here. (line drawings come through gint.h, not as driver calls) */
        break;
    }
}

/* the terminal's, unused here */
void set_input_mode(bool flush_input) { (void)flush_input; }
void reset_input_mode() {}
bool output_terminal() { return false; }
void autoruninit(char *logfilename) { (void)logfilename; }
int readdecimal(char **s) { return (int)strtol(*s, s, 10); }

void glk_main(void)
{
    main_window = glk_window_open(0, 0, 0, wintype_TextBuffer, 0);
    if (!main_window || !game_path) return;
    glk_set_window(main_window);
    if (run_v2()) return;
    quengle_nowrap = true;
    gamedatafilename = game_path;
    if (autosave_read()) quengle_resume(&place);
    {
        uint16_t r = page_seed();
        setrandomseed = r ? r : 1;
    }
    intstart();
}
