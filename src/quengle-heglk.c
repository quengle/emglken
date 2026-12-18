/* quengle: heglk.c with pictures (also in hugo windows, as overlays) and sound. emglken compiles heglk.c's media stubs; gargoyle's hemedia.c writes each
   resource to a PIC<n>/SND<n> file for glk to find, which remglk-rs can't. here the bytes go straight to remglk-rs
   (quengle_add_image/quengle_add_sound, see remglk.patch), which hands them to the display. compiled in place of
   heglk.c, which it includes, since that keeps mainwin/currentwin static */

#define GRAPHICS_SUPPORTED
#define SOUND_SUPPORTED
/* wrapped below: clearing also clears overlay pictures */
#define hugo_clearfullscreen heglk_clearfullscreen
#define hugo_clearwindow heglk_clearwindow
#define hugo_settextwindow heglk_settextwindow
/* wrapped below: the colors go to glk too */
#define hugo_settextcolor heglk_settextcolor
#define hugo_setbackcolor heglk_setbackcolor
/* wrapped below: the command in the game's input color */
#define hugo_getline heglk_getline
#define heglk_get_linelength heglk_get_linelength_orig
#define heglk_get_screenheight heglk_get_screenheight_orig
/* text in floating windows (see quengle_print below) */
#define hugo_print heglk_print
#define hugo_settextpos heglk_settextpos
/* heglk's video stubs (engine 3.x, i.e. without COMPILE_V25): replaced below */
#define hugo_hasvideo heglk_hasvideo
#define hugo_playvideo heglk_playvideo
#define hugo_stopvideo heglk_stopvideo
/* heglk's event waits: a music track's end is noted on its way past (quengle_glk_select). glk.h first, so its
   own glk_select keeps its name */
#include "glk.h"
#define glk_select quengle_glk_select
static void quengle_glk_select(event_t *ev);
#include "heglk.c"
#undef glk_select
#include "glkstart.h"
#undef hugo_hasvideo
#undef hugo_playvideo
#undef hugo_stopvideo
#undef heglk_get_linelength
#undef heglk_get_screenheight
#undef hugo_print
#undef hugo_settextpos
#undef hugo_clearfullscreen
#undef hugo_clearwindow
#undef hugo_settextwindow
#undef hugo_settextcolor
#undef hugo_setbackcolor
#undef hugo_getline

glui32 quengle_add_image(const unsigned char *buf, glui32 len);
glui32 quengle_add_sound(const unsigned char *buf, glui32 len);
void quengle_overlay(glui32 op, glui32 id, glui32 left, glui32 top, glui32 right, glui32 bottom);
void quengle_video_data(glui32 id, const unsigned char *buf, glui32 len);
void quengle_overlay_text(glui32 left, glui32 top, glui32 right, glui32 bottom, glui32 cols, glui32 rows,
	glui32 col, glui32 row, glui32 fg, glui32 bg, glui32 font, const char *text, glui32 len);
glui32 quengle_video_busy(void);

/* pictures in a hugo `window` (title screens: logos, mugshots side by side) have no glk equivalent: glk windows
   tile, they can't sit anywhere. the display lays these over the game instead, at the window's place as a fraction
   (0-10000) of the screen size the game last read (display.screenwidth/height), which its layout maths is based
   on: across, of its width; down, of the rows below the status window (yfraction), which keeps its own height in
   pixels however tall the screen is. a clear removes them */
#define OVERLAY_CLEAR 0
#define OVERLAY_PICTURE 1
#define OVERLAY_CLEAR_RECT 2
/* the main text area. after window blocks the engine narrows it (below a room picture under the status line;
   beside a portrait column), which glk can't express: the display moves the main window there instead */
#define OVERLAY_MAIN 3
/* a video in the window (Future Boy!: cinepak avi). id packs the clip (low 16 bits), loop (bit 16) and volume
   0-100 (bits 17-23). VIDEO_STOP ends any */
