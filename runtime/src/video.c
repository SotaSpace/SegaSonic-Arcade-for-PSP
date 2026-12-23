/**
 *    Name:        video.c
 *    Description: Sega System 32 video: the tilemaps, text, bitmap and backdrop layers, the sprite frame
 *                 buffers and the mixer, drawing each frame from the board's memories
 *    Version:     0.1.0
 *    Created:     13-10-2026
 *    Modified:    19-10-2026
 *    Author:      Sebastian Toyos
 *
 *    license:BSD-3-Clause
 *    Behavior follows MAME's sega/segas32_v.cpp (Aaron Giles) pixel for pixel: tools/reference/video
 *    builds that file unmodified, and tools/check_scenarios.py --video compares its frames with these.
 *    MAME's terms are in tools/reference/mame/LICENSE.
 *
 *    How a frame is made: every layer draws a palette offset per pixel (0 is transparent) into a buffer
 *    of its own, through its clip windows. The sprites were drawn before, into the hidden one of two
 *    frame buffers, when the board sent the list. The mixer then takes, pixel by pixel, the topmost
 *    layer that is not transparent in the order its priority registers give, maybe blends it with the
 *    one below, and looks the color up in the palette.
 *
 *    Video RAM holds the tilemap pages (32 x 16 cells of a 16x16 tile, 0x400 bytes each), the text cells
 *    and their graphics, the bitmap layer, the line tables, and the registers at 0x31FF00.
 */
#include "s32/video.h"

#include "s32/machine.h"
#include "s32/workers.h"
#include "s32/sprite_pager.h"

/* #define S32_VERIFY_PAINT 1 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define WIDTH   S32_VIDEO_MAX_WIDTH
#define HEIGHT  S32_VIDEO_HEIGHT

/* The layers in the mixer's order: its registers come in this order */
enum
{
	LAYER_TEXT,
	LAYER_NBG0,
	LAYER_NBG1,
	LAYER_NBG2,
	LAYER_NBG3,
	LAYER_BITMAP,
	LAYER_SPRITES,
	LAYER_BACKDROP,
	LAYERS
};

/* A rectangle with inclusive edges (the clip windows keep one past their right and bottom edges) */
typedef struct area
{
	int left;
	int right;
	int top;
	int bottom;
} area;

/* What a layer drew: a palette offset per pixel, and the rows where everything is transparent */
typedef struct layer
{
	uint16_t pixels[HEIGHT][WIDTH];
	bool empty[HEIGHT];
} layer;

/* Where the clip windows turn a layer on and off along each row: lists of columns that start at the
   left edge and end one past the right edge, one for each set of windows (0-31) and one for each row
   whose windows come from the line table (32 + the row) */
typedef struct clip_runs
{
	uint8_t list_of_row[256];
	uint16_t lists[256][16];
} clip_runs;

/* The source of one row of a layer: its pixel at a screen column */
typedef uint16_t (*pixel_source)(const void *row, int x);

/* A layer in the mixer's list */
typedef struct mix_layer
{
	const uint16_t *row;
	uint16_t palette_base;
	uint16_t sprite_blend;      /* sprite groups this layer blends with */
	uint8_t blend;              /* layers this one blends with */
	uint8_t index;              /* LAYER_ */
	uint8_t priority;           /* the register's priority << 3 | the layer's own rank */
	uint8_t shift;              /* of the pixel, before the palette base is added */
	uint8_t offsets;            /* color offsets 0 or 1, or none (2) */
	uint8_t fast_plain;
} mix_layer;

/* What one sprite draws with */
typedef struct sprite_drawing
{
	uint16_t *row;
	const area *inside;         /* the clip it draws in */
	const area *outside;        /* the clip it leaves alone, on the rows it covers */
	bool outside_row;
	bool indirect;              /* pens go through a table of 16 colors */
	bool shadow;                /* darkens what is under it instead */
	bool bits8;
	int color;
	int transparent_bits;       /* an indirect color with all these bits set is transparent */
	uint16_t table[16];
	int32_t pixels[256];        /* what each pen puts in the buffer, or -1 for none (the same as put_sprite_pixel works out) */
} sprite_drawing;

static struct
{
	const uint8_t *tiles;
	uint32_t tile_count;
	uint32_t tile_mask;
	const uint8_t *sprite_rom;
	uint32_t sprite_rom_words;
	uint32_t sprite_word_mask;
	uint32_t sprite_banks;                  /* of 4 MB */

	area visible;                           /* 320 or 416 x 224 */
	bool wide;                              /* s32_video_set_wide */
	bool half_lines;                        /* s32_video_set_half_lines */
	bool half_columns;                      /* s32_video_set_half_columns */
	int side;                               /* this frame's: S32_VIDEO_WIDE_SIDE when wide, else 0 */
	int sprite_side;                        /* the sprite list's: every sprite that much to the right */
	layer layers[LAYER_BITMAP + 1];         /* LAYER_TEXT .. LAYER_BITMAP */
	uint16_t backdrop[HEIGHT];              /* one color per scanline */
	uint16_t sprites[2][HEIGHT][WIDTH];     /* frame buffers: one is shown, the list draws into the other */
	int shown_sprites;
	uint32_t frame[HEIGHT][WIDTH];
#ifdef __PSP__
	uint16_t frame_565[HEIGHT][WIDTH] __attribute__((aligned(16)));
#endif
	clip_runs runs;
} video;

static int row_step(void)
{
	return video.half_lines ? 2 : 1;
}

static const uint16_t transparent_row[WIDTH] = { 0 };

/* ---- the board's memories ---- */

static bool bit(uint32_t value, int number)
{
	return (value >> number) & 1;
}

static int sign_extend(uint32_t value, int bits)
{
	const uint32_t sign = 1u << (bits - 1);
	return (int)((value & ((sign << 1) - 1)) ^ sign) - (int)sign;
}

/* x >> count, rounding down for negative numbers too */
static int shift_down(int value, int count)
{
	return value >= 0 ? value >> count : ~(~value >> count);
}

static inline uint16_t video_word(uint32_t index)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	return ((const uint16_t *)s32_board.video_ram)[index & 0xffff];
#else
	const uint8_t *at = &s32_board.video_ram[(index & 0xffff) * 2];
	return (uint16_t)(at[0] | at[1] << 8);
#endif
}

/* A register of the tilemap chip, by its offset from 0x31FF00 */
static inline uint16_t video_register(uint32_t offset)
{
	return video_word((0x1ff00 + offset) / 2);
}

/* A mixer register, by its offset in the mixer's window */
static inline uint16_t mixer_register(uint32_t offset)
{
	return s32_board.mixer[offset / 2];
}

static inline uint16_t sprite_word(uint32_t index)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	return ((const uint16_t *)s32_board.sprite_ram)[index & 0xffff];
#else
	const uint8_t *at = &s32_board.sprite_ram[(index & 0xffff) * 2];
	return (uint16_t)(at[0] | at[1] << 8);
#endif
}

static inline uint32_t big_endian_word(const uint8_t *at)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	return __builtin_bswap32(*(const uint32_t *)at);
#else
	return (uint32_t)at[0] << 24 | (uint32_t)at[1] << 16 | (uint32_t)at[2] << 8 | at[3];
#endif
}

static void clip_area(area *target, const area *bounds)
{
	if (bounds->left > target->left)
		target->left = bounds->left;
	if (bounds->right < target->right)
		target->right = bounds->right;
	if (bounds->top > target->top)
		target->top = bounds->top;
	if (bounds->bottom < target->bottom)
		target->bottom = bounds->bottom;
}

/* ---- tiles and text cells ---- */

/* A pixel of a tilemap page (32 x 16 cells, 512 x 256 pixels). A cell is the tile number (13 bits, the
   bank above them), its color (bits 4-12, over the number) and its flips (bit 14 x, bit 15 y). */
static const uint16_t *own_cell_words;    /* s32_video_set_cells */
static const uint8_t *own_cell_marks;


/* A tile (16x16) is rows of 8 bytes, two pens a byte with the high nibble first, and the byte pairs of each
   half of the row swapped (byte_of_column).

   The cell a row of a tilemap last looked at: its pixels are 16 in a row, and the row is the same line of the
   same cells all along, so a cell's tile is found once for its 16 pixels (page_pixel's work, a cell at a
   time). The cache is the row's own: rows on other threads have theirs. */
typedef struct tile_cache
{
	uint32_t index;        /* the cell's place in the pages, or all ones: none yet */
	uint32_t color;        /* the cell's color, in its place in a pixel */
	const uint8_t *line;   /* the 8 bytes of the tile's line (flipped in y already) */
	uint32_t words[2];     /* the two 32-bit halves of 'line' */
	bool flip_x;
	bool blank;            /* the line has no pen */
} tile_cache;

static inline uint32_t wrap_tile(uint32_t tile)
{
	return video.tile_mask ? (tile & video.tile_mask) : (tile % video.tile_count);
}

static inline uint16_t page_pixel_cached(tile_cache *cache, int page, int bank, int y, int x)
{
	static const uint8_t byte_of_column[16] = { 0, 0, 2, 2, 1, 1, 3, 3, 4, 4, 6, 6, 5, 5, 7, 7 };
	const uint32_t index = (uint32_t)page << 9 | (uint32_t)(y >> 4) << 5 | (uint32_t)(x >> 4);

	if (index != cache->index)
	{
		const uint16_t cell = own_cell_marks && own_cell_marks[index] ? own_cell_words[index] : video_word(index);
		const uint32_t tile = (uint32_t)bank << 13 | (cell & 0x1fff);
		const int line = (cell & 0x8000) ? 15 - (y & 15) : (y & 15);
		const uint32_t *line32;

		cache->index = index;
		cache->color = (uint32_t)((cell >> 4) & 0x1ff) << 4;
		cache->line = &video.tiles[(size_t)wrap_tile(tile) * 128 + (size_t)line * 8];
		cache->flip_x = (cell & 0x4000) != 0;
		line32 = (const uint32_t *)cache->line;
		cache->words[0] = line32[0];
		cache->words[1] = line32[1];
		cache->blank = (cache->words[0] | cache->words[1]) == 0;
	}
	if (cache->blank)
		return 0;
	{
		const int column = cache->flip_x ? 15 - (x & 15) : (x & 15);
		const uint8_t value = cache->line[byte_of_column[column]];
		const int pen = (column & 1) ? (value & 0x0f) : (value >> 4);

		return pen ? (uint16_t)(cache->color | (uint32_t)pen) : 0;
	}
}

/* A run of pixels along one cell's row of a tilemap's page: 'count' pixels from page column 'x' (0-511, the run stays
   inside its cell of 16), going right (dir 1) or left (dir -1), into 'out'; how many of them are transparent.
   A row of the tile with no pen at all is the whole run at once. */
