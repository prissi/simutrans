/*
 * This file is part of the Simutrans project under the Artistic License.
 * (see LICENSE.txt)
 */

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <string>

#include "../image.h"
#include "image_writer.h"
#include "root_writer.h"
#include "obj_node.h"
#include "obj_pak_exception.h"
#include "../../macros.h"
#include "../../utils/simstring.h"
#include "../../simdebug.h"
#include "../../io/raw_image.h"

#ifndef _WIN32
#include <dirent.h>
#include <sys/types.h>
#endif


#define IMG_VERSION 3


struct dimension
{
	int xmin;
	int xmax;
	int ymin;
	int ymax;
};


std::string image_writer_t::last_img_file;

raw_image_t image_writer_t::input_img;
int image_writer_t::img_size = 64;


uint32 image_writer_t::block_getpix(int x, int y)
{
	const uint8 *pixel_data = input_img.access_pixel(x, y);

	switch (input_img.get_format()) {
		case raw_image_t::FMT_GRAY8: {
			const uint8 gray_level = pixel_data[0];
			return
				gray_level <<  0 |
				gray_level <<  8 |
				gray_level << 16;
		}
		case raw_image_t::FMT_RGBA8888: {
			const uint32 pixel =
				(pixel_data[2] <<  0) + // B
				(pixel_data[1] <<  8) + // G
				(pixel_data[0] << 16) + // R
				(pixel_data[3] << 24);  // A

			// invert alpha channel, we want 0 == opaque
			return pixel ^ 0xFF000000;
		}
		case raw_image_t::FMT_RGB888: {
			return
				(pixel_data[2] <<  0) | // B
				(pixel_data[1] <<  8) | // G
				(pixel_data[0] << 16);  // R
		}
		default:
			dbg->fatal("image_writer_t::block_getpix", "Unsupported input image format");
	}
}


// colors with higher alpha are considered transparent
#define ALPHA_THRESHOLD (0xF8000000u)


/**
 * Encodes image data into the internal representation,
 * considers special colors.
 */
static uint16 pixrgb_to_pixval(uint32 rgb)
{
	uint16 pix;

	// first: find about alpha
	assert(  rgb < ALPHA_THRESHOLD  );

	if(  rgb > 0x07FFFFFF  ) { // transparencies smaller than this are considered opaque
		sint16 alpha = (((255 - (rgb >> 24)) * 33) / 255) - 1; // alpha = 31 would be transparent -1 opaque

		// first see if this is a transparent special color (like player color)
		for (int i = 0; i < SPECIAL; i++) {
			if (image_t::rgbtab[i] == (uint32)(rgb & 0x00FFFFFFu)) {
				// player or light color
				pix = 0x8020 +  i*31 + alpha;
				return pix;
			}
		}
		// else store color as 3 red, 4, green, 3 red
		pix = ((rgb >> 14) & 0x0380) | ((rgb >>  9) & 0x0078) | ((rgb >> 5) & 0x07);
		pix = 0x8020 + 31*31 + pix*31 + alpha;
		return pix;
	}

	// force non-transparent pixel
	rgb &= 0x00FFFFFF;
	for (int i = 0; i < SPECIAL; i++) {
		if (image_t::rgbtab[i] == (uint32)rgb) {
			pix = 0x8000 + i;
			return pix;
		}
	}

	const int r = (rgb >> 16);
	const int g = (rgb >>  8) & 0xFF;
	const int b = (rgb >>  0) & 0xFF;

	// RGB 555
	pix = ((r & 0xF8) << 7) | ((g & 0xF8) << 2) | ((b & 0xF8) >> 3);
	return pix;
}


// true if transparent
inline bool is_transparent( const uint32 pix )
{
	return (pix & 0x00FFFFFF) == SPECIAL_TRANSPARENT  ||  (pix >= ALPHA_THRESHOLD);
}


static void init_dim(uint32 *image, dimension *dim, int img_size)
{
	int x,y;
	bool found = false;

	dim->ymin = dim->xmin = img_size;
	dim->ymax = dim->xmax = 0;

	for (y = 0; y < img_size; y++) {
		for (x = 0; x < img_size; x++) {
			if(  !is_transparent(image[x + y * img_size])  ) {
				if (x < dim->xmin) dim->xmin = x;
				if (y < dim->ymin) dim->ymin = y;
				if (x > dim->xmax) dim->xmax = x;
				if (y > dim->ymax) dim->ymax = y;
				found = true;
			}
		}
	}
	if (!found) {
		// Negative values not usable
		dim->xmin = 1;
		dim->ymin = 1;
	}
}


