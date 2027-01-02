/*
 * This file is part of the Simutrans project under the Artistic License.
 * (see LICENSE.txt)
 */

#include <cmath>

#include "../descriptor/image.h"

#include "../simtypes.h"
#include "../simdebug.h"

#include "../tpl/vector_tpl.h"
#include "../dataobj/environment.h"

#include "simgraph.h"
#include "simgraph_palette.h"
#include "simgraph32.h"

#include "imagemanager32.h"



typedef uint8 PIXVAL32;


#ifdef MULTI_THREAD
 // currently just redrawing/rezooming
static pthread_mutex_t rezoom_img_mutex[MAX_THREADS];
static pthread_mutex_t recode_img_mutex;
#include "../utils/simthread.h"
#endif

/******************** color functions *****************************/

#define RGBMAPSIZE (0x8000+MAX_PLAYER_COUNT+LIGHT_COUNT+1024 /* included RGB343 transparent */)

/*
 * mapping tables for RGB 555 to actual output format
 * plus the special (player, day&night) colors appended
 *
 * 0x0000 - 0x7FFF: RGB colors
 * 0x8000 - 0x800F: Player colors
 * 0x8010 - 0x001F: Day&Night special colors
 * There are also transparent colors in 31 transparency levels
 * The following transparent colors are not in the colortable
 * 0x0x83F3 - 0xFFA1: 3 4 3 RGB transparent colors in 31 transparency levels
 */
static rgb888_t rgbmap_day_night[RGBMAPSIZE];

/*
 * same as rgbmap_day_night, but always daytime colors
 */
static rgb888_t rgbmap_all_day[RGBMAPSIZE];

/*
 * mapping table for special-colors (AI player colors)
 * to actual output format - day&night mode
 * 16 sets of 16 colors
 */
static rgb888_t specialcolormap_day_night[256];


/*
 * mapping table for special-colors (AI player colors)
 * to actual output format - all day mode
 * 16 sets of 16 colors
 */
rgb888_t specialcolormap_all_day[256];


#define TRANSPARENT_RUN (0x8000u)

#define PIXVAL_SPECIAL_COLOR_START (0x8000)
#define PIXVAL_TRANSPARENT_START (0x8020+(31*31))
#define PIXVAL_TRANSPARENT_END (0x8020+(31*31)+(0x3FF*31))

static int light_level = 0;

/*
 * special colors during nighttime
 */
static rgb888_t display_night_lights[LIGHT_COUNT] = {
	{ 0xD3, 0xC3, 0x80 }, // Dark windows, lit yellowish at night
	{ 0x80, 0xC3, 0xD3 }, // Lighter windows, lit blueish at night
	{ 0xFF, 0xFF, 0x53 }, // Yellow light
	{ 0xFF, 0x21, 0x1D }, // Red light
	{ 0x01, 0xDD, 0x01 }, // Green light
	{ 0x6B, 0x6B, 0x6B }, // Non-darkening grey 1 (menus)
	{ 0x9B, 0x9B, 0x9B }, // Non-darkening grey 2 (menus)
	{ 0xB3, 0xB3, 0xB3 }, // non-darkening grey 3 (menus)
	{ 0xC9, 0xC9, 0xC9 }, // Non-darkening grey 4 (menus)
	{ 0xDF, 0xDF, 0xDF }, // Non-darkening grey 5 (menus)
	{ 0xFF, 0xFF, 0xE3 }, // Nearly white light at day, yellowish light at night
	{ 0xD3, 0xC3, 0x80 }, // Windows, lit yellow
	{ 0xD3, 0xC3, 0x80 }, // Windows, lit yellow
	{ 0xE1, 0x00, 0xE1 }, // purple light for signals
	{ 0x01, 0x01, 0xFF }  // blue light
};

// offsets of first and second company color
static uint8 player_offsets[MAX_PLAYER_COUNT][2];

static uint8 player_night = 0xFF;
static uint8 player_day = 0xFF;


const rgb888_t* activate_player_color(sint8 player_nr, bool daynight)
{
	// caches the last settings
	if (!daynight) {
		if (player_day != player_nr) {
			int i;
			player_day = player_nr;
			for (i = 0; i < 8; i++) {
				rgbmap_all_day[0x8000 + i] = specialcolormap_all_day[player_offsets[player_day][0] + i];
				rgbmap_all_day[0x8008 + i] = specialcolormap_all_day[player_offsets[player_day][1] + i];
			}
		}
		return rgbmap_all_day;
	}
	else {
		// changing color table
		if (player_night != player_nr) {
			int i;
			player_night = player_nr;
			for (i = 0; i < 8; i++) {
				rgbmap_day_night[0x8000 + i] = specialcolormap_day_night[player_offsets[player_night][0] + i];
				rgbmap_day_night[0x8008 + i] = specialcolormap_day_night[player_offsets[player_night][1] + i];
			}
		}
		return rgbmap_day_night;
	}
}

inline static PIXVAL16 rgb_to_pixval(rgb888_t col)
{
	return ((col.r & 0xF8) << 8) | ((col.g & 0xFC) << 3) | (col.b >> 3);
}

static int night_shift = -1;

void imagemanager32_t::calc_base_pal_from_night_shift(const int night)
{
	if (night == night_shift) {
		return;
	}

	const int night2 = min(night, 4);
	const int day = 4 - night2;
	unsigned int i;
	night_shift = night;

	// constant multiplier 0,66 - dark night  255 will drop to 49, 55 to 10
	//                     0,7  - dark, but all is visible     61        13
	//                     0,73                                72        15
	//                     0,75 - quite bright                 80        17
	//                     0,8    bright                      104        22

	const double RG_night_multiplier = pow(0.75, night) * ((light_level + 8.0) / 8.0);
	const double B_night_multiplier = pow(0.83, night) * ((light_level + 8.0) / 8.0);

	for (i = 0; i < 0x8000; i++) {
		// (1<<15) this is total no of all possible colors in RGB555)
		// RGB 555 input
		int R = (i & 0x7C00) >> 7;
		int G = (i & 0x03E0) >> 2;
		int B = (i & 0x001F) << 3;
		// lines generate all possible colors in 555RGB code - input
		// however the result is in 888RGB - 8bit per channel

		rgbmap_day_night[i] = {
			(uint8)(R * RG_night_multiplier),
			(uint8)(G * RG_night_multiplier),
			(uint8)(B * B_night_multiplier),
		};

	}

	// again the same but for transparent colors
	for (i = 0; i < 0x0400; i++) {
		// RGB 343 input
		int R = (i & 0x0380) >> 2;
		int G = (i & 0x0078) << 1;
		int B = (i & 0x0007) << 5;
#if 0	// Transparent colors darken a dark landscape => so we do not touch them
		// lines generate all possible colors in 343RGB code - input
		// however the result is in 888RGB - 8bit per channel
		R = (int)(R * RG_night_multiplier);
		G = (int)(G * RG_night_multiplier);
		B = (int)(B * B_night_multiplier);
#endif
		rgbmap_day_night[0x8000 + MAX_PLAYER_COUNT + LIGHT_COUNT + i] = { (uint8)R, (uint8)G, (uint8)B };
	}

	// player color map (and used for map display etc.)
	for (i = 0; i < SPECIAL_COLOR_COUNT; i++) {
		const int R = (int)(special_pal[i].r * RG_night_multiplier);
		const int G = (int)(special_pal[i].g * RG_night_multiplier);
		const int B = (int)(special_pal[i].b * B_night_multiplier);

		specialcolormap_day_night[i] = { (uint8)R, (uint8)G, (uint8)B };
	}

	// special light colors (actually, only non-darkening greys should be used)
	for (i = 0; i < LIGHT_COUNT; i++) {
		specialcolormap_day_night[SPECIAL_COLOR_COUNT + i] = display_day_lights[i];
	}

	// init with black for forbidden colors
	for (i = SPECIAL_COLOR_COUNT + LIGHT_COUNT; i < 256; i++) {
		specialcolormap_day_night[i] = { 0,0,0 };
	}

	// default player colors
	for (i = 0; i < 8; i++) {
		rgbmap_day_night[0x8000 + i] = specialcolormap_day_night[player_offsets[0][0] + i];
		rgbmap_day_night[0x8008 + i] = specialcolormap_day_night[player_offsets[0][1] + i];
	}
	player_night = 0;

	// Lights
	for (i = 0; i < LIGHT_COUNT; i++) {
		const int day_R = display_day_lights[i].r;
		const int day_G = display_day_lights[i].g;
		const int day_B = display_day_lights[i].b;

		const int night_R = display_night_lights[i].r;
		const int night_G = display_night_lights[i].g;
		const int night_B = display_night_lights[i].b;

		const int R = (day_R * day + night_R * night2) >> 2;
		const int G = (day_G * day + night_G * night2) >> 2;
		const int B = (day_B * day + night_B * night2) >> 2;

		rgbmap_day_night[0x8000 + MAX_PLAYER_COUNT + i] = { (uint8)max(R,0), (uint8)max(G,0), (uint8)max(B,0) };
	}

	imagemanager32_t::recode();
	gfx->mark_screen_dirty();
}


// set first and second company color for player
void imagemanager32_t::set_player_color_scheme(const int player, const uint8 col1, const uint8 col2)
{
	if (player_offsets[player][0] != col1 || player_offsets[player][1] != col2) {
		// set new player colors
		player_offsets[player][0] = col1;
		player_offsets[player][1] = col2;

		if (player == player_day || player == player_night) {
			// and recalculate map (and save it)
			calc_base_pal_from_night_shift(0);
			memcpy(rgbmap_all_day, rgbmap_day_night, RGBMAPSIZE * sizeof(*rgbmap_day_night));
			if (night_shift != 0) {
				calc_base_pal_from_night_shift(night_shift);
			}
			// calc_base_pal_from_night_shift resets player_night to 0
			player_day = player_night;
		}

		imagemanager32_t::recode();
		gfx->mark_screen_dirty();
	}
}

