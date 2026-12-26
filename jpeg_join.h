/*
 *  Makes a JPEG file of its own from a piece of a TIFF or of a slide, whose tables
 *  are kept apart and whose colours are said by the container.
 *
 *  The same file is in wsi and libtiff.
 */
#ifndef JPEG_JOIN_H
#define JPEG_JOIN_H

#include <stddef.h>
#include <stdint.h>

/* The tables, or NULL, then the piece, and a mark that says what the components are:
 * as they come out (plain) or luminance and chrominance. malloc(), NULL if it is no
 * JPEG. */
uint8_t *jpeg_join(const uint8_t *tables, size_t ntables, const uint8_t *data, size_t size, int plain, size_t *length);

#endif