#define OVERLAY_VIDEO 4
#define OVERLAY_VIDEO_STOP 5
/* a picture in a window over the main text (blank lines printed for it first: Future Boy!'s chapter headings):
   it belongs to the text and scrolls with it. a marker character goes into mainwin where it was drawn */
#define OVERLAY_TEXT_PICTURE 7
/* the color a command is typed in: id = hugo color + 1, 0 for the theme's. glk has no color for the line input
   field itself, only for the text echoed once it's sent */
#define OVERLAY_INPUT_COLOR 8
#define TEXT_PICTURE_MARK 0x2063
/* window clears carry a color: id = hugo color + 1 when the window's background differs from the main window's
   (Cryptozookeeper's purple panel), else 0 (transparent: the theme shows through) */

/* the screen size the game last read (see heglk_get_linelength below) */
static int seen_width = 80, seen_height = 25;
/* the status window's rows in that reading */
static int seen_status = 0;
static glui32 fraction(int pos, int size);
static glui32 yfraction(int row);
static void quengle_keep_sound(void);
static void quengle_resume_sound(void);
static glui32 main_rect[4] = { 0, 0, 10000, 10000 };
/* first row of the last main text area with room in it (a window block parks the main area off screen for its
   duration): pictures in windows below it are drawn over the text */
static int text_top = 1;
/* line ends printed to mainwin since its last text: a game makes room for a picture in the text that way */
static int blank_lines = 0;

/* the current hugo window, in characters, 1-based inclusive. kept here because heglk drops floating windows
   before it updates physical_window* */
static int window_left = 1, window_top = 1, window_right = 0x7fff, window_bottom = 0x7fff;

/* our cursor in a floating window, 1-based. heglk drops text there (glk can't place such a window) */
static int float_col = 1, float_row = 1;

/* heglk keeps hugo's colors to itself. they go to glk as gargoyle's colors, for the text and, on a clear, the
   window: hugo's 16 as hugor shows them (as hugo.js's overlays), its defaults (16-19, the player's) the theme's */
static const glui32 hugo_rgb[16] = {
	0x000000, 0x000080, 0x008000, 0x008080, 0x800000, 0x800080, 0x808000, 0xc0c0c0,
	0x808080, 0x0000ff, 0x00ff00, 0x00ffff, 0xff0000, 0xff00ff, 0xffff00, 0xffffff };
static int glk_fg = 16, glk_bg = 17;

static glui32 hugo_zcolor(int c)
{
	/* 20: the foreground's */
	if (c == 20) c = glk_fg;
	return c >= 0 && c < 16 ? hugo_rgb[c] : zcolor_Default;
}

static void quengle_colors(void)
{
	if (currentwin)
		garglk_set_zcolors_stream(glk_window_get_stream(currentwin), hugo_zcolor(glk_fg), hugo_zcolor(glk_bg));
}

void hugo_settextcolor(int c)
{
	heglk_settextcolor(c);
	glk_fg = c;
	quengle_colors();
}

void hugo_setbackcolor(int c)
{
	heglk_setbackcolor(c);
	glk_bg = c;
	quengle_colors();
}

/* heglk prints the prompt and takes the line in the text color: the line in the input color (the third of hugo's
   color; the engine sets it to the text color when unset) */
/* the game's colors beside the autosave (herun.c's): a continue doesn't run init, where games set them
   (Cryptozookeeper's light gray on black), so it printed in the defaults below the replayed text, on the theme's
   page. fcolor, bgcolor, icolor, default_bgcolor */
static const char *quengle_colors_path = "/autosave/hugo-colors";

/* the status window as last printed, beside the autosave too: a continue opens it again with these rows, as the
   game would draw it at its next turn. its height and width, then a character and its colors per cell */
static const char *quengle_status_path = "/autosave/hugo-status";
#define STATUS_ROWS 8
#define STATUS_COLS 255
struct status_cell { char ch, fg, bg; };
static struct status_cell status_cells[STATUS_ROWS][STATUS_COLS];
static int status_col = 1, status_row = 1;
/* the last print ended a line with \r: a \n right after it is the same line end (heglk prints one) */
static int status_after_cr = false;

