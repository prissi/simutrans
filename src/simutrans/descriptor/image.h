/*
 * This file is part of the Simutrans project under the Artistic License.
 * (see LICENSE.txt)
 */

#ifndef DESCRIPTOR_IMAGE_H
#define DESCRIPTOR_IMAGE_H

#include "../tpl/freelist_tpl.h"

#include "../display/simgraph.h"
#include "../display/simimg.h"
#include "obj_desc.h"


// number of special colors
#define SPECIAL (31)

#define SPECIAL_TRANSPARENT (0x00E7FFFF)

#define MAX_PIX (3)

typedef uint16 PIXVAL16;

#if COLOUR_DEPTH == 0

/**
 * Data of one image
 *
 * Child nodes:
 *  (none)
 */
class image_t : public obj_desc_t
{
private:
	static freelist_tpl<image_t> ifl;

public:
	enum {
		IMG_ZOOMABLE = 1,
		IMG_IS_16BIT = 2,
		IMG_HAS_PLAYER1_COLOR = 4,
		IMG_HAS_PLAYER2_COLOR = 8,
		IMG_HAS_NIGHT_COLOR = 16
	};

	static const uint32 rgbtab[SPECIAL];

	scr_coord_val x = 0;  ///< x offset of data[] image
	scr_coord_val y = 0;  ///< y offset of data[] image
	scr_coord_val w = 0;  ///< width of data[] image
	scr_coord_val h = 0;  ///< height of data[] image
	image_id imageid = 0; ///< Graphics renderer image id

	void* operator new(size_t) { return ifl.gimme_node(); }
	void operator delete(void* p) { return ifl.putback_node(p); }

	static image_t* copy_image(const image_t& other);

	const image_t* get_pic() const { return this; }

	image_id get_id() const { return imageid; }

	/* rotate_image_data - produces a (rotated) image
	 * only rotates by 90 degrees or multiples thereof, and assumes a square image
	 * Otherwise it will only succeed for angle=0;
	 */
	image_t* copy_rotate(const sint16 angle) const;

	image_t* copy_flipvertical() const;
	image_t* copy_fliphorizontal() const;

	static image_t* create_single_pixel();

	struct ARGB {
		uint8 r, g, b, a; // or uint8 c[4];
	};

	inline bool is_transparent(STORED_PIXVAL pix) const {
		return pix >= 0x8020;
	}

	inline ARGB get_argb(STORED_PIXVAL pix) const {
		return ARGB{ 0,0,0,0 };
	}

	inline STORED_PIXVAL get_pixval(ARGB) const { return 0xFFFF;  }

	void register_image() { this->imageid = gfx->register_image(this); }

private:
	friend class image_reader_t;
};

#else


/**
 * Data of one image
 *
 * Child nodes:
 *  (none)
 */
class image_t : public obj_desc_t
{
private:
	static freelist_tpl<image_t> ifl;

public:
	static const uint32 rgbtab[SPECIAL];

	enum {
		IMG_ZOOMABLE = 1,
		IMG_IS_16BIT = 2,
		IMG_HAS_PLAYER_COLOR = 4,
		IMG_HAS_NIGHT_COLOR = 8
	};

	// the images in different formats:
	// DAY+NIGHT are 32 bit compressed
	// PLAYER1+2 are 8 bit grayscales only containing area with player colors
	enum {IMG_DAY, IMG_NIGHT, IMG_PLAYER1, IMG_PLAYER2 };

	scr_coord_val x = 0;  ///< x offset of data[] image
	scr_coord_val y = 0;  ///< y offset of data[] image
	scr_coord_val w = 0;  ///< width of data[] image
	scr_coord_val h = 0;  ///< height of data[] image
	image_id imageid = 0; ///< Graphics renderer image id
	uint8 flags = 0;      ///< some images may not be zoomed i.e. icons
	uint32 len[MAX_PIX] = { 0,0,0 };         ///< length of data[] in STORED_PIXVAL units
	PIXVAL16* data[MAX_PIX] = { 0,0,0 };///< RLE encoded image data, stored space

	void* operator new(size_t) { return ifl.gimme_node(); }
	void operator delete(void* p) { return ifl.putback_node(p); }

	~image_t()
	{
		assert(len[0] != 0xFFFF);
		for (int i = 0; i < MAX_PIX; i++) {
			if (data[i]  &&  len[0]) {
				delete [] data[i];
				data[i] = (PIXVAL16*)-1; // mark illegal
				len[0] = 0xFFFF;
			}
		}
	}

	static image_t* copy_image(const image_t& other);

	const image_t* get_pic() const { return this; }

	image_id get_id() const { return imageid; }

	/* rotate_image_data - produces a (rotated) image
	 * only rotates by 90 degrees or multiples thereof, and assumes a square image
	 * Otherwise it will only succeed for angle=0;
	 */
	image_t* copy_rotate(const sint16 angle) const;

	image_t* copy_flipvertical() const;
	image_t* copy_fliphorizontal() const;