void imagemanager32_t::set_light_color(int light_idx, rgb888_t day_colour, rgb888_t night_colour)
{
	display_day_lights[light_idx] = day_colour;
	display_night_lights[light_idx] = night_colour;
}

/*********************************** image functions ********************************/

// Flags for recoding
#define FLAG_HAS_PLAYER_COLOR (1)
#define FLAG_HAS_TRANSPARENT_COLOR (2)
#define FLAG_ZOOMABLE (4)
#define FLAG_REZOOM (8)
#define FLAG_DAY_RECODED (16)


struct imd {
	img_t img;
	img_t base;

	uint8 zoom_factor;	// current zoom factor
	uint8 recode_flags;
	uint16 player_flags; // bit # is player number, ==1 cache image needs recoding
	uint16 base_player_flags; // Same for base images

	// since only few images have actually player color, we save some byte ...
	// this contained the cached recoded images in day/night
	union {
		PIXVAL16** player_data;
		PIXVAL16* recoded_data;
	};

	// all daylight unzoomed variants
	union {
		PIXVAL16** base_player_data;
		PIXVAL16* base_recoded_data;
	};

	PIXVAL16* zoom_data[MAX_PIX]; // zoomed original data, stored space
	uint32 zoom_len[MAX_PIX];    // current zoom image data size (used for allocation purposes only)

	const image_t* node; // original image data
};

#define IS_16BIT(img) (img.node->flags&image_t::IMG_IS_16BIT)

vector_tpl<imd> images;
static bool image_manager_ready = false;


#define PIXVAL_SPECIAL_COLOR_START (0x8000)
#define PIXVAL_SPECIAL_COLOR_START (0x8000)
#define PIXVAL_TRANSPARENT_SPECIAL_START (0x8020+(16*31))
#define PIXVAL_TRANSPARENT_RGB343_START (0x8020+(31*31))
#define PIXVAL_TRANSPARENT_END (0x8020+(31*31)+(1024*31))

static void inline write_color(uint16* &d16, uint8 alpha, const rgb888_t *rgb)
{
#ifndef SIM_BIG_ENDIAN
	uint8* dest = (uint8*)d16;
	// little endian, blue is first
	*dest++ = rgb->b;
	*dest++ = rgb->g;
	*dest++ = rgb->r;
	*dest++ = alpha;
	d16 = (uint16*)dest;
#else
	uint8* dest = (uint8*)d16;
	// little endian, alpha is first
	*dest++ = alpha;
	*dest++ = rgb->r;
	*dest++ = rgb->g;
	*dest++ = rgb->b;
	d16 = (uint16*)dest;
#endif
}

/**
 * Convert a certain image data to actual output data
 */
static uint32 recode_img_src_target16to32(scr_coord_val h, PIXVAL16* src, const PIXVAL16* target, const rgb888_t *rgbmap)
{
	PIXVAL16* dest = (PIXVAL16*)target;
	if (h > 0) {
		do {
			uint16 runlen = *dest++ = *src++;
			// decode rows
			do {
				// clear run is always ok
				runlen = *dest++ = *src++;
				if (runlen & TRANSPARENT_RUN) {
					runlen &= ~TRANSPARENT_RUN;
					while (runlen--) {
						// expand transparent color
						const uint8 alpha = 255-((*src - 0x8020) % 31) * 8-8;
						write_color(dest, alpha, rgbmap + ((*src - 0x8020) / 31 + 0x8000));
						src++;
					}
				}
				else {
					// now just convert the color pixels
					while (runlen--) {
						write_color(dest, 0, rgbmap + (*src++) );
					}
				}
				// next clear run or zero = end
			} while ((runlen = *dest++ = *src++));
		} while (--h);
	}
	return dest - target;
}


#define RED32(p) ((uint8 *)(p))[2]
#define GREEN32(p) ((uint8 *)(p))[1]
#define BLUE32(p) ((uint8 *)(p))[0]

/**
 * Convert a certain image data to actual output data
 */
static uint32 recode_img_darken32( sint16 h, PIXVAL16* src, const PIXVAL16* target)
{
	const double RG_night_multiplier = pow(0.75, night_shift) * ((light_level + 8.0) / 8.0);
	const double B_night_multiplier = pow(0.83, night_shift) * ((light_level + 8.0) / 8.0);

	static image_t img;
	img.flags = 0;

	// same runlen encoding as 16 bit
	PIXVAL16* dest = (PIXVAL16*)target;
	if (h > 0) {
		do {
			uint16 runlen = *dest++ = *src++;
			// decode rows
			do {
				// clear run is always ok
				runlen = *dest++ = *src++;
				if (runlen & TRANSPARENT_RUN) {
					runlen &= ~TRANSPARENT_RUN;
					while (runlen--) {
						// darken transparent color
						*dest++ = *src++;
						*dest++ = *src++;
						RED32(dest - 2) *= RG_night_multiplier;
						GREEN32(dest - 2) *= RG_night_multiplier;
						BLUE32(dest - 2) *= B_night_multiplier;
					}
				}
				else {
					// now just convert the color pixels
					while (runlen--) {
						// darken opaue color
						*dest++ = *src++;
						*dest++ = *src++;
						RED32(dest-2) *= RG_night_multiplier;
						GREEN32(dest-2) *= RG_night_multiplier;
						BLUE32(dest-2) *= B_night_multiplier;
					}
				}
				// next clear run or zero = end
			} while ((runlen = *dest++ = *src++));
		} while (--h);
	}
	return dest - target;
}


/**
 * Handles the conversion of an image to the output color
 */
static void recode_img(const image_id n, const sint8 player_nr, bool daynight)
{
	// may this image be zoomed
	imd& im = images[n];
#ifdef MULTI_THREAD
	pthread_mutex_lock(&recode_img_mutex);
	if ((im.player_flags & (1 << player_nr)) == 0) {
		// other thread did already the re-code...
		pthread_mutex_unlock(&recode_img_mutex);
		return;
	}
#endif
	if (im.recode_flags & FLAG_HAS_PLAYER_COLOR && im.player_data == NULL) {
		im.player_data = MALLOCN(PIXVAL16*, MAX_PLAYER_COUNT);
		memset(im.player_data, 0, sizeof(PIXVAL16*) * MAX_PLAYER_COUNT);
	}

	if (IS_16BIT(im)) {
		PIXVAL16* src = (PIXVAL16*)(im.zoom_data[0] ? im.zoom_data[0] : im.node->data[0]);
		PIXVAL16*& dest = (im.recode_flags & FLAG_HAS_PLAYER_COLOR) ? im.player_data[player_nr] : im.recoded_data;
		if (dest == NULL) {
			dest = MALLOCN(PIXVAL16, (im.zoom_data[0] ? im.zoom_len[0] : im.node->len[0])*2);
		}
		// contains now the player color ...
		recode_img_src_target16to32(im.img.h, src, dest, activate_player_color(player_nr, daynight));
	}
	else {
		if (im.recode_flags & FLAG_HAS_PLAYER_COLOR) {
			assert(0);
		}
		else {
			uint32 len_day = im.zoom_data[0] ? im.zoom_len[0] : im.node->len[0];
			uint32 len_night = im.zoom_data[1] ? im.zoom_len[1] : im.node->len[1];
			uint32 len_player = im.zoom_data[2] ? im.zoom_len[2] : im.node->len[2];
			uint32 len = max(len_day, max(len_night, len_player));	// buffer large enough for day/nicht and colors

			PIXVAL16* src = (PIXVAL16*)(im.zoom_data[0] ? im.zoom_data[0] : im.node->data[0]);
			PIXVAL16*& dest = (im.recode_flags & FLAG_HAS_PLAYER_COLOR) ? im.player_data[player_nr] : im.recoded_data;
			if (dest == NULL) {
				dest = MALLOCN(PIXVAL16, len * 2);
			}
			// contains now the player color ...
			if (!daynight || night_shift == 0) {
				// just copy day image
				memcpy(dest, src, len_day * sizeof(PIXVAL16));
			}
			else {
				PIXVAL16* src_night = (PIXVAL16*)(im.zoom_data[1] ? im.zoom_data[1] : im.node->data[1]);
				if (src_night) {
					if (night_shift < 4) {
						// just darken as needed
						recode_img_darken32(im.img.h, src, dest);
					}
					else {
						// copy night image
						memcpy(dest, src_night, len_night * sizeof(PIXVAL16));
					}
				}
				else {
					// just darken as needed
					recode_img_darken32(im.img.h, src, dest);
				}
			}
		}
	}
	im.player_flags &= ~(1 << player_nr);
#ifdef MULTI_THREAD
	pthread_mutex_unlock(&recode_img_mutex);
#endif
}

// recode base img to daylight colors
static void recode_base_img(const image_id n, const sint8 player_nr)
{
	// may this image be zoomed
	imd& im = images[n];
#ifdef MULTI_THREAD
	pthread_mutex_lock(&recode_img_mutex);
	if ((im.base_player_flags & (1 << player_nr)) == 0) {
		// other thread did already the re-code...
		pthread_mutex_unlock(&recode_img_mutex);
		return;
	}
#endif
	bool use_multiplayer = im.recode_flags & FLAG_HAS_PLAYER_COLOR;
	if (use_multiplayer && im.base_player_data == NULL) {
		im.base_player_data = MALLOCN(PIXVAL16*, MAX_PLAYER_COUNT);
		memset(im.base_player_data, 0, sizeof(PIXVAL16*) * MAX_PLAYER_COUNT);
	}
	bool use_zoomed = im.zoom_data[0] && !(im.recode_flags & FLAG_ZOOMABLE);	// zoomed as base!
	if (IS_16BIT(im)) {
		PIXVAL16* src = (PIXVAL16*)(use_zoomed ? im.zoom_data[0] : im.node->data[0]);
		sint16 h = use_zoomed ? im.img.h : im.node->h;
		uint32 len = use_zoomed ? im.zoom_len[0] : im.node->len[0];
		PIXVAL16*& dest = use_multiplayer ? im.base_player_data[player_nr] : im.base_recoded_data;
		if (dest == NULL) {
			dest = MALLOCN(PIXVAL16, len*2);
		}
		recode_img_src_target16to32(h, src, dest, activate_player_color(player_nr, false));
	}
	else {
		if (!use_multiplayer) {
			// can reuse base image
			PIXVAL16* src = (PIXVAL16*)(use_zoomed ? im.zoom_data[0] : im.node->data[0]);
			sint16 h = use_zoomed ? im.img.h : im.node->h;
			uint32 len = use_zoomed ? im.zoom_len[0] : im.node->len[0];
			PIXVAL16*& dest = im.base_recoded_data;
			if (dest == NULL) {
				dest = MALLOCN(PIXVAL16, len * 2);
			}
			memcpy(dest, src, len * 2);
		}
		else {
			//must render base image into player colors
			assert(0);
		}
	}
	im.base_player_flags &= ~(1 << player_nr);
#ifdef MULTI_THREAD
	pthread_mutex_unlock(&recode_img_mutex);
#endif
}



