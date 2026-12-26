/*
 *  Pictures that a TIFF reader for photographs does not show: elevations,
 *  satellite bands, measures in floating point, and maps too large for a page.
 *
 *  This file is part of the Bevara filters, LGPL-2.1-or-later. It does not
 *  depend on GPAC.
 */
#ifndef TIFF_VIEW_H
#define TIFF_VIEW_H

#ifdef __EMSCRIPTEN__
#include <tiff/tiffio.h>
#else
#include <tiffio.h>
#endif

typedef struct
{
	unsigned int width, height;
	unsigned char *rgb;      /* to be freed */
} TiffView;

/* 1 if it drew the picture, 0 if TIFFReadRGBAImage is to do it, -1 if memory
 * lacks, -2 if the file is damaged or of a kind that is not read. The current
 * directory is the first one after 0. */
int tiff_view(TIFF *tif, TiffView *out);

#endif