static int tile_span(tile_cache *cache, int page, int bank, int y, int x, int count, int dir,
	uint16_t *pixels, int first, int screen_x, bool *cleared)
{
	static const uint8_t byte_of_column[16] = { 0, 0, 2, 2, 1, 1, 3, 3, 4, 4, 6, 6, 5, 5, 7, 7 };
	const uint32_t index = (uint32_t)page << 9 | (uint32_t)(y >> 4) << 5 | (uint32_t)(x >> 4);
	uint16_t *out = pixels + screen_x;
	int column = x & 15;
	int transparent = 0;

	if (index != cache->index)
	{
		const uint16_t cell = own_cell_marks && own_cell_marks[index] ? own_cell_words[index] : video_word(index);
		const uint32_t tile = (uint32_t)bank << 13 | (cell & 0x1fff);
		const int line = (cell & 0x8000) ? 15 - (y & 15) : (y & 15);
		const uint32_t *line32;

		cache->index = index;
		cache->color = (uint32_t)((cell >> 4) & 0x1ff) << 4;
		cache->line = &video.tiles[(size_t)wrap_tile(tile) * 128 + (size_t)line * 8];
		cache->flip_x = (cell & 0x4000) != 0;
		line32 = (const uint32_t *)cache->line;
		cache->words[0] = line32[0];
		cache->words[1] = line32[1];
		cache->blank = (cache->words[0] | cache->words[1]) == 0;
	}
	if (cache->blank)
	{
		if (*cleared)
		{
			if (count == 16)
			{
				out[0] = 0; out[1] = 0; out[2] = 0; out[3] = 0;
				out[4] = 0; out[5] = 0; out[6] = 0; out[7] = 0;
				out[8] = 0; out[9] = 0; out[10] = 0; out[11] = 0;
				out[12] = 0; out[13] = 0; out[14] = 0; out[15] = 0;
			}
			else
				memset(out, 0, (size_t)count * sizeof(uint16_t));
		}
		return count;
	}
	if (!*cleared)
	{
		if (screen_x > first)
			memset(pixels + first, 0, (size_t)(screen_x - first) * sizeof(uint16_t));
		*cleared = true;
	}
	if (count == 16 && dir == 1)
	{
		const uint32_t c = cache->color;
		const uint32_t w0 = cache->words[0];
		const uint32_t w1 = cache->words[1];

		if (!cache->flip_x)
		{
			if (w0 == 0)
			{
				out[0] = 0; out[1] = 0; out[2] = 0; out[3] = 0;
				out[4] = 0; out[5] = 0; out[6] = 0; out[7] = 0;
			}
			else
			{
				uint32_t p;
				p = (w0 >> 4) & 15;  out[0] = p ? (uint16_t)(c | p) : 0;
				p = w0 & 15;         out[1] = p ? (uint16_t)(c | p) : 0;
				p = (w0 >> 20) & 15; out[2] = p ? (uint16_t)(c | p) : 0;
				p = (w0 >> 16) & 15; out[3] = p ? (uint16_t)(c | p) : 0;
				p = (w0 >> 12) & 15; out[4] = p ? (uint16_t)(c | p) : 0;
				p = (w0 >> 8) & 15;  out[5] = p ? (uint16_t)(c | p) : 0;
				p = w0 >> 28;        out[6] = p ? (uint16_t)(c | p) : 0;
				p = (w0 >> 24) & 15; out[7] = p ? (uint16_t)(c | p) : 0;
			}
			if (w1 == 0)
			{
				out[8] = 0; out[9] = 0; out[10] = 0; out[11] = 0;
				out[12] = 0; out[13] = 0; out[14] = 0; out[15] = 0;
			}
			else
			{
				uint32_t p;
				p = (w1 >> 4) & 15;  out[8]  = p ? (uint16_t)(c | p) : 0;
				p = w1 & 15;         out[9]  = p ? (uint16_t)(c | p) : 0;
				p = (w1 >> 20) & 15; out[10] = p ? (uint16_t)(c | p) : 0;
				p = (w1 >> 16) & 15; out[11] = p ? (uint16_t)(c | p) : 0;
				p = (w1 >> 12) & 15; out[12] = p ? (uint16_t)(c | p) : 0;
				p = (w1 >> 8) & 15;  out[13] = p ? (uint16_t)(c | p) : 0;
				p = w1 >> 28;        out[14] = p ? (uint16_t)(c | p) : 0;
				p = (w1 >> 24) & 15; out[15] = p ? (uint16_t)(c | p) : 0;
			}
			return 0;
		}
		else
		{
			if (w1 == 0)
			{
				out[0] = 0; out[1] = 0; out[2] = 0; out[3] = 0;
				out[4] = 0; out[5] = 0; out[6] = 0; out[7] = 0;
			}
			else
			{
				uint32_t p;
				p = (w1 >> 24) & 15; out[0] = p ? (uint16_t)(c | p) : 0;
				p = w1 >> 28;        out[1] = p ? (uint16_t)(c | p) : 0;
				p = (w1 >> 8) & 15;  out[2] = p ? (uint16_t)(c | p) : 0;
				p = (w1 >> 12) & 15; out[3] = p ? (uint16_t)(c | p) : 0;
				p = (w1 >> 16) & 15; out[4] = p ? (uint16_t)(c | p) : 0;
				p = (w1 >> 20) & 15; out[5] = p ? (uint16_t)(c | p) : 0;
				p = w1 & 15;         out[6] = p ? (uint16_t)(c | p) : 0;
				p = (w1 >> 4) & 15;  out[7] = p ? (uint16_t)(c | p) : 0;
			}
			if (w0 == 0)
			{
				out[8] = 0; out[9] = 0; out[10] = 0; out[11] = 0;
				out[12] = 0; out[13] = 0; out[14] = 0; out[15] = 0;
			}
			else
			{
				uint32_t p;
				p = (w0 >> 24) & 15; out[8]  = p ? (uint16_t)(c | p) : 0;
				p = w0 >> 28;        out[9]  = p ? (uint16_t)(c | p) : 0;
				p = (w0 >> 8) & 15;  out[10] = p ? (uint16_t)(c | p) : 0;
				p = (w0 >> 12) & 15; out[11] = p ? (uint16_t)(c | p) : 0;
				p = (w0 >> 16) & 15; out[12] = p ? (uint16_t)(c | p) : 0;
				p = (w0 >> 20) & 15; out[13] = p ? (uint16_t)(c | p) : 0;
				p = w0 & 15;         out[14] = p ? (uint16_t)(c | p) : 0;
				p = (w0 >> 4) & 15;  out[15] = p ? (uint16_t)(c | p) : 0;
			}
			return 0;
		}
	}
	for (int pixel = 0; pixel < count; pixel++, column += dir)
	{
		const int at = cache->flip_x ? 15 - column : column;
		const uint8_t value = cache->line[byte_of_column[at]];
		const int pen = (at & 1) ? (value & 0x0f) : (value >> 4);

		out[pixel] = pen ? (uint16_t)(cache->color | (uint32_t)pen) : 0;
		transparent += pen == 0;
	}
	return transparent;
}

/* ---- clip windows ---- */

/* Window 0-4 (0x60 + 8 each: left, top, right, bottom), with one past its right and bottom edges */
static void window_of(int number, bool flip, area *window)
{
	const uint32_t at = 0x60 + 8 * (uint32_t)number;
	const int left = video_register(at) & 0x1ff;
	const int top = video_register(at + 2) & 0xff;
	const int right = (video_register(at + 4) & 0x1ff) + 1;
	const int bottom = (video_register(at + 6) & 0xff) + 1;

	if (!flip)
	{
		window->left = left + video.side;
		window->right = right + video.side;
		if (video.side && left == 0 && right >= 320)
		{
			window->left = 0;
			window->right = video.visible.right + 1;
		}
		window->top = top;
		window->bottom = bottom;
	}
	else
	{
		window->left = video.visible.right + 1 - right;
		window->right = video.visible.right + 1 - left;
		window->top = video.visible.bottom + 1 - bottom;
		window->bottom = video.visible.bottom + 1 - top;
	}
}

static void sort_by_left(const area *windows, int *order)
{
	for (int index = 1; index < 5; index++)
	{
		const int key = order[index];
		int place = index - 1;

		while (place >= 0 && windows[order[place]].left > windows[key].left)
		{
			order[place + 1] = order[place];
			place--;
		}
		order[place + 1] = key;
	}
}

/* The list for a set of windows: taken from left to right, a window that starts inside the last run
   stretches it */
static void merge_windows(uint16_t *list, const area *windows, const int *order, int set, const area *edges)
{
	uint16_t *end = list;

	*end++ = (uint16_t)edges->left;
	for (int index = 0; index < 5; index++)
	{
		const area *window = &windows[order[index]];

		if (!bit((uint32_t)set, order[index]))
			continue;
		if (end != list + 1 && window->left <= end[-1])
		{
			if (window->right > end[-1])
				end[-1] = (uint16_t)window->right;
		}
		else
		{
			*end++ = (uint16_t)window->left;
			*end++ = (uint16_t)window->right;
		}
	}
	*end = (uint16_t)edges->right;
}

/* Windows 2 and 3 can take their columns from the line table instead, row by row (0xFFFF: none) */
static void line_window(int number, int line, bool flip, uint32_t table, const area *edges, area *window, int *crossing)
{
	const uint16_t left = video_word(table + 0x100 * (uint32_t)(number - 2) + (uint32_t)line);
	const uint16_t right = video_word(table + 0x200 + 0x100 * (uint32_t)(number - 2) + (uint32_t)line);

	if (left == 0xffff || right == 0xffff)
		*crossing &= ~(1 << number);
	else if (!flip)
	{
		window->left = (left & 0x1ff) + video.side;
		window->right = (right & 0x1ff) + 1 + video.side;
		if (video.side && (left & 0x1ff) == 0 && (right & 0x1ff) + 1 >= 320)
		{
			window->left = 0;
			window->right = video.visible.right + 1;
		}
	}
	else
	{
		window->left = video.visible.right + 1 - ((right & 0x1ff) + 1);
		window->right = video.visible.right + 1 - (left & 0x1ff);
	}
	clip_area(window, edges);
	if (window->left >= window->right)
		*crossing &= ~(1 << number);
}

/* A layer's runs: 'selected' picks windows 0-4. The first run of each row is drawn when the layer draws
   outside its windows (or has them off), and the runs alternate from there. */
static bool find_clip_runs(bool enabled, bool outside, int selected, clip_runs *runs)
{
	const bool flip = bit(video_register(0x00), 9);
	const uint16_t line_control = video_register(0x04);
	const bool line_windows = bit(line_control, 4) || bit(line_control, 5);
	const area edges = { video.visible.left, video.visible.right + 1, video.visible.top, video.visible.bottom + 1 };
	area windows[5];
	int order[5];

	runs->lists[0][0] = (uint16_t)edges.left;
	runs->lists[0][1] = (uint16_t)edges.right;
	if (!enabled)
	{
		memset(runs->list_of_row, 0, sizeof(runs->list_of_row));
		return true;
	}

	for (int number = 0; number < 5; number++)
	{
		window_of(number, flip, &windows[number]);
		clip_area(&windows[number], &edges);
		order[number] = number;
	}
	sort_by_left(windows, order);
	for (int set = 1; set < 32; set++)
		if (set & selected)
			merge_windows(runs->lists[set], windows, order, set, &edges);

	for (int y = edges.top; y < edges.bottom; y++)
	{
		int crossing = 0;
		area row_windows[5];
		int row_order[5];

		for (int number = 0; number < 5; number++)
			if (bit((uint32_t)selected, number) && y >= windows[number].top && y < windows[number].bottom)
				crossing |= 1 << number;
		if (!line_windows)
		{
			runs->list_of_row[y] = (uint8_t)crossing;
			continue;
		}

		for (int number = 0; number < 5; number++)
		{
			row_windows[number] = windows[number];
			row_order[number] = number;
		}
		for (int number = 2; number <= 3; number++)
			if (bit(line_control, number + 2) && bit((uint32_t)selected, number))
				line_window(number, flip ? video.visible.bottom - y : y, flip, (uint32_t)(line_control >> 10) * 0x400,
					&edges, &row_windows[number], &crossing);
		sort_by_left(row_windows, row_order);
		merge_windows(runs->lists[32 + y], row_windows, row_order, crossing, &edges);
		runs->list_of_row[y] = (uint8_t)(32 + y);
	}
	return outside;
}

/* One row of a layer through its runs, which alternate between drawn and cleared starting with 'drawn'.
   Overlapping windows can make a run start before the last one ended: it is drawn again. 'fill' makes the pixels
   [first, end) of the row and says how many of them are transparent. */
typedef int (*fill_source)(void *row, uint16_t *pixels, int first, int end);

static void draw_row(layer *out, int y, const uint16_t *runs, bool drawn, fill_source fill, void *row)
{
	uint16_t *pixels = out->pixels[y];
	int transparent = 0;

	for (;; runs++, drawn = !drawn)
	{
		const int end = runs[1] < WIDTH ? runs[1] : WIDTH;

		if (drawn)
		{
			if (runs[0] < end)
				transparent += fill(row, pixels, runs[0], end);
		}
		else
		{
			if (runs[0] < end)
				memset(pixels + runs[0], 0, (size_t)(end - runs[0]) * sizeof(uint16_t));
			transparent += runs[1] - runs[0];
		}
		if (runs[1] > video.visible.right)
			break;
	}
	out->empty[y] = transparent == video.visible.right + 1 - video.visible.left;
}

/* ---- the layers ---- */

/* The four pages of tilemap 0-3 (upper left, upper right, lower left, lower right) and its tile bank */
static int pages_of(int number, int *pages)
{
	const uint16_t upper = video_register(0x40 + 4 * (uint32_t)number);
	const uint16_t lower = video_register(0x42 + 4 * (uint32_t)number);

	pages[0] = upper & 0x7f;
	pages[1] = (upper >> 8) & 0x7f;
	pages[2] = lower & 0x7f;
	pages[3] = (lower >> 8) & 0x7f;
	return (s32_board.tilebank_external & 1) << 1 | ((video_register(0x00) >> 10) & 1);
}

/* Register 0x00 flips tilemap 0-3 against the whole screen's flip (bit 9); bit 8 keeps them from
   flipping vertically */
static void flips_of(int number, bool *flip_x, bool *flip_y)
{
	const uint16_t control = video_register(0x00);
	const bool screen_flip = bit(control, 9);
	const bool layer_flip = bit(control, number);

	*flip_x = layer_flip ? !screen_flip : screen_flip;
	*flip_y = (layer_flip && !bit(control, 8)) ? !screen_flip : screen_flip;
}

typedef struct zoomed_row
{
	int pages[2];       /* left and right page of the row's half */
	int bank;
	int line;           /* the row within the pages */
	uint32_t x_start;   /* source column at the left edge, 12.20 */
	uint32_t x_step;
	tile_cache cache;
} zoomed_row;

