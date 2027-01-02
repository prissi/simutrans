/*
 * This file is part of the Simutrans project under the Artistic License.
 * (see LICENSE.txt)
 */

#include "image.h"
#include "../display/simgraph.h"
#include "../simtypes.h"
#include "../simdebug.h"
#include "../macros.h"

#include <string.h>
#include <stdlib.h>

#define TRANSPARENT_RUN (0x8000u)


freelist_tpl<image_t> image_t::ifl;

/**
 * Definition of special colors
 */
const uint32 image_t::rgbtab[SPECIAL] = {
	0x244B67, // Player color 1
	0x395E7C,
	0x4C7191,
	0x6084A7,
	0x7497BD,
	0x88ABD3,
	0x9CBEE9,
	0xB0D2FF,

	0x7B5803, // Player color 2
	0x8E6F04,
	0xA18605,
	0xB49D07,
	0xC6B408,
	0xD9CB0A,
	0xECE20B,
	0xFFF90D,

	0x57656F, // Dark windows, lit yellowish at night
	0x7F9BF1, // Lighter windows, lit blueish at night
	0xFFFF53, // Yellow light
	0xFF211D, // Red light
	0x01DD01, // Green light
	0x6B6B6B, // Non-darkening grey 1 (menus)
	0x9B9B9B, // Non-darkening grey 2 (menus)
	0xB3B3B3, // non-darkening grey 3 (menus)
	0xC9C9C9, // Non-darkening grey 4 (menus)
	0xDFDFDF, // Non-darkening grey 5 (menus)
	0xE3E3FF, // Nearly white light at day, yellowish light at night
	0xC1B1D1, // Windows, lit yellow
	0x4D4D4D, // Windows, lit yellow
	0xFF017F, // purple light
	0x0101FF, // blue light
};


image_t* image_t::copy_image(const image_t& other)
{
#if COLOUR_DEPTH == 0
	image_t* img = new image_t();
	img->x = other.x;
	img->y = other.y;
	img->w = other.w;
	img->h = other.h;
	img->imageid = IMG_EMPTY;
#else
	image_t* img = new image_t();
	img->x   = other.x;
	img->y   = other.y;
	img->w   = other.w;
	img->h   = other.h;
	img->imageid  = IMG_EMPTY;
	img->flags = other.flags;
	for(int i = 0; i < MAX_PIX; i++) {
		img->len[i] = other.len[i];
		if (other.len[i]) {
			img->data[i] = new PIXVAL16[other.len[i]];
			memcpy(img->data[i], other.data[i], other.len[i]*sizeof(PIXVAL16));
		}
		else {
			img->data[i] = NULL;
		}
	}
#endif
	return img;
}

// creates a dummy picture
image_t* image_t::create_single_pixel()
{
	image_t* desc = new image_t();
	desc->x = 0;
	desc->y = 0;
	desc->w = 0;
	desc->h = 0;
#if COLOUR_DEPTH != 0
	desc->flags = 0;
	desc->data[0] = 0;
	desc->data[1] = 0;
	desc->data[2] = 0;
	desc->len[0] = 0;
	desc->len[1] = 0;
	desc->len[2] = 0;
#endif
	return desc;
}