static void status_clear(void)
{
	for (int r = 0; r < STATUS_ROWS; r++)
		for (int c = 0; c < STATUS_COLS; c++)
			status_cells[r][c] = (struct status_cell){ ' ', (char)glk_fg, (char)glk_bg };
	status_col = status_row = 1;
	status_after_cr = false;
}

/* what the game prints in the status window, cell by cell as the grid takes it */
static void status_print(const char *a)
{
	glui32 cols = 0;
	glk_window_get_size(secondwin, &cols, NULL);
	for (; *a; a++)
	{
		if (*a == '\n' && status_after_cr)
		{
			status_after_cr = false;
			continue;
		}
		status_after_cr = *a == '\r';
		if (*a == '\n' || *a == '\r')
		{
			status_col = 1;
			status_row++;
			continue;
		}
		if ((glui32)status_col > cols)
		{
			status_col = 1;
			status_row++;
		}
		if (status_row >= 1 && status_row <= STATUS_ROWS && status_col >= 1 && status_col <= STATUS_COLS)
			status_cells[status_row - 1][status_col - 1] = (struct status_cell){ *a, (char)glk_fg, (char)glk_bg };
		status_col++;
	}
}

static strid_t quengle_beside_stream(const char *path, glui32 mode)
{
	frefid_t fref = glkunix_fileref_create_by_name_uncleaned(fileusage_Data | fileusage_BinaryMode,
		(char *)path, 0);
	strid_t s = NULL;
	if (!fref) return NULL;
	if (mode == filemode_Write || glk_fileref_does_file_exist(fref))
		s = glk_stream_open_file(fref, mode, 0);
	glk_fileref_destroy(fref);
	return s;
}

/* a restart (herun.c): the screen as a fresh start has it, without the status window, which the game opens again
   at its first turn. heglk's clear leaves the window up, and its last line showed over the title */
void quengle_restarting(void)
{
	if (secondwin)
	{
		if (currentwin == secondwin) glk_set_window(currentwin = mainwin);
		glk_window_close(secondwin, NULL);
		secondwin = NULL;
	}
	status_clear();
}

/* the game continued from its autosave (herun.c), before its first input */
void quengle_resumed(void)
{
	strid_t s;
	char c[4];

	/* the host put the layer back as the autosave had it, its main area too, over the screen this run set up
	   before loading: the next main area the game sets is sent whatever this run took it for (a restart's whole
	   screen went unsent, its title drawn in the old area) */
	memset(main_rect, 0xff, sizeof main_rect);

	if ((s = quengle_beside_stream(quengle_colors_path, filemode_Read)) != NULL)
	{
		if (glk_get_buffer_stream(s, c, 4) == 4)
		{
			fcolor = c[0];
			bgcolor = c[1];
			icolor = c[2];
			default_bgcolor = c[3];
			/* the main window cleared in the game's background, as its init did (the host puts the replayed
			   text back after a clear before the first command), then the current colors */
			hugo_settextcolor(fcolor);
			hugo_setbackcolor(default_bgcolor);
			glk_window_clear(mainwin);
			mainwin_bgcolor = glk_bgcolor;
			hugo_setbackcolor(bgcolor);
		}
		glk_stream_close(s, NULL);
	}

	/* the status window again, opened as heglk opens it (hugo_settextwindow), with its rows */
	if (!secondwin && (s = quengle_beside_stream(quengle_status_path, filemode_Read)) != NULL)
	{
		unsigned char size[2];
		if (glk_get_buffer_stream(s, (char *)size, 2) == 2 && size[0] > 0 && size[0] <= STATUS_ROWS && size[1] > 0)
		{
			glui32 rows = size[0], cols = size[1];
			for (glui32 r = 0; r < rows; r++)
				for (glui32 c = 0; c < cols; c++)
					if (glk_get_buffer_stream(s, (char *)&status_cells[r][c], 3) != 3) rows = 0;
			if (rows)
			{
				glk_stylehint_set(wintype_TextGrid, style_Normal, stylehint_ReverseColor, 1);
				glk_stylehint_set(wintype_TextGrid, style_Subheader, stylehint_ReverseColor, 1);
				glk_stylehint_set(wintype_TextGrid, style_Emphasized, stylehint_ReverseColor, 1);
				secondwin = glk_window_open(mainwin, winmethod_Above | winmethod_Fixed, rows, wintype_TextGrid, 0);
			}
			if (secondwin)
			{
				strid_t out = glk_window_get_stream(secondwin);
				/* cleared in the bar's color first, as the game clears it: what's past the last whole column too */
				garglk_set_zcolors_stream(out, hugo_zcolor(status_cells[0][0].fg), hugo_zcolor(status_cells[0][0].bg));
				glk_window_clear(secondwin);
				for (glui32 r = 0; r < rows; r++)
				{
					glk_window_move_cursor(secondwin, 0, r);
					for (glui32 c = 0; c < cols; c++)
					{
						struct status_cell cell = status_cells[r][c];
						garglk_set_zcolors_stream(out, hugo_zcolor(cell.fg), hugo_zcolor(cell.bg));
						glk_put_char_stream(out, (unsigned char)cell.ch);
					}
				}
			}
		}
		glk_stream_close(s, NULL);
	}

	quengle_resume_sound();
}

