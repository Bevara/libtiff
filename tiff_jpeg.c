/* See tiff_jpeg.h. The first part is a codec for libtiff, instead of its tif_jpeg.c;
 * the second one stands for libjpeg under its tif_ojpeg.c, which rebuilds a stream
 * out of what an old-style JPEG has here and there. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jpeglib.h>
#include "tiffiop.h"

#include "jpeg_join.h"
#include "tiff_mem_io.h"
#include "tiff_jpeg.h"

#define MAX_COMPS 4

static TiffJpeg *jpeg_of(TIFF *tif)
{
	return ((TiffMemHandle *)TIFFClientdata(tif))->jpeg;
}

/* ------------------------------------------------------------------------- */
/* The codec                                                                 */
/* ------------------------------------------------------------------------- */

#define FIELD_JPEGTABLES (FIELD_CODEC + 0)

static const TIFFField fields[] = {
	{TIFFTAG_JPEGTABLES, -3, -3, TIFF_UNDEFINED, 0, TIFF_SETGET_C32_UINT8, FIELD_JPEGTABLES, FALSE, TRUE, "JPEGTables", NULL},
	{TIFFTAG_JPEGCOLORMODE, 0, 0, TIFF_ANY, 0, TIFF_SETGET_INT, FIELD_PSEUDO, FALSE, FALSE, "", NULL},
};

typedef struct
{
	TIFFVGetMethod get;
	TIFFVSetMethod set;
	void *tables;
	uint32_t ntables;
	int mode;
} State;

/* The decoder gives R, G and B for all the pixels: the sizes of libtiff follow. */
static void set_upsampled(TIFF *tif)
{
	const State *s = (const State *)tif->tif_data;
	TIFFDirectory *td = &tif->tif_dir;
	tif->tif_flags &= ~TIFF_UPSAMPLED;
	if (td->td_planarconfig == PLANARCONFIG_CONTIG && td->td_photometric == PHOTOMETRIC_YCBCR && s->mode == JPEGCOLORMODE_RGB)
		tif->tif_flags |= TIFF_UPSAMPLED;
	if (td->td_tilesize > 0)
		td->td_tilesize = isTiled(tif) ? TIFFTileSize(tif) : (tmsize_t)-1;
	if (td->td_scanlinesize > 0)
		td->td_scanlinesize = TIFFScanlineSize(tif);
}

static int set_field(TIFF *tif, uint32_t tag, va_list ap)
{
	State *s = (State *)tif->tif_data;
	int res;
	switch (tag)
	{
	case TIFFTAG_JPEGTABLES:
	{
		const uint32_t n = va_arg(ap, uint32_t);
		if (!n)
			return 0;
		_TIFFsetByteArrayExt(tif, &s->tables, va_arg(ap, void *), n);
		s->ntables = s->tables ? n : 0;
		TIFFSetFieldBit(tif, FIELD_JPEGTABLES);
		return 1;
	}
	case TIFFTAG_JPEGCOLORMODE:
		s->mode = va_arg(ap, int);
		set_upsampled(tif);
		return 1;
	case TIFFTAG_PHOTOMETRIC:
		res = s->set(tif, tag, ap);
		set_upsampled(tif);
		return res;
	default:
		return s->set(tif, tag, ap);
	}
}

static int get_field(TIFF *tif, uint32_t tag, va_list ap)
{
	State *s = (State *)tif->tif_data;
	switch (tag)
	{
	case TIFFTAG_JPEGTABLES:
		*va_arg(ap, uint32_t *) = s->ntables;
		*va_arg(ap, const void **) = s->tables;
		return 1;
	case TIFFTAG_JPEGCOLORMODE:
		*va_arg(ap, int *) = s->mode;
		return 1;
	default:
		return s->get(tif, tag, ap);
	}
}

static int setup(TIFF *tif)
{
	tif->tif_postdecode = _TIFFNoPostDecode;
	return 1;
}