static int fill_zoomed(void *source, uint16_t *pixels, int first, int end)
{
	zoomed_row *row = (zoomed_row *)source;
	uint32_t column = row->x_start + row->x_step * (uint32_t)(first - video.visible.left);
	int transparent = 0;

	if (row->x_step == 0x100000u || row->x_step == 0u - 0x100000u)
	{
		/* not zoomed: whole runs of a cell, as a scrolled layer's */
		const int dir = row->x_step == 0x100000u ? 1 : -1;
		bool cleared = !(first == video.visible.left && end > video.visible.right);
		int x = first;

		while (x < end)
		{
			const int at = (int)((column >> 20) & 0x1ff);
			int run = dir > 0 ? 16 - (at & 15) : (at & 15) + 1;

			if (run > end - x)
				run = end - x;
			transparent += tile_span(&row->cache, row->pages[(column >> 29) & 1], row->bank, row->line, at, run, dir,
				pixels, first, x, &cleared);
			x += run;
			column += (uint32_t)(run * dir) << 20;
		}
		return transparent;
	}
	{
		static const uint8_t byte_of_column[16] = { 0, 0, 2, 2, 1, 1, 3, 3, 4, 4, 6, 6, 5, 5, 7, 7 };
		const uint32_t row_index_base = (uint32_t)(row->line >> 4) << 5;
		const int y_in_tile = row->line & 15;
		tile_cache *cache = &row->cache;

		for (int x = first; x < end; x++, column += row->x_step)
		{
			const int page = row->pages[(column >> 29) & 1];
			const int col = (int)((column >> 20) & 0x1ff);
			const uint32_t index = (uint32_t)page << 9 | row_index_base | (uint32_t)(col >> 4);

			if (index != cache->index)
			{
				const uint16_t cell = own_cell_marks && own_cell_marks[index] ? own_cell_words[index] : video_word(index);
				const uint32_t tile = (uint32_t)row->bank << 13 | (cell & 0x1fff);
				const int line = (cell & 0x8000) ? 15 - y_in_tile : y_in_tile;
				const uint32_t *line32;

				cache->index = index;
				cache->color = (uint32_t)((cell >> 4) & 0x1ff) << 4;
				cache->line = &video.tiles[(size_t)wrap_tile(tile) * 128 + (size_t)line * 8];
				cache->flip_x = (cell & 0x4000) != 0;
				line32 = (const uint32_t *)cache->line;
				cache->words[0] = line32[0];
				cache->words[1] = line32[1];
				cache->blank = (cache->words[0] | cache->words[1]) == 0;
			}
			if (cache->blank)
			{
				pixels[x] = 0;
				transparent++;
			}
			else
			{
				const int c = cache->flip_x ? 15 - (col & 15) : (col & 15);
				const uint8_t value = cache->line[byte_of_column[c]];
				const int pen = (c & 1) ? (value & 0x0f) : (value >> 4);

				pixels[x] = pen ? (uint16_t)(cache->color | (uint32_t)pen) : 0;
				transparent += pen == 0;
			}
		}
	}
	return transparent;
}

/* What NBG0 or NBG1 draws with, the same on every row: the source at the top row, and how it moves */
typedef struct zoomed_layer
{
	int number;
	int pages[4];
	int bank;
	bool first_drawn;
	uint32_t x_start;
	uint32_t x_step;
	uint32_t source_y;  /* at the top row, 12.20 */
	uint32_t y_step;
} zoomed_layer;

static void draw_zoomed_rows(void *context, int first, int last)
{
	const zoomed_layer *zoomed = (const zoomed_layer *)context;

	for (int y = first; y <= last; y += row_step())
	{
		const uint32_t source_y = zoomed->source_y + (uint32_t)(y - video.visible.top) * zoomed->y_step;
		const int half = (source_y >> 27) & 2;
		zoomed_row row = {
			{ zoomed->pages[half], zoomed->pages[half + 1] }, zoomed->bank, (source_y >> 20) & 0xff,
			zoomed->x_start, zoomed->x_step, { 0xffffffffu, 0, NULL, { 0, 0 }, false, false }
		};

		draw_row(&video.layers[LAYER_NBG0 + zoomed->number], y, video.runs.lists[video.runs.list_of_row[y]],
			zoomed->first_drawn, fill_zoomed, &row);
	}
}

/* NBG0 and NBG1: scrolled (with a fraction) and zoomed about a center. The steps are screen pixels per
   source pixel (0x200 = 1); the source moves by their reciprocal, in 12.20. */
static void draw_zoomed(int number)
{
	const uint32_t scroll = 0x10 + 8 * (uint32_t)number;
	const uint32_t center = 0x30 + 4 * (uint32_t)number;
	int pages[4];
	const int bank = pages_of(number, pages);
	bool flip_x;
	bool flip_y;
	int x_zoom = video_register(0x50 + 4 * (uint32_t)number) & 0xfff;
	int y_zoom = bit(video_register(0x00), 14) ? video_register(0x52 + 4 * (uint32_t)number) & 0xfff : x_zoom;
	uint32_t x_step;
	uint32_t y_step;
	uint32_t x_start;
	uint32_t source_y;
	const bool first_drawn = find_clip_runs(bit(video_register(0x02), 11 + number), bit(video_register(0x02), 6 + number),
		(video_register(0x06) >> (4 * number)) & 0x0f, &video.runs);

	flips_of(number, &flip_x, &flip_y);
	if (x_zoom < 0x80)
		x_zoom = 0x80;
	if (y_zoom < 0x80)
		y_zoom = 0x80;
	x_step = (0x200u << 20) / (uint32_t)x_zoom;
	y_step = (0x200u << 20) / (uint32_t)y_zoom;

	/* the scroll with its fraction, less the center (one bit more of it while zoomed) */
	x_start = (uint32_t)(video_register(scroll + 2) & 0x3ff) << 20;
	x_start += (uint32_t)(video_register(scroll) & 0xff00) << 4;
	source_y = (uint32_t)(video_register(scroll + 6) & 0x1ff) << 20;
	source_y += (uint32_t)(video_register(scroll + 4) & 0xfe00) << 4;
	x_start -= (uint32_t)sign_extend(video_register(center), x_zoom != 0x200 ? 10 : 9) * x_step;
	source_y -= (uint32_t)sign_extend(video_register(center + 2), y_zoom != 0x200 ? 10 : 9) * y_step;
	x_start += (uint32_t)(video.visible.left - video.side) * x_step;
	source_y += (uint32_t)video.visible.top * y_step;
	if (flip_y)
	{
		source_y += (uint32_t)(video.visible.bottom - 2 * video.visible.top) * y_step;
		y_step = 0u - y_step;
	}
	if (flip_x)
	{
		x_start += (uint32_t)(video.visible.right - 2 * video.visible.left) * x_step;
		x_step = 0u - x_step;
	}

	{
		const zoomed_layer zoomed = {
			number, { pages[0], pages[1], pages[2], pages[3] }, bank, first_drawn, x_start, x_step, source_y, y_step
		};

		s32_workers_rows(draw_zoomed_rows, (void *)&zoomed, video.visible.top, video.visible.bottom);
	}
}

typedef struct scrolled_row
{
	int pages[2];
	int bank;
	int line;
	int x_start;        /* source column at the left edge */
	int x_step;
	tile_cache cache;
} scrolled_row;

static int fill_scrolled(void *source, uint16_t *pixels, int first, int end)
{
	scrolled_row *row = (scrolled_row *)source;
	uint32_t column = (uint32_t)(row->x_start + row->x_step * (first - video.visible.left));
	const int dir = row->x_step;
	bool cleared = !(first == video.visible.left && end > video.visible.right);
	int transparent = 0;
	int x = first;

	while (x < end)
	{
		const int at = (int)(column & 0x1ff);
		int run = dir > 0 ? 16 - (at & 15) : (at & 15) + 1;

		if (run > end - x)
			run = end - x;
		transparent += tile_span(&row->cache, row->pages[(column >> 9) & 1], row->bank, row->line, at, run, dir,
			pixels, first, x, &cleared);
		x += run;
		column += (uint32_t)(run * dir);
	}
	return transparent;
}

/* What NBG2 or NBG3 draws with, the same on every row */
typedef struct scrolled_layer
{
	int number;
	uint32_t table;
	bool row_scroll;
	bool row_select;
	int x_scroll;
	int y_scroll;
	int pages[4];
	int bank;
	bool flip_x;
	bool flip_y;
	bool first_drawn;
} scrolled_layer;

static void draw_scrolled_rows(void *context, int first, int last)
{
	const scrolled_layer *scrolled = (const scrolled_layer *)context;

	for (int y = first; y <= last; y += row_step())
	{
		const int line = scrolled->flip_y ? video.visible.bottom - y : y;
		int source_y = scrolled->y_scroll + line;
		scrolled_row row;

		row.cache.index = 0xffffffffu;
		row.x_start = (scrolled->flip_x ? video.visible.right : video.visible.left) + scrolled->x_scroll - video.side;
		row.x_step = scrolled->flip_x ? -1 : 1;
		if (scrolled->row_scroll)
			row.x_start += video_word(scrolled->table + (uint32_t)line) & 0x3ff;
		if (scrolled->row_select)
			source_y = (scrolled->y_scroll + video_word(scrolled->table + 0x200 + (uint32_t)line)) & 0x1ff;
		row.pages[0] = scrolled->pages[(source_y >> 7) & 2];
		row.pages[1] = scrolled->pages[((source_y >> 7) & 2) + 1];
		row.bank = scrolled->bank;
		row.line = source_y & 0xff;
		draw_row(&video.layers[LAYER_NBG0 + scrolled->number], y, video.runs.lists[video.runs.list_of_row[y]],
			scrolled->first_drawn, fill_scrolled, &row);
	}
}

/* NBG2 and NBG3: scrolled, and row by row the line table can add to the column (row scroll) or pick
   the source row (row select). Register 0x04 turns those on; its top bits place the table. */
static void draw_scrolled(int number)
{
	const uint16_t line_control = video_register(0x04);
	const bool line_windows = bit(line_control, number + 2);
	scrolled_layer scrolled;

	scrolled.number = number;
	scrolled.table = (uint32_t)(line_control >> 10) * 0x400 + 0x100 * (uint32_t)(number - 2);
	scrolled.row_scroll = bit(line_control, number - 2) && !line_windows;
	scrolled.row_select = bit(line_control, number) && !line_windows;
	scrolled.x_scroll = (video_register(0x12 + 8 * (uint32_t)number) & 0x3ff) - (video_register(0x30 + 4 * (uint32_t)number) & 0x1ff);
	scrolled.y_scroll = video_register(0x16 + 8 * (uint32_t)number) & 0x1ff;
	scrolled.bank = pages_of(number, scrolled.pages);
	scrolled.first_drawn = find_clip_runs(bit(video_register(0x02), 11 + number), bit(video_register(0x02), 6 + number),
		(video_register(0x06) >> (4 * number)) & 0x0f, &video.runs);
	flips_of(number, &scrolled.flip_x, &scrolled.flip_y);
	s32_workers_rows(draw_scrolled_rows, &scrolled, video.visible.top, video.visible.bottom);
}

/* The text layer, with no scroll and no windows; the screen's flip turns the whole 512 x 256 map. A cell is 8 x 8
   pixels of a character (64 x 32 cells of the map, the cells' page and the bank of their graphics from register
   0x5C; the graphics are in video RAM too, 32 bytes a character, four bytes a row, the high nibble first): a
   cell's character is found once for its 8 pixels, a blank row of it makes 8 transparent pixels at once, and a
   row with no pixel at all is marked empty for the mixer. */
static void draw_text_rows(void *context, int first, int last)
{
	const bool flip = *(const bool *)context;
	const uint16_t control = video_register(0x5c);
	const uint32_t map = (uint32_t)((control >> 4) & 0x1f) << 11;
	const uint32_t characters = (uint32_t)(control & 7) << 9;
	const int limit = video.side ? 320 : video.visible.right + 1;

	for (int y = first; y <= last; y++)
	{
		uint16_t *out = video.layers[LAYER_TEXT].pixels[y];
		const int map_y = flip ? 255 - y : y;
		const uint32_t map_row = map | (uint32_t)(map_y >> 3) << 6;
		const int pixel_row = (map_y & 7) * 4;
		int nonzero = 0;

		if (!flip && video.visible.left == 0 && (limit & 7) == 0)
		{
			bool cleared = false;

			for (int col = 0; col < limit; col += 8)
			{
				const uint32_t cell_column = (uint32_t)col >> 3;
				const uint16_t cell = video_word(map_row | cell_column);
				const uint8_t *bytes = &s32_board.video_ram[((characters | (cell & 0x1ff)) * 32) + (uint32_t)pixel_row];
				uint32_t row_words;

				memcpy(&row_words, bytes, 4);
				if (row_words == 0)
					continue;
				if (!cleared)
				{
					memset(out, 0, (size_t)(video.visible.right + 1) * sizeof(uint16_t));
					cleared = true;
				}
				{
					const uint32_t color = (uint32_t)((cell >> 9) & 0x7f) << 4;
					uint16_t *dst = out + video.side + col;
					const uint8_t b0 = bytes[0], b1 = bytes[1], b2 = bytes[2], b3 = bytes[3];
					uint32_t p;

					p = b0 >> 4; if (p) { dst[0] = (uint16_t)(color | p); nonzero++; }
					p = b0 & 15; if (p) { dst[1] = (uint16_t)(color | p); nonzero++; }
					p = b1 >> 4; if (p) { dst[2] = (uint16_t)(color | p); nonzero++; }
					p = b1 & 15; if (p) { dst[3] = (uint16_t)(color | p); nonzero++; }
					p = b2 >> 4; if (p) { dst[4] = (uint16_t)(color | p); nonzero++; }
					p = b2 & 15; if (p) { dst[5] = (uint16_t)(color | p); nonzero++; }
					p = b3 >> 4; if (p) { dst[6] = (uint16_t)(color | p); nonzero++; }
					p = b3 & 15; if (p) { dst[7] = (uint16_t)(color | p); nonzero++; }
				}
			}
			video.layers[LAYER_TEXT].empty[y] = nonzero == 0;
			continue;
		}
		{
			uint32_t cached = 0xffffffffu;    /* the cell (its map column) the next values are of */
			const uint8_t *bytes = NULL;
			uint32_t color = 0;
			bool blank = true;

			for (int x = video.visible.left; x <= video.visible.right; x++)
			{
				const int column = x - video.side;

				if (column < 0 || column >= limit)
				{
					out[x] = 0;
					continue;
				}
				{
					const int map_x = flip ? 511 - column : column;
					const uint32_t cell_column = (uint32_t)map_x >> 3;

					if (cell_column != cached)
					{
						const uint16_t cell = video_word(map_row | cell_column);

						cached = cell_column;
						bytes = &s32_board.video_ram[((characters | (cell & 0x1ff)) * 32) + (uint32_t)pixel_row];
						color = (uint32_t)((cell >> 9) & 0x7f) << 4;
						blank = (bytes[0] | bytes[1] | bytes[2] | bytes[3]) == 0;
					}
					if (blank)
						out[x] = 0;
					else
					{
						const uint8_t value = bytes[(map_x & 7) >> 1];
						const int pen = (map_x & 1) ? (value & 0x0f) : (value >> 4);

						out[x] = pen ? (uint16_t)(color | (uint32_t)pen) : 0;
						nonzero += pen != 0;
					}
				}
			}
			video.layers[LAYER_TEXT].empty[y] = nonzero == 0;
		}
	}
}