static void quengle_keep_colors(void)
{
	strid_t s;
	char c[4];

	c[0] = fcolor;
	c[1] = bgcolor;
	c[2] = icolor;
	c[3] = default_bgcolor;
	if ((s = quengle_beside_stream(quengle_colors_path, filemode_Write)) != NULL)
	{
		glk_put_buffer_stream(s, c, 4);
		glk_stream_close(s, NULL);
	}

	if ((s = quengle_beside_stream(quengle_status_path, filemode_Write)) != NULL)
	{
		glui32 cols = 0, rows = 0;
		if (secondwin) glk_window_get_size(secondwin, &cols, &rows);
		if (rows > STATUS_ROWS) rows = STATUS_ROWS;
		if (cols > STATUS_COLS) cols = STATUS_COLS;
		unsigned char size[2] = { (unsigned char)rows, (unsigned char)cols };
		glk_put_buffer_stream(s, (char *)size, 2);
		for (glui32 r = 0; r < rows; r++)
			glk_put_buffer_stream(s, (char *)status_cells[r], cols * 3);
		glk_stream_close(s, NULL);
	}
}

void hugo_getline(char *prmpt)
{
	if (currentwin == NULL) glk_set_window(currentwin = mainwin);
	quengle_keep_colors();
	quengle_keep_sound();
	glk_put_string(prmpt);
	int fg = glk_fg;
	glk_fg = icolor;
	quengle_colors();
	static glui32 input_color = (glui32)-1;
	glui32 c = icolor >= 0 && icolor < 16 ? (glui32)icolor + 1 : 0;
	if (c != input_color)
	{
		quengle_overlay(OVERLAY_INPUT_COLOR, c, 0, 0, 0, 0);
		input_color = c;
	}
	heglk_getline("");
	glk_fg = fg;
	quengle_colors();
}

void hugo_settextwindow(int left, int top, int right, int bottom)
{
	float_col = float_row = 1;
	window_left = left;
	window_top = top;
	window_right = right;
	window_bottom = bottom;
	heglk_settextwindow(left, top, right, bottom);
	quengle_colors();

	/* a floating window: heglk returns before measuring it, so the engine's cls put the cursor on the main
	   screen's last row, past the window's, and its text was dropped */
	if (inwindow && currentwin == NULL)
	{
		physical_windowleft = (left - 1) * FIXEDCHARWIDTH;
		physical_windowtop = (top - 1) * FIXEDLINEHEIGHT;
		physical_windowright = right * FIXEDCHARWIDTH - 1;
		physical_windowbottom = bottom * FIXEDLINEHEIGHT - 1;
		physical_windowwidth = (right - left + 1) * FIXEDCHARWIDTH;
		physical_windowheight = (bottom - top + 1) * FIXEDLINEHEIGHT;
	}

	/* outside a window block, this is the main text area */
	if (!inwindow)
	{
		/* heglk calls a main area that ends above the previous window's bottom "floating" and drops what's
		   printed there (Cryptozookeeper's intro and room text). it's the main text: mainwin, which the display
		   moves to this rect */
		if (currentwin == NULL) glk_set_window(currentwin = mainwin);
		if (bottom - top > 3) text_top = top;
		glui32 r[4] = { fraction(left - 1, seen_width), yfraction(top - 1),
			fraction(right, seen_width), yfraction(bottom) };
		if (memcmp(r, main_rect, sizeof r))
		{
			memcpy(main_rect, r, sizeof r);
			quengle_overlay(OVERLAY_MAIN, 0, r[0], r[1], r[2], r[3]);
		}
	}
}