static int before(TIFF *tif, uint16_t sample)
{
	(void)tif;
	(void)sample;
	return 1;
}

static int decode(TIFF *tif, uint8_t *buf, tmsize_t size, uint16_t sample)
{
	const TiffJpeg *j = jpeg_of(tif);
	const TIFFDirectory *td = &tif->tif_dir;
	const uint32_t n = isTiled(tif) ? td->td_curtile : td->td_curstrip;
	const unsigned int samples = td->td_planarconfig == PLANARCONFIG_CONTIG ? td->td_samplesperpixel : 1;
	const size_t row = (size_t)(isTiled(tif) ? td->td_tilewidth : td->td_imagewidth) * samples;
	(void)sample;
	memset(buf, 0, (size_t)size);
	tif->tif_rawcp += tif->tif_rawcc;
	tif->tif_rawcc = 0;
	return j && n < j->nkept && td->td_bitspersample == 8 && tiff_jpeg_copy(&j->kept[n], buf, (size_t)size, row, samples);
}

static void cleanup(TIFF *tif)
{
	State *s = (State *)tif->tif_data;
	tif->tif_tagmethods.vgetfield = s->get;
	tif->tif_tagmethods.vsetfield = s->set;
	_TIFFfreeExt(tif, s->tables);
	_TIFFfreeExt(tif, s);
	tif->tif_data = NULL;
	_TIFFSetDefaultCompressionState(tif);
}

static int init(TIFF *tif, int scheme)
{
	State *s;
	(void)scheme;
	if (!_TIFFMergeFields(tif, fields, TIFFArrayCount(fields)))
		return 0;
	s = (State *)_TIFFcallocExt(tif, 1, sizeof(State));
	if (!s)
		return 0;
	s->get = tif->tif_tagmethods.vgetfield;
	s->set = tif->tif_tagmethods.vsetfield;
	s->mode = JPEGCOLORMODE_RAW;
	tif->tif_data = (uint8_t *)s;
	tif->tif_tagmethods.vgetfield = get_field;
	tif->tif_tagmethods.vsetfield = set_field;
	tif->tif_setupdecode = setup;
	tif->tif_predecode = before;
	tif->tif_decoderow = decode;
	tif->tif_decodestrip = decode;
	tif->tif_decodetile = decode;
	tif->tif_cleanup = cleanup;
	tif->tif_flags |= TIFF_NOBITREV;
	return 1;
}

int tiff_jpeg_register(void)
{
	static int done;
	if (!done)
		done = TIFFRegisterCODEC(COMPRESSION_JPEG, "JPEG", init) != NULL;
	return done;
}

/* ------------------------------------------------------------------------- */
/* The pieces                                                                */
/* ------------------------------------------------------------------------- */

void tiff_jpeg_begin(TiffJpeg *j, TIFF *tif, const int *plane, uint32_t planes, uint32_t blocks)
{
	uint16_t photometric = 0;
	const void *tables = NULL;
	tiff_jpeg_end(j);
	j->tif = tif;
	j->planes = planes;
	j->blocks = blocks;
	memcpy(j->plane, plane, planes * sizeof(*plane));
	j->count = planes * blocks;
	TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &photometric);
	j->plain = photometric != PHOTOMETRIC_YCBCR;
	if (TIFFGetField(tif, TIFFTAG_JPEGTABLES, &j->ntables, &tables))
		j->tables = (const unsigned char *)tables;
	else
		j->ntables = 0;
	j->wake(j->udta);
}

int tiff_jpeg_begin_all(TiffJpeg *j, TIFF *tif)
{
	const uint32_t n = TIFFIsTiled(tif) ? TIFFNumberOfTiles(tif) : TIFFNumberOfStrips(tif);
	const int first = 0;
	TiffPiece *kept;
	if (!n || n > 1u << 24 || !(kept = (TiffPiece *)calloc(n, sizeof(TiffPiece))))
		return 0;
	tiff_jpeg_begin(j, tif, &first, 1, n);
	j->kept = kept;
	j->nkept = n;
	return 1;
}