/**
 * Encodes an image into a sprite data structure, considers
 * special colors.
 */
uint16 *image_writer_t::encode_image16(int x, int y, dimension *dim, int *len)
{
	int line;
	uint16 *dest;
	uint16 *dest_base = new uint16[img_size * img_size * 2];
	uint16 *colored_run_counter;

	dest = dest_base;

	x += dim->xmin;
	y += dim->ymin;

	const int img_width  = dim->xmax - dim->xmin + 1;
	const int img_height = dim->ymax - dim->ymin + 1;

	for(  line = 0;  line < img_height;  line++  ) {
		int row_px_count = 0; // index of the currently handled pixel
		uint16 clear_colored_run_pair_count = 0;

		uint32 pix = block_getpix( x + row_px_count, y + line );
		row_px_count++;

		do { // read one row
			uint16 count = 0;

			// read transparent pixels
			while(  is_transparent(pix)  ) {
				count ++;
				if (row_px_count >= img_width) { // end of line ?
					break;
				}
				pix = block_getpix( x + row_px_count, y + line );
				row_px_count++;
			}
			// write number of transparent pixels
			*dest++ = endian(count);

			// position to write number of colored pixels to
			colored_run_counter = dest++;
			count = 0;

			uint16 has_transparent = 0;
			while(  !is_transparent(pix)  ) {
				// write the colored pixel
				uint16 pixval = pixrgb_to_pixval(pix);
				if(  pixval >= 0x8020  &&  !has_transparent  ) {
					if(  count  ) {
						*colored_run_counter = endian(uint16(count));
						*dest++ = endian(uint16(0x8000));
						colored_run_counter = dest++;
						count = 0;
					}
					has_transparent = 0x8000;
				}
				else if(  pixval < 0x8020  &&  has_transparent  ) {
					if(  count  ) {
						*colored_run_counter = endian(uint16(count+has_transparent));
						*dest++ = endian(uint16(0x8000));
						colored_run_counter = dest++;
						count = 0;
					}
					has_transparent = 0;
				}
				*dest++ = endian(uint16(pixval));
				count++;
				if (row_px_count >= img_width) { // end of line ?
					break;
				}
				pix = block_getpix( x + row_px_count, y + line );
				row_px_count++;
			}

			/*
			 * If it is not the first clear-colored-run pair and its colored run is empty
			 * --> it is superfluous and can be removed by rolling back the pointer
			 */
			if(  clear_colored_run_pair_count > 0  &&  count == 0  ) {
				dest -= 2;
				// this only happens at the end of a line, so no need to increment clear_colored_run_pair_count
			}
			else {
				*colored_run_counter = endian(uint16(count + has_transparent));
				clear_colored_run_pair_count++;
			}
		} while(  row_px_count < img_width  );

		*dest++ = 0;
	}

	*len = dest - dest_base;

	return dest_base;
}



#ifndef SIM_BIG_ENDIAN
#define mem_write_uint16(p,i) {*p++=i;*p++=(i>>8);}
#else 
#define mem_write_uint16(p,i) {*p++=(i>>8);*p++=i;}
#endif
#define mem_write_argb(p,i) { *p++=i>>24; *p++=i>>16; *p++=i>>8; *p++=i; }
#define mem_write_rgb(p,i) { *p++=0; *p++=i>>16; *p++=i>>8; *p++=i; } // wasting on byte per pixel

/**
 * Encodes an image into a 32 bit data struct
 * may fail on special colorsspecial colors.
 *
 * the data are rle encoded
 * rle is either
 * 0x8000+count : clear run (transparent)
 * 0x4000+count : alpha run, followed by count argb 4 byte data
 * 0x0000+count : color_run, followed by count rgb 3 byte data
 * end of row marked by 0x0000
 */