int heglk_get_linelength(void)
{
	int w = heglk_get_linelength_orig();
	if (w > 0) seen_width = w;
	return w;
}

int heglk_get_screenheight(void)
{
	/* heglk leaves out auxwin, the grid it opens under mainwin for positioned text, which takes mainwin's room:
	   the screen seemed to shrink, and windows laid out on the old height overflowed */
	int h = heglk_get_screenheight_orig();
	if (auxwin)
	{
		glui32 aux = 0;
		glk_window_get_size(auxwin, NULL, &aux);
		h += aux;
	}
	/* each glk window's rows round down on their own, so the sum wobbles by a row as windows open and close,
	   and panels placed on one reading didn't meet a main area placed on the next. the height measured with
	   mainwin alone holds while readings stay within rounding of it; a bigger change is a real resize */
	static int whole = 0;
	if (!secondwin && !auxwin) whole = h;
	else if (whole && abs(h - whole) <= 2) h = whole;
	if (h > 0)
	{
		glui32 status = 0;
		if (secondwin) glk_window_get_size(secondwin, NULL, &status);
		seen_height = h;
		seen_status = (int)status < h ? (int)status : 0;
	}
	return h;
}

static glui32 fraction(int pos, int size)
{
	if (pos < 0) pos = 0;
	if (pos > size) pos = size;
	return (glui32)((long long)pos * 10000 / size);
}

/* a row boundary (0-based) as a fraction of the rows below the status window: the display maps it into what's below
   that window, at any height */
static glui32 yfraction(int row)
{
	return fraction(row - seen_status, seen_height - seen_status);
}

static void quengle_overlay_rect(glui32 op, glui32 id)
{
	quengle_overlay(op, id,
		fraction(window_left - 1, seen_width), yfraction(window_top - 1),
		fraction(window_right, seen_width), yfraction(window_bottom));
}

void hugo_clearfullscreen(void)
{
	blank_lines = 0;
	status_clear();
	quengle_overlay(OVERLAY_CLEAR, 0, 0, 0, 0, 0);
	heglk_clearfullscreen();
}

void hugo_clearwindow(void)
{
	/* only floating windows get a color: a real glk window (the status line) shows its own */
	if (inwindow) quengle_overlay_rect(OVERLAY_CLEAR_RECT,
		currentwin == NULL && glk_bgcolor != mainwin_bgcolor ? (glui32)glk_bgcolor + 1 : 0);
	else quengle_overlay(OVERLAY_CLEAR, 0, 0, 0, 0, 0);
	float_col = float_row = 1;
	if (currentwin && currentwin == secondwin) status_clear();
	heglk_clearwindow();
}

void hugo_settextpos(int x, int y)
{
	float_col = x;
	float_row = y;
	if (currentwin && currentwin == secondwin)
	{
		status_col = x;
		status_row = y;
	}
	/* heglk takes positioned fixed-width text in the main window for a menu and opens auxwin for it, except at
	   the bottom of the screen; closing auxwin later clears mainwin. it measures "bottom" against the whole
	   screen, so a main area below window panels (Cryptozookeeper parks the cursor at its bottom so text scrolls
	   up from there) looked like a menu and lost its text. measured against the main area instead */
	if (!inwindow && currentwin == mainwin && y > window_bottom - window_top + 1 - 0x0f)
	{
		just_cleared_screen = false;
		currentline = y;
		currentpos = (x - 1) * CHARWIDTH;
		return;
	}
	heglk_settextpos(x, y);
}