/*
 * Static buffers for rezoom_img()
 */
static uint8* rezoom_baseimage[MAX_THREADS];
static PIXVAL16* rezoom_baseimage2[MAX_THREADS];
static size_t rezoom_size[MAX_THREADS];


// for zoom out
#define SumSubpixel(p) \
	if(*(p)<255  &&  valid<255) { \
	if(*(p)==1) { valid = 255; r = g = b = 0; } else { valid ++; } /* mark special colors */\
		r += (p)[1]; \
		g += (p)[2]; \
		b += (p)[3]; \
	}

// recode 4*bytes into PIXVAL16
PIXVAL16 inline compress_pixel(uint8* p)
{
	return (((p[0] == 1 ? 0x8000 : 0) | p[1]) + (((uint16)p[2]) << 5) + (((uint16)p[3]) << 10));
}

// recode 4*bytes into PIXVAL16, respect transparency
PIXVAL16 inline compress_pixel_transparent(uint8* p)
{
	return p[0] == 255 ? 0x73FE : compress_pixel(p);
}

// zoom-in pixel taking color of above/below and transparency of diagonal neighbor into account
PIXVAL16 inline zoomin_pixel(uint8* p, uint8* pab, uint8* prl, uint8* pdia)
{
	if (p[0] == 255) {
		if ((pab[0] | prl[0] | pdia[0]) == 255) {
			return 0x73FE; // pixel and one neighbor transparent -> return transparent
		}
		// pixel transparent but all three neighbors not -> interpolate
		uint8 valid = 0;
		uint8 r = 0, g = 0, b = 0;
		SumSubpixel(pab);
		SumSubpixel(prl);
		if (valid == 0) {
			return 0x73FE;
		}
		else if (valid == 255) {
			return (0x8000 | r) + (((uint16)g) << 5) + (((uint16)b) << 10);
		}
		else {
			return (r / valid) + (((uint16)(g / valid)) << 5) + (((uint16)(b / valid)) << 10);
		}
	}
	else {
		if ((pab[0] & prl[0] & pdia[0]) != 255) {
			// pixel and one neighbor not transparent
			return compress_pixel(p);
		}
		return 0x73FE;
	}
}