	static image_t* create_single_pixel();

	struct ARGB {
		uint8 a, r, g, b; // or uint8 c[4];
	};

	inline bool is_transparent(STORED_PIXVAL pix) const {
		return pix >= 0x8020;
	}

	inline ARGB get_argb(const STORED_PIXVAL *pix_ptr) const {
		// assume RGB 555 and special
		// attention, for reading routines, alpha convetion is 0 opaque!
		ARGB argb;
		if ((flags & image_t::IMG_IS_16BIT) == 0) {
			const uint8* px = (const uint8*)pix_ptr;
			argb.b = *px++;
			argb.g = *px++;
			argb.r = *px++;
			argb.a = *px;
			return argb;
		}
		STORED_PIXVAL pix = *pix_ptr;

		// 1. Opaque standard RGB555 pixel (bit 15 is 0)
		if ((pix & 0x8000) == 0) {
			argb.r = ((pix >> 7) & 0xF8);
			argb.g = ((pix >> 2) & 0xF8);
			argb.b = ((pix << 3) & 0xF8);
			argb.a = 0;
			return argb;
		}

		// 2. Opaque special color (0x8000 to 0x801F)
		if (pix < 0x8020) {
			int i = pix - 0x8000;
			argb.r = image_t::rgbtab[i] >> 16;
			argb.g = image_t::rgbtab[i] >> 8;
			argb.b = image_t::rgbtab[i];
			argb.a = 0;
			return argb;
		}

		// 3. Transparent / Alpha-blended pixel (pix >= 0x8020)
		uint16 val = pix - 0x8020;

		// Check if it is a transparent special color
		if (val < SPECIAL * 31) {
			int i = val / 31;
			argb.r = image_t::rgbtab[i] >> 16;
			argb.g = image_t::rgbtab[i] >> 8;
			argb.b = image_t::rgbtab[i];

			// Reverse alpha formula: alpha = (((255 - a_byte) * 33) / 255) - 1
			int alpha = val % 31; // Range: 0..30
			argb.a = 255 - (((alpha + 1) * 255 + 16) / 33);

			return argb;
		}

		// 4. Transparent general RGB (3-bit R, 4-bit G, 3-bit B)
		val -= 31 * 31;
		uint16 rgb10 = val / 31;
		uint16 alpha = val % 31;

		argb.r = ((rgb10 & 0x0380) >> 2); // 3 bits -> bits 7..5
		argb.g = ((rgb10 & 0x0078) << 1); // 4 bits -> bits 7..4
		argb.b = ((rgb10 & 0x0007) << 5); // 3 bits -> bits 7..5

		argb.a = 255 - (((alpha + 1) * 255 + 16) / 33);

		return argb;
	}

	inline void write_argb(PIXVAL16*& dest, const ARGB argb) {
		if ((flags & image_t::IMG_IS_16BIT) == 0) {
			uint8* px = (uint8*)dest;
			*px++ = argb.b;
			*px++ = argb.g;
			*px++ = argb.r;
			*px++ = argb.a;
			dest = (PIXVAL16*)px;
		}
		else {
			// always an ordinary RGB555 colour: a mixed colour that happens to equal
			// no player or light colour must not become one
			*dest++ = ((argb.r & 0xF8) << 7) | ((argb.g & 0xF8) << 2) | (argb.b >> 3);
		}
	}


	inline STORED_PIXVAL get_pixval(ARGB argb) const {
		uint16 pix;

		// find about alpha
		if (argb.a >= 0xF8) {
			// transparent pixel (illegal data)
			return 0xFFFF;
		}

		// make rgb to test if this is a transparent special color (like player color)
		uint32 rgb = argb.r * 0x10000ul + argb.g * 0x100ul + argb.b;

		if (argb.a > 0x07) { // transparencies smaller than this are considered opaque
			sint16 alpha = (((255 - argb.a) * 33) / 255) - 1; // alpha = 31 would be transparent -1 opaque

			for (int i = 0; i < SPECIAL; i++) {
				if (image_t::rgbtab[i] == rgb) {
					// player or light color
					pix = 0x8020 + (i * 31) + alpha;
					return pix;
				}
			}
			// else store color as 3 red, 4, green, 3 red
			pix = ((rgb >> 14) & 0x0380) | ((rgb >> 9) & 0x0078) | ((rgb >> 5) & 0x07);
			pix = 0x8020 + (31 * 31) + (pix * 31) + alpha;
			return pix;
		}

		// force non-transparent pixel special
		for (int i = 0; i < SPECIAL; i++) {
			if (image_t::rgbtab[i] == (uint32)rgb) {
				pix = 0x8000 + i;
				return pix;
			}
		}

		// non transparent normal pixel
		return (argb.r & 0xF8) * 0x0080u + (argb.g & 0xF8) * 0x0004u + (argb.b >> 3);
	}

	void register_image() { this->imageid = gfx->register_image(this); }

private:
	bool image_has_valid_data() const;

	friend class image_reader_t;
};

#endif

#endif