static void draw_text(void)
{
	bool flip = bit(video_register(0x00), 9);

	s32_workers_rows(draw_text_rows, &flip, video.visible.top, video.visible.bottom);
}

typedef struct bitmap_row
{
	uint32_t start;     /* the row in video RAM: a byte offset (8 bits a pixel) or a word (4 bits) */
	int x_scroll;
	int color;
	bool bits8;
} bitmap_row;

static int fill_bitmap(void *source, uint16_t *pixels, int first, int end)
{
	const bitmap_row *row = (const bitmap_row *)source;
	int transparent = 0;

	for (int x = first; x < end; x++)
	{
		const int column = (x - video.side + row->x_scroll) & 0x1ff;
		int pixel;

		if (row->bits8)
		{
			pixel = s32_board.video_ram[row->start + (uint32_t)column] + row->color;
			pixels[x] = (pixel & 0xff) ? (uint16_t)(pixel & 0x1fff) : 0;
		}
		else
		{
			pixel = ((video_word(row->start + (uint32_t)column / 4) >> (4 * (column & 3))) & 0x0f) + row->color;
			pixels[x] = (pixel & 0x0f) ? (uint16_t)(pixel & 0x1fff) : 0;
		}
		transparent += pixels[x] == 0;
	}
	return transparent;
}

/* What the bitmap layer draws with, the same on every row */
typedef struct bitmap_layer
{
	bool bits8;
	int x_scroll;
	int y_scroll;
	int color;
	bool first_drawn;
} bitmap_layer;

static void draw_bitmap_rows(void *context, int first, int last)
{
	const bitmap_layer *bitmap = (const bitmap_layer *)context;

	for (int y = first; y <= last; y += row_step())
	{
		const bitmap_row row = {
			bitmap->bits8 ? 512 * (uint32_t)((y + bitmap->y_scroll) & 0xff) : 128 * (uint32_t)((y + bitmap->y_scroll) & 0x1ff),
			bitmap->x_scroll, bitmap->color, bitmap->bits8
		};

		draw_row(&video.layers[LAYER_BITMAP], y, video.runs.lists[video.runs.list_of_row[y]], bitmap->first_drawn,
			fill_bitmap, (void *)&row);
	}
}

/* The bitmap layer: 512 pixels a row from the start of video RAM, 4 or 8 bits each (register 0x00
   bit 11), scrolled by registers 0x88 and 0x8A, its palette from 0x8C; window 4 clips it */
static void draw_bitmap(void)
{
	bitmap_layer bitmap;

	bitmap.bits8 = bit(video_register(0x00), 11);
	bitmap.x_scroll = video_register(0x88) & 0x1ff;
	bitmap.y_scroll = video_register(0x8a) & 0x1ff;
	bitmap.color = (video_register(0x8c) << 4) & 0x1fff0 & ~((1 << (bitmap.bits8 ? 8 : 4)) - 1);
	bitmap.first_drawn = find_clip_runs(bit(video_register(0x02), 15), bit(video_register(0x02), 10), 0x10, &video.runs);
	s32_workers_rows(draw_bitmap_rows, &bitmap, video.visible.top, video.visible.bottom);
}

/* The backdrop: one color for the screen, or one per line (register 0x5E bit 15), wrapping at 511 */
static void draw_backdrop(void)
{
	const uint16_t control = video_register(0x5e);
	const bool flip = bit(video_register(0x00), 9);

	for (int y = video.visible.top; y <= video.visible.bottom; y++)
	{
		const int color = (control & 0x1e00) + (bit(control, 15) ? (control + y) & 0x1ff : 0);

		video.backdrop[flip ? video.visible.bottom - y : y] = (uint16_t)color;
	}
}

/* Every layer the registers leave on (0x02 and 0x8E turn them off, 0x00 bits 12-13 too for NBG2-3);
   the backdrop is always there. The layers drawn, as bits by LAYER_. */
s32_tile_observer s32_video_tile_observer = NULL;

/* Every cell of the pages tilemap 'number' shows, to s32_video_tile_observer */
static void observe_tilemap(int number)
{
	int pages[4];
	const int bank = pages_of(number, pages);

	for (int index = 0; index < 4; index++)
	{
		bool seen = false;

		for (int earlier = 0; earlier < index; earlier++)
			seen = seen || pages[earlier] == pages[index];
		if (seen)
			continue;
		for (uint32_t cell = 0; cell < 32 * 16; cell++)
		{
			const uint16_t word = video_word((uint32_t)pages[index] << 9 | cell);

			s32_video_tile_observer(number, (uint32_t)bank << 13 | (word & 0x1fff), (word >> 4) & 0x1ff);
		}
	}
}

static bool layer_has_priority(int index)
{
	return (mixer_register(0x20 + 2 * (uint32_t)index) & 0x0f) != 0;
}

static int draw_layers(void)
{
	const uint16_t control = video_register(0x00);
	const uint16_t off = video_register(0x02);
	const uint16_t more_off = video_register(0x8e);
	int drawn = 0;

	if (!bit(off, 0) && !bit(more_off, 1))
	{
		if (layer_has_priority(LAYER_NBG0))
		{
			draw_zoomed(0);
			drawn |= 1 << LAYER_NBG0;
		}
		if (s32_video_tile_observer != NULL)
			observe_tilemap(0);
	}
	if (!bit(off, 1) && !bit(more_off, 2))
	{
		if (layer_has_priority(LAYER_NBG1))
		{
			draw_zoomed(1);
			drawn |= 1 << LAYER_NBG1;
		}
		if (s32_video_tile_observer != NULL)
			observe_tilemap(1);
	}
	if (!bit(off, 2) && !bit(more_off, 3) && !bit(control, 12))
	{
		if (layer_has_priority(LAYER_NBG2))
		{
			draw_scrolled(2);
			drawn |= 1 << LAYER_NBG2;
		}
		if (s32_video_tile_observer != NULL)
			observe_tilemap(2);
	}
	if (!bit(off, 3) && !bit(more_off, 4) && !bit(control, 13))
	{
		if (layer_has_priority(LAYER_NBG3))
		{
			draw_scrolled(3);
			drawn |= 1 << LAYER_NBG3;
		}
		if (s32_video_tile_observer != NULL)
			observe_tilemap(3);
	}
	if (!bit(off, 4) && !bit(more_off, 0) && layer_has_priority(LAYER_TEXT))
	{
		draw_text();
		drawn |= 1 << LAYER_TEXT;
	}
	if (!bit(off, 5) && !bit(more_off, 5) && layer_has_priority(LAYER_BITMAP))
	{
		draw_bitmap();
		drawn |= 1 << LAYER_BITMAP;
	}
	draw_backdrop();
	return drawn;
}

/* ---- sprites ---- */

s32_sprite_observer s32_video_sprite_observer = NULL;

static inline void put_sprite_pixel(const sprite_drawing *sprite, int x, int pen, int skipped_pen)
{
	int pixel;

	if (x < sprite->inside->left || x > sprite->inside->right || pen == skipped_pen)
		return;
	if (sprite->outside_row && x >= sprite->outside->left && x <= sprite->outside->right)
		return;
	pixel = sprite->pixels[pen];
	if (pixel < 0)
		return;
	if (!sprite->shadow)
		sprite->row[x] = (uint16_t)pixel;
	else
		sprite->row[x] &= 0x7fff;
}

/* The table of what each pen draws: the pen's pixel, or -1 where it draws nothing */
static void sprite_pixels(sprite_drawing *sprite)
{
	const int pens = sprite->bits8 ? 256 : 16;

	for (int pen = 0; pen < pens; pen++)
	{
		int pixel;

		if (!sprite->indirect)
			pixel = pen == 0 ? -1 : sprite->color | pen;
		else
		{
			pixel = sprite->bits8 ? sprite->table[pen >> 4] | (pen & 0x0f) : sprite->table[pen];
			if ((pixel & sprite->transparent_bits) == sprite->transparent_bits)
				pixel = -1;
		}
		sprite->pixels[pen] = pixel;
	}
}

/* A 32-bit word of sprite graphics: from the ROM bank, or from sprite RAM itself */
static uint32_t sprite_graphics(bool from_ram, uint32_t bank, uint32_t index)
{
	if (from_ram)
		return big_endian_word(&s32_board.sprite_ram[(index & 0x7fff) * 4]);
	{
		size_t word = (size_t)((bank << 20) | (index & 0xfffff));

		if (word >= video.sprite_rom_words)
			word = video.sprite_word_mask ? (word & video.sprite_word_mask) : (word % video.sprite_rom_words);

		/* (no array of the chips: the pager's blocks, s32/sprite_pager.h) */
		return big_endian_word(video.sprite_rom ? &video.sprite_rom[word * 4] : s32_sprite_bytes((uint32_t)(word * 4)));
	}
}

/* One row of a sprite: words of 8 pens (4 bits) or 4 (8 bits), each pen repeated or skipped by the
   zoom. The first and last pen of a word are transparent at all ones (unless the sprite is opaque),
   and a word that ends with them ends the row. */
static void draw_sprite_row(const sprite_drawing *sprite, bool from_ram, uint32_t bank, uint32_t address,
	int x, int x_end, int x_delta, int x_zoom, int end_pen)
{
	const int bits = sprite->bits8 ? 8 : 4;
	const int pens = 32 / bits;
	const int pen_mask = (1 << bits) - 1;
	int x_accumulator = 0;

	if (x_zoom == 0x10000 && !sprite->bits8 && !sprite->outside_row && !sprite->shadow)
	{
		const int left = sprite->inside->left;
		const int right = sprite->inside->right;
		const int32_t *pixels = sprite->pixels;
		uint16_t *row = sprite->row;
		const bool zero_transparent = pixels[0] < 0;

		while (x != x_end)
		{
			const uint32_t word = sprite_graphics(from_ram, bank, address++);

			if (word == 0 && zero_transparent)
			{
				const int rem = (x_end - x) * x_delta;
				const int step = rem < 8 ? rem : 8;

				x += step * x_delta;
				continue;
			}
			for (int index = 0; index < 8 && x != x_end; index++, x += x_delta)
			{
				const int pen = (int)(word >> (28 - 4 * index)) & 15;
				const int skipped_pen = (index == 0 || index == 7) ? end_pen : 0;

				if (x >= left && x <= right && pen != skipped_pen)
				{
					const int32_t pixel = pixels[pen];

					if (pixel >= 0)
						row[x] = (uint16_t)pixel;
				}
			}
			if (end_pen != 0 && (int)(word & 15) == 15)
				break;
		}
		return;
	}

	while (x != x_end)
	{
		const uint32_t word = sprite_graphics(from_ram, bank, address++);
		int pen = 0;

		if (word == 0 && sprite->pixels[0] < 0)
		{
			for (int index = 0; index < pens; index++)
			{
				while (x_accumulator < 0x10000 && x != x_end)
				{
					x += x_delta;
					x_accumulator += x_zoom;
				}
				x_accumulator -= 0x10000;
			}
			continue;
		}
		for (int index = 0; index < pens; index++)
		{
			const int skipped_pen = (index == 0 || index == pens - 1) ? end_pen : 0;

			pen = (int)(word >> (32 - bits * (index + 1))) & pen_mask;
			while (x_accumulator < 0x10000 && x != x_end)
			{
				put_sprite_pixel(sprite, x, pen, skipped_pen);
				x += x_delta;
				x_accumulator += x_zoom;
			}
			x_accumulator -= 0x10000;
		}
		if (end_pen != 0 && pen == pen_mask)
			break;
	}
}

/* A sprite entry (8 words): flags, source height and width, screen height (and bank bits), screen
   width, y, x, the graphics' offset in the bank, and the color. Hands back how many more entries it
   takes: an indirect table kept in the list takes two. */