unsigned char *tiff_jpeg_next(TiffJpeg *j, size_t *size)
{
	const uint32_t n = j->next++;
	uint32_t at;
	uint64_t from, length;
	if (n >= j->count)
		return NULL;
	if (j->old)
		return jpeg_join(NULL, 0, j->old, j->nold, j->plain, size);
	at = n / j->planes + (uint32_t)j->plane[n % j->planes] * j->blocks;
	if (at >= (TIFFIsTiled(j->tif) ? TIFFNumberOfTiles(j->tif) : TIFFNumberOfStrips(j->tif)))
		return NULL;
	from = TIFFGetStrileOffset(j->tif, at);
	length = TIFFGetStrileByteCount(j->tif, at);
	if (from >= j->size || !length)
		return NULL;
	if (length > j->size - from)
		length = j->size - from;
	return jpeg_join(j->tables, j->ntables, j->file + from, (size_t)length, j->plain, size);
}

int tiff_jpeg_copy(const TiffPiece *p, unsigned char *to, size_t size, size_t row, unsigned int samples)
{
	const size_t n = (size_t)p->w * p->comps;
	uint32_t y;
	if (!p->px || p->comps != samples)
		return 0;
	for (y = 0; y < p->h && size >= row; y++, to += row, size -= row)
		memcpy(to, p->px + (size_t)y * p->stride, n < row ? n : row);
	return 1;
}

int tiff_jpeg_keep(TiffJpeg *j, uint32_t n, const TiffPiece *p)
{
	uint32_t w = 0, h = 0;
	size_t row;
	unsigned char *px;
	TiffPiece *k = &j->kept[n];
	/* (never more than the picture has there) */
	if (TIFFIsTiled(j->tif))
	{
		TIFFGetField(j->tif, TIFFTAG_TILEWIDTH, &w);
		TIFFGetField(j->tif, TIFFTAG_TILELENGTH, &h);
	}
	else
	{
		TIFFGetField(j->tif, TIFFTAG_IMAGEWIDTH, &w);
		TIFFGetFieldDefaulted(j->tif, TIFFTAG_ROWSPERSTRIP, &h);
	}
	w = p->w < w ? p->w : w;
	h = p->h < h ? p->h : h;
	row = (size_t)w * p->comps;
	if (!row || !h)
		return 1;
	px = (unsigned char *)calloc(h, row);
	if (!px)
		return 0;
	tiff_jpeg_copy(p, px, row * h, row, p->comps);
	k->px = px;
	k->w = w;
	k->h = h;
	k->stride = (uint32_t)row;
	k->comps = p->comps;
	return 1;
}

void tiff_jpeg_end(TiffJpeg *j)
{
	uint32_t i;
	for (i = 0; i < j->nkept; i++)
		free((void *)j->kept[i].px);
	free(j->kept);
	free(j->old);
	j->kept = NULL;
	j->old = NULL;
	j->tables = NULL;
	j->tif = NULL;
	j->nold = j->aold = 0;
	j->nkept = j->ntables = j->count = j->next = 0;
}

/* ------------------------------------------------------------------------- */
/* Old-style JPEG                                                            */
/* ------------------------------------------------------------------------- */

int tiff_jpeg_begin_old(TiffJpeg *j, TIFF *tif)
{
	unsigned char some[16];
	uint16_t planar = 0;
	tiff_jpeg_end(j);
	TIFFGetFieldDefaulted(tif, TIFFTAG_PLANARCONFIG, &planar);
	if (planar == PLANARCONFIG_SEPARATE)
	{
		uint16_t samples = 0;
		TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLESPERPIXEL, &samples);
		if (samples > 1)
			return 0;
	}
	j->tif = tif;
	/* libtiff reads the headers to decode the first block, and gets no further than
	 * jpeg_read_header_encap(), below */
	if (TIFFIsTiled(tif))
		TIFFReadEncodedTile(tif, 0, some, sizeof(some));
	else
		TIFFReadEncodedStrip(tif, 0, some, sizeof(some));
	if (!j->nold)
		return 0;
	j->plain = 1;
	j->count = 1;
	j->wake(j->udta);
	return 1;
}