// actual zooming and returns the length in PIXVAL16
static uint32 rezoom_core16bit( const image_t *img, sint8 num, sint16 den, int n, scr_rect &dim )
{
	// embed the baseimage in an image with margin ~ remainder
	const sint16 x_rem = (img->x * num) % den;
	const sint16 y_rem = (img->y * num) % den;
	const sint16 xl_margin = max(x_rem, 0);
	const sint16 xr_margin = max(-x_rem, 0);
	const sint16 yl_margin = max(y_rem, 0);
	const sint16 yr_margin = max(-y_rem, 0);
	// baseimage top-left  corner is at (xl_margin, yl_margin)
	// ...       low-right corner is at (xr_margin, yr_margin)

	sint32 orgzoomwidth = ((img->w + den - 1) / den) * den;
	sint32 newzoomwidth = (orgzoomwidth * num) / den;
	sint32 orgzoomheight = ((img->h + den - 1) / den) * den;
	sint32 newzoomheight = (orgzoomheight * num) / den;

	// we will unpack, re-sample, pack it

	// thus the unpack buffer must at least fit the window => find out maximum size
	// Note: This value is certainly way bigger than the average size we'll get,
	// but it's the worst scenario possible, a succession of solid - transparent - solid - transparent
	// pattern.
	// This would encode EACH LINE as:
	// 0x0000 (0 transparent) 0x0001 PIXWORD 0x0001 (every 2 pixels, 3 words) 0x0000 (EOL)
	// The extra +1 is to make sure we cover divisions with module != 0
	// We end with an over sized buffer for the normal usage, but since it's re-used for all re-zooms,
	// it's not performance critical and we are safe from all possible inputs.

	size_t new_size = (((newzoomwidth * 3) / 2) + 1 + 2) * newzoomheight * sizeof(PIXVAL16);
	size_t unpack_size = (xl_margin + orgzoomwidth + xr_margin) * (yl_margin + orgzoomheight + yr_margin) * 4;
	if (unpack_size > new_size) {
		new_size = unpack_size;
	}
	new_size = ((new_size * 128) + 127) / 128; // enlarge slightly to try and keep buffers on their own cacheline for multithreaded access. A portable aligned_alloc would be better.
	if (rezoom_size[n] < new_size) {
		free(rezoom_baseimage2[n]);
		free(rezoom_baseimage[n]);
		rezoom_size[n] = new_size;
		rezoom_baseimage[n] = MALLOCN(uint8, new_size);
		rezoom_baseimage2[n] = reinterpret_cast<PIXVAL16*>(MALLOCN(uint8, new_size));
	}
	uint8 *buffer = rezoom_baseimage[n];
	memset(buffer, 255, new_size); // fill with invalid data to mark transparent regions

	// index of top-left corner
	uint32 baseoff = 4 * (yl_margin * (xl_margin + orgzoomwidth + xr_margin) + xl_margin);
	sint32 basewidth = xl_margin + orgzoomwidth + xr_margin;

	// now: unpack the image
	PIXVAL16* src = img->data[0];
	for (sint32 y = 0; y < img->h; ++y) {
		uint16 runlen;
		uint8* p = buffer + baseoff + y * (basewidth * 4);

		// decode line
		runlen = *src++;
		do {
			// clear run
			p += (runlen & ~TRANSPARENT_RUN) * 4;
			// color pixel
			runlen = (*src++) & ~TRANSPARENT_RUN;
			while (runlen--) {
				// get rgb components
				PIXVAL s = *src++;
				*p++ = (s >> 15);
				*p++ = (s & 31);
				s >>= 5;
				*p++ = (s & 31);
				s >>= 5;
				*p++ = (s & 31);
			}
			runlen = *src++;
		} while (runlen != 0);
	}

	// now we have the image, we do a repack then
	PIXVAL16 *dest = (PIXVAL16*)rezoom_baseimage2[n];
	switch (den) {
	case 1: {
		assert(num == 2);

		// first half row - just copy values, do not fiddle with neighbor colors
		uint8* p1 = buffer + baseoff;
		for (sint16 x = 0; x < orgzoomwidth; x++) {
			PIXVAL c1 = compress_pixel_transparent(p1 + (x * 4));
			// now set the pixel ...
			dest[x * 2] = c1;
			dest[x * 2 + 1] = c1;
		}
		// skip one line
		dest += newzoomwidth;

		for (sint16 y = 0; y < orgzoomheight - 1; y++) {
			uint8* p1 = buffer + baseoff + y * (basewidth * 4);
			// copy leftmost pixels
			dest[0] = compress_pixel_transparent(p1);
			dest[newzoomwidth] = compress_pixel_transparent(p1 + basewidth * 4);
			for (sint16 x = 0; x < orgzoomwidth - 1; x++) {
				uint8* px1 = p1 + (x * 4);
				// pixel at 2,2 in 2x2 superpixel
				dest[x * 2 + 1] = zoomin_pixel(px1, px1 + 4, px1 + basewidth * 4, px1 + basewidth * 4 + 4);

				// 2x2 superpixel is transparent but original pixel was not
				// preserve one pixel
				if (dest[x * 2 + 1] == 0x73FE && px1[0] != 255 && dest[x * 2] == 0x73FE && dest[x * 2 - newzoomwidth] == 0x73FE && dest[x * 2 - newzoomwidth - 1] == 0x73FE) {
					// preserve one pixel
					dest[x * 2 + 1] = compress_pixel(px1);
				}

				// pixel at 2,1 in next 2x2 superpixel
				dest[x * 2 + 2] = zoomin_pixel(px1 + 4, px1, px1 + basewidth * 4 + 4, px1 + basewidth * 4);

				// pixel at 1,2 in next row 2x2 superpixel
				dest[x * 2 + newzoomwidth + 1] = zoomin_pixel(px1 + basewidth * 4, px1 + basewidth * 4 + 4, px1, px1 + 4);

				// pixel at 1,1 in next row next 2x2 superpixel
				dest[x * 2 + newzoomwidth + 2] = zoomin_pixel(px1 + basewidth * 4 + 4, px1 + basewidth * 4, px1 + 4, px1);
			}
			// copy rightmost pixels
			dest[2 * orgzoomwidth - 1] = compress_pixel_transparent(p1 + 4 * (orgzoomwidth - 1));
			dest[2 * orgzoomwidth + newzoomwidth - 1] = compress_pixel_transparent(p1 + 4 * (orgzoomwidth - 1) + basewidth * 4);
			// skip two lines
			dest += 2 * newzoomwidth;
		}
		// last half row - just copy values, do not fiddle with neighbor colors
		p1 = buffer + baseoff + (orgzoomheight - 1) * (basewidth * 4);
		for (sint16 x = 0; x < orgzoomwidth; x++) {
			PIXVAL c1 = compress_pixel_transparent(p1 + (x * 4));
			// now set the pixel ...
			dest[x * 2] = c1;
			dest[x * 2 + 1] = c1;
		}
		break;
	}
	case 2:
		for (sint16 y = 0; y < newzoomheight; y++) {
			uint8* p1 = buffer + baseoff + ((y * den + 0 - y_rem) / num) * (basewidth * 4);
			uint8* p2 = buffer + baseoff + ((y * den + 1 - y_rem) / num) * (basewidth * 4);
			for (sint16 x = 0; x < newzoomwidth; x++) {
				uint8 valid = 0;
				uint8 r = 0, g = 0, b = 0;
				sint16 xreal1 = ((x * den + 0 - x_rem) / num) * 4;
				sint16 xreal2 = ((x * den + 1 - x_rem) / num) * 4;
				SumSubpixel(p1 + xreal1);
				SumSubpixel(p1 + xreal2);
				SumSubpixel(p2 + xreal1);
				SumSubpixel(p2 + xreal2);
				if (valid == 0) {
					*dest++ = 0x73FE;
				}
				else if (valid == 255) {
					*dest++ = (0x8000 | r) + (((uint16)g) << 5) + (((uint16)b) << 10);
				}
				else {
					*dest++ = (r / valid) + (((uint16)(g / valid)) << 5) + (((uint16)(b / valid)) << 10);
				}
			}
		}
		break;
	case 3:
		for (sint16 y = 0; y < newzoomheight; y++) {
			uint8* p1 = buffer + baseoff + ((y * den + 0 - y_rem) / num) * (basewidth * 4);
			uint8* p2 = buffer + baseoff + ((y * den + 1 - y_rem) / num) * (basewidth * 4);
			uint8* p3 = buffer + baseoff + ((y * den + 2 - y_rem) / num) * (basewidth * 4);
			for (sint16 x = 0; x < newzoomwidth; x++) {
				uint8 valid = 0;
				uint16 r = 0, g = 0, b = 0;
				sint16 xreal1 = ((x * den + 0 - x_rem) / num) * 4;
				sint16 xreal2 = ((x * den + 1 - x_rem) / num) * 4;
				sint16 xreal3 = ((x * den + 2 - x_rem) / num) * 4;
				SumSubpixel(p1 + xreal1);
				SumSubpixel(p1 + xreal2);
				SumSubpixel(p1 + xreal3);
				SumSubpixel(p2 + xreal1);
				SumSubpixel(p2 + xreal2);
				SumSubpixel(p2 + xreal3);
				SumSubpixel(p3 + xreal1);
				SumSubpixel(p3 + xreal2);
				SumSubpixel(p3 + xreal3);
				if (valid == 0) {
					*dest++ = 0x73FE;
				}
				else if (valid == 255) {
					*dest++ = (0x8000 | r) + (((uint16)g) << 5) + (((uint16)b) << 10);
				}
				else {
					*dest++ = (r / valid) | (((uint16)(g / valid)) << 5) | (((uint16)(b / valid)) << 10);
				}
			}
		}
		break;
	case 4:
		for (sint16 y = 0; y < newzoomheight; y++) {
			uint8* p1 = buffer + baseoff + ((y * den + 0 - y_rem) / num) * (basewidth * 4);
			uint8* p2 = buffer + baseoff + ((y * den + 1 - y_rem) / num) * (basewidth * 4);
			uint8* p3 = buffer + baseoff + ((y * den + 2 - y_rem) / num) * (basewidth * 4);
			uint8* p4 = buffer + baseoff + ((y * den + 3 - y_rem) / num) * (basewidth * 4);
			for (sint16 x = 0; x < newzoomwidth; x++) {
				uint8 valid = 0;
				uint16 r = 0, g = 0, b = 0;
				sint16 xreal1 = ((x * den + 0 - x_rem) / num) * 4;
				sint16 xreal2 = ((x * den + 1 - x_rem) / num) * 4;
				sint16 xreal3 = ((x * den + 2 - x_rem) / num) * 4;
				sint16 xreal4 = ((x * den + 3 - x_rem) / num) * 4;
				SumSubpixel(p1 + xreal1);
				SumSubpixel(p1 + xreal2);
				SumSubpixel(p1 + xreal3);
				SumSubpixel(p1 + xreal4);
				SumSubpixel(p2 + xreal1);
				SumSubpixel(p2 + xreal2);
				SumSubpixel(p2 + xreal3);
				SumSubpixel(p2 + xreal4);
				SumSubpixel(p3 + xreal1);
				SumSubpixel(p3 + xreal2);
				SumSubpixel(p3 + xreal3);
				SumSubpixel(p3 + xreal4);
				SumSubpixel(p4 + xreal1);
				SumSubpixel(p4 + xreal2);
				SumSubpixel(p4 + xreal3);
				SumSubpixel(p4 + xreal4);
				if (valid == 0) {
					*dest++ = 0x73FE;
				}
				else if (valid == 255) {
					*dest++ = (0x8000 | r) + (((uint16)g) << 5) + (((uint16)b) << 10);
				}
				else {
					*dest++ = (r / valid) | (((uint16)(g / valid)) << 5) | (((uint16)(b / valid)) << 10);
				}
			}
		}
		break;
	case 8:
		for (sint16 y = 0; y < newzoomheight; y++) {
			uint8* p1 = buffer + baseoff + ((y * den + 0 - y_rem) / num) * (basewidth * 4);
			uint8* p2 = buffer + baseoff + ((y * den + 1 - y_rem) / num) * (basewidth * 4);
			uint8* p3 = buffer + baseoff + ((y * den + 2 - y_rem) / num) * (basewidth * 4);
			uint8* p4 = buffer + baseoff + ((y * den + 3 - y_rem) / num) * (basewidth * 4);
			uint8* p5 = buffer + baseoff + ((y * den + 4 - y_rem) / num) * (basewidth * 4);
			uint8* p6 = buffer + baseoff + ((y * den + 5 - y_rem) / num) * (basewidth * 4);
			uint8* p7 = buffer + baseoff + ((y * den + 6 - y_rem) / num) * (basewidth * 4);
			uint8* p8 = buffer + baseoff + ((y * den + 7 - y_rem) / num) * (basewidth * 4);
			for (sint16 x = 0; x < newzoomwidth; x++) {
				uint8 valid = 0;
				uint16 r = 0, g = 0, b = 0;
				sint16 xreal1 = ((x * den + 0 - x_rem) / num) * 4;
				sint16 xreal2 = ((x * den + 1 - x_rem) / num) * 4;
				sint16 xreal3 = ((x * den + 2 - x_rem) / num) * 4;
				sint16 xreal4 = ((x * den + 3 - x_rem) / num) * 4;
				sint16 xreal5 = ((x * den + 4 - x_rem) / num) * 4;
				sint16 xreal6 = ((x * den + 5 - x_rem) / num) * 4;
				sint16 xreal7 = ((x * den + 6 - x_rem) / num) * 4;
				sint16 xreal8 = ((x * den + 7 - x_rem) / num) * 4;
				SumSubpixel(p1 + xreal1);
				SumSubpixel(p1 + xreal2);
				SumSubpixel(p1 + xreal3);
				SumSubpixel(p1 + xreal4);
				SumSubpixel(p1 + xreal5);
				SumSubpixel(p1 + xreal6);
				SumSubpixel(p1 + xreal7);
				SumSubpixel(p1 + xreal8);
				SumSubpixel(p2 + xreal1);
				SumSubpixel(p2 + xreal2);
				SumSubpixel(p2 + xreal3);
				SumSubpixel(p2 + xreal4);
				SumSubpixel(p2 + xreal5);
				SumSubpixel(p2 + xreal6);
				SumSubpixel(p2 + xreal7);
				SumSubpixel(p2 + xreal8);
				SumSubpixel(p3 + xreal1);
				SumSubpixel(p3 + xreal2);
				SumSubpixel(p3 + xreal3);
				SumSubpixel(p3 + xreal4);
				SumSubpixel(p3 + xreal5);
				SumSubpixel(p3 + xreal6);
				SumSubpixel(p3 + xreal7);
				SumSubpixel(p3 + xreal8);
				SumSubpixel(p4 + xreal1);
				SumSubpixel(p4 + xreal2);
				SumSubpixel(p4 + xreal3);
				SumSubpixel(p4 + xreal4);
				SumSubpixel(p4 + xreal5);
				SumSubpixel(p4 + xreal6);
				SumSubpixel(p4 + xreal7);
				SumSubpixel(p4 + xreal8);
				SumSubpixel(p5 + xreal1);
				SumSubpixel(p5 + xreal2);
				SumSubpixel(p5 + xreal3);
				SumSubpixel(p5 + xreal4);
				SumSubpixel(p5 + xreal5);
				SumSubpixel(p5 + xreal6);
				SumSubpixel(p5 + xreal7);
				SumSubpixel(p5 + xreal8);
				SumSubpixel(p6 + xreal1);
				SumSubpixel(p6 + xreal2);
				SumSubpixel(p6 + xreal3);
				SumSubpixel(p6 + xreal4);
				SumSubpixel(p6 + xreal5);
				SumSubpixel(p6 + xreal6);
				SumSubpixel(p6 + xreal7);
				SumSubpixel(p6 + xreal8);
				SumSubpixel(p7 + xreal1);
				SumSubpixel(p7 + xreal2);
				SumSubpixel(p7 + xreal3);
				SumSubpixel(p7 + xreal4);
				SumSubpixel(p7 + xreal5);
				SumSubpixel(p7 + xreal6);
				SumSubpixel(p7 + xreal7);
				SumSubpixel(p7 + xreal8);
				SumSubpixel(p8 + xreal1);
				SumSubpixel(p8 + xreal2);
				SumSubpixel(p8 + xreal3);
				SumSubpixel(p8 + xreal4);
				SumSubpixel(p8 + xreal5);
				SumSubpixel(p8 + xreal6);
				SumSubpixel(p8 + xreal7);
				SumSubpixel(p8 + xreal8);
				if (valid == 0) {
					*dest++ = 0x73FE;
				}
				else if (valid == 255) {
					*dest++ = (0x8000 | r) + (((uint16)g) << 5) + (((uint16)b) << 10);
				}
				else {
					*dest++ = (r / valid) | (((uint16)(g / valid)) << 5) | (((uint16)(b / valid)) << 10);
				}
			}
		}
		break;
	default: assert(0);
	}

	// now encode the image again
	dest = (PIXVAL16*)buffer;
	for (sint16 y = 0; y < newzoomheight; y++) {
		PIXVAL* line = ((PIXVAL*)rezoom_baseimage2[n]) + (y * newzoomwidth);
		PIXVAL count;
		sint16 x = 0;
		uint16 clear_colored_run_pair_count = 0;

		do {
			// check length of transparent pixels
			for (count = 0; x < newzoomwidth && line[x] == 0x73FE; count++, x++)
			{
			}
			// first runlength: transparent pixels
			*dest++ = count;
			uint16 has_alpha = 0;
			// copy for non-transparent
			count = 0;
			while (x < newzoomwidth && line[x] != 0x73FE) {
				PIXVAL pixval = line[x++];
				if (pixval >= 0x8020 && !has_alpha) {
					if (count) {
						*dest++ = count;
						dest += count;
						count = 0;
						*dest++ = TRANSPARENT_RUN;
					}
					has_alpha = TRANSPARENT_RUN;
				}
				else if (pixval < 0x8020 && has_alpha) {
					if (count) {
						*dest++ = count + TRANSPARENT_RUN;
						dest += count;
						count = 0;
						*dest++ = TRANSPARENT_RUN;
					}
					has_alpha = 0;
				}
				count++;
				dest[count] = pixval;
			}

			/*
			 * If it is not the first clear-colored-run pair and its colored run is empty
			 * --> it is superfluous and can be removed by rolling back the pointer
			 */
			if (clear_colored_run_pair_count > 0 && count == 0) {
				dest--;
				// this only happens at the end of a line, so no need to increment clear_colored_run_pair_count
			}
			else {
				*dest++ = count + has_alpha; // number of colored pixels
				dest += count; // skip them
				clear_colored_run_pair_count++;
			}
		} while (x < newzoomwidth);
		*dest++ = 0; // mark line end
	}

	dim.w = newzoomwidth;
	dim.h = newzoomheight;
	return (uint32)(dest - (PIXVAL16*)buffer);
}