static int draw_sprite(uint32_t entry, int x_offset, int y_offset, const area *inside, const area *outside)
{
	static const uint16_t transparent_bits[4][4] = {
		{ 0x7fff, 0x3fff, 0x1fff, 0x0fff },
		{ 0x3fff, 0x1fff, 0x0fff, 0x07ff },
		{ 0x3fff, 0x1fff, 0x0fff, 0x07ff },
		{ 0x1fff, 0x0fff, 0x07ff, 0x03ff }
	};
	const uint8_t *latched = s32_board.sprite_control_latched;
	const uint16_t flags = sprite_word(entry);
	const uint16_t size = sprite_word(entry + 1);
	const uint16_t height_word = sprite_word(entry + 2);
	const uint16_t width_word = sprite_word(entry + 3);
	const bool table_inline = bit(flags, 12);
	const bool from_ram = bit(flags, 10);
	const bool flip_y = bit(flags, 7);
	const bool flip_x = bit(flags, 6);
	const int source_height = size >> 8;
	const int height = height_word & 0x3ff;
	const int width = width_word & 0x3ff;
	const uint32_t bank = ((width_word & 0x0800) >> 11 | (width_word & 0x4000) >> 13) % (video.sprite_banks ? video.sprite_banks : 1);
	const int taken = (bit(flags, 13) && table_inline) ? 2 : 0;
	sprite_drawing sprite;
	int source_width;
	int end_pen;
	int x;
	int y;
	int x_delta = 1;
	int y_delta = 1;
	int x_end;
	int y_end;
	int x_zoom;
	int y_zoom;
	int y_accumulator = 0;
	uint32_t address = sprite_word(entry + 6) | (uint32_t)(height_word & 0xf000) << 4;

	sprite.inside = inside;
	sprite.outside = outside;
	sprite.indirect = bit(flags, 13);
	sprite.shadow = bit(flags, 11) && bit(latched[5], 0);
	sprite.bits8 = bit(flags, 9);
	sprite.color = 0x8000 | (sprite_word(entry + 7) & (sprite.bits8 ? 0x7f00 : 0x7ff0));
	source_width = sprite.bits8 ? (size & 0x3f) : ((size >> 1) & 0x3f);
	end_pen = bit(flags, 8) ? 0 : (sprite.bits8 ? 0xff : 0x0f);
	if (source_width == 0 || source_height == 0 || width == 0 || height == 0)
		return taken;

	sprite.transparent_bits = transparent_bits[latched[4] & 3][latched[5] & 3];
	if (sprite.bits8)
		sprite.transparent_bits &= 0xfff0;

	/* place it: the list's offset, then its alignment (0 or 3 centered, 1 by the far edge, 2 by the near) */
	x = sign_extend(sprite_word(entry + 5), 12) + (bit(flags, 4) ? x_offset : 0) + video.sprite_side;
	y = sign_extend(sprite_word(entry + 4), 12) + (bit(flags, 5) ? y_offset : 0);
	switch (flags & 3)
	{
		case 0:
		case 3: x -= (width - 1) / 2; break;
		case 1: x -= width - 1; break;
		default: break;
	}
	switch ((flags >> 2) & 3)
	{
		case 0:
		case 3: y -= (height - 1) / 2; break;
		case 1: y -= height - 1; break;
		default: break;
	}
	if (flip_x)
	{
		x += width - 1;
		x_delta = -1;
	}
	if (flip_y)
	{
		y += height - 1;
		y_delta = -1;
	}
	x_end = x + x_delta * width;
	y_end = y + y_delta * height;

	/* rows end at the sprite's width, or at the clip. (MAME tests a flipped sprite's end against the clip's
	   right edge instead of its left one, so the sprite runs on to the left edge reading whatever follows
	   it in the ROM: an opaque one, which ignores end codes, leaves copies of the next frames there. The
	   reference, tools/reference/mame/sega/segas32_v.cpp, has the same line fixed.) */
	if (x_delta > 0 && x_end > inside->right)
	{
		x_end = inside->right + 1;
		if (x >= x_end)
			return taken;
	}
	if (x_delta < 0 && x_end < inside->left)
	{
		x_end = inside->left - 1;
		if (x <= x_end)
			return taken;
	}
	if (y_delta > 0 && (y > inside->bottom || y_end <= inside->top))
		return taken;
	if (y_delta < 0 && (y < inside->top || y_end >= inside->bottom))
		return taken;

	if (sprite.indirect)
	{
		/* the table follows the entry, or is an entry of the list picked by the color word */
		const uint32_t table = table_inline ? entry + 8 : 8 * (uint32_t)(sprite_word(entry + 7) & 0x1fff);

		for (int index = 0; index < 16; index++)
			sprite.table[index] = (uint16_t)((sprite_word(table + (uint32_t)index) & (sprite.bits8 ? 0xfff0 : 0xffff)) |
				(bit(latched[5], 0) ? 0x8000 : 0));
	}

	sprite_pixels(&sprite);
	if (s32_video_sprite_observer != NULL && !from_ram)
	{
		/* the pixel each pen puts in the buffer, as put_sprite_pixel works it out */
		uint16_t pixels[256];
		const int pens = sprite.bits8 ? 256 : 16;

		for (int pen = 0; pen < pens; pen++)
			pixels[pen] = (uint16_t)(!sprite.indirect ? (sprite.color | pen)
				: (sprite.bits8 ? sprite.table[pen >> 4] | (pen & 0x0f) : sprite.table[pen]));
		s32_video_sprite_observer(bank << 20 | (address & 0xfffff), source_width, source_height, sprite.bits8,
			end_pen == 0, pixels);
	}

	x_zoom = (((sprite.bits8 ? 4 : 8) * source_width) << 16) / width;
	y_zoom = (source_height << 16) / height;

	for (int row = y; row != y_end; row += y_delta)
	{
		if (row >= inside->top && row <= inside->bottom)
		{
			sprite.row = video.sprites[video.shown_sprites ^ 1][row];
			sprite.outside_row = row >= outside->top && row <= outside->bottom;
			draw_sprite_row(&sprite, from_ram, bank, address, x, x_end, x_delta, x_zoom, end_pen);
		}
		/* the zoom steps through the source rows */
		y_accumulator += y_zoom;
		address += (uint32_t)(source_width * (y_accumulator >> 16));
		y_accumulator &= 0xffff;
	}
	return taken;
}

/* The list in sprite RAM, 16 bytes an entry, its command in the top two bits of the first word: draw a
   sprite, set the clips (bit 12 the one to draw in, bit 13 the one to leave alone), jump (and with
   bit 13, set the offset sprites can add), or end. */
static void draw_sprite_list(void)
{
	const bool wide = video.wide && !bit(s32_board.sprite_control_latched[6], 0);
	const int side = wide ? S32_VIDEO_WIDE_SIDE : 0;
	const area screen = { 0, wide || bit(s32_board.sprite_control_latched[6], 0) ? 415 : 319, 0, HEIGHT - 1 };
	area inside = screen;
	area outside = { 0, -1, 0, -1 };
	int x_offset = 0;

	video.sprite_side = side;
	int y_offset = 0;
	int number = 0;

	for (int entries = 0; entries < 0x20000 / 16; entries++)
	{
		const uint32_t entry = 8 * (uint32_t)(number & 0x1fff);
		const uint16_t command = sprite_word(entry);

		switch (command >> 14)
		{
			case 0:
				number += 1 + draw_sprite(entry, x_offset, y_offset, &inside, &outside);
				break;
			case 1:
				if (bit(command, 12))
				{
					inside.left = sign_extend(sprite_word(entry + 2), 12);
					inside.right = sign_extend(sprite_word(entry + 3), 12);
					inside.top = sign_extend(command, 12);
					inside.bottom = sign_extend(sprite_word(entry + 1), 12);
					if (wide && inside.left <= 0 && inside.right >= 319)
						inside.right = screen.right;    /* (the whole screen: the wide one) */
					else
					{
						inside.left += side;
						inside.right += side;
					}
					clip_area(&inside, &screen);
				}
				if (bit(command, 13))
				{
					outside.left = sign_extend(sprite_word(entry + 6), 12) + side;
					outside.right = sign_extend(sprite_word(entry + 7), 12) + side;
					outside.top = sign_extend(sprite_word(entry + 4), 12);
					outside.bottom = sign_extend(sprite_word(entry + 5), 12);
				}
				number++;
				break;
			case 2:
				if (bit(command, 13))
				{
					y_offset = sign_extend(sprite_word(entry + 1), 12);
					x_offset = sign_extend(sprite_word(entry + 2), 12);
				}
				number = command & 0x1fff;
				break;
			default:
				return;
		}
	}
}

#ifdef __PSP__
#include <pspkernel.h>
uint64_t s32_prof_sprites_us, s32_prof_layers_us, s32_prof_mix_us;
uint32_t s32_prof_mix_fast_rows, s32_prof_mix_slow_rows, s32_prof_mix_copy_rows, s32_prof_mix_slow_px, s32_prof_mix_sprite_px;
uint32_t s32_prof_mix_slow_why;    /* bit 0 column_step, 1 flipped sprites, 2 not all fast, 3 more than 4 layers */
#endif

static bool plan_this = true;     /* s32_video_plan */
static bool plan_next = true;

void s32_video_plan(bool this_frame, bool next_frame)
{
	plan_this = this_frame;
	plan_next = next_frame;
}

bool s32_video_picture_planned(void)
{
	return plan_this;
}

void s32_video_sprites(bool erase, bool draw)
{
#ifdef __PSP__
	uint32_t t0 = sceKernelGetSystemTimeLow();
#endif
	if (!plan_this && !plan_next)
		return;
	if (erase && plan_next)
		memset(video.sprites[video.shown_sprites], 0xff, sizeof(video.sprites[0]));
	if (draw)
	{
		video.shown_sprites ^= 1;
		if (plan_next)
			draw_sprite_list();
	}
#ifdef __PSP__
	s32_prof_sprites_us += (uint32_t)(sceKernelGetSystemTimeLow() - t0);
#endif
}

/* ---- the mixer ---- */

/* Which color offset a layer takes (0x3E bit 15 and the layer's bit there pick how its own flag counts) */
static uint8_t color_offsets(bool layer_bit, bool layer_flag)
{
	switch ((bit(mixer_register(0x3e), 15) ? 2 : 0) | (layer_bit ? 1 : 0))
	{
		case 1: return 2;
		case 2: return layer_flag ? 0 : 2;
		default: return layer_flag ? 0 : 1;
	}
}

/* The sprite groups a layer blends with: the group equal to a value, at most it, at least it, or all */
static uint16_t sprite_blend(int encoding)
{
	const int value = encoding & 0x0f;

	switch ((encoding >> 4) & 3)
	{
		case 0: return (uint16_t)(1 << value);
		case 1: return (uint16_t)((1 << value) | ((1 << value) - 1));
		case 2: return (uint16_t)(~((1 << value) - 1) & 0xffff);
		default: return 0xffff;
	}
}

typedef struct sprite_grouping
{
	uint8_t shift;      /* where the group is in a sprite pixel */
	uint8_t mask;
	uint8_t base;       /* the first group's priority register */
} sprite_grouping;

/* The sprite groupings register 0x4C picks */
static const sprite_grouping groupings[16] = {
	{ 14, 0x00, 0x01 }, { 14, 0x01, 0x02 }, { 13, 0x03, 0x04 }, { 12, 0x07, 0x08 },
	{ 14, 0x01, 0x00 }, { 13, 0x03, 0x00 }, { 12, 0x07, 0x00 }, { 11, 0x0f, 0x00 },
	{ 14, 0x01, 0x00 }, { 13, 0x03, 0x00 }, { 12, 0x07, 0x00 }, { 11, 0x0f, 0x00 },
	{ 13, 0x01, 0x00 }, { 12, 0x03, 0x00 }, { 11, 0x07, 0x00 }, { 10, 0x0f, 0x00 }
};

/* The first layer down the list that is not transparent there; the backdrop always is. A sprite pixel
   all ones lets the layers below show, and the shadow pen darkens them. */
static inline const mix_layer *top_layer(const mix_layer *entry, const uint16_t *const *rows, int x, int sprite_pixel,
	int shadow_mask, int sprite_bits, int shadow_pen, uint16_t backdrop_pixel, int *pixel, int *shadow)
{
	for (;; entry++)
	{
		if (entry->index < LAYER_SPRITES)
		{
			*pixel = rows[entry->index][x] & 0x1fff;
			if (*pixel != 0)
				return entry;
			continue;
		}
		if (entry->index == LAYER_BACKDROP)
		{
			*pixel = backdrop_pixel;
			return entry;
		}
		*pixel = sprite_pixel;
		*shadow = ~sprite_pixel & shadow_mask;
		if ((sprite_pixel & 0x7fff) != 0x7fff)
		{
			*pixel = sprite_pixel & sprite_bits;
			if ((*pixel & 0x7ffe) != shadow_pen)
				return entry;
			*shadow = 1;
		}
	}
}

static inline const mix_layer *top_layer_no_sprite(const mix_layer *entry, const uint16_t *const *rows, int x,
	uint16_t backdrop_pixel, int *pixel)
{
	(void)rows;
	for (;; entry++)
	{
		const uint16_t *r = entry->row;

		if (!r)
		{
			*pixel = backdrop_pixel;
			return entry;
		}
		*pixel = r[x];
		if (*pixel != 0)
			return entry;
	}
}

static inline uint16_t palette_color(const mix_layer *entry, int pixel)
{
	if (entry->shift == 0)
		return s32_board.palette[(entry->palette_base + pixel) & 0x3fff];
	return s32_board.palette[(entry->palette_base + ((pixel >> entry->shift) & 0xfff0) + (pixel & 0x0f)) & 0x3fff];
}

uint16_t s32_video_tile_pen_color(int tilemap, uint16_t color, int pen)
{
	const uint16_t control = mixer_register(0x20 + 2 * (uint32_t)(LAYER_NBG0 + tilemap));
	mix_layer layer;

	layer.palette_base = (uint16_t)((control & 0x00f0) << 6);
	layer.shift = (control >> 8) & 3;
	return palette_color(&layer, ((color & 0x1ff) << 4 | (pen & 0x0f)) & 0x1fff);
}

uint16_t s32_video_sprite_pixel_color(uint16_t pixel)
{
	const uint16_t sprite_control = mixer_register(0x4c);
	const sprite_grouping grouping = groupings[sprite_control & 0x0f];
	const int group = (pixel >> grouping.shift) & grouping.mask;
	const uint16_t control = mixer_register(2 * (uint32_t)(grouping.base | group));
	mix_layer sprites;

	sprites.palette_base = (uint16_t)((((sprite_control & 3) != 3) ? control : sprite_control) & 0x00f0) << 6;
	sprites.shift = (control >> 8) & 3;
	return palette_color(&sprites, pixel & (((1 << grouping.shift) - 1) & 0x3fff));
}