uint8* image_writer_t::encode_image32(int x, int y, dimension* dim, int* len, bool break_on_special_colors)
{
	int line;
	uint8* dest;
	uint8* dest_base = new uint8[img_size * img_size * 4];
	uint8* colored_run_counter;

	dest = dest_base;

	x += dim->xmin;
	y += dim->ymin;

	const int img_width = dim->xmax - dim->xmin + 1;
	const int img_height = dim->ymax - dim->ymin + 1;

	for (line = 0; line < img_height; line++) {
		int row_px_count = 0; // index of the currently handled pixel

		uint32 pix = block_getpix(x + row_px_count, y + line);
		row_px_count++;

		while (1) { // read one row, ends with 3 goto ...
			uint16 count = 0;

			if (is_transparent(pix)) {
				// clear_run
				do {
					count++;
					if (row_px_count >= img_width) { // end of line ? => not saving anything
						goto next_row;
					}
					pix = block_getpix(x + row_px_count, y + line);
					row_px_count++;
				} while (is_transparent(pix));
				mem_write_uint16(dest, 0x8000 | count);
			}
			else if (pix < ALPHA_THRESHOLD && pix > 0x00FFFFFFu) {
				colored_run_counter = dest;
				dest += 2;
				// alpha_run
				do {
					if (break_on_special_colors) {
						uint16 px = pixrgb_to_pixval(pix);
						if (px < 0x8020 + 31*16) {
							// special color => do 16 bit
							delete[] dest_base;
							return NULL;
						}
					}
					mem_write_argb(dest, pix);
					count++;
					if (row_px_count >= img_width) { // end of line ? => not saving anything
						mem_write_uint16(colored_run_counter, 0x4000 | count);
						goto next_row;
					}
					pix = block_getpix(x + row_px_count, y + line);
					row_px_count++;
				} while (pix < ALPHA_THRESHOLD && pix > 0x00FFFFFFu);
				mem_write_uint16(colored_run_counter, 0x4000 | count);
			}
			else if (pix <= 0x00FFFFFF) {
				colored_run_counter = dest;
				dest += 2;
				// alpha_run
				do {
					if (break_on_special_colors) {
						uint16 px = pixrgb_to_pixval(pix);
						if (px >= 0x8000) {
							// special color => do 16 bit
							delete[] dest_base;
							return NULL;
						}
					}
					mem_write_rgb(dest, pix);
					count++;
					if (row_px_count >= img_width) { // end of line ? => not saving anything
						mem_write_uint16(colored_run_counter, count);
						goto next_row;
					}
					pix = block_getpix(x + row_px_count, y + line);
					row_px_count++;
				} while (pix <= 0x00FFFFFF);
				mem_write_uint16(colored_run_counter, count);
			}

		}
	next_row:
		mem_write_uint16(dest, 0);

	}

	*len = dest - dest_base;

	return dest_base;
}


bool image_writer_t::block_load(const char *fname)
{
	// The last image file is cached
	// Note that this method accepts any file name if the content has a supported format,
	// even though makeobj only supports image file names with a ".png" suffix.
	// See image_writer_t::write_obj for details.
	if(  last_img_file == fname  ) {
		return true;
	}
	else if (load_image_from_file(fname)) {
		if ((input_img.get_width()%img_size != 0) || (input_img.get_height()%img_size != 0)) {
			dbg->error("image_writer_t::block_load", "Cannot load image file '%s': "
				"Size not divisible by %d.", fname, img_size);
			last_img_file = "";
			return false;
		}

		last_img_file = fname;
		return true;
	}

	// error message is handled by image_writer_t::write_obj
	last_img_file = "";
	return false;
}


bool image_writer_t::load_image_from_file(const char* fname)
{
	if (input_img.read_from_file(fname)) {
		return true;
	}

	// Not an exact match, try to case-insensitive search.
#ifndef _WIN32
	std::string actual_path;
	size_t len = strlen(fname);
	actual_path.reserve(len);
	const char * sep_beg = fname;
	const char * sep_end = sep_beg + strspn(sep_beg, "/");
	if (sep_end == sep_beg) {
		// relative
		actual_path = "./";
	}

	char const * end = fname + len;

	std::string name;
	while (true) {
		actual_path.insert(actual_path.end(), sep_beg, sep_end);
		sep_beg = sep_end + strcspn(sep_end, "/");
		if (sep_beg == sep_end) {
			break;
		}
		name.assign(sep_end, sep_beg);
		DIR * dir = opendir(actual_path.c_str());
		if (!dir) {
			break;
		}
		struct dirent * ent = NULL;
		while ((ent = readdir(dir)) != NULL) {
			if (!STRICMP(ent->d_name, name.c_str())) {
				actual_path += ent->d_name;
				break;
			}
		}
		closedir(dir);
		if (!ent) {
			break;
		}

		if (sep_beg == end) {
			return input_img.read_from_file(actual_path.c_str());
		}
		sep_end = sep_beg + strspn(sep_beg, "/");
	}
#endif

	return false;
}


/* the syntax for image the string is
 *   "-" empty image
 * [> ]imagefilename_without_extension[[[[.row].col],xoffset],yoffset]
 *  leading "> " set the flag for a non-zoomable image
 *  after the dots also spaces and comments are allowed
 */