/* text for a floating window goes to the display as a run at our cursor, with its colors and font; the display
   draws it in the frame buffer on the window's grid of cells */
void hugo_print(char *a)
{
	if (currentwin == NULL && inwindow)
	{
		glui32 cols = window_right - window_left + 1, rows = window_bottom - window_top + 1;
		/* run by run: up to a line end or the window's edge. the engine ends a line with \r then \n, and may send
		   neither after one that fills the width. so at the edge the cursor waits there (as a terminal's): the next
		   character wraps, a line end ends the line, only once */
		while (*a)
		{
			glui32 len = strcspn(a, "\n\r");
			if (len)
			{
				if ((glui32)float_col > cols)
				{
					float_col = 1;
					float_row++;
				}
				glui32 room = float_col >= 1 ? cols - float_col + 1 : 0;
				if (len > room) len = room;
				if (len && float_row >= 1 && (glui32)float_row <= rows)
				{
					quengle_overlay_text(fraction(window_left - 1, seen_width), yfraction(window_top - 1),
						fraction(window_right, seen_width), yfraction(window_bottom),
						cols, rows, float_col, float_row, glk_fcolor,
						glk_bgcolor != mainwin_bgcolor ? (glui32)glk_bgcolor + 1 : 0, glk_current_font, a, len);
				}
				if (!len) len = strcspn(a, "\n\r");
				float_col += len;
				a += len;
			}
			else
			{
				float_col = 1;
				if (*a == '\n') float_row++;
				a++;
			}
		}
		return;
	}
	if (currentwin && currentwin == secondwin) status_print(a);
	if (currentwin == mainwin && !inwindow)
	{
		if (a[0] == '\n' || a[0] == '\r') blank_lines++;
		else if (a[0]) blank_lines = 0;
	}
	heglk_print(a);
}

#ifndef MAX_RES_PATH
#define MAX_RES_PATH 255 /* as heres.c */
#endif
#define MAX_RESOURCES 512

/* the same resource is read again whenever it's used: register it once per (file, resource) */
static struct {
	char file[MAX_RES_PATH];
	char res[MAX_RES_PATH];
	int sound;
	glui32 id;
} resources[MAX_RESOURCES];
static int resource_count = 0;

/* the resource's glk number, 0 if unusable. closes infile */
static glui32 quengle_resource(HUGO_FILE infile, long reslength, int sound)
{
	glui32 id = 0;
	int i;

	for (i = 0; i < resource_count; i++)
	{
		if (resources[i].sound == sound && !strcmp(resources[i].file, loaded_filename)
			&& !strcmp(resources[i].res, loaded_resname))
		{
			fclose(infile);
			return resources[i].id;
		}
	}

	if (reslength > 0)
	{
		unsigned char *buf = malloc(reslength);
		if (buf)
		{
			glui32 got = glk_get_buffer_stream(infile, (char *)buf, reslength);
			if (got == (glui32)reslength)
				id = sound ? quengle_add_sound(buf, got) : quengle_add_image(buf, got);
			free(buf);
		}
	}
	fclose(infile);

	if (id && resource_count < MAX_RESOURCES)
	{
		strcpy(resources[resource_count].file, loaded_filename);
		strcpy(resources[resource_count].res, loaded_resname);
		resources[resource_count].sound = sound;
		resources[resource_count++].id = id;
	}
	return id;
}

int hugo_hasgraphics(void)
{
	return glk_gestalt(gestalt_Graphics, 0)
		&& glk_gestalt(gestalt_DrawImage, glk_window_get_type(mainwin));
}