/* What the mixer mixes with, the same on every row of a frame: the layers' order under each sprite group */
typedef struct mix_frame
{
	int blend_factor;
	sprite_grouping grouping;
	int shadow_mask;
	int sprite_bits;
	int shadow_pen;
	uint8_t sprite_flips;
	int offsets[3][3];
	bool plain[3];              /* the color offsets 0, 1, 2 add nothing */
	mix_layer orders[16][8];
} mix_frame;

/* A palette color (5 bits a channel, as the board's words have them) as the frame's pixel */
static uint32_t color_pixel[0x8000];
#ifdef __PSP__
static bool frame_32_valid;

static inline uint16_t pack_bgr565(uint32_t red, uint32_t green, uint32_t blue)
{
	return (uint16_t)((blue << 11) | ((green << 1 | green >> 4) << 5) | red);
}

static inline uint16_t color_555_to_565(uint32_t c)
{
	return (uint16_t)(((c & 0x7fe0u) << 1) | ((c & 0x0200u) >> 4) | (c & 0x001fu));
}
#endif

#ifdef __PSP__
/* A layer in the PSP mixer's quick list: what a pixel of it needs to become a palette index */
enum
{
	FAST_LAYER,             /* a layer: its pixel through the shift to the palette */
	FAST_BLEND_LAYER,       /* a layer that blends with some below it (no color offset): blended here */
	FAST_SLOW_LAYER,        /* a layer that takes a color offset: the whole mixer */
	FAST_SPRITES,
	FAST_SLOW_SPRITES,
	FAST_BACKDROP,
	FAST_SLOW_BACKDROP
};

typedef struct fast_entry
{
	const uint16_t *row;
	uint16_t base;
	uint16_t sprite_blend;
	uint8_t shift;
	uint8_t kind;
	uint8_t index;
	uint8_t blend;
} fast_entry;

static void fast_orders_of(const mix_layer *order, const mix_frame *frame, fast_entry *out)
{
	for (;; order++, out++)
	{
		const bool plain = frame->plain[order->offsets];

		out->row = NULL;
		out->base = order->palette_base;
		out->shift = order->shift;
		out->index = order->index;
		out->blend = order->blend;
		out->sprite_blend = order->sprite_blend;
		if (order->index == LAYER_BACKDROP)
		{
			out->kind = plain ? FAST_BACKDROP : FAST_SLOW_BACKDROP;
			return;
		}
		if (order->index == LAYER_SPRITES)
			out->kind = plain ? FAST_SPRITES : FAST_SLOW_SPRITES;
		else if (!plain)
			out->kind = FAST_SLOW_LAYER;
		else
			out->kind = order->blend == 0 ? FAST_LAYER : FAST_BLEND_LAYER;
	}
}

/* The first entry down a quick list that is not transparent at x, and its pixel (the backdrop's for the backdrop);
   NULL where a sprite's shadow or color offset needs the whole mixer */
static inline const fast_entry *fast_top(const fast_entry *e, int x, uint32_t sprite_pixel, uint32_t sprite_bits,
	uint32_t shadow_pen, uint32_t shadow_mask, uint32_t backdrop_pixel, uint32_t *pixel)
{
	for (;; e++)
	{
		uint32_t p;

		if (e->kind <= FAST_SLOW_LAYER)
		{
			if ((p = e->row[x]) != 0)
			{
				*pixel = p;
				return e;
			}
			continue;
		}
		if (e->kind >= FAST_BACKDROP)
		{
			*pixel = backdrop_pixel;
			return e;
		}
		if ((~sprite_pixel & shadow_mask) || e->kind == FAST_SLOW_SPRITES)
			return NULL;
		if ((sprite_pixel & 0x7fff) == 0x7fff)
			continue;    /* (all ones: the layers below show) */
		p = sprite_pixel & sprite_bits;
		if ((p & 0x7ffe) == shadow_pen)
			return NULL;
		*pixel = p;
		return e;
	}
}

static inline uint32_t fast_color(const uint16_t *pal, const fast_entry *e, uint32_t p)
{
	return pal[(e->base + (((p >> e->shift) & 0xfff0) | (p & 15))) & 0x3fff];
}

/* One pixel the whole way, as the mixer's loop below works it out: the topmost layer, its blend with the one
   under it, the shadow, the color offsets */
static uint16_t mix_pixel_565(const mix_frame *frame, const mix_layer (*orders)[8], const mix_layer *orders_no_sprite,
	const uint16_t *const *rows, int x, int sprite_pixel, uint16_t backdrop_pixel)
{
	const int blend_factor = frame->blend_factor;
	const int group = (sprite_pixel >> frame->grouping.shift) & frame->grouping.mask;
	int shadow = 0;
	int pixel;
	const mix_layer *first_layer = sprite_pixel == 0xffff
		? top_layer_no_sprite(orders_no_sprite, rows, x, backdrop_pixel, &pixel)
		: top_layer(orders[group], rows, x, sprite_pixel, frame->shadow_mask, frame->sprite_bits, frame->shadow_pen,
			backdrop_pixel, &pixel, &shadow);
	uint16_t color = palette_color(first_layer, pixel);
	int red = (color & 0x1f) + frame->offsets[first_layer->offsets][0];
	int green = ((color >> 5) & 0x1f) + frame->offsets[first_layer->offsets][1];
	int blue = ((color >> 10) & 0x1f) + frame->offsets[first_layer->offsets][2];

	if (first_layer->blend != 0)
	{
		int below;
		const mix_layer *second = sprite_pixel == 0xffff
			? top_layer_no_sprite(first_layer + 1, rows, x, backdrop_pixel, &below)
			: top_layer(first_layer + 1, rows, x, sprite_pixel, frame->shadow_mask, frame->sprite_bits, frame->shadow_pen,
				backdrop_pixel, &below, &shadow);

		if (bit(first_layer->blend, second->index) && (second->index != LAYER_SPRITES || bit(first_layer->sprite_blend, group)))
		{
			color = palette_color(second, below);
			red = shift_down(red * (7 - blend_factor) + ((color & 0x1f) + frame->offsets[second->offsets][0]) * (blend_factor + 1), 3);
			green = shift_down(green * (7 - blend_factor) + (((color >> 5) & 0x1f) + frame->offsets[second->offsets][1]) * (blend_factor + 1), 3);
			blue = shift_down(blue * (7 - blend_factor) + (((color >> 10) & 0x1f) + frame->offsets[second->offsets][2]) * (blend_factor + 1), 3);
		}
	}
	if (shadow)
	{
		red = shift_down(red, 1);
		green = shift_down(green, 1);
		blue = shift_down(blue, 1);
	}
	red = red > 31 ? 31 : (red > 0 ? red : 0);
	green = green > 31 ? 31 : (green > 0 ? green : 0);
	blue = blue > 31 ? 31 : (blue > 0 ? blue : 0);
	return pack_bgr565((uint32_t)red, (uint32_t)green, (uint32_t)blue);
}

/* ---- the PSP's quick mixer ----

   The same search from the top down as the mixer's, for the rows whose layers take no color offset: the rows of
   the layers that have something on the row are in a list, top first, closed by a row that is never transparent
   (the backdrop's place), so finding the top layer at a column is only loads and tests. A sprite pixel that is
   plainly there (no shadow) is found by looking only at the layers above its group's place. The colors come from
   the palette already in BGR565 (s32_palette_565), and a layer that blends finds the one under it the same way.
   A pixel a shadow could touch goes through mix_pixel_565. */
#define QUICK_LEVELS 9

typedef struct quick_plan
{
	bool ok;
	int count;                          /* layers above the backdrop, top first */
	const uint16_t *rows[QUICK_LEVELS]; /* and rows[count]: quick_backdrop_row */
	uint16_t base[QUICK_LEVELS];
	uint8_t shift[QUICK_LEVELS];
	uint8_t index[QUICK_LEVELS];        /* LAYER_; LAYER_BACKDROP at count */
	uint8_t blend[QUICK_LEVELS];        /* the layers it blends with (0: none) */
	uint16_t sprite_blend[QUICK_LEVELS];
	int8_t place[16];                   /* by sprite group: how many layers are above it (-1: under the backdrop) */
	uint16_t sprite_base[16];
	uint8_t sprite_shift[16];
	uint16_t backdrop_base;
	uint8_t backdrop_shift;
} quick_plan;

static uint16_t quick_backdrop_row[WIDTH];    /* all ones: never transparent */

static void plan_quick(quick_plan *plan, const fast_entry *none, fast_entry (*per_group)[9], int groups)
{
	const fast_entry *e;
	int n = 0;

	plan->ok = false;
	if (quick_backdrop_row[0] == 0)
		memset(quick_backdrop_row, 0xff, sizeof(quick_backdrop_row));
	for (e = none; e->kind <= FAST_SLOW_LAYER; e++)
	{
		if (e->kind == FAST_SLOW_LAYER || n >= QUICK_LEVELS - 1)
			return;
		plan->base[n] = e->base;
		plan->shift[n] = e->shift;
		plan->index[n] = e->index;
		plan->blend[n] = e->kind == FAST_BLEND_LAYER ? e->blend : 0;
		plan->sprite_blend[n] = e->sprite_blend;
		n++;
	}
	if (e->kind != FAST_BACKDROP)
		return;
	plan->count = n;
	plan->rows[n] = quick_backdrop_row;
	plan->index[n] = LAYER_BACKDROP;
	plan->blend[n] = 0;
	plan->backdrop_base = e->base;
	plan->backdrop_shift = e->shift;
	for (int group = 0; group < 16; group++)
		plan->place[group] = -1;
	for (int group = 0; group < groups; group++)
	{
		int position = 0;

		for (e = per_group[group];; e++, position++)
		{
			if (e->kind >= FAST_BACKDROP)
				break;
			if (e->kind == FAST_SLOW_SPRITES)
				return;
			if (e->kind == FAST_SPRITES)
			{
				plan->place[group] = (int8_t)position;
				plan->sprite_base[group] = e->base;
				plan->sprite_shift[group] = e->shift;
				break;
			}
		}
	}
	plan->ok = true;
}

static inline uint32_t quick_index(uint32_t base, uint32_t shift, uint32_t p)
{
	return (base + (((p >> shift) & 0xfff0) | (p & 15))) & 0x3fff;
}

static inline uint16_t quick_blend(uint32_t color, uint32_t below, uint32_t top_weight, uint32_t under_weight)
{
	const uint32_t red = ((color & 0x1f) * top_weight + (below & 0x1f) * under_weight) >> 3;
	const uint32_t green = (((color >> 5) & 0x1f) * top_weight + ((below >> 5) & 0x1f) * under_weight) >> 3;
	const uint32_t blue = (((color >> 10) & 0x1f) * top_weight + ((below >> 10) & 0x1f) * under_weight) >> 3;

	return pack_bgr565(red, green, blue);
}

/* One row; the columns left to the whole mixer go in 'slow' (their count is returned) */
static int quick_row(quick_plan *plan, const uint16_t *const *layer_rows, int right, uint16_t *dst,
	const mix_frame *frame, uint32_t backdrop_pixel, uint16_t *slow)
{
	const uint16_t *const pal = s32_board.palette;
	const uint16_t *const pal565 = s32_palette_565;
	const uint16_t *const sp = layer_rows[LAYER_SPRITES];
	const uint16_t *const *const rows = plan->rows;
	const int n = plan->count;
	const uint32_t top_weight = (uint32_t)(7 - frame->blend_factor);
	const uint32_t under_weight = (uint32_t)(frame->blend_factor + 1);
	const uint32_t group_shift = frame->grouping.shift;
	const uint32_t group_mask = frame->grouping.mask;
	const uint32_t shadow_mask = (uint32_t)frame->shadow_mask;
	const uint32_t sprite_bits = (uint32_t)frame->sprite_bits;
	const uint32_t shadow_pen = (uint32_t)frame->shadow_pen;
	const uint32_t backdrop_index = quick_index(plan->backdrop_base, plan->backdrop_shift, backdrop_pixel);
	const uint32_t backdrop_raw = pal[backdrop_index];
	const uint16_t backdrop_565 = pal565[backdrop_index];
	int slow_count = 0;

	for (int k = 0; k < n; k++)
		plan->rows[k] = layer_rows[plan->index[k]];
	for (int x = 0; x <= right; x++)
	{
		const uint32_t s = sp[x];
		uint32_t p, q, color;
		int k, k2;

		if (s != 0xffff)
		{
			const uint32_t group = (s >> group_shift) & group_mask;
			const int place = plan->place[group];
			uint32_t pixel, sprite_index;

			if (place < 0)
				goto no_sprite;
			if (~s & shadow_mask)
				goto whole;
			if ((s & 0x7fff) == 0x7fff)
				goto no_sprite;
			pixel = s & sprite_bits;
			if ((pixel & 0x7ffe) == shadow_pen)
				goto whole;
			sprite_index = quick_index(plan->sprite_base[group], plan->sprite_shift[group], pixel);
			for (k = 0; k < place; k++)
				if ((p = rows[k][x]) != 0)
					break;
			if (k == place)
			{
				dst[x] = pal565[sprite_index];    /* (a sprite never blends) */
				continue;
			}
			{
				const uint32_t top_index = quick_index(plan->base[k], plan->shift[k], p);
				const uint32_t blend = plan->blend[k];

				if (blend == 0)
				{
					dst[x] = pal565[top_index];
					continue;
				}
				for (k2 = k + 1; k2 < place; k2++)
					if ((q = rows[k2][x]) != 0)
						break;
				if (k2 == place)
				{
					if (((blend >> LAYER_SPRITES) & 1) && ((plan->sprite_blend[k] >> group) & 1))
						dst[x] = quick_blend(pal[top_index], pal[sprite_index], top_weight, under_weight);
					else
						dst[x] = pal565[top_index];
					continue;
				}
				if ((blend >> plan->index[k2]) & 1)
					dst[x] = quick_blend(pal[top_index], pal[quick_index(plan->base[k2], plan->shift[k2], q)],
						top_weight, under_weight);
				else
					dst[x] = pal565[top_index];
				continue;
			}
		}
	no_sprite:
		k = 0;
		while ((p = rows[k][x]) == 0)
			k++;
		if (k == n)
		{
			dst[x] = backdrop_565;
			continue;
		}
		{
			const uint32_t top_index = quick_index(plan->base[k], plan->shift[k], p);
			const uint32_t blend = plan->blend[k];

			if (blend == 0)
			{
				dst[x] = pal565[top_index];
				continue;
			}
			color = pal[top_index];
			k2 = k + 1;
			while ((q = rows[k2][x]) == 0)
				k2++;
			if (!((blend >> plan->index[k2]) & 1))
				dst[x] = pal565[top_index];
			else if (k2 == n)
				dst[x] = quick_blend(color, backdrop_raw, top_weight, under_weight);
			else
				dst[x] = quick_blend(color, pal[quick_index(plan->base[k2], plan->shift[k2], q)], top_weight,
					under_weight);
			continue;
		}
	whole:
		slow[slow_count++] = (uint16_t)x;
	}
	return slow_count;
}