/* rotate_image_data - produces a (rotated) image
 * only rotates by 90 degrees or multiples thereof, and assumes a square image
 * Otherwise it will only succeed for angle=0;
*/
image_t *image_t::copy_rotate(const sint16 angle) const
{
#if COLOUR_DEPTH == 0
	(void)angle;
	return create_single_pixel();
#else
	assert(angle == 0 || (w == h && x == 0 && y == 0));

	image_t* target_image = copy_image(*this);

	// the format is
	// transparent PIXELVAL number
	// PIXEL number of pixels, data*PIXVAL
	// repeated until zero transparent pixels
	// in pak64 case it is 0 64 64*PIXVAL 0 for a single line, e.g. 70 bytes per line for pak64
	// first data will have an offset of two PIXVAL
	// now you should understand below arithmetics ...


	if (flags & IMG_IS_16BIT) {
		const sint16  x_y = w;
		STORED_PIXVAL const* const src = (const STORED_PIXVAL*)(data[0]);
		STORED_PIXVAL* const    target = (STORED_PIXVAL*)(target_image->data[0]);
		switch (angle) {
			case 90:
				for (int j = 0; j < h; j++) {
					for (int i = 0; i < x_y; i++) {
						target[j * (x_y + 3) + i + 2] = src[i * (x_y + 3) + (x_y - j - 1) + 2];
					}
				}
				break;

			case 180:
				for (int j = 0; j < x_y; j++) {
					for (int i = 0; i < x_y; i++) {
						target[j * (x_y + 3) + i + 2] = src[(x_y - j - 1) * (x_y + 3) + (x_y - i - 1) + 2];
					}
				}
				break;
			case 270:
				for (int j = 0; j < x_y; j++) {
					for (int i = 0; i < x_y; i++) {
						target[j * (x_y + 3) + i + 2] = src[(x_y - i - 1) * (x_y + 3) + j + 2];
					}
				}
				break;
			default: // no rotation, just converts to array
				;
		}
	}
	else {
		// needs to copy 2 bytes for 32 bit images
		const sint16  linewidth = (w * 2) + 3;
		STORED_PIXVAL const* const src = (const STORED_PIXVAL*)(data[0]);
		STORED_PIXVAL* const    target = (STORED_PIXVAL*)(target_image->data[0]);
		switch (angle) {
		case 90:
			for (int j = 0; j < h; j++) {
				for (int i = 0; i < h; i++) {
					target[j * linewidth + i * 2 + 2] = src[i * linewidth + (h - j - 1) * 2 + 2];
					target[j * linewidth + i * 2 + 3] = src[i * linewidth + (h - j - 1) * 2 + 3];
				}
			}
			break;

		case 180:
			for (int j = 0; j < h; j++) {
				for (int i = 0; i < h; i++) {
					target[j * linewidth + i * 2 + 2] = src[(h - j - 1) * linewidth + (h - i - 1) * 2 + 2];
					target[j * linewidth + i * 2 + 3] = src[(h - j - 1) * linewidth + (h - i - 1) * 2 + 3];
				}
			}
			break;
		case 270:
			for (int j = 0; j < h; j++) {
				for (int i = 0; i < h; i++) {
					target[j * linewidth + i * 2 + 2] = src[(h - i - 1) * linewidth + j * 2 + 2];
					target[j * linewidth + i * 2 + 3] = src[(h - i - 1) * linewidth + j * 2 + 3];
				}
			}
			break;
		default: // no rotation, just converts to array
			;
		}
		assert(target_image->image_has_valid_data());
	}
	return target_image;
#endif
}


image_t *image_t::copy_flipvertical() const
{
#if COLOUR_DEPTH == 0
	return create_single_pixel();
#else
	assert(x == 0 && y == 0);
	image_t* target_image = copy_image(*this);

	// the format is
	// transparent PIXELVAL number
	// PIXEL number of pixels, data*PIXVAL
	// repeated until zero transparent pixels
	// in pak64 case it is 0 64 64*PIXVAL 0 for a single line, e.g. 70 bytes per line for pak64
	// first data will have an offset of two PIXVAL
	// now you should understand below arithmetics ...

	sint16        const x_y        = w * (flags & IMG_IS_16BIT ? 1 : 2) + 3;
	STORED_PIXVAL const* const src = (const STORED_PIXVAL*)(data[0]);
	STORED_PIXVAL* const    target = (STORED_PIXVAL*)(target_image->data[0]);

	for (int j = 0; j < h; j++) {
		memcpy(target + j * x_y, src + (h - j - 1) * x_y, x_y*sizeof(PIXVAL16));
		assert(target[(j + 1) * x_y - 1] == 0);
	}
	return target_image;
#endif
}