void image_writer_t::write_obj(FILE* outfp, obj_node_t& parent, std::string an_imagekey, uint32 index)
{
	// Only the values that go into the node are needed here, and the encoded
	// pixels are held in pixdata: image_t is the runtime image and carries
	// neither data[] nor these fields when built at COLOUR_DEPTH 0.
	struct {
		scr_coord_val x = 0;
		scr_coord_val y = 0;
		scr_coord_val w = 0;
		scr_coord_val h = 0;
		uint8 flags = 0;
	} image;
	dimension dim;
	void* pixdata[MAX_PIX] = { NULL,NULL,NULL };
	uint32 pixlen[MAX_PIX] = { 0,0,0 };

	// if first char is a '>' then this image is not zoomable
	if(  an_imagekey[0] == '>'  ) {
		an_imagekey = an_imagekey.substr(1);
		image.flags = image_t::IMG_ZOOMABLE;
	}
	else {
		image.flags = true;
	}
	bool check_16bit = an_imagekey.find('|') == std::string::npos;
	if (an_imagekey[0] == '|') {
		an_imagekey = an_imagekey.substr(1);
	}
	std::string imagekey = trim(an_imagekey);

	std::string next_key;
	for (int index = 0; index < MAX_PIX;  index++ ) {

		if(  !imagekey.empty()  &&  imagekey != "-"  &&  imagekey[1]!='|') {

			// divide key in filename and image number
			int row = -1, col = -1;
			std::string numkey;

			int j = imagekey.rfind('|');
			if (j == -1) {
				next_key.clear();
			}
			else {
				next_key = imagekey.substr(j+1);
			}

			j = imagekey.rfind('/');
			if(  j == -1  ) {
				numkey = imagekey;
			}
			else {
				numkey = imagekey.substr(j + 1);
			}

			int i = numkey.find('.');
			if(  i == -1  ) {
				char reason[1024];
				sprintf(reason, "no image number in %s", imagekey.c_str() );
				throw obj_pak_exception_t("image_writer_t", reason);
			}
			numkey = numkey.substr(i+1);

			imagekey = root_writer_t::get_inpath() + imagekey.substr( 0, imagekey.size()-numkey.size() - 1 ) + ".png";

			row = atoi(numkey.c_str());

			i = numkey.find('.');
			if(i != -1) {
				col = atoi( numkey.c_str()+i+1 );

				// add image offsets
				int comma_pos = numkey.find(',');
				if(comma_pos != -1) {
					numkey = numkey.substr(comma_pos + 1);
					image.x = atoi( numkey.c_str() );
					comma_pos = numkey.find(',');
					if(comma_pos != -1) {
						image.y = atoi(numkey.substr( comma_pos + 1).c_str());
					}
				}
			}

			// Load complete file
			if (!block_load(imagekey.c_str())) {
				char reason[1024];
				sprintf(reason, "cannot open %s", imagekey .c_str());
				throw obj_pak_exception_t("image_writer_t", reason);
			}

			if (col == -1) {
				col = row % (input_img.get_width()  / img_size);
				row = row / (input_img.get_height() / img_size);
			}
			if (col >= (int)(input_img.get_width() / img_size) || row >= (int)(input_img.get_height() / img_size)) {
				char reason[1024];
				sprintf(reason, "invalid image number in %s.%s", imagekey.c_str(), numkey.c_str());
				throw obj_pak_exception_t("image_writer_t", reason);
			}
			row *= img_size;
			col *= img_size;

			// Temp. read image and determine drawing area.
			uint32 *image_data = new uint32[img_size * img_size];
			for (int x = 0; x < img_size; x++) {
				for (int y = 0; y < img_size; y++) {
					image_data[x + y * img_size] = block_getpix(x + col, y + row);
				}
			}

			if (index == 0) {
				// subsequent images must be same size!
				init_dim(image_data, &dim, img_size);
			}
			delete [] image_data;

			image.x += dim.xmin;
			image.y += dim.ymin;
			image.w = dim.xmax - dim.xmin + 1;
			image.h = dim.ymax - dim.ymin + 1;

			if (image.h > 0) {
				int len;
				if (check_16bit) {
					pixdata[index] = encode_image32(col, row, &dim, &len, true);
					pixlen[index] = len;
					if (pixdata[index] == 0) {
						// we have special colors => use 16 bit
						dbg->warning("Endocding as 16 bit because of special colors (overide with |)","%s.%s", imagekey.c_str(), numkey.c_str());
						pixdata[index] = encode_image16(col, row, &dim, &len);
						pixlen[index] = len*2;	// because it is saved in unit16
						image.flags |= image_t::IMG_IS_16BIT;
					}
				}
				else {
					pixdata[index] = encode_image32(col, row, &dim, &len, false);
					pixlen[index] = len;
				}
			}
			dbg->debug( "", "image[%3u] =%-30s %-20s %5u %5u %5u %5u %5u %6u $%4x", index, an_imagekey.c_str(), imagekey.c_str(), col, row, image.x, image.y, image.w, image.h, image.flags );
		}
		else {
			dbg->debug( "", "image[%3u] =%-30s %-20s %5u %5u %5u %5u %5u %6u $%4X", index, an_imagekey.c_str(), imagekey.c_str(), 0, 0, image.x, image.y, image.w, image.h, image.flags );
		}

#if IMG_VERSION == 0
		obj_node_t node(this, 12 + (pixlen[0] * sizeof(uint16)), &parent);

		// to avoid any problems due to structure changes, we write the data manually
		node.write_uint8 (outfp, image.x);
		node.write_uint8 (outfp, image.w);
		node.write_uint8 (outfp, image.y);
		node.write_uint8 (outfp, image.h);
		node.write_uint32(outfp, pixlen[0]);
		node.write_uint16(outfp, 0);
		node.write_uint8 (outfp, image.zoomable);
		node.write_uint8 (outfp, 0);

		if (pixlen[0]) {
			// only called if there is something to store
			node.write_bytes(outfp, pixlen[0] * sizeof(STORED_PIXVAL), pixdata[0]);
			delete [] pixdata[0];
		}
		node.check_and_write_header(outfp);
		break;
#elif IMG_VERSION == 1 || IMG_VERSION == 2
		// version 1 or 2
		obj_node_t node(this, 10 + (pixlen[0] * sizeof(uint16)), &parent);

		// to avoid any problems due to structure changes, we write the data manually
		node.write_uint16(outfp, image.x);
		node.write_uint16(outfp, image.y);
		node.write_uint8 (outfp, image.w);
		node.write_uint8 (outfp, image.h);
		node.write_uint8 (outfp, IMG_VERSION);
		uint16 len = (uint16)pixlen[0];
		node.write_uint16(outfp, len);
		node.write_uint8 (outfp, image.zoomable);
		assert(image.flags& image_t::IMG_IS_16BIT);

		if (len) {
			// only called if there is something to store
			node.write_bytes(outfp, pixlen[0] * sizeof(STORED_PIXVAL), pixdata[0]);
			delete [] pixdata[0];
		}
		node.check_and_write_header(outfp);
		break;
#elif IMG_VERSION == 3
		obj_node_t node(this, 10 + (pixlen[0] * sizeof(uint16)), &parent);

		// to avoid any problems due to structure changes, we write the data manually
		node.write_uint16(outfp, image.x);
		node.write_uint16(outfp, image.y);
		node.write_uint16(outfp, image.w);
		node.write_uint8 (outfp, IMG_VERSION);
		node.write_uint16(outfp, image.h);
		// no need to write len, it is now calculated automatically
		node.write_uint8 (outfp, image.flags);
		assert(image.flags& image_t::IMG_IS_16BIT  ||  pixlen[0]);
		if (pixlen[0]) {
			// only called, if there is something to store
			node.write_bytes(outfp, pixlen[0] * sizeof(uint16), pixdata[0]);
			delete [] pixdata[0];
		}
		node.check_and_write_header(outfp);
		break;
#elif IMG_VERSION == 4
		imagekey = next_key;
#else
#  error "Unknown image version"
#endif
	}

#if IMG_VERSION == 4
	obj_node_t node(this, 9 + 4 * MAX_PIX + pixlen[0] + pixlen[1] + pixlen[2] + pixlen[3], &parent);
	node.write_uint16(outfp, image.x);
	node.write_uint16(outfp, image.y);
	node.write_uint16(outfp, image.w);
	node.write_uint16(outfp, image.h);
	node.write_uint8(outfp, image.flags);
	node.write_uint32(outfp, pixlen[0]);
	node.write_bytes(outfp, pixlen[0], pixdata[0]);
	node.write_uint32(outfp, pixlen[1]);
	node.write_bytes(outfp, pixlen[1], pixdata[1]);
	node.write_uint32(outfp, pixlen[2]);
	node.write_bytes(outfp, pixlen[2], pixdata[2]);
	node.write_uint32(outfp, pixlen[3]);
	node.write_bytes(outfp, pixlen[3], pixdata[3]);
	node.check_and_write_header(outfp);
#endif
}