#undef  SumSubpixel

// for zoom out 32b
#ifndef SIM_BIG_ENDIAN
#define SumSubpixel(p) \
	if(alpha(p)<255  &&  valid<255) { \
        a += ((uint8*)(p))[3]; \
		r += ((uint8*)(p))[2]; \
		g += ((uint8*)(p))[1]; \
		b += ((uint8*)(p))[0]; \
        valid ++; \
	}
#else
#define SumSubpixel(p) \
	if (alpha(p) < 255 && valid < 255) { \
		a += ((uint8*)(p))[0]; \
		r += ((uint8*)(p))[1]; \
		g += ((uint8*)(p))[2]; \
		b += ((uint8*)(p))[3]; \
		valid++; \
}
#endif

#ifndef SIM_BIG_ENDIAN
#define WritePixel32(p) \
	if(valid==0) { \
		*(p) = 0xFFFFFFFFul; \
	} \
	else { \
		uint8 *ptr = (uint8*)(p); \
		*ptr++ = b / valid; \
		*ptr++ = g / valid; \
		*ptr++ = r / valid; \
		*ptr++ = a / valid; \
	}
#else
#define WritePixel32(p) \
	if(valid=0) { \
		*(p) = 0xFFFFFFFFul; \
	} \
	else { \
		((uint8*)(p))[3] = b / valid; \
		((uint8*)(p))[2] = g / valid; \
		((uint8*)(p))[1] = r / valid; \
		((uint8*)(p))[0] = a / valid; \
	}
#endif

#ifndef SIM_BIG_ENDIAN
#define alpha(p) (((uint8*)(p))[3])
#else
#define alpha(p) (((uint8*)(p))[0])
#endif


// zoom-in pixel taking color of above/below and transparency of diagonal neighbor into account
uint32 inline zoomin_pixel32(uint32* p, uint32* pab, uint32* prl, uint32* pdia)
{
	if (alpha(p) == 255) {
		if ((alpha(pab) | alpha(prl) | alpha(pdia)) == 255) {
			return 0xFFFFFFFFul; // pixel and one neighbor transparent -> return transparent
		}
	}
	else {
		if ((alpha(pab) & alpha(prl) & alpha(pdia)) == 255) {
			return 0xFFFFFFFFul; // pixel not but and all neighbor transparent -> return transparent
		}
	}
	// pixel -> interpolate
	uint8 valid = 0;
	uint16 r = 0, g = 0, b = 0, a = 0;
	SumSubpixel(pab);
	SumSubpixel(prl);
	if (valid == 0) {
		return 0xFFFFFFFF;
	}
	else if (a > 4 * valid) {
		// transparent
		return (((uint32)a / valid) << 24) + ((r / valid) << 16) + ((g / valid) << 8) + (b / valid);
	}
	else {
		// opaque
		return (((uint32)r / valid) << 16) + ((g / valid) << 8) + (b / valid);
	}
}


// colors with higher alpha are considered transparent
#define ALPHA_THRESHOLD_HIGH (0xF8000000u)
#define ALPHA_THRESHOLD_LOW (0x07FFFFFFu)


/**
 * Encodes an image into a 32 bit data struct
 * may fail on special colorsspecial colors.
 *
 * the data are rle encoded same as 16 bit
 * alternating tansparent run then
 * either 0x8000+x for alpha run, followed by and opaque run
 * or opaque run either followed by alpha run or a transparent run (got first line)
 * end of row marked by 0x0000 for transparent run
 */
static uint32 encode_image32(uint32* src, PIXVAL* dest_base, scr_rect* dim, sint32 img_size)
{
	uint16* dest = dest_base;
	uint16* colored_run_counter;

	const sint32 x = dim->x;
	const sint32 max_width = dim->w + 1;

	for (int line = dim->y; line <= dim->y + dim->h; line++) {
		int row_px_count = 0; // index of the currently handled pixel
		uint16 clear_colored_run_pair_count = 0;

		uint32 pix = src[x + row_px_count + line * img_size];
		row_px_count++;

		do { // read one row
			uint16 count = 0;

			// read transparent pixels
			while (pix >= ALPHA_THRESHOLD_HIGH) {
				count++;
				if (row_px_count >= max_width) { // end of line ?
					break;
				}
				pix = src[x + row_px_count + line * img_size];
				row_px_count++;
			}
			// write number of transparent pixels
			*dest++ = count;

			// position to write number of colored pixels to
			colored_run_counter = dest++;
			count = 0;

			uint16 has_transparent = 0;
			while (pix < ALPHA_THRESHOLD_HIGH) {
				// write the colored pixel
				if (pix>= ALPHA_THRESHOLD_LOW && !has_transparent) {
					if (count) {
						*colored_run_counter = count;
						*dest++ = 0x8000;
						colored_run_counter = dest++;
						count = 0;
					}
					has_transparent = 0x8000;
				}
				else if (pix < ALPHA_THRESHOLD_LOW && has_transparent) {
					if (count) {
						*colored_run_counter = count + has_transparent;
						*dest++ = 0x8000;
						colored_run_counter = dest++;
						count = 0;
					}
					has_transparent = 0;
				}
				if (!has_transparent) {
					pix &= 0x00FFFFFFul;
				}
				memcpy(dest, &pix, sizeof(uint32));
				dest += 2;
				count++;
				if (row_px_count >= max_width) { // end of line ?
					break;
				}
				pix = src[x + row_px_count + line * img_size];
				row_px_count++;
			}

			/*
			 * If it is not the first clear-colored-run pair and its colored run is empty
			 * --> it is superfluous and can be removed by rolling back the pointer
			 */
			if (clear_colored_run_pair_count > 0 && count == 0) {
				dest -= 2;
				// this only happens at the end of a line, so no need to increment clear_colored_run_pair_count
			}
			else {
				*colored_run_counter = count + has_transparent;
				clear_colored_run_pair_count++;
			}
		} while (row_px_count < max_width);

		*dest++ = 0;
	}

	return dest - dest_base;
}