int hugo_displaypicture(HUGO_FILE infile, long reslength)
{
	glui32 id = quengle_resource(infile, reslength, false);
	if (!id) return false;

	if (inwindow)
	{
		if (window_top > text_top && blank_lines >= 2)
		{
			glk_put_char_stream_uni(glk_window_get_stream(mainwin), TEXT_PICTURE_MARK);
			quengle_overlay_rect(OVERLAY_TEXT_PICTURE, id);
		}
		else quengle_overlay_rect(OVERLAY_PICTURE, id);
		return true;
	}
	if (glk_image_draw(mainwin, id, imagealign_InlineUp, 0))
		glk_put_char('\n');
	return true;
}

/* hugo has one music and one sample channel */
static schanid_t music_channel = NULL;
static schanid_t sample_channel = NULL;

/* what plays on each channel (music, sample): kept beside the autosave and started again on a continue. music
   until it ends (a track played once: the game's notified end clears it), a sample only while it loops: one that
   plays once was over, or nearly */
static const char *quengle_sound_path = "/autosave/hugo-sound";
static struct quengle_loop {
	char file[MAX_RES_PATH], name[MAX_RES_PATH];
	int volume;
	char playing, loops;
} sound_loops[2] = { { "", "", 100, false, false }, { "", "", 100, false, false } };

static schanid_t quengle_channel(int music)
{
	schanid_t *chan = music ? &music_channel : &sample_channel;
	if (!*chan && glk_gestalt(gestalt_Sound, 0))
		*chan = glk_schannel_create(0);
	return *chan;
}

static int quengle_play(HUGO_FILE infile, long reslength, char loop_flag, int music)
{
	schanid_t chan = quengle_channel(music);
	glui32 id;

	if (!chan)
	{
		fclose(infile);
		return true; /* no sound here: not the game's error */
	}
	id = quengle_resource(infile, reslength, true);
	if (!id) return false;
	struct quengle_loop *loop = &sound_loops[music ? 0 : 1];
	loop->playing = music || loop_flag;
	loop->loops = loop_flag != 0;
	if (loop->playing)
	{
		/* the resource FindResource just found (heres.c) */
		strcpy(loop->file, loaded_filename);
		strcpy(loop->name, loaded_resname);
	}
	/* a track played once tells when it's over (1: the music channel's) */
	return glk_schannel_play_ext(chan, id, loop_flag ? (glui32)-1 : 1, music && !loop_flag ? 1 : 0) != 0;
}

static void quengle_glk_select(event_t *ev)
{
	glk_select(ev);
	/* val2: the notify value the track was started with. another track started meanwhile ends the first unnotified */
	if (ev->type == evtype_SoundNotify && ev->val2 == 1) sound_loops[0].playing = false;
}

int hugo_playmusic(HUGO_FILE infile, long reslength, char loop_flag)
{
	return quengle_play(infile, reslength, loop_flag, true);
}

int hugo_playsample(HUGO_FILE infile, long reslength, char loop_flag)
{
	return quengle_play(infile, reslength, loop_flag, false);
}

/* hugo volumes are 0-100 */
void hugo_musicvolume(int vol)
{
	sound_loops[0].volume = vol;
	schanid_t chan = quengle_channel(true);
	if (chan) glk_schannel_set_volume(chan, (glui32)vol * 0x10000 / 100);
}

void hugo_samplevolume(int vol)
{
	sound_loops[1].volume = vol;
	schanid_t chan = quengle_channel(false);
	if (chan) glk_schannel_set_volume(chan, (glui32)vol * 0x10000 / 100);
}

void hugo_stopmusic(void)
{
	sound_loops[0].playing = false;
	if (music_channel) glk_schannel_stop(music_channel);
}

void hugo_stopsample(void)
{
	sound_loops[1].playing = false;
	if (sample_channel) glk_schannel_stop(sample_channel);
}

static void quengle_keep_sound(void)
{
	strid_t s = quengle_beside_stream(quengle_sound_path, filemode_Write);
	if (!s) return;
	glk_put_buffer_stream(s, (char *)sound_loops, sizeof sound_loops);
	glk_stream_close(s, NULL);
}