static uint16_t quick_slow[WIDTH];

#ifdef S32_VERIFY_PAINT
uint32_t s32_paint_mismatches, s32_paint_checked;
#endif
#endif

static void mix_rows(void *context, int first, int last)
{
	const mix_frame *frame = (const mix_frame *)context;
	const int blend_factor = frame->blend_factor;
	const sprite_grouping grouping = frame->grouping;
	const int groups = grouping.mask + 1;
	/* the orders of the layers that have something on a row: a layer with nothing there is left out of them,
	   and they are made again when the rows that have nothing change */
	mix_layer orders[16][8];
	mix_layer orders_no_sprite[8];
	int n_no_sprite = 0;
	bool all_fast_no_sprite = false;
	bool fast_sprite_top[16] = { false };
	unsigned orders_for = ~0u;
#ifdef __PSP__
	fast_entry fast_orders[16][9];
	fast_entry fast_none[9];
	unsigned fast_for = ~0u;
	quick_plan plan;
#endif
#ifdef __PSP__
#define STORE_PIXEL_COLOR(color_555) do { const uint16_t stored = color_555_to_565(color_555); \
		video.frame_565[y][x] = stored; \
		if (column_step == 2 && x < video.visible.right) video.frame_565[y][x + 1] = stored; } while (0)
#define STORE_PIXEL_RGB(r, g, b) do { const uint16_t stored = pack_bgr565((uint32_t)(r), (uint32_t)(g), (uint32_t)(b)); \
		video.frame_565[y][x] = stored; \
		if (column_step == 2 && x < video.visible.right) video.frame_565[y][x + 1] = stored; } while (0)
#else
#define STORE_PIXEL_COLOR(color_555) do { const uint32_t stored = color_pixel[(color_555) & 0x7fff]; \
		video.frame[y][x] = stored; \
		if (column_step == 2 && x < video.visible.right) video.frame[y][x + 1] = stored; } while (0)
#define STORE_PIXEL_RGB(r, g, b) do { const uint32_t stored = (uint32_t)(r) << 19 | (uint32_t)(g) << 11 | (uint32_t)(b) << 3; \
		video.frame[y][x] = stored; \
		if (column_step == 2 && x < video.visible.right) video.frame[y][x + 1] = stored; } while (0)
#endif

	for (int y = first; y <= last; y++)
	{
		const uint16_t *rows[LAYER_SPRITES + 1];
		const uint16_t backdrop_pixel = video.backdrop[y] & 0x1fff;
		/* half lines: the layers but the text are drawn on the even rows only, so an odd row is the even one
		   above it, unless the text has something on it or on that one (then the text is sharp) */
		int layer_y = y;
		if (video.half_lines && (y & 1))
		{
			if (video.layers[LAYER_TEXT].empty[y] && video.layers[LAYER_TEXT].empty[y - 1])
			{
#ifdef __PSP__
				s32_prof_mix_copy_rows++;
				memcpy(video.frame_565[y], video.frame_565[y - 1], (size_t)(video.visible.right + 1) * sizeof(video.frame_565[y][0]));
#else
				memcpy(video.frame[y], video.frame[y - 1], (size_t)(video.visible.right + 1) * sizeof(video.frame[y][0]));
#endif
				continue;
			}
			layer_y = y - 1;
		}
		/* (the sprite buffer is scanned flipped as the sprite controls say) */
		const int sprite_y = bit(frame->sprite_flips, 1) ? video.visible.bottom - (layer_y - video.visible.top) : layer_y;
		int sprite_x = bit(frame->sprite_flips, 0) ? video.visible.right : video.visible.left;
		const int sprite_dx = bit(frame->sprite_flips, 0) ? -1 : 1;
		unsigned empty = 0;
		/* every other column, but the rows the text has something on (it stays sharp) */
		const int column_step = video.half_columns && video.layers[LAYER_TEXT].empty[y] ? 2 : 1;

		for (int index = LAYER_TEXT; index <= LAYER_BITMAP; index++)
		{
			const int source_y = index == LAYER_TEXT ? y : layer_y;

			if (video.layers[index].empty[source_y])
				empty |= 1u << index;
			rows[index] = video.layers[index].empty[source_y] ? transparent_row : video.layers[index].pixels[source_y];
		}
		rows[LAYER_SPRITES] = video.sprites[video.shown_sprites][sprite_y];

		if (empty != orders_for)
		{
			for (int group = 0; group < groups; group++)
			{
				int kept = 0;

				for (const mix_layer *entry = frame->orders[group];; entry++)
				{
					if (entry->index > LAYER_BITMAP || !(empty & (1u << entry->index)))
						orders[group][kept++] = *entry;
					if (entry->index == LAYER_BACKDROP)
						break;
				}
				fast_sprite_top[group] = orders[group][0].index == LAYER_SPRITES && orders[group][0].fast_plain != 0;
			}
			{
				int kept = 0;
				bool all_fast = true;

				for (const mix_layer *entry = orders[0];; entry++)
				{
					if (entry->index != LAYER_SPRITES)
					{
						if (!entry->fast_plain)
							all_fast = false;
						orders_no_sprite[kept++] = *entry;
					}
					if (entry->index == LAYER_BACKDROP)
						break;
				}
				n_no_sprite = kept - 1;
				all_fast_no_sprite = all_fast && n_no_sprite <= 4;
			}
			orders_for = empty;
		}
		for (int k = 0; k < n_no_sprite; k++)
			orders_no_sprite[k].row = rows[orders_no_sprite[k].index];
		orders_no_sprite[n_no_sprite].row = NULL;

#ifdef __PSP__
		/* The PSP's mixer: each layer's palette index made straight from its pixel (any shift), a sprite's too,
		   and only the pixels that blend, are shadowed or take a color offset go through the whole mixer */
		if (column_step == 1 && sprite_dx == 1)
		{
			const uint16_t * const pal = s32_board.palette;
			const uint16_t * const sp_row = rows[LAYER_SPRITES];
			uint16_t * const dst = video.frame_565[y];
			const int right = video.visible.right;
			const uint32_t sprite_bits = (uint32_t)frame->sprite_bits;
			const uint32_t shadow_pen = (uint32_t)frame->shadow_pen;
			const uint32_t shadow_mask = (uint32_t)frame->shadow_mask;
			const uint32_t group_shift = grouping.shift;
			const uint32_t group_mask = grouping.mask;
			const uint32_t top_weight = (uint32_t)(7 - blend_factor);
			const uint32_t under_weight = (uint32_t)(blend_factor + 1);
			uint16_t backdrop_565 = 0;
			uint32_t slow = 0;

			if (empty != fast_for)
			{
				for (int group = 0; group < groups; group++)
					fast_orders_of(orders[group], frame, fast_orders[group]);
				fast_orders_of(orders_no_sprite, frame, fast_none);
				plan_quick(&plan, fast_none, fast_orders, groups);
				fast_for = empty;
			}
			if (plan.ok)
			{
				const int slow_count = quick_row(&plan, rows, right, dst, frame, backdrop_pixel, quick_slow);

				for (int k = 0; k < slow_count; k++)
				{
					const int x = quick_slow[k];

					dst[x] = mix_pixel_565(frame, orders, orders_no_sprite, rows, x, sp_row[x], backdrop_pixel);
				}
				s32_prof_mix_slow_px += (uint32_t)slow_count;
				s32_prof_mix_copy_rows++;
#ifdef S32_VERIFY_PAINT
				for (int x = video.visible.left; x <= right; x++)
				{
					const uint16_t want = mix_pixel_565(frame, orders, orders_no_sprite, rows, x, sp_row[x], backdrop_pixel);

					s32_paint_checked++;
					if (dst[x] != want)
					{
						if (s32_paint_mismatches++ < 20)
							fprintf(stderr, "paint: y %d x %d got %04x want %04x sprite %04x\n", y, x, dst[x], want, sp_row[x]);
					}
				}
#endif
				continue;
			}
			for (int group = 0; group < groups; group++)
				for (fast_entry *e = fast_orders[group]; e->kind <= FAST_SLOW_LAYER; e++)
					e->row = rows[e->index];
			for (fast_entry *e = fast_none; e->kind <= FAST_SLOW_LAYER; e++)
				e->row = rows[e->index];
			{
				const fast_entry *e = fast_none;

				while (e->kind <= FAST_SLOW_LAYER)
					e++;
				if (e->kind == FAST_BACKDROP)
					backdrop_565 = color_555_to_565(pal[(e->base + ((((uint32_t)backdrop_pixel >> e->shift) & 0xfff0)
						| (backdrop_pixel & 15))) & 0x3fff]);
			}

			s32_prof_mix_fast_rows++;
			for (int x = video.visible.left; x <= right; x++)
			{
				const uint32_t sprite_pixel = sp_row[x];
				const uint32_t group = (sprite_pixel >> group_shift) & group_mask;
				const fast_entry *e;
				uint32_t p = 0;
				uint32_t color;

				e = fast_top(sprite_pixel == 0xffff ? fast_none : fast_orders[group], x, sprite_pixel, sprite_bits,
					shadow_pen, shadow_mask, backdrop_pixel, &p);
				if (e == NULL || e->kind == FAST_SLOW_LAYER || e->kind == FAST_SLOW_BACKDROP)
					goto whole;
				if (e->kind == FAST_BACKDROP)
				{
					dst[x] = backdrop_565;
					continue;
				}
				color = fast_color(pal, e, p);
				if (e->kind == FAST_BLEND_LAYER)
				{
					uint32_t below = 0;
					const fast_entry *second = fast_top(e + 1, x, sprite_pixel, sprite_bits, shadow_pen, shadow_mask,
						backdrop_pixel, &below);

					if (second == NULL || second->kind == FAST_SLOW_LAYER || second->kind == FAST_SLOW_BACKDROP)
						goto whole;
					if (((e->blend >> second->index) & 1)
						&& (second->index != LAYER_SPRITES || ((e->sprite_blend >> group) & 1)))
					{
						const uint32_t under = fast_color(pal, second, below);
						const uint32_t red = ((color & 0x1f) * top_weight + (under & 0x1f) * under_weight) >> 3;
						const uint32_t green = (((color >> 5) & 0x1f) * top_weight + ((under >> 5) & 0x1f) * under_weight) >> 3;
						const uint32_t blue = (((color >> 10) & 0x1f) * top_weight + ((under >> 10) & 0x1f) * under_weight) >> 3;

						dst[x] = pack_bgr565(red, green, blue);
						s32_prof_mix_sprite_px++;
						continue;
					}
				}
				dst[x] = color_555_to_565(color);
				continue;
			whole:
				dst[x] = mix_pixel_565(frame, orders, orders_no_sprite, rows, x, (int)sprite_pixel, backdrop_pixel);
				slow++;
			}
			s32_prof_mix_slow_px += slow;
			continue;
		}
		s32_prof_mix_slow_rows++;
		s32_prof_mix_slow_why |= (column_step != 1 ? 1u : 0u) | (sprite_dx != 1 ? 2u : 0u);
#endif

		for (int x = video.visible.left; x <= video.visible.right; x += column_step, sprite_x += sprite_dx * column_step)
		{
			const int sprite_pixel = rows[LAYER_SPRITES][sprite_x];
			int shadow = 0;
			int pixel;
			const mix_layer *first_layer;

			if (sprite_pixel == 0xffff)
			{
				first_layer = top_layer_no_sprite(orders_no_sprite, rows, x, backdrop_pixel, &pixel);
				if (first_layer->fast_plain)
				{
					STORE_PIXEL_COLOR(s32_board.palette[(first_layer->palette_base + pixel) & 0x3fff]);
					continue;
				}
				if (first_layer->blend == 0 && frame->plain[first_layer->offsets])
				{
					STORE_PIXEL_COLOR(palette_color(first_layer, pixel));
					continue;
				}
			}
			else
			{
				const int group = (sprite_pixel >> grouping.shift) & grouping.mask;

				first_layer = top_layer(orders[group], rows, x, sprite_pixel, frame->shadow_mask,
					frame->sprite_bits, frame->shadow_pen, backdrop_pixel, &pixel, &shadow);
				if (!shadow && first_layer->fast_plain)
				{
					STORE_PIXEL_COLOR(s32_board.palette[(first_layer->palette_base + pixel) & 0x3fff]);
					continue;
				}
				if (first_layer->blend == 0 && !shadow && frame->plain[first_layer->offsets])
				{
					STORE_PIXEL_COLOR(palette_color(first_layer, pixel));
					continue;
				}
			}
			{
				uint16_t color = palette_color(first_layer, pixel);
				int red = (color & 0x1f) + frame->offsets[first_layer->offsets][0];
				int green = ((color >> 5) & 0x1f) + frame->offsets[first_layer->offsets][1];
				int blue = ((color >> 10) & 0x1f) + frame->offsets[first_layer->offsets][2];

				if (first_layer->blend != 0)
				{
					int below;
					const int group = (sprite_pixel >> grouping.shift) & grouping.mask;
					const mix_layer *second = (sprite_pixel == 0xffff)
						? top_layer_no_sprite(first_layer + 1, rows, x, backdrop_pixel, &below)
						: top_layer(first_layer + 1, rows, x, sprite_pixel, frame->shadow_mask,
							frame->sprite_bits, frame->shadow_pen, backdrop_pixel, &below, &shadow);

					if (bit(first_layer->blend, second->index)
						&& (second->index != LAYER_SPRITES || bit(first_layer->sprite_blend, group)))
					{
						color = palette_color(second, below);
						red = shift_down(red * (7 - blend_factor) + ((color & 0x1f) + frame->offsets[second->offsets][0]) * (blend_factor + 1), 3);
						green = shift_down(green * (7 - blend_factor) + (((color >> 5) & 0x1f) + frame->offsets[second->offsets][1]) * (blend_factor + 1), 3);
						blue = shift_down(blue * (7 - blend_factor) + (((color >> 10) & 0x1f) + frame->offsets[second->offsets][2]) * (blend_factor + 1), 3);
					}
				}
				if (shadow)
				{
					red = shift_down(red, 1);
					green = shift_down(green, 1);
					blue = shift_down(blue, 1);
				}
				red = red > 31 ? 31 : (red > 0 ? red : 0);
				green = green > 31 ? 31 : (green > 0 ? green : 0);
				blue = blue > 31 ? 31 : (blue > 0 ? blue : 0);
				STORE_PIXEL_RGB(red, green, blue);
			}
		}
	}
}
#undef STORE_PIXEL_COLOR
#undef STORE_PIXEL_RGB