// actual zooming and returns the length in PIXVAL16
static uint32 rezoom_core32bit(const image_t* img, int node, sint8 num, sint16 den, int n, scr_rect& dim)
{
	// embed the baseimage in an image with margin ~ remainder
	const sint16 x_rem = (img->x * num) % den;
	const sint16 y_rem = (img->y * num) % den;
	const sint16 xl_margin = max(x_rem, 0);
	const sint16 xr_margin = max(-x_rem, 0);
	const sint16 yl_margin = max(y_rem, 0);
	const sint16 yr_margin = max(-y_rem, 0);
	// baseimage top-left  corner is at (xl_margin, yl_margin)
	// ...       low-right corner is at (xr_margin, yr_margin)

	sint32 orgzoomwidth = ((img->w + den - 1) / den) * den;
	sint32 newzoomwidth = (orgzoomwidth * num) / den;
	sint32 orgzoomheight = ((img->h + den - 1) / den) * den;
	sint32 newzoomheight = (orgzoomheight * num) / den;

	// we will unpack, re-sample, pack it

	// thus the unpack buffer must at least fit the window => find out maximum size
	// Note: This value is certainly way bigger than the average size we'll get,
	// but it's the worst scenario possible, a succession of solid - transparent - solid - transparent
	// pattern.
	// This would encode EACH LINE as:
	// 0x0000 (0 transparent) 0x0001 uint32 0x0001 (every 2 pixels, 3 words) 0x0000 (EOL)
	// The extra +1 is to make sure we cover divisions with module != 0
	// We end with an over sized buffer for the normal usage, but since it's re-used for all re-zooms,
	// it's not performance critical and we are safe from all possible inputs.

	size_t new_size = (newzoomwidth * 6 + 4) * newzoomheight + 4;
	size_t unpack_size = (xl_margin + orgzoomwidth + xr_margin) * (yl_margin + orgzoomheight + yr_margin) * 4;
	if (unpack_size > new_size) {
		new_size = unpack_size;
	}
	new_size = ((new_size * 128) + 127) / 128; // enlarge slightly to try and keep buffers on their own cacheline for multithreaded access. A portable aligned_alloc would be better.
	if (rezoom_size[n] < new_size) {
		free(rezoom_baseimage2[n]);
		free(rezoom_baseimage[n]);
		rezoom_size[n] = new_size;
		rezoom_baseimage[n] = MALLOCN(uint8, new_size);
		rezoom_baseimage2[n] = reinterpret_cast<PIXVAL16*>(MALLOCN(uint8, new_size));
	}
	uint32* buffer = (uint32 *)rezoom_baseimage[n];
	memset(buffer, 255, new_size); // fill with invalid data to mark transparent regions

	// index of top-left corner
	uint32 baseoff = (yl_margin * (xl_margin + orgzoomwidth + xr_margin) + xl_margin);
	sint32 basewidth = xl_margin + orgzoomwidth + xr_margin;

	// now: unpack the image
	PIXVAL16* src = img->data[node];
	for (sint32 y = 0; y < img->h; ++y) {
		uint16 runlen;
		uint32* p = buffer + baseoff + y * basewidth;

		// decode line
		runlen = *src++;
		do {
			// clear run
			p += (runlen & ~TRANSPARENT_RUN);
			// color pixel
			runlen = (*src++) & ~TRANSPARENT_RUN;
			while (runlen--) {
				// get rgb components
				memcpy(p, src, 4);
				src += 2;
				p ++;
			}
			runlen = *src++;
		} while (runlen != 0);
	}

	// now we have the image, we do a repack then
	uint32* dest = (uint32 *)rezoom_baseimage2[n];
	switch (den) {
	case 1: {
		assert(num == 2);
		// double size
		// first half row - just copy values, do not fiddle with neighbor colors
		uint32* p1 = buffer + baseoff;
		for (sint16 x = 0; x < orgzoomwidth; x++) {
			uint32 c1 = p1[x];
			// now set the pixel twice ...
			dest[x * 2] = c1;
			dest[x * 2 + 1] = c1;
		}
		// skip one line
		dest += newzoomwidth;

		for (sint16 y = 0; y < orgzoomheight - 1; y++) {
			uint32* p1 = buffer + baseoff + y * basewidth;
			// copy leftmost pixels
			dest[0] = *p1;
			dest[newzoomwidth] = *p1;
			for (sint16 x = 0; x < orgzoomwidth - 1; x++) {
				uint32* px1 = p1 + x;

				// pixel at 2,2 in 2x2 superpixel
				dest[x*2 + 1] = zoomin_pixel32(px1, px1 + 1, px1 + basewidth, px1 + basewidth + 1);

				// pixel at 2,1 in next 2x2 superpixel
				dest[x*2 + 2] = zoomin_pixel32(px1+1, px1, px1 + basewidth + 1, px1 + basewidth);

				// pixel at 1,2 in next row 2x2 superpixel
				dest[x*2 + newzoomwidth+ 1] = zoomin_pixel32(px1 + basewidth, px1 + basewidth + 1, px1, px1 + 1);

				// pixel at 1,1 in next row next 2x2 superpixel
				dest[x*2 + newzoomwidth + 2] = zoomin_pixel32(px1 + basewidth +1, px1 + basewidth, px1 + 1, px1);
			}
			// copy rightmost pixels
			dest[2 * orgzoomwidth - 1] = p1[orgzoomwidth - 1];
			dest[2 * orgzoomwidth + newzoomwidth - 1] = p1[(orgzoomwidth - 1) + basewidth];
			// skip two lines
			dest += 2 * newzoomwidth;
		}
		// last half row - just copy values, do not fiddle with neighbor colors
		p1 = buffer + baseoff + (orgzoomheight - 1) * basewidth;
		for (sint16 x = 0; x < orgzoomwidth; x++) {
			uint32 c1 = p1[x];
			// now set the pixel twice ...
			dest[x * 2] = c1;
			dest[x * 2 + 1] = c1;
		}
		break;
	}
	case 2:
		for (sint16 y = 0; y < newzoomheight; y++) {
			uint32* p1 = buffer + baseoff + ((y * den + 0 - y_rem) / num) * basewidth;
			uint32* p2 = buffer + baseoff + ((y * den + 1 - y_rem) / num) * basewidth;
			for (sint16 x = 0; x < newzoomwidth; x++) {
				uint8 valid = 0;
				uint16 a = 0, r = 0, g = 0, b = 0;
				sint16 xreal1 = ((x * den + 0 - x_rem) / num);
				sint16 xreal2 = ((x * den + 1 - x_rem) / num);
				SumSubpixel(p1 + xreal1);
				SumSubpixel(p1 + xreal2);
				SumSubpixel(p2 + xreal1);
				SumSubpixel(p2 + xreal2);
				WritePixel32(dest);
				dest++;
			}
		}
		break;
	case 3:
		for (sint16 y = 0; y < newzoomheight; y++) {
			uint32* p1 = buffer + baseoff + ((y * den + 0 - y_rem) / num) * basewidth;
			uint32* p2 = buffer + baseoff + ((y * den + 1 - y_rem) / num) * basewidth;
			uint32* p3 = buffer + baseoff + ((y * den + 2 - y_rem) / num) * basewidth;
			for (sint16 x = 0; x < newzoomwidth; x++) {
				uint8 valid = 0;
				uint16 a = 0, r = 0, g = 0, b = 0;
				sint16 xreal1 = ((x * den + 0 - x_rem) / num);
				sint16 xreal2 = ((x * den + 1 - x_rem) / num);
				sint16 xreal3 = ((x * den + 2 - x_rem) / num);
				SumSubpixel(p1 + xreal1);
				SumSubpixel(p1 + xreal2);
				SumSubpixel(p1 + xreal3);
				SumSubpixel(p2 + xreal1);
				SumSubpixel(p2 + xreal2);
				SumSubpixel(p2 + xreal3);
				SumSubpixel(p3 + xreal1);
				SumSubpixel(p3 + xreal2);
				SumSubpixel(p3 + xreal3);
				WritePixel32(dest);
				dest++;
			}
		}
		break;
	case 4:
		for (sint16 y = 0; y < newzoomheight; y++) {
			uint32* p1 = buffer + baseoff + ((y * den + 0 - y_rem) / num) * basewidth;
			uint32* p2 = buffer + baseoff + ((y * den + 1 - y_rem) / num) * basewidth;
			uint32* p3 = buffer + baseoff + ((y * den + 2 - y_rem) / num) * basewidth;
			uint32* p4 = buffer + baseoff + ((y * den + 3 - y_rem) / num) * basewidth;
			for (sint16 x = 0; x < newzoomwidth; x++) {
				uint8 valid = 0;
				uint16 a = 0, r = 0, g = 0, b = 0;
				sint16 xreal1 = ((x * den + 0 - x_rem) / num);
				sint16 xreal2 = ((x * den + 1 - x_rem) / num);
				sint16 xreal3 = ((x * den + 2 - x_rem) / num);
				sint16 xreal4 = ((x * den + 3 - x_rem) / num);
				SumSubpixel(p1 + xreal1);
				SumSubpixel(p1 + xreal2);
				SumSubpixel(p1 + xreal3);
				SumSubpixel(p1 + xreal4);
				SumSubpixel(p2 + xreal1);
				SumSubpixel(p2 + xreal2);
				SumSubpixel(p2 + xreal3);
				SumSubpixel(p2 + xreal4);
				SumSubpixel(p3 + xreal1);
				SumSubpixel(p3 + xreal2);
				SumSubpixel(p3 + xreal3);
				SumSubpixel(p3 + xreal4);
				SumSubpixel(p4 + xreal1);
				SumSubpixel(p4 + xreal2);
				SumSubpixel(p4 + xreal3);
				SumSubpixel(p4 + xreal4);
				WritePixel32(dest);
				dest++;
			}
		}
		break;
	case 8:
		for (sint16 y = 0; y < newzoomheight; y++) {
			uint32* p1 = buffer + baseoff + ((y * den + 0 - y_rem) / num) * basewidth;
			uint32* p2 = buffer + baseoff + ((y * den + 1 - y_rem) / num) * basewidth;
			uint32* p3 = buffer + baseoff + ((y * den + 2 - y_rem) / num) * basewidth;
			uint32* p4 = buffer + baseoff + ((y * den + 3 - y_rem) / num) * basewidth;
			uint32* p5 = buffer + baseoff + ((y * den + 4 - y_rem) / num) * basewidth;
			uint32* p6 = buffer + baseoff + ((y * den + 5 - y_rem) / num) * basewidth;
			uint32* p7 = buffer + baseoff + ((y * den + 6 - y_rem) / num) * basewidth;
			uint32* p8 = buffer + baseoff + ((y * den + 7 - y_rem) / num) * basewidth;
			for (sint16 x = 0; x < newzoomwidth; x++) {
				uint8 valid = 0;
				uint16 a = 0, r = 0, g = 0, b = 0;
				sint16 xreal1 = ((x * den + 0 - x_rem) / num);
				sint16 xreal2 = ((x * den + 1 - x_rem) / num);
				sint16 xreal3 = ((x * den + 2 - x_rem) / num);
				sint16 xreal4 = ((x * den + 3 - x_rem) / num);
				sint16 xreal5 = ((x * den + 4 - x_rem) / num);
				sint16 xreal6 = ((x * den + 5 - x_rem) / num);
				sint16 xreal7 = ((x * den + 6 - x_rem) / num);
				sint16 xreal8 = ((x * den + 7 - x_rem) / num);
				SumSubpixel(p1 + xreal1);
				SumSubpixel(p1 + xreal2);
				SumSubpixel(p1 + xreal3);
				SumSubpixel(p1 + xreal4);
				SumSubpixel(p1 + xreal5);
				SumSubpixel(p1 + xreal6);
				SumSubpixel(p1 + xreal7);
				SumSubpixel(p1 + xreal8);
				SumSubpixel(p2 + xreal1);
				SumSubpixel(p2 + xreal2);
				SumSubpixel(p2 + xreal3);
				SumSubpixel(p2 + xreal4);
				SumSubpixel(p2 + xreal5);
				SumSubpixel(p2 + xreal6);
				SumSubpixel(p2 + xreal7);
				SumSubpixel(p2 + xreal8);
				SumSubpixel(p3 + xreal1);
				SumSubpixel(p3 + xreal2);
				SumSubpixel(p3 + xreal3);
				SumSubpixel(p3 + xreal4);
				SumSubpixel(p3 + xreal5);
				SumSubpixel(p3 + xreal6);
				SumSubpixel(p3 + xreal7);
				SumSubpixel(p3 + xreal8);
				SumSubpixel(p4 + xreal1);
				SumSubpixel(p4 + xreal2);
				SumSubpixel(p4 + xreal3);
				SumSubpixel(p4 + xreal4);
				SumSubpixel(p4 + xreal5);
				SumSubpixel(p4 + xreal6);
				SumSubpixel(p4 + xreal7);
				SumSubpixel(p4 + xreal8);
				SumSubpixel(p5 + xreal1);
				SumSubpixel(p5 + xreal2);
				SumSubpixel(p5 + xreal3);
				SumSubpixel(p5 + xreal4);
				SumSubpixel(p5 + xreal5);
				SumSubpixel(p5 + xreal6);
				SumSubpixel(p5 + xreal7);
				SumSubpixel(p5 + xreal8);
				SumSubpixel(p6 + xreal1);
				SumSubpixel(p6 + xreal2);
				SumSubpixel(p6 + xreal3);
				SumSubpixel(p6 + xreal4);
				SumSubpixel(p6 + xreal5);
				SumSubpixel(p6 + xreal6);
				SumSubpixel(p6 + xreal7);
				SumSubpixel(p6 + xreal8);
				SumSubpixel(p7 + xreal1);
				SumSubpixel(p7 + xreal2);
				SumSubpixel(p7 + xreal3);
				SumSubpixel(p7 + xreal4);
				SumSubpixel(p7 + xreal5);
				SumSubpixel(p7 + xreal6);
				SumSubpixel(p7 + xreal7);
				SumSubpixel(p7 + xreal8);
				SumSubpixel(p8 + xreal1);
				SumSubpixel(p8 + xreal2);
				SumSubpixel(p8 + xreal3);
				SumSubpixel(p8 + xreal4);
				SumSubpixel(p8 + xreal5);
				SumSubpixel(p8 + xreal6);
				SumSubpixel(p8 + xreal7);
				SumSubpixel(p8 + xreal8);
				WritePixel32(dest);
				dest++;
			}
		}
		break;
	default: assert(0);
	}

	dim.x = dim.y = 0;
	dim.w = newzoomwidth;
	dim.h = newzoomheight;
	return encode_image32((uint32*)rezoom_baseimage2[n], (PIXVAL16 *)rezoom_baseimage[n], &dim, newzoomwidth);
}


