/*
 *  JPEG in TIFF, without a JPEG decoder: the strips and tiles are handed out one by
 *  one as JPEG files, and what is made of them elsewhere comes back here. No GPAC
 *  type in this file.
 */
#ifndef TIFF_JPEG_H
#define TIFF_JPEG_H

#include <stddef.h>
#include <stdint.h>
#include <tiff/tiffio.h>

/* A strip or a tile, decoded: comps bytes a pixel. */
typedef struct
{
	const unsigned char *px;
	uint32_t w, h, stride;
	unsigned int comps;
} TiffPiece;

typedef enum { PIECE_WAIT, PIECE_HERE, PIECE_LOST } PieceState;

typedef struct TiffJpeg
{
	/* What the filter gives: wake() when there are pieces to hand out; take() what
	 * became of piece n, asked for in order, and drop() when it was used. */
	void *udta;
	void (*wake)(void *udta);
	PieceState (*take)(void *udta, uint32_t n, TiffPiece *p);
	void (*drop)(void *udta);

	const unsigned char *file;
	size_t size;

	/* the pieces to hand out: count of them, next is the first one left */
	TIFF *tif;
	uint32_t count, next;
	uint32_t planes, blocks;
	int plane[4];
	int plain;
	const unsigned char *tables;
	uint32_t ntables;
	unsigned char *old;       /* an old-style JPEG is one piece */
	size_t nold, aold;

	/* those kept for libtiff, by number of strip or tile */
	TiffPiece *kept;
	uint32_t nkept;
} TiffJpeg;

/* libtiff then reads JPEG from what tiff_jpeg_keep() was given. Once is enough. */
int tiff_jpeg_register(void);

/* Prepares the pieces of the current picture: for each of its blocks, one for each
 * of these planes. */
void tiff_jpeg_begin(TiffJpeg *j, TIFF *tif, const int *plane, uint32_t planes, uint32_t blocks);
/* The same for all of them, to be kept for libtiff; 0 without memory. */
int tiff_jpeg_begin_all(TiffJpeg *j, TIFF *tif);
/* The same for an old-style JPEG, as one piece that has the whole picture; 0 if it is
 * damaged. Its components come back as they are, for tiff_jpeg_colours(). */
int tiff_jpeg_begin_old(TiffJpeg *j, TIFF *tif);
/* The next piece as a JPEG file, malloc(); NULL when it is not in the file. */
unsigned char *tiff_jpeg_next(TiffJpeg *j, size_t *size);
/* Piece n of tiff_jpeg_begin_all(); 0 without memory. */
int tiff_jpeg_keep(TiffJpeg *j, uint32_t n, const TiffPiece *p);
/* Writes a piece as rows of row bytes, samples to the pixel; 0 if it has others. */
int tiff_jpeg_copy(const TiffPiece *p, unsigned char *to, size_t size, size_t row, unsigned int samples);
/* What turns the luminance and chrominance of a picture into colours, with the
 * range that the file says; free(). NULL when they are colours already. */
TIFFYCbCrToRGB *tiff_jpeg_colours(TIFF *tif);
void tiff_jpeg_end(TiffJpeg *j);

#endif