/* The frame from the layers: registers 0x00-0x1E give each sprite group its priority and palette, 0x20-0x2C
   each layer, 0x30-0x3A what each blends with, 0x40-0x4A two color offsets, 0x4C the sprite grouping and
   shadows, 0x4E blending */
static void mix(int drawn)
{
	const uint16_t blend_control = mixer_register(0x4e);
	const bool blending = bit(blend_control, 11);
	const uint16_t sprite_control = mixer_register(0x4c);
	const sprite_grouping grouping = groupings[sprite_control & 0x0f];
	static mix_frame frame;
	int (*offsets)[3] = frame.offsets;
	mix_layer (*orders)[8] = frame.orders;
	mix_layer sorted[8];
	int count = 0;

	frame.blend_factor = (blend_control >> 8) & 7;
	frame.grouping = grouping;
	frame.shadow_mask = bit(sprite_control, 2) ? 0x8000 : 0;
	frame.sprite_bits = ((1 << grouping.shift) - 1) & 0x3fff;
	frame.shadow_pen = 0x7ffe & frame.sprite_bits;
	frame.sprite_flips = s32_board.sprite_control_latched[2];
	for (int channel = 0; channel < 3; channel++)
	{
		offsets[0][channel] = sign_extend(mixer_register(0x40 + 2 * (uint32_t)channel), 6);
		offsets[1][channel] = sign_extend(mixer_register(0x46 + 2 * (uint32_t)channel), 6);
		offsets[2][channel] = 0;
	}
	for (int set = 0; set < 3; set++)
		frame.plain[set] = offsets[set][0] == 0 && offsets[set][1] == 0 && offsets[set][2] == 0;

	/* the layers that are on and have a priority, then the backdrop, from the top down */
	for (int index = LAYER_TEXT; index <= LAYER_BITMAP; index++)
	{
		const uint16_t control = mixer_register(0x20 + 2 * (uint32_t)index);
		const uint16_t blend = mixer_register(0x30 + 2 * (uint32_t)index);

		if (!bit((uint32_t)drawn, index) || (control & 0x0f) == 0)
			continue;
		sorted[count].row = NULL;
		sorted[count].index = (uint8_t)index;
		sorted[count].priority = (uint8_t)((control & 0x0f) << 3 | (6 - index));
		sorted[count].palette_base = (uint16_t)((control & 0x00f0) << 6);
		sorted[count].shift = (control >> 8) & 3;
		sorted[count].blend = blending ? (uint8_t)((blend >> 6) & 0xff) : 0;
		sorted[count].sprite_blend = sprite_blend(blend & 0x3f);
		sorted[count].offsets = color_offsets(bit(mixer_register(0x3e), index), bit(blend, 14));
		sorted[count].fast_plain = (sorted[count].blend == 0 && frame.plain[sorted[count].offsets] && sorted[count].shift == 0) ? 1 : 0;
		count++;
	}
	sorted[count].row = NULL;
	sorted[count].index = LAYER_BACKDROP;
	sorted[count].priority = 1 << 3;
	sorted[count].palette_base = (uint16_t)((mixer_register(0x2c) & 0x00f0) << 6);
	sorted[count].shift = (mixer_register(0x2c) >> 8) & 3;
	sorted[count].blend = 0;
	sorted[count].sprite_blend = 0;
	sorted[count].offsets = color_offsets(bit(mixer_register(0x3e), 8), bit(mixer_register(0x3e), 14));
	sorted[count].fast_plain = (frame.plain[sorted[count].offsets] && sorted[count].shift == 0) ? 1 : 0;
	count++;
	for (int index = 0; index < count; index++)
		for (int other = index + 1; other < count; other++)
			if (sorted[other].priority > sorted[index].priority)
			{
				const mix_layer swap = sorted[other];

				sorted[other] = sorted[index];
				sorted[index] = swap;
			}

	/* each sprite group goes in above the first layer of a lower priority */
	for (int group = 0; group <= grouping.mask; group++)
	{
		const uint16_t control = mixer_register(2 * (uint32_t)(grouping.base | group));
		const int priority = (control & 0x0f) << 3 | 7;
		int place = count;
		int copied = 0;
		mix_layer *sprites;

		for (int index = 0; index < count; index++)
		{
			if (priority > sorted[index].priority && place == count)
				place = copied++;
			orders[group][copied++] = sorted[index];
		}
		sprites = &orders[group][place];
		sprites->row = NULL;
		sprites->index = LAYER_SPRITES;
		sprites->priority = (uint8_t)priority;
		sprites->palette_base = (uint16_t)((((sprite_control & 3) != 3) ? control : sprite_control) & 0x00f0) << 6;
		sprites->shift = (control >> 8) & 3;
		sprites->blend = 0;
		sprites->sprite_blend = 0;
		sprites->offsets = color_offsets(bit(mixer_register(0x3e), 6), bit(sprite_control, 15));
		sprites->fast_plain = (frame.plain[sprites->offsets] && sprites->shift == 0) ? 1 : 0;
	}
	s32_workers_rows(mix_rows, &frame, video.visible.top, video.visible.bottom);
}

/* ---- the frame ---- */

void s32_video_draw_frame(void)
{
	const bool board_wide = bit(video_register(0x00), 15);
	const int width = board_wide || video.wide ? 416 : 320;

	if (!plan_this)
		return;
#ifdef __PSP__
	frame_32_valid = false;
#endif
	video.side = video.wide && !board_wide ? S32_VIDEO_WIDE_SIDE : 0;
	video.visible.left = 0;
	video.visible.right = width - 1;
	video.visible.top = 0;
	video.visible.bottom = HEIGHT - 1;

	/* the I/O chip's CNT1 output turns the display on */
	if (!bit(s32_board.io_cnt, 1))
	{
		for (int y = 0; y < HEIGHT; y++)
#ifdef __PSP__
			memset(video.frame_565[y], 0, (size_t)width * sizeof(video.frame_565[y][0]));
#else
			memset(video.frame[y], 0, (size_t)width * sizeof(video.frame[y][0]));
#endif
		return;
	}
#ifdef __PSP__
	{
		uint32_t t0 = sceKernelGetSystemTimeLow();
		int drawn = draw_layers();
		uint32_t t1 = sceKernelGetSystemTimeLow();
		mix(drawn);
		uint32_t t2 = sceKernelGetSystemTimeLow();
		s32_prof_layers_us += (uint32_t)(t1 - t0);
		s32_prof_mix_us += (uint32_t)(t2 - t1);
	}
#else
	mix(draw_layers());
#endif
}

#define BLANK_TILES_MOST 0x8000    /* 4 banks of 8192 tiles */

static uint8_t blank_tiles[BLANK_TILES_MOST];    /* by tile: 0 not looked at yet, 1 blank, 2 drawn */

bool s32_video_cell_blank(uint16_t cell)
{
	const uint32_t bank = (s32_board.tilebank_external & 1) << 1 | ((video_register(0x00) >> 10) & 1);
	const uint32_t tile = wrap_tile(bank << 13 | (cell & 0x1fff)) & (BLANK_TILES_MOST - 1);

	if (blank_tiles[tile] == 0)
	{
		const uint8_t *bytes = &video.tiles[(size_t)tile * 128];
		int index = 0;

		while (index < 128 && bytes[index] == 0)
			index++;
		blank_tiles[tile] = index == 128 ? 1 : 2;
	}
	return blank_tiles[tile] == 1;
}

void s32_video_set_cells(const uint16_t *words, const uint8_t *marks)
{
	own_cell_words = words;
	own_cell_marks = words ? marks : NULL;
}

void s32_video_init(const uint8_t *tiles, size_t tiles_size, const uint8_t *sprites, size_t sprites_size)
{
	memset(&video, 0, sizeof(video));
	memset(blank_tiles, 0, sizeof(blank_tiles));
	for (uint32_t color = 0; color < 0x8000; color++)
	{
		color_pixel[color] = (color & 0x1f) << 19 | ((color >> 5) & 0x1f) << 11 | ((color >> 10) & 0x1f) << 3;
	}
	video.tiles = tiles;
	video.tile_count = (uint32_t)(tiles_size / 128);
	video.tile_mask = (video.tile_count && (video.tile_count & (video.tile_count - 1)) == 0) ? (video.tile_count - 1) : 0;
	video.sprite_rom = sprites;
	video.sprite_rom_words = (uint32_t)(sprites_size / 4);
	video.sprite_word_mask = (video.sprite_rom_words && (video.sprite_rom_words & (video.sprite_rom_words - 1)) == 0) ? (video.sprite_rom_words - 1) : 0;
	video.sprite_banks = video.sprite_rom_words >> 20;
	video.visible.right = 319;
	video.visible.bottom = HEIGHT - 1;
	s32_board.sprites_due = s32_video_sprites;
	s32_board.frame_shown = s32_video_draw_frame;
}

/* The pen (0-15) of pixel 'x', 'y' (0-15) of a tile (bank << 13 | number), as the tilemaps draw it */
int s32_video_tile_pen(uint32_t tile, int x, int y)
{
	static const uint8_t byte_of_column[16] = { 0, 0, 2, 2, 1, 1, 3, 3, 4, 4, 6, 6, 5, 5, 7, 7 };
	const uint8_t *bytes = &video.tiles[(size_t)(tile % video.tile_count) * 128 + (size_t)(y & 15) * 8];
	const uint8_t value = bytes[byte_of_column[x & 15]];

	return (x & 1) ? (value & 0x0f) : (value >> 4);
}

void s32_video_set_half_lines(bool half)
{
	video.half_lines = half;
}

void s32_video_set_half_columns(bool half)
{
	video.half_columns = half;
}

void s32_video_set_wide(bool wide)
{
	video.wide = wide;
}

int s32_video_side(void)
{
	return video.side;
}

const uint32_t *s32_video_frame(int *width)
{
#ifdef __PSP__
	if (!frame_32_valid)
	{
		for (int y = 0; y < HEIGHT; y++)
			for (int x = 0; x <= video.visible.right; x++)
			{
				const uint16_t p = video.frame_565[y][x];
				const uint32_t r = p & 0x1fu;
				const uint32_t g = (p >> 6) & 0x1fu;
				const uint32_t b = (p >> 11) & 0x1fu;

				video.frame[y][x] = (r << 19) | (g << 11) | (b << 3);
			}
		frame_32_valid = true;
	}
#endif
	if (width)
		*width = video.visible.right + 1;
	return &video.frame[0][0];
}

#ifdef __PSP__
uint16_t *s32_video_frame_565(int *width)
{
	if (width)
		*width = video.visible.right + 1;
	return &video.frame_565[0][0];
}
#endif

uint64_t s32_video_frame_hash(void)
{
	uint64_t hash = 0xcbf29ce484222325ull;

	for (int y = 0; y < HEIGHT; y++)
		for (int x = 0; x <= video.visible.right; x++)
			for (int shift = 0; shift < 24; shift += 8)
				hash = (hash ^ ((video.frame[y][x] >> shift) & 0xff)) * 0x100000001b3ull;
	return hash;
}