/**
 * Convert base image data to actual image size
 * Uses averages of all sampled points to get the "real" value
 * Blurs a bit
 */
static void rezoom_img(const image_id n, const uint8 zoom_factor)
{
	imd& img = images[n];
	img.zoom_factor = zoom_factor;
	// may this image be zoomed
	if (img.base.h > 0) {
#ifdef MULTI_THREAD
		pthread_mutex_lock(&rezoom_img_mutex[n % env_t::num_threads]);
		if ((img.recode_flags & FLAG_REZOOM) == 0) {
			// other routine did already the re-zooming ...
			pthread_mutex_unlock(&rezoom_img_mutex[n % env_t::num_threads]);
			return;
		}
#endif
		// we may need night conversion afterwards
		img.player_flags = 0xFFFF; // recode all player colors
		if ((img.recode_flags & FLAG_ZOOMABLE) == 0) {
			img.base_player_flags = 0xFFFF; // recode all base player colors
		}

		//  we recalculate the len (since it may be larger than before)
		// thus we have to free the old caches
		if (img.zoom_data[0] != NULL) {
			free(img.zoom_data[0]);
			img.zoom_data[0] = NULL;
		}
		// free all cached recoded data if there are
		if (img.player_data) {
			if (img.recode_flags & FLAG_HAS_PLAYER_COLOR) {
				for (uint8 i = 0; i < MAX_PLAYER_COUNT; i++) {
					if (img.player_data[i] != NULL) {
						free(img.player_data[i]);
						img.player_data[i] = NULL;
					}
				}
			}
			else {
				free(img.recoded_data);
				img.recoded_data = NULL;
			}
		}
		// just restore original size?
		if (zoom_factor == ZOOM_NEUTRAL || (img.recode_flags & FLAG_ZOOMABLE) == 0) {
			// this we can do be a simple copy ...
			// BEWARE: These coudl be the zoomed size on unzoomable images!
			img.img.x = img.base.x;
			img.img.w = img.base.w;
			img.img.y = img.base.y;
			img.img.h = img.base.h;
			img.recode_flags &= ~FLAG_REZOOM;
#ifdef MULTI_THREAD
			pthread_mutex_unlock(&rezoom_img_mutex[n % env_t::num_threads]);
#endif
			return;
		}

		// now we want to downsize the image

		// zoom factor
		const sint16 num = g_simgraph32.zoom_num[zoom_factor];
		const sint16 den = g_simgraph32.zoom_den[zoom_factor];

		// just divide the sizes
		img.img.x = (img.node->x * num) / den;
		img.img.y = (img.node->y * num) / den;
		img.img.w = (img.node->w * num) / den;
		img.img.h = (img.node->h * num) / den;

		if (img.img.h > 0 && img.img.w > 0) {
			// just recalculate the image in the new size
			for (int i = 0; i < MAX_PIX; i++) {
				img.zoom_len[i] = 0;
			}
			scr_rect dim = { 0,0,0,0 };
			if (IS_16BIT(img)) {
				img.zoom_len[0] = rezoom_core16bit(img.node, num, den, n % env_t::num_threads, dim);
				if (dim.h > 0) {
					img.zoom_data[0] = MALLOCN(PIXVAL16, img.zoom_len[0]);
					memcpy(img.zoom_data[0], rezoom_baseimage[n % env_t::num_threads], img.zoom_len[0] * sizeof(PIXVAL16));
				}
			}
			else { // 32 bit
				img.zoom_len[0] = rezoom_core32bit(img.node, 0, num, den, n % env_t::num_threads, dim);
				if (dim.h > 0) {
					img.zoom_data[0] = MALLOCN(PIXVAL16, img.zoom_len[0]);
					memcpy(img.zoom_data[0], rezoom_baseimage[n % env_t::num_threads], img.zoom_len[0] * sizeof(PIXVAL16));
					if (img.node->len[1]) {
						scr_rect test_dim = { 0,0,0,0 };
						img.zoom_len[1] = rezoom_core32bit(img.node, 1, num, den, n % env_t::num_threads, test_dim);
						if (test_dim.h > 0) {
							img.zoom_data[1] = MALLOCN(PIXVAL16, img.zoom_len[1]);
							memcpy(img.zoom_data[1], rezoom_baseimage[n % env_t::num_threads], img.zoom_len[1] * sizeof(PIXVAL16));
						}
					}
					if (img.node->len[2]) {
						scr_rect test_dim = { 0,0,0,0 };
						img.zoom_len[2] = rezoom_core32bit(img.node, 2, num, den, n % env_t::num_threads, test_dim);
						if (test_dim.h > 0) {
							img.zoom_data[1] = MALLOCN(PIXVAL16, img.zoom_len[1]);
							memcpy(img.zoom_data[1], rezoom_baseimage[n % env_t::num_threads], img.zoom_len[1] * sizeof(PIXVAL16));
						}
					}
				}
			}

			img.img.w = dim.w;
			img.img.h = dim.h;
		}
		else {
			//			if (img.img.w <= 0) {
			//				// h=0 will be ignored, with w=0 there was an error!
			//				printf("WARNING: image%d w=0!\n", n);
			//			}
			img.img.h = 0;
		}
		img.recode_flags &= ~FLAG_REZOOM;
#ifdef MULTI_THREAD
		pthread_mutex_unlock(&rezoom_img_mutex[n % env_t::num_threads]);
#endif
	}
}


/**
 * Flag all images to recode colors on next draw
 */
void imagemanager32_t::recode()
{
	for (image_id n = 0; n < images.get_count(); n++) {
		images[n].player_flags = 0xFFFF;  // recode all player colors
		images[n].base_player_flags = 0xFFFF;  // recode all player colors
	}
}


/**
 * Flag all images for rezoom on next draw
 */
void imagemanager32_t::rezoom()
{
	for (image_id n = 0; n < images.get_count(); n++) {
		if ((images[n].recode_flags & FLAG_ZOOMABLE) != 0 && images[n].base.h > 0) {
			images[n].recode_flags |= FLAG_REZOOM;
		}
	}
}


// query actual size
scr_rect imagemanager32_t::get_image_offset(image_id image)
{
	if (img_t* img = get_image_size(image)) {
		return scr_rect{
			img->x,
			img->y,
			img->w,
			img->h
		};
	}
	return scr_rect{ 0, 0, 0, 0 };
}


// base image (can be xoomed in case of unrezoomable images!)
// 
img_t* imagemanager32_t::get_base_image_size(image_id id)
{
	if (id < images.get_count()) {
		imd& image = images[id];
		if (image.recode_flags & FLAG_ZOOMABLE || image.zoom_data[0] == NULL) {
			image.base.data = (PIXVAL16*)image.node->data[0];
			return &(image.base);
		}
		else {
			// unzoomable images could be ironically zoomed once to fit the size
			image.img.data = (PIXVAL16*)image.zoom_data[0];
			return &(images[id].img);
		}
	}
	return NULL;
}


// query un-zoomed size
scr_rect imagemanager32_t::get_base_image_offset(image_id image)
{
	if (img_t* img = get_base_image_size(image)) {
		return scr_rect{
			img->x,
			img->y,
			img->w,
			img->h
		};
	}
	return scr_rect{ 0, 0, 0, 0 };
}