TIFFYCbCrToRGB *tiff_jpeg_colours(TIFF *tif)
{
	uint16_t photometric = 0;
	float usual[3] = {0.299f, 0.587f, 0.114f}, range[6] = {0, 255, 128, 255, 128, 255};
	float *luma = usual, *ref = range;
	TIFFYCbCrToRGB *t;
	int i, good;
	TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &photometric);
	if (photometric != PHOTOMETRIC_YCBCR)
		return NULL;
	TIFFGetFieldDefaulted(tif, TIFFTAG_YCBCRCOEFFICIENTS, &luma);
	TIFFGetFieldDefaulted(tif, TIFFTAG_REFERENCEBLACKWHITE, &ref);
	good = luma[1] > 0;
	for (i = 0; i < 3; i++)
		good = good && luma[i] >= 0 && luma[i] <= 1;
	for (i = 0; i < 6; i++)
		good = good && ref[i] >= -65536 && ref[i] <= 65536;
	/* (as libtiff's own reader allocates it) */
	t = (TIFFYCbCrToRGB *)calloc(1, TIFFroundup_32(sizeof(*t), sizeof(long)) + 4 * 256 + 2 * 256 * sizeof(int) + 3 * 256 * sizeof(int32_t));
	if (t && TIFFYCbCrToRGBInit(t, good ? luma : usual, good ? ref : range) < 0)
	{
		free(t);
		t = NULL;
	}
	return t;
}

int jpeg_create_decompress_encap(void *sp, struct jpeg_decompress_struct *c)
{
	(void)sp;
	(void)c;
	return 1;
}

/* The stream comes in small pieces, and its end again and again. */
int jpeg_read_header_encap(void *sp, struct jpeg_decompress_struct *c, uint8_t require_image)
{
	TiffJpeg *j = jpeg_of((TIFF *)c->client_data);
	int ends = 0;
	(void)sp;
	(void)require_image;
	j->nold = 0;
	while (ends < 2)
	{
		size_t n;
		const JOCTET *p;
		c->src->bytes_in_buffer = 0;
		c->src->next_input_byte = NULL;
		c->src->fill_input_buffer(c);
		n = c->src->bytes_in_buffer;
		p = c->src->next_input_byte;
		if (!n || !p)
			break;
		ends = n == 2 && p[0] == 0xFF && p[1] == JPEG_EOI ? ends + 1 : 0;
		if (ends == 2)
			break;
		if (n > j->aold - j->nold)
		{
			const size_t want = j->aold * 2 + n + 65536;
			/* (strips may share their bytes, but not without end) */
			unsigned char *to = want / 8 > j->size + 65536 ? NULL : (unsigned char *)realloc(j->old, want);
			if (!to)
			{
				j->nold = 0;
				break;
			}
			j->old = to;
			j->aold = want;
		}
		memcpy(j->old + j->nold, p, n);
		j->nold += n;
	}
	return 0;
}

/* None of these is reached. */
int jpeg_start_decompress_encap(void *sp, struct jpeg_decompress_struct *c) { (void)sp; (void)c; return 0; }
int jpeg_read_scanlines_encap(void *sp, struct jpeg_decompress_struct *c, void *lines, uint32_t n) { (void)sp; (void)c; (void)lines; (void)n; return 0; }
int jpeg_read_raw_data_encap(void *sp, struct jpeg_decompress_struct *c, void *data, uint32_t n) { (void)sp; (void)c; (void)data; (void)n; return 0; }
void jpeg_encap_unwind(TIFF *tif) { (void)tif; }
struct jpeg_error_mgr *jpeg_std_error(struct jpeg_error_mgr *e) { memset(e, 0, sizeof(*e)); return e; }
void jpeg_destroy(j_common_ptr c) { (void)c; }