/* a continue: what looped then, again */
static void quengle_resume_sound(void)
{
	strid_t s = quengle_beside_stream(quengle_sound_path, filemode_Read);
	struct quengle_loop saved[2];
	if (!s) return;
	glui32 got = glk_get_buffer_stream(s, (char *)saved, sizeof saved);
	glk_stream_close(s, NULL);
	if (got != sizeof saved) return;
	for (int i = 0; i < 2; i++)
	{
		long length;
		saved[i].file[MAX_RES_PATH - 1] = saved[i].name[MAX_RES_PATH - 1] = '\0';
		if (!saved[i].playing || !(length = FindResource(saved[i].file, saved[i].name))) continue;
		if (i == 0) hugo_musicvolume(saved[i].volume); else hugo_samplevolume(saved[i].volume);
		if (i == 0) hugo_playmusic(resource_file, length, saved[i].loops); else hugo_playsample(resource_file, length, true);
	}
}

/* video: the clip's bytes go to the display once (quengle_video_data), then play as an overlay at the current
   window. without `background` the game waits until the clip ends; a key skips it */
#define MAX_VIDEOS 128
static struct {
	char file[MAX_RES_PATH];
	char res[MAX_RES_PATH];
} videos[MAX_VIDEOS];
static int video_count = 0;

int hugo_hasvideo(void)
{
	return hugo_hasgraphics();
}

void hugo_stopvideo(void)
{
	quengle_overlay(OVERLAY_VIDEO_STOP, 0, 0, 0, 0, 0);
}

int hugo_playvideo(HUGO_FILE infile, long reslength, char loop_flag, char background, int volume)
{
	glui32 id = 0;
	int i;

	for (i = 0; i < video_count; i++)
	{
		if (!strcmp(videos[i].file, loaded_filename) && !strcmp(videos[i].res, loaded_resname))
		{
			id = i + 1;
			break;
		}
	}
	if (!id)
	{
		unsigned char *buf;
		if (video_count >= MAX_VIDEOS || reslength <= 0 || !(buf = malloc(reslength)))
		{
			fclose(infile);
			return false;
		}
		if (glk_get_buffer_stream(infile, (char *)buf, reslength) != (glui32)reslength)
		{
			free(buf);
			fclose(infile);
			return false;
		}
		strcpy(videos[video_count].file, loaded_filename);
		strcpy(videos[video_count].res, loaded_resname);
		id = ++video_count;
		quengle_video_data(id, buf, reslength);
		free(buf);
	}
	fclose(infile);

	if (volume < 0) volume = 0;
	if (volume > 100) volume = 100;
	quengle_overlay_rect(OVERLAY_VIDEO, id | (loop_flag ? 1u << 16 : 0) | ((glui32)volume << 17));

	if (!background && !loop_flag)
	{
		/* the display starts the clip with the update the first glk_select sends */
		event_t ev;
		glk_request_char_event(mainwin);
		glk_request_timer_events(100);
		for (;;)
		{
			glk_select(&ev);
			if (ev.type == evtype_CharInput)
			{
				hugo_stopvideo();
				break;
			}
			if (ev.type == evtype_Timer && !quengle_video_busy())
			{
				glk_cancel_char_event(mainwin);
				break;
			}
		}
		glk_request_timer_events(0);
	}
	return true;
}

/* a resource out of a resourcefile, without reading the whole file (heres.c FindResource, QUENGLE_RESOURCES):
   the display reads just this resource in place and hands its bytes over; the engine gets a memory stream on
   them. the buffer lives until the next resource is asked for, by which time the engine has closed this one */
unsigned char *quengle_resource_read(const char *file, const char *name, glui32 *len);
static unsigned char *resource_bytes = NULL;

HUGO_FILE quengle_open_resource(char *filename, char *resname, long *length)
{
	glui32 len = 0;
	if (resource_bytes)
	{
		free(resource_bytes);
		resource_bytes = NULL;
	}
	resource_bytes = quengle_resource_read(filename, resname, &len);
	if (!resource_bytes) return NULL;
	*length = len;
	return glk_stream_open_memory((char *)resource_bytes, len, filemode_Read, 0);
}