// force a certain size on a image (for rescaling tool images)
// base.data points to zoom_data[0]!
void imagemanager32_t::fit_img_to_width(const image_id n, sint16 new_w)
{
	if (n < images.get_count()) {
		imd& image = images[n];
		if (image.base.h > 0 && image.img.w != new_w) {
			for (int i = 0; i <= MAX_ZOOM_FACTOR; i++) {
				int zoom_w = (image.node->w * g_simgraph32.zoom_num[i]) / g_simgraph32.zoom_den[i];
				if (zoom_w <= new_w) {
					uint8 old_zoom_flag = image.recode_flags & FLAG_ZOOMABLE;
					image.recode_flags |= FLAG_REZOOM | FLAG_ZOOMABLE;
					rezoom_img(n, i);
					if (image.recode_flags & FLAG_HAS_PLAYER_COLOR) {
						if (image.base_player_data) {
							for (uint8 i = 0; i < MAX_PLAYER_COUNT; i++) {
								if (image.base_player_data[i] != NULL) {
									free(image.base_player_data[i]);
									image.base_player_data[i] = NULL;
								}
							}
						}
					}
					else {
						free(image.base_recoded_data);
						image.base_recoded_data = NULL;
					}
					image.base_player_flags = 0xFFFF;
					image.recode_flags &= ~FLAG_ZOOMABLE;
					image.recode_flags |= old_zoom_flag;
					return;
				}
			}
		}
	}
}


// get next smallest size when scaling to percent
scr_size imagemanager32_t::get_best_matching_size(const image_id n, sint16 zoom_percent)
{
	if (n < images.get_count()) {
		imd& image = images[n];
		int new_w = (image.base.w * zoom_percent + 1) / 100;
		for (int i = 0; i <= MAX_ZOOM_FACTOR; i++) {
			int zoom_w = (image.base.w * g_simgraph32.zoom_num[i]) / g_simgraph32.zoom_den[i];
			int zoom_h = (image.base.h * g_simgraph32.zoom_num[i]) / g_simgraph32.zoom_den[i];
			if (zoom_w <= new_w) {
				// first size smaller or equal to requested
				return scr_size(zoom_w, zoom_h);
			}
		}
	}
	return scr_size(32, 32); // default size
}



void imagemanager32_t::init()
{
	if (image_manager_ready) return;
#ifdef MULTI_THREAD
	pthread_mutex_init(&recode_img_mutex, NULL);
#endif
	for (int i = 0; i < MAX_THREADS; ++i) {
#ifdef MULTI_THREAD
		pthread_mutex_init(&rezoom_img_mutex[i], NULL);
#endif
		rezoom_baseimage[i] = NULL;
		rezoom_baseimage2[i] = NULL;
		rezoom_size[i] = 0;
	}
	image_manager_ready = true;

	// Calculate daylight rgbmap and save it for unshaded tile drawing
	// init player colors
	for (int i = 0; i < MAX_PLAYER_COUNT; i++) {
		player_offsets[i][0] = i * 8;
		player_offsets[i][1] = i * 8 + 24;
	}
	player_day = 0;

	calc_base_pal_from_night_shift(0);

	memcpy(specialcolormap_all_day, specialcolormap_day_night, 256 * sizeof(*specialcolormap_day_night));
	memcpy(rgbmap_all_day, rgbmap_day_night, RGBMAPSIZE * sizeof(*rgbmap_day_night));

}


void imagemanager32_t::exit()
{
	if (!image_manager_ready) return;
	free_all_images_above(0);
	for (int i = 0; i < MAX_THREADS; ++i) {
		free(rezoom_baseimage[i]);
		free(rezoom_baseimage2[i]);
#ifdef MULTI_THREAD
		pthread_mutex_destroy(&rezoom_img_mutex[i]);
#endif
	}
#ifdef MULTI_THREAD
	pthread_mutex_destroy(&recode_img_mutex);
#endif
	image_manager_ready = false;
}


bool imagemanager32_t::is_ready()
{
	return image_manager_ready;
}


img_t* imagemanager32_t::get_image_size(image_id id)
{
	if (id < images.get_count()) {
		if (images[id].recode_flags & FLAG_REZOOM) {
			rezoom_img(id, gfx->get_zoom_factor());
		}
		return reinterpret_cast<img_t*>(&(images[id].img));
	}
	return NULL;
}


// with all player colors etc flattened.
img_t* imagemanager32_t::get_base_image(image_id id, uint8 player_nr)
{
	if (id < images.get_count()) {
		imd& image = images[id];
		player_nr *= image.base_player_flags & FLAG_HAS_PLAYER_COLOR;
		if (image.base_player_flags & (1 << player_nr)) {
			recode_base_img(id, player_nr);
		}
		// zoomed or not?
		img_t& im = (image.recode_flags & FLAG_ZOOMABLE || image.zoom_data[0] == NULL) ? image.base : image.img;
		im.data = (PIXVAL16*)((image.recode_flags & FLAG_HAS_PLAYER_COLOR) ? image.base_player_data[player_nr] : image.base_recoded_data);
		return &im;
	}
	return NULL;
}


img_t* imagemanager32_t::get_image(image_id id, uint8 player_nr, bool daynight)
{
	if (id < images.get_count()) {
		// need to go to nightmode and or rezoomed?
		imd& im = images[id];
		if (im.recode_flags & FLAG_HAS_PLAYER_COLOR) {
			if ((im.recode_flags & FLAG_REZOOM)) {
				rezoom_img(id, gfx->get_zoom_factor());
				recode_img(id, player_nr, daynight);
			}
			else if (im.player_flags & (1 << player_nr)) {
				recode_img(id, player_nr, daynight);
			}
			im.img.data = (PIXVAL16*)im.player_data[player_nr];
			return &(im.img);
		}
		else {
			if ((im.recode_flags & FLAG_REZOOM)) {
				rezoom_img(id, gfx->get_zoom_factor());
				recode_img(id, 0, daynight);
			}
			else if (im.player_flags & 1) {
				recode_img(id, 0, daynight);
			}
			im.img.data = (PIXVAL16*)im.recoded_data;
			return &(im.img);
		}
	}
	return NULL;
}


uint32 imagemanager32_t::get_count()
{
	return images.get_count();
}


image_id imagemanager32_t::register_image(const image_t* image_in)
{
	/* valid image? */
	if (image_in->len[0] == 0 || image_in->h == 0) {
		dbg->warning("register_image()", "Ignoring image because of missing data");
		return IMG_EMPTY;
	}

	if (images.get_count() == images.get_capacity()) {
		images.reserve(images.get_count() + 1024);
	}

	const image_id id = images.get_count();
	struct imd image;

	image.img.x = image_in->x;
	image.img.w = image_in->w;
	image.img.y = image_in->y;
	image.img.h = image_in->h;
	image.img.data = NULL;
	image.base = image.img;

	image.recode_flags = FLAG_REZOOM;
	if (image_in->flags & image_t::IMG_ZOOMABLE) {
		image.recode_flags |= FLAG_ZOOMABLE;
	}

	if (image_in->flags & image_t::IMG_IS_16BIT) {
		// find out if there are really player colors
		for (PIXVAL16* src = (PIXVAL16*)image_in->data[0], y = 0; y < image_in->h; ++y) {
			uint16 runlen;

			// decode line
			runlen = *src++;
			do {
				// clear run .. nothing to do
				runlen = *src++;
				if (runlen & TRANSPARENT_RUN) {
					image.recode_flags |= FLAG_HAS_TRANSPARENT_COLOR;
					runlen &= ~TRANSPARENT_RUN;
				}
				// no this many color pixel
				while (runlen--) {
					// get rgb components
					PIXVAL16 s = *src++;
					if (s >= 0x8000 && s < 0x8010) {
						image.recode_flags |= FLAG_HAS_PLAYER_COLOR;
						goto finish_player_color_check;
					}
					else if (s >= 0x8020 && (s - 0x8020 < 16 * 31)) {
						// Transparent player color
						image.recode_flags |= FLAG_HAS_PLAYER_COLOR;
						goto finish_player_color_check;
					}
				}
				runlen = *src++;
			} while (runlen != 0); // end of row: runlen == 0
		}
	}
	else {
		if (image_in->len[MAX_PIX-1]) {
			image.recode_flags |= FLAG_HAS_PLAYER_COLOR;
		}
	}
finish_player_color_check:

	image.player_data = NULL;
	image.player_flags = 0xFFFF; // recode all player colors

	image.base_player_data = NULL;
	image.base_player_flags = 0xFFFF; // recode all player colors

	for (int i = 0; i < MAX_PIX; i++) {
		image.zoom_data[i] = NULL;
		image.zoom_len[i] = 0;
	}

	// keep the original data
	image.node = image_in;

	images.append(image);

	return id;
}


// delete all images above a certain number ...
// (mostly needed when changing climate zones)
void imagemanager32_t::free_all_images_above(image_id above)
{
	for (image_id id = images.get_count(); id > above; ) {
		--id;
		if (images[id].zoom_data[0] != NULL) {
			for (int i = 0; i < MAX_PIX; i++) {
				if (images[id].zoom_data[i]) {
					free(images[id].zoom_data[i]);
					images[id].zoom_data[i] = NULL;
					images[id].zoom_len[i] = 0;
				}
			}
		}
		if (images[id].player_data) {
			if (images[id].recode_flags & FLAG_HAS_PLAYER_COLOR) {
				for (uint8 i = 0; i < MAX_PLAYER_COUNT; i++) {
					if (images[id].player_data[i] != NULL) {
						free(images[id].player_data[i]);
					}
				}
			}
			free(images[id].player_data);
		}
		if (images[id].base_player_data) {
			if (images[id].recode_flags & FLAG_HAS_PLAYER_COLOR) {
				for (uint8 i = 0; i < MAX_PLAYER_COUNT; i++) {
					if (images[id].base_player_data[i] != NULL) {
						free(images[id].base_player_data[i]);
					}
				}
			}
			free(images[id].base_player_data);
		}
		delete images[id].node;
		images.remove_at(id);
	}
}


