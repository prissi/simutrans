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
	memcpy(img->len, other.len, sizeof(uint32) * MAX_PIX);
	for(int i = 0; i < MAX_PIX; i++) {
		if (other.data[i]) {
			img->data[i] = new uint8[other.len[i]];
			memcpy(img->data[i], other.data[i], other.len[i]);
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
	desc->data[3] = 0;
	desc->len[0] = 0;
	desc->len[1] = 0;
	desc->len[2] = 0;
	desc->len[3] = 0;	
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
#endif
	assert(angle == 0 || (w == h && x == 0 && y == 0));

	image_t* target_image = copy_image(*this);

	if (target_image->flags & image_t::IMG_IS_16BIT) {

		// the format is
		// transparent PIXELVAL number
		// PIXEL number of pixels, data*PIXVAL
		// repeated until zero transparent pixels
		// in pak64 case it is 0 64 64*PIXVAL 0 for a single line, e.g. 70 bytes per line for pak64
		// first data will have an offset of two PIXVAL
		// now you should understand below arithmetics ...

		sint16        const x_y    = w;
		STORED_PIXVAL const* const src = (const STORED_PIXVAL*)(data[0]);
		STORED_PIXVAL* const    target = (STORED_PIXVAL*)(target_image->data[0]);

		switch(angle) {
			case 90:
				for(int j=0; j<x_y; j++) {
					for(int i=0; i<x_y; i++) {
						target[j*(x_y+3)+i+2]=src[i*(x_y+3)+(x_y-j-1)+2];
					}
				}
			break;

			case 180:
				for(int j=0; j<x_y; j++) {
					for(int i=0; i<x_y; i++) {
						target[j*(x_y+3)+i+2]=src[(x_y-j-1)*(x_y+3)+(x_y-i-1)+2];
					}
				}
			break;
			case 270:
				for(int j=0; j<x_y; j++) {
					for(int i=0; i<x_y; i++) {
						target[j*(x_y+3)+i+2]=src[(x_y-i-1)*(x_y+3)+j+2];
					}
				}
			break;
			default: // no rotation, just converts to array
				;
		}
	}
	return target_image;
}


image_t *image_t::copy_flipvertical() const
{
#if COLOUR_DEPTH == 0
	return create_single_pixel();
#endif
	assert((w == h && x == 0 && y == 0));

	image_t* target_image = copy_image(*this);

	if (flags & image_t::IMG_IS_16BIT) {
		// the format is
		// transparent PIXELVAL number
		// PIXEL number of pixels, data*PIXVAL
		// repeated until zero transparent pixels
		// in pak64 case it is 0 64 64*PIXVAL 0 for a single line, e.g. 70 bytes per line for pak64
		// first data will have an offset of two PIXVAL
		// now you should understand below arithmetics ...

		sint16        const x_y    = w;
		STORED_PIXVAL const* const src = (const STORED_PIXVAL*)(data[0]);
		STORED_PIXVAL* const    target = (STORED_PIXVAL*)(target_image->data[0]);

		for(  int j = 0;  j < x_y;  j++  ) {
			for(  int i = 0;  i < x_y;  i++  ) {
				target[i * (x_y + 3) + j + 2] = src[(x_y - i - 1) * (x_y + 3) + j + 2];
			}
		}
	}
	else {
		dbg->fatal("no 32 bit images", "");
	}
	return target_image;
}


image_t *image_t::copy_fliphorizontal() const
{
#if COLOUR_DEPTH == 0
	return create_single_pixel();
#endif
	// assumes square uncompressed image
	assert((w == h && x == 0 && y == 0));

	image_t* target_image  = copy_image(*this);
	if(flags&IMG_IS_16BIT) {
		// the format is
		// transparent PIXELVAL number
		// PIXEL number of pixels, data*PIXVAL
		// repeated until zero transparent pixels
		// in pak64 case it is 0 64 64*PIXVAL 0 for a single line, e.g. 70 bytes per line for pak64
		// first data will have an offset of two PIXVAL
		// now you should understand below arithmetics ...

		sint16        const x_y    = w;
		STORED_PIXVAL const* const src    = (const STORED_PIXVAL *)(data[0]);
		STORED_PIXVAL*       const target = (STORED_PIXVAL *)(target_image->data[0]);

		for(  int i = 0;  i < x_y;  i++  ) {
			for(  int j = 0;  j < x_y;  j++  ) {
				target[i * (x_y + 3) + j + 2] = src[i * (x_y + 3) + (x_y - j - 1) + 2];
			}
		}
	}
	else {
		dbg->fatal("no 32 bit images", "");
	}
	return target_image;
}
