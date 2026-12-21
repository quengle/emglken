/* quengle: a glk driver for level 9's own interpreter (dlevel9/: int.c, stint.c, pcint.c, a c translation of level 9
   computing's 68000 a-code interpreter, apache 2.0, from github.com/MikeTheTechie/Level9-Public l9dev). it stands in
   for l9dev's terminal driver.c: the interpreter calls driver(code, buffer) for its input and output. v3 and v4 game
   data (gamedat1.dat …), text only for now.
   autosave and continue: the game's workspace (its variables and lists, all a level 9 save holds) at the game's main
   input, the first line it asks for in a session. a continue runs the game quietly to that input, then puts the
   workspace back. undo is the games' own (oops: ram save and ram restore, kept here in memory) */

#include <stdarg.h>
#include <stddef.h>
#include <sys/random.h>

#include "glk.h"
#include "glkstart.h"
#include "int.h"

/* the interpreter's memory (l9dev's compramsize); its ram saves (oops) sit at the end, below autorunsize */
#define autorunsize 32000
/* a key poll waits this long for a key, as level 9's own did (1/50 s): long walks (go to) can be stopped */
#define POLL_MS 20

static const char *autosave_path = "/autosave/dlevel9.sav";
static const char autosave_magic[8] = "QDL9SAV1";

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

/* the main input: where the first line was asked for (pc into the a-code, gosub depth) */
static int main_known;
static long main_pc;
static int main_depth;
/* a continue: quiet until the main input, then the saved workspace */
static int continuing;
static struct _workspace saved_workspace;
static uint16_t saved_seed;
/* the part the main input was found in: a new part (chainprog) has its own */
static char main_part;

glkunix_argumentlist_t glkunix_arguments[] = {
    { "", glkunix_arg_ValueFollows, "filename: the game's data (gamedat1.dat …)" },
    { NULL, glkunix_arg_End, NULL }
};

int glkunix_startup_code(glkunix_startup_t *data)
{
    if (data->argc < 2) return FALSE;
    /* chainprog writes the next part's number into the name: a copy of our own */
    game_path = strdup(data->argv[1]);
    return game_path != NULL;
}

/* ---- output */

static void put_char(char c)
{
    if (continuing) return;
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

/* ---- keys */

/* a key, waiting at most ms (0: as long as it takes); 0 when none came */
static char get_key(glui32 ms)
{
    event_t ev;
    if (continuing) return ' ';
    glk_request_char_event(main_window);
    if (ms) glk_request_timer_events(ms);
    for (;;) {
        glk_select(&ev);
        if (ev.type == evtype_CharInput) break;
        if (ev.type == evtype_Timer) {
            glk_request_timer_events(0);
            glk_cancel_char_event(main_window);
            return 0;
        }
    }
    if (ms) glk_request_timer_events(0);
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

/* the part the game is on: the digit before ".dat" in the name chainprog patches */
static char current_part(void)
{
    size_t n = strlen(game_path);
    return n >= 5 ? game_path[n - 5] : '1';
}

static void autosave(void)
{
    strid_t s = autosave_stream(filemode_Write);
    char part = current_part();
    if (!s) return;
    glk_put_buffer_stream(s, (char *)autosave_magic, 8);
    glk_put_char_stream(s, (unsigned char)part);
    glk_put_char_stream(s, randomseed >> 8);
    glk_put_char_stream(s, randomseed & 0xff);
    glk_put_buffer_stream(s, (char *)&workspace, sizeof workspace);
    glk_stream_close(s, NULL);
}

/* the saved workspace, and its part named into game_path; 0 if there's none or it doesn't fit */
static int autosave_read(void)
{
    char magic[8];
    int ok = 0, part, hi, lo;
    strid_t s = autosave_stream(filemode_Read);
    if (!s) return 0;
    if (glk_get_buffer_stream(s, magic, 8) == 8 && memcmp(magic, autosave_magic, 8) == 0
        && (part = glk_get_char_stream(s)) >= '1' && part <= '9' && (hi = glk_get_char_stream(s)) >= 0
        && (lo = glk_get_char_stream(s)) >= 0
        && glk_get_buffer_stream(s, (char *)&saved_workspace, sizeof saved_workspace) == sizeof saved_workspace) {
        size_t n = strlen(game_path);
        if (n >= 5) game_path[n - 5] = (char)part;
        saved_seed = (uint16_t)(hi << 8 | lo);
        ok = 1;
    }
    glk_stream_close(s, NULL);
    return ok;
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
    static char line[256];
    event_t ev;
    long here = pc - acodeptr;

    if (!main_known || main_part != current_part()) {
        main_known = 1;
        main_part = current_part();
        main_pc = here;
        main_depth = quengle_depth;
    }
    if (here == main_pc && quengle_depth == main_depth) {
        if (continuing) {
            /* back where the autosave was taken: the player's place */
            memcpy(&workspace, &saved_workspace, sizeof workspace);
            randomseed = saved_seed;
            continuing = 0;
        }
        autosave();
    }

    glk_request_line_event(main_window, line, sizeof line - 1, 0);
    do glk_select(&ev); while (ev.type != evtype_LineInput);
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

static void load_file(struct _fcb *fcb)
{
    strid_t s = fcb_stream(fcb, filemode_Read);
    glui32 n;
    if (!s) {
        if (*fcb_name(fcb)) prs("Can't find file on disk.\n");
        *(char *)fcb = 1;
        return;
    }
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
        /* a poll: a key if one's pressed now */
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
        uint16_t r = 0;
        getentropy(&r, sizeof r);
        *(uint16_t *)buffer = r ? r : 1;
        break;
    }
    case getclockdcode: {
        glktimeval_t t;
        glk_current_time(&t);
        *(uint32_t *)buffer = (uint32_t)(t.low_sec * 50 + t.microsec / 20000);
        break;
    }
    case ramsavedcode: {
        void **b = buffer;
        if (initram(b)) {
            memcpy(b[2], b[0], (uint8_t *)b[1] - (uint8_t *)b[0]);
            *(uint8_t *)buffer = 0;
        }
        break;
    }
    case ramloaddcode: {
        void **b = buffer;
        if (initram(b)) {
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
    case testhirescode:
        *(uint16_t *)buffer = 0; /* no picture shown */
        break;
    default:
        /* init, text mode, the picture calls (clg, line, fill, colours): pictures come later */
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
    quengle_nowrap = true;
    gamedatafilename = game_path;
    continuing = autosave_read();
    {
        uint16_t r = 0;
        getentropy(&r, sizeof r);
        setrandomseed = r ? r : 1;
    }
    intstart();
}