image_t *image_t::copy_fliphorizontal() const
{
#if COLOUR_DEPTH == 0
	return create_single_pixel();
#else
	// assumes square uncompressed image
	assert(x == 0 && y == 0);

	image_t* target_image  = copy_image(*this);
	// the format is
	// transparent PIXELVAL number
	// PIXEL number of pixels, data*PIXVAL
	// repeated until zero transparent pixels
	// in pak64 case it is 0 64 64*PIXVAL 0 for a single line, e.g. 70 bytes per line for pak64
	// first data will have an offset of two PIXVAL
	// now you should understand below arithmetics ...

	STORED_PIXVAL const* const src    = (const STORED_PIXVAL *)(data[0]);
	STORED_PIXVAL*       const target = (STORED_PIXVAL *)(target_image->data[0]);

	if (flags & IMG_IS_16BIT) {
		const sint16 x_y = w+3;
		for (int i = 0; i < h; i++) {
			for (int j = 0; j < w; j++) {
				target[i * x_y + j + 2] = src[i * x_y + (w - j - 1) + 2];
			}
			assert(target[(i + 1) * x_y - 1] == 0);
		}
	}
	else {
		const sint16 x_y = w * 2 + 3;
		for (int i = 0; i < h; i++) {
			for (int j = 0; j < w; j++) {
				target[i * x_y + j * 2 + 2] = src[i * x_y + (w - j - 1) * 2 + 2];
				target[i * x_y + j * 2 + 3] = src[i * x_y + (w - j - 1) * 2 + 3];
			}
		}
		assert(target_image->image_has_valid_data());
	}
	return target_image;
#endif
}


bool image_t::image_has_valid_data() const
{
#if COLOUR_DEPTH == 0
	return true;
#else
	// for now only check 16 bit images
	if (flags & image_t::IMG_IS_16BIT) {
		PIXVAL16* src = data[0];
		PIXVAL16* end = data[0] + len[0];

		for (int ty = 0; ty < h; ++ty) {
			// decode line
			uint16 runlen = *src++;
			do {
				if (src >= end) {
					return false;
				}

				uint16 is_transparent = *src & TRANSPARENT_RUN;
				runlen = *src++ & ~TRANSPARENT_RUN;
				if (is_transparent) {
					while (runlen--) {
						if (src >= end) {
							return false;
						}
						if (*src < 0x8020 && *src >= 0x8020 + (31 + 1024) * 31) {
							return false;
						}
						src++;
					}
				}
				else {
					while (runlen--) {
						if (src >= end) {
							return false;
						}
						if (*src < 0x8020 && *src >= 0x8020 + (31 + 1024) * 31) {
							return false;
						}
						src++;
					}
				}

				runlen = *src++;
			} while (runlen != 0); // end of row: runlen == 0
		}
		return src == end;
	}
	else {
		// 32 bit
		PIXVAL16* src = data[0];
		PIXVAL16* end = data[0] + len[0];

		for (int ty = 0; ty < h; ++ty) {
			// decode line
			uint16 runlen = *src++;
			do {
				if (src >= end) {
					return false;
				}

				uint16 is_transparent = *src & TRANSPARENT_RUN;
				runlen = *src++ & ~TRANSPARENT_RUN;
				if (is_transparent) {
					while (runlen--) {
						if (src >= end) {
							return false;
						}
						// just test transparent byte
						uint8 pix = *((uint8*)src + 3);
						if (!pix) {
							return false;
						}
						src += 2;
					}
				}
				else {
					while (runlen--) {
						if (src >= end) {
							return false;
						}
						// just test transparent byte
						uint8 pix = *((uint8*)src + 3);
						if (pix) {
							return false;
						}
						src += 2;
					}
				}

				runlen = *src++;
			} while (runlen != 0); // end of row: runlen == 0
		}
		return src == end;
	}
	return true;
#endif
}
