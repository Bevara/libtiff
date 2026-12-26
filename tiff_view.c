/*
 *  See tiff_view.h. Two kinds of files come here: those with a place on Earth
 *  (GeoTIFF), and those whose numbers libtiff does not turn into colours.
 *
 *  The size that suits a page is taken among those that the file keeps
 *  (overviews), and reduced by the mean of the surface, without what the file
 *  says is not data. Then: colours as they are, bands stretched to the range of
 *  what they hold, elevations as a relief with a light from the north-west.
 */
#include "tiff_view.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SIDE 2048u                  /* of a map, at most */
#define LARGE (96u << 20)           /* pixels, from which any picture is reduced */
#define MAX_DIRECTORIES 128

#define TAG_PIXEL_SCALE 33550
#define TAG_TIE_POINTS 33922
#define TAG_TRANSFORMATION 34264
#define TAG_GEO_KEYS 34735
#define TAG_GDAL_METADATA 42112
#define TAG_GDAL_NODATA 42113

typedef struct
{
	uint32_t width, height;
	uint16_t bits, samples, format, planar, photometric;
	uint32_t subfile;
	uint64_t offset;
} Level;

typedef struct { uint32_t tiled, bw, bh, across, down; tmsize_t size; } Blocks;

typedef enum { S_NONE, S_U8, S_I8, S_U16, S_I16, S_U32, S_I32, S_U64, S_I64, S_F16, S_F32, S_F64, S_CI16, S_CF32, S_CF64 } Kind;

typedef struct
{
	TIFF *tif;
	Level level;
	Kind kind;
	int geo;
	unsigned int nb;            /* values per pixel that are read: 1 or 3 */
	int band[3], alpha;         /* where they are; alpha -1 for none */
	const uint16_t *map[3];     /* of a palette */
	double nodata;
	int has_nodata, elevation;  /* it may be one, for what is usual in those */
	unsigned int step, w, h;    /* pixels per pixel, and the size of the picture */
	float *sum, *weight;        /* the mean of each value; how much there was */
	unsigned char *mask;        /* of the level, a byte per pixel, or NULL */
	double narrow;
	int flip;
	/* how far the reading is: plane of block */
	Blocks blocks;
	TiffJpeg *jpeg;             /* NULL when libtiff reads the blocks */
	unsigned char *buf;
	uint32_t block;
	unsigned int part;
	tmsize_t there;
	size_t good;
} View;

static Kind kind_of(const Level *l)
{
	switch (l->format)
	{
	case SAMPLEFORMAT_UINT:
	case SAMPLEFORMAT_VOID: return l->bits == 8 ? S_U8 : l->bits == 16 ? S_U16 : l->bits == 32 ? S_U32 : l->bits == 64 ? S_U64 : S_NONE;
	case SAMPLEFORMAT_INT: return l->bits == 8 ? S_I8 : l->bits == 16 ? S_I16 : l->bits == 32 ? S_I32 : l->bits == 64 ? S_I64 : S_NONE;
	case SAMPLEFORMAT_IEEEFP: return l->bits == 16 ? S_F16 : l->bits == 32 ? S_F32 : l->bits == 64 ? S_F64 : S_NONE;
	case SAMPLEFORMAT_COMPLEXINT: return l->bits == 32 ? S_CI16 : S_NONE;
	case SAMPLEFORMAT_COMPLEXIEEEFP: return l->bits == 64 ? S_CF32 : l->bits == 128 ? S_CF64 : S_NONE;
	default: return S_NONE;
	}
}

static double half(uint16_t v)
{
	const int e = v >> 10 & 31, m = v & 1023;
	const double a = e == 31 ? (m ? NAN : INFINITY) : e ? ldexp(m + 1024, e - 25) : ldexp(m, -24);
	return v & 0x8000 ? -a : a;
}

static double sample(const unsigned char *p, Kind k)
{
	union { uint16_t u16; int16_t i16; uint32_t u32; int32_t i32; uint64_t u64; int64_t i64; float f; double d; int16_t ci[2]; float cf[2]; double cd[2]; } u;
	switch (k)
	{
	case S_U8: return p[0];
	case S_I8: return (signed char)p[0];
	case S_U16: memcpy(&u, p, 2); return u.u16;
	case S_I16: memcpy(&u, p, 2); return u.i16;
	case S_U32: memcpy(&u, p, 4); return u.u32;
	case S_I32: memcpy(&u, p, 4); return u.i32;
	case S_U64: memcpy(&u, p, 8); return (double)u.u64;
	case S_I64: memcpy(&u, p, 8); return (double)u.i64;
	case S_F16: memcpy(&u, p, 2); return half(u.u16);
	case S_F32: memcpy(&u, p, 4); return u.f;
	case S_F64: memcpy(&u, p, 8); return u.d;
	/* a radar's: how strong, without its phase */
	case S_CI16: memcpy(&u, p, 4); return sqrt((double)u.ci[0] * u.ci[0] + (double)u.ci[1] * u.ci[1]);
	case S_CF32: memcpy(&u, p, 8); return sqrt((double)u.cf[0] * u.cf[0] + (double)u.cf[1] * u.cf[1]);
	case S_CF64: memcpy(&u, p, 16); return sqrt(u.cd[0] * u.cd[0] + u.cd[1] * u.cd[1]);
	default: return NAN;
	}
}

/* A tag that libtiff does not know: how many values, and where. */
static uint32_t unknown_tag(TIFF *tif, uint32_t tag, const void **data)
{
	uint32_t n = 0;
	void *p = NULL;
	const TIFFField *f = TIFFFindField(tif, tag, TIFF_ANY);
	if (!f || !TIFFFieldPassCount(f) || TIFFFieldReadCount(f) != TIFF_VARIABLE2 || !TIFFGetField(tif, tag, &n, &p) || !p)
		return 0;
	*data = p;
	return n;
}

static uint32_t doubles(TIFF *tif, uint32_t tag, const double **data)
{
	const void *p;
	const uint32_t n = unknown_tag(tif, tag, &p);
	if (!n || TIFFFieldDataType(TIFFFindField(tif, tag, TIFF_ANY)) != TIFF_DOUBLE)
		return 0;
	*data = p;
	return n;
}

static uint32_t text(TIFF *tif, uint32_t tag, const char **data)
{
	const void *p;
	const uint32_t n = unknown_tag(tif, tag, &p);
	if (!n || TIFFFieldDataType(TIFFFindField(tif, tag, TIFF_ANY)) != TIFF_ASCII)
		return 0;
	*data = p;
	return n;
}

static void read_level(TIFF *tif, Level *l)
{
	memset(l, 0, sizeof(*l));
	TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &l->width);
	TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &l->height);
	TIFFGetFieldDefaulted(tif, TIFFTAG_BITSPERSAMPLE, &l->bits);
	TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLESPERPIXEL, &l->samples);
	TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLEFORMAT, &l->format);
	TIFFGetFieldDefaulted(tif, TIFFTAG_PLANARCONFIG, &l->planar);
	TIFFGetFieldDefaulted(tif, TIFFTAG_SUBFILETYPE, &l->subfile);
	if (!TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &l->photometric))
		l->photometric = PHOTOMETRIC_MINISBLACK;
	l->offset = TIFFCurrentDirOffset(tif);
}

static uint32_t longest(const Level *l) { return l->width > l->height ? l->width : l->height; }

/* The smallest size that has the detail wanted, and its mask if it has one. */
static void choose(TIFF *tif, Level *best, uint32_t want, uint64_t *mask)
{
	const Level first = *best;
	Level l;
	uint64_t masks[MAX_DIRECTORIES], subs[MAX_DIRECTORIES];
	uint32_t mw[MAX_DIRECTORIES], mh[MAX_DIRECTORIES];
	int i, nmasks = 0;
	uint16_t nsubs = 0;
	uint64_t *p = NULL;
	*mask = 0;
	/* some programs keep the smaller sizes under the first one */
	if (TIFFGetField(tif, TIFFTAG_SUBIFD, &nsubs, &p) && p)
	{
		nsubs = nsubs < MAX_DIRECTORIES ? nsubs : MAX_DIRECTORIES;
		memcpy(subs, p, nsubs * sizeof(*subs));
	}
	else
		nsubs = 0;
	for (i = 0; i < nsubs + MAX_DIRECTORIES; i++)
	{
		if (i < nsubs)
		{
			if (!TIFFSetSubDirectory(tif, subs[i]))
				continue;
		}
		else if (i == nsubs)
		{
			if (!TIFFSetDirectory(tif, 0))
				break;
			continue;
		}
		else if (!TIFFReadDirectory(tif))
			break;
		read_level(tif, &l);
		if (!l.width || !l.height)
			continue;
		if (l.subfile & FILETYPE_MASK)
		{
			masks[nmasks] = l.offset;
			mw[nmasks] = l.width;
			mh[nmasks] = l.height;
			if (++nmasks == MAX_DIRECTORIES)
				break;
			continue;
		}
		if ((i < nsubs || (l.subfile & FILETYPE_REDUCEDIMAGE)) && l.bits == first.bits && l.samples == first.samples && l.format == first.format &&
		    l.photometric == first.photometric && l.width < best->width && l.height <= best->height && longest(&l) >= want &&
		    fabs((double)l.width / l.height - (double)first.width / first.height) < 0.05 * first.width / first.height)
			*best = l;
	}
	for (i = 0; i < nmasks; i++)
		if (mw[i] == best->width && mh[i] == best->height)
			*mask = masks[i];
}

/* ------------------------------------------------------------------------- */
/* Reading                                                                   */
/* ------------------------------------------------------------------------- */

static int blocks(TIFF *tif, const Level *l, Blocks *b)
{
	memset(b, 0, sizeof(*b));
	b->tiled = TIFFIsTiled(tif) != 0;
	if (b->tiled)
	{
		TIFFGetField(tif, TIFFTAG_TILEWIDTH, &b->bw);
		TIFFGetField(tif, TIFFTAG_TILELENGTH, &b->bh);
		b->size = TIFFTileSize(tif);
	}
	else
	{
		b->bw = l->width;
		TIFFGetFieldDefaulted(tif, TIFFTAG_ROWSPERSTRIP, &b->bh);
		if (b->bh > l->height)
			b->bh = l->height;
		b->size = TIFFStripSize(tif);
	}
	if (!b->bw || !b->bh || b->size <= 0 || b->size > (tmsize_t)1 << 30)
		return 0;
	b->across = (l->width - 1) / b->bw + 1;
	b->down = (l->height - 1) / b->bh + 1;
	return (uint64_t)b->across * b->down <= 1u << 24;
}

static tmsize_t read_block(TIFF *tif, const Blocks *b, uint32_t index, void *buf)
{
	/* (one that is not there has no size) */
	if (index >= (b->tiled ? TIFFNumberOfTiles(tif) : TIFFNumberOfStrips(tif)) || !TIFFGetStrileByteCount(tif, index))
		return 0;
	return b->tiled ? TIFFReadEncodedTile(tif, index, buf, b->size) : TIFFReadEncodedStrip(tif, index, buf, b->size);
}

/* The mask of the file, one bit per pixel. */
static int read_mask(View *v, uint64_t offset)
{
	Level l;
	Blocks b;
	unsigned char *buf;
	uint32_t i;
	if (!TIFFSetSubDirectory(v->tif, offset))
		return 1;
	read_level(v->tif, &l);
	if (l.width != v->level.width || l.height != v->level.height || l.samples != 1 || (l.bits != 1 && l.bits != 8) || !blocks(v->tif, &l, &b))
		return 1;
	buf = malloc((size_t)b.size);
	v->mask = calloc(l.width, l.height);
	if (!buf || !v->mask)
	{
		free(buf);
		return 0;
	}
	for (i = 0; i < b.across * b.down; i++)
	{
		const uint32_t x0 = i % b.across * b.bw, y0 = i / b.across * b.bh;
		const size_t row = l.bits == 1 ? (b.bw + 7) / 8 : b.bw;
		const tmsize_t n = read_block(v->tif, &b, i, buf);
		uint32_t x, y;
		for (y = 0; y < b.bh && y0 + y < l.height && (tmsize_t)((y + 1) * row) <= n; y++)
			for (x = 0; x < b.bw && x0 + x < l.width; x++)
				v->mask[(size_t)(y0 + y) * l.width + x0 + x] = l.bits == 1 ? buf[y * row + x / 8] >> (7 - x % 8) & 1 : buf[y * row + x] != 0;
	}
	free(buf);
	return 1;
}

static int is_nodata(const View *v, double a)
{
	if (!(fabs(a) < 1e300))
		return 1;
	if (v->has_nodata && (a == v->nodata || (v->kind == S_F32 && (float)a == (float)v->nodata)))
		return 1;
	/* what elevations have where nothing was measured, said or not */
	return v->elevation && (a <= -32767 || a == -9999 || a >= 1e30);
}

/* A block of the picture; -1 while it is away. */
static tmsize_t read_part(View *v, uint32_t index, uint32_t piece, size_t row, unsigned int samples, unsigned char *to)
{
	const Blocks *b = &v->blocks;
	TiffPiece p;
	int good;
	if (!v->jpeg)
		return read_block(v->tif, b, index, to);
	switch (v->jpeg->take(v->jpeg->udta, piece, &p))
	{
	case PIECE_WAIT: return -1;
	case PIECE_LOST: return 0;
	default: break;
	}
	memset(to, 0, (size_t)b->size);
	good = tiff_jpeg_copy(&p, to, (size_t)b->size, row, samples);
	v->jpeg->drop(v->jpeg->udta);
	return good ? b->size : 0;
}

/* 1, a refusal as tiff_view() has them, or 2 while a block is away. */
static int read_values(View *v, TiffJpeg *jpeg)
{
	const Level *l = &v->level;
	const size_t bytes = l->bits / 8;
	const int apart = l->planar == PLANARCONFIG_SEPARATE && l->samples > 1;
	const unsigned int planes = apart ? v->nb + (v->alpha >= 0) : 1;
	Blocks b;
	unsigned char *plane[4];
	uint32_t i;
	unsigned int k;

	if (!v->buf)
	{
		uint16_t how = 0;
		if (!blocks(v->tif, l, &v->blocks))
			return -2;
		/* (what a tile holds for sure, whatever its samples) */
		if ((size_t)v->blocks.size / v->blocks.bw / v->blocks.bh < bytes * (apart ? 1 : l->samples))
			return -2;
		v->buf = malloc((size_t)v->blocks.size * planes);
		v->sum = calloc((size_t)v->w * v->h * v->nb, sizeof(float));
		v->weight = calloc((size_t)v->w * v->h, sizeof(float));
		if (!v->buf || !v->sum || !v->weight)
			return -1;
		v->there = v->blocks.size;
		TIFFGetField(v->tif, TIFFTAG_COMPRESSION, &how);
		if (how == COMPRESSION_JPEG)
		{
			int which[4] = {0, 0, 0, 0};
			for (k = 0; k < planes && apart; k++)
				which[k] = k < v->nb ? v->band[k] : v->alpha;
			v->jpeg = jpeg;
			tiff_jpeg_begin(jpeg, v->tif, which, planes, v->blocks.across * v->blocks.down);
		}
	}
	b = v->blocks;
	for (k = 0; k < planes; k++)
		plane[k] = v->buf + (size_t)b.size * k;
	for (i = v->block; i < b.across * b.down; i++)
	{
		const uint32_t x0 = i % b.across * b.bw, y0 = i / b.across * b.bh;
		const size_t pixel = apart ? bytes : bytes * l->samples, row = pixel * b.bw;
		const unsigned char *buf = v->buf;
		tmsize_t n;
		uint32_t x, y;
		for (k = v->part; k < planes && v->there > 0; k++)
		{
			const int s = apart ? (k < v->nb ? v->band[k] : v->alpha) : 0;
			const tmsize_t m = read_part(v, i + (uint32_t)s * b.across * b.down, i * planes + k, row, apart ? 1 : l->samples, plane[k]);
			if (m < 0 && v->jpeg)
			{
				v->block = i;
				v->part = k;
				return 2;
			}
			v->there = m < v->there ? m : v->there;
		}
		n = v->there;
		v->there = b.size;
		v->part = 0;
		if (n <= 0)
			continue;
		v->good++;
		for (y = 0; y < b.bh && y0 + y < l->height && (tmsize_t)((y + 1) * row) <= n; y++)
			for (x = 0; x < b.bw && x0 + x < l->width; x++)
			{
				const unsigned char *p = buf + y * row + x * pixel;
				const size_t at = (size_t)((y0 + y) / v->step) * v->w + (x0 + x) / v->step;
				double a[3], w = 1;
				int none = 0;
				if (v->mask && !v->mask[(size_t)(y0 + y) * l->width + x0 + x])
					continue;
				for (k = 0; k < v->nb; k++)
				{
					a[k] = sample(apart ? plane[k] + (size_t)(p - buf) : p + (size_t)v->band[k] * bytes, v->kind);
					none += is_nodata(v, a[k]);
				}
				/* (a color may have a zero that is also the value for nothing) */
				if (none == (int)v->nb || (none && v->nb == 1))
					continue;
				if (v->alpha >= 0)
				{
					const double top = v->kind == S_U8 ? 255 : v->kind == S_U16 ? 65535 : 1;
					w = sample(apart ? plane[v->nb] + (size_t)(p - buf) : p + (size_t)v->alpha * bytes, v->kind) / top;
					if (!(w > 0))
						continue;
					w = w > 1 ? 1 : w;
				}
				if (v->map[0])
				{
					const unsigned int c = (unsigned int)a[0];
					for (k = 0; k < 3; k++)
						a[k] = v->map[k][c] / 257.0;
					for (k = 0; k < 3; k++)
						v->sum[at * 3 + k] += (float)(a[k] * w);
				}
				else
					for (k = 0; k < v->nb; k++)
						if (fabs(a[k]) < 1e30)
							v->sum[at * v->nb + k] += (float)(a[k] * w);
				v->weight[at] += (float)w;
			}
	}
	if (!v->good)
		return -2;
	for (i = 0; i < v->w * v->h; i++)
		if (v->weight[i] > 0)
			for (k = 0; k < v->nb; k++)
				v->sum[(size_t)i * v->nb + k] /= v->weight[i];
	return 1;
}

/* ------------------------------------------------------------------------- */
/* Colours                                                                   */
/* ------------------------------------------------------------------------- */

static int by_value(const void *a, const void *b)
{
	const float x = *(const float *)a, y = *(const float *)b;
	return x < y ? -1 : x > y;
}

/* Two values that leave out a part of the others at each end; band -1 is all. */
static int range(const View *v, int band, double part, double *lo, double *hi)
{
	const size_t n = (size_t)v->w * v->h, step = n / 200000 + 1;
	float *s = malloc((n / step + 1) * v->nb * sizeof(float));
	size_t i, m = 0;
	unsigned int k;
	if (!s)
		return 0;
	for (i = 0; i < n; i += step)
		if (v->weight[i] > 0)
			for (k = 0; k < v->nb; k++)
				if (band < 0 || (int)k == band)
					s[m++] = v->sum[i * v->nb + k];
	*lo = 0;
	*hi = 1;
	if (m)
	{
		qsort(s, m, sizeof(float), by_value);
		*lo = s[(size_t)((double)(m - 1) * part)];
		*hi = s[(size_t)((double)(m - 1) * (1 - part) + 0.5)];
		if (!(*hi > *lo))
		{
			*lo = s[0];
			*hi = s[m - 1];
		}
	}
	free(s);
	return 1;
}

static unsigned char byte(double v) { return (unsigned char)(v <= 0 ? 0 : v >= 1 ? 255 : v * 255 + 0.5); }

typedef struct { double at; unsigned char c[3]; } Stop;

static void along(const Stop *s, int n, double t, double *out)
{
	int i, k;
	for (i = 0; i < n - 2 && t > s[i + 1].at; i++)
		;
	t = (t - s[i].at) / (s[i + 1].at - s[i].at);
	t = t < 0 ? 0 : t > 1 ? 1 : t;
	for (k = 0; k < 3; k++)
		out[k] = (s[i].c[k] + (s[i + 1].c[k] - s[i].c[k]) * t) / 255;
}

/* A step between neighbours, across the place at x, y; 0 where data lack. */
static double slope(const View *v, unsigned int x, unsigned int y, int down)
{
	const size_t at = (size_t)y * v->w + x, by = down ? v->w : 1;
	const unsigned int p = down ? y : x, most = down ? v->h : v->w;
	const int a = p > 0 && v->weight[at - by] > 0, b = p + 1 < most && v->weight[at + by] > 0;
	const double c = v->sum[at];
	if (!a && !b)
		return 0;
	return ((b ? v->sum[at + by] : c) - (a ? v->sum[at - by] : c)) / (a + b);
}

static void relief(const View *v, double lo, double hi, double narrow, unsigned char *rgb)
{
	static const Stop land[] = {{0, {116, 160, 112}}, {0.18, {168, 192, 130}}, {0.38, {222, 209, 153}}, {0.58, {198, 160, 116}}, {0.78, {164, 130, 108}}, {0.92, {208, 202, 198}}, {1, {250, 250, 250}}};
	static const Stop sea[] = {{0, {28, 62, 120}}, {0.5, {72, 128, 184}}, {0.9, {150, 198, 224}}, {1, {196, 224, 236}}};
	const int wet = lo < -20;
	double mean = 0, flat = 0;
	unsigned int x, y;
	size_t n = 0, zeros = 0;
	int k;
	for (y = 0; y < v->h; y++)
		for (x = 0; x < v->w; x++)
			if (v->weight[(size_t)y * v->w + x] > 0)
			{
				const double a = slope(v, x, y, 0) * narrow, b = slope(v, x, y, 1);
				mean += sqrt(a * a + b * b);
				zeros += v->sum[(size_t)y * v->w + x] == 0;
				n++;
			}
	mean = n ? mean / (double)n : 1;
	flat = 0.5 / (mean > 0 ? mean : 1);     /* the slopes of any place look about the same */
	for (y = 0; y < v->h; y++)
		for (x = 0; x < v->w; x++)
		{
			const size_t at = (size_t)y * v->w + x;
			const double z = v->sum[at];
			double c[3], a, b, light;
			if (!(v->weight[at] > 0))
				continue;
			if ((wet && z <= 0) || (!wet && z == 0 && zeros > n / 50))
				along(sea, 4, wet ? 1 - z / lo : 0.9, c);
			else
			{
				const double from = wet || lo < 0 ? 0 : lo;
				along(land, 7, hi > from ? (z - from) / (hi - from) : 0, c);
			}
			a = slope(v, x, y, 0) * narrow * flat;
			b = slope(v, x, y, 1) * flat;
			/* the light is high in the north-west */
			light = (0.5 * a + 0.5 * b + 0.7071) / sqrt(1 + a * a + b * b);
			light = 0.28 + 0.72 * (light > 0 ? light : 0) / 0.7071;
			for (k = 0; k < 3; k++)
				rgb[at * 3 + (size_t)k] = byte(c[k] * light);
		}
}

/* How much neighbours differ, next to the range of all: little for a ground. */
static double roughness(const View *v, double lo, double hi)
{
	double s = 0;
	size_t n = 0;
	unsigned int x, y;
	for (y = 0; y < v->h; y++)
		for (x = 1; x < v->w; x++)
		{
			const size_t at = (size_t)y * v->w + x;
			if (v->weight[at] > 0 && v->weight[at - 1] > 0)
			{
				s += fabs(v->sum[at] - v->sum[at - 1]);
				n++;
			}
		}
	return n && hi > lo ? s / (double)n / (hi - lo) : 1;
}

static int colour(View *v, unsigned char *rgb, double narrow)
{
	static const Stop scale[] = {{0, {68, 1, 84}}, {0.25, {59, 82, 139}}, {0.5, {33, 145, 140}}, {0.75, {94, 201, 98}}, {1, {253, 231, 37}}};
	const size_t n = (size_t)v->w * v->h;
	const int real = v->kind >= S_F16 && v->kind <= S_F64;
	int plain = v->map[0] || v->kind == S_U8;
	double lo[3] = {0, 0, 0}, hi[3] = {255, 255, 255};
	size_t i;
	unsigned int k;
	memset(rgb, 240, n * 3);
	/* (classes numbered from 0, without the colours they should have) */
	if (plain && v->nb == 1 && v->geo)
	{
		if (!range(v, -1, 0, &lo[0], &hi[0]))
			return 0;
		plain = hi[0] >= 64;
		if (plain)
		{
			lo[0] = 0;
			hi[0] = 255;
		}
	}
	if (!plain)
	{
		/* bands of the same light share a range; otherwise each has its own */
		const int same = v->nb == 1 || v->level.photometric == PHOTOMETRIC_RGB;
		for (k = 0; k < v->nb; k++)
			if (same && k)
			{
				lo[k] = lo[0];
				hi[k] = hi[0];
			}
			else if (!range(v, same ? -1 : (int)k, v->geo ? (v->nb == 1 ? 0.005 : 0.02) : 0.001, &lo[k], &hi[k]))
				return 0;
		if (v->nb == 1 && v->geo && v->elevation && hi[0] - lo[0] >= 5 && roughness(v, lo[0], hi[0]) < 0.06)
		{
			relief(v, lo[0], hi[0], narrow, rgb);
			return 1;
		}
		/* (what goes from 0 to 1 already has its range) */
		if (!v->geo && real && lo[0] >= 0 && hi[0] <= 1 && hi[0] > 0.3)
			for (k = 0; k < v->nb; k++)
			{
				lo[k] = 0;
				hi[k] = 1;
			}
	}
	for (i = 0; i < n; i++)
	{
		double c[3];
		if (!(v->weight[i] > 0))
			continue;
		for (k = 0; k < v->nb; k++)
			c[k] = hi[k] > lo[k] ? (v->sum[i * v->nb + k] - lo[k]) / (hi[k] - lo[k]) : 0.5;
		if (v->nb == 1 && v->level.photometric == PHOTOMETRIC_MINISWHITE)
			c[0] = 1 - c[0];
		if (v->nb == 1 && v->geo && real)
			along(scale, 5, c[0], c);
		else if (v->nb == 1)
			c[1] = c[2] = c[0];
		for (k = 0; k < 3; k++)
			rgb[i * 3 + k] = byte(c[k]);
	}
	return 1;
}

/* ------------------------------------------------------------------------- */
/* Which bands, and where                                                    */
/* ------------------------------------------------------------------------- */

static int same_word(const char *s, size_t n, const char *w)
{
	size_t i;
	for (i = 0; i < n && w[i]; i++)
		if ((s[i] >= 'A' && s[i] <= 'Z' ? s[i] + 32 : s[i]) != w[i])
			return 0;
	return i == n && !w[i];
}

/* Bands of a satellite may be named: by their colour, or by the numbers that
 * Sentinel-2 and Landsat 8 and 9 have for them. */
static void named_bands(View *v)
{
	static const char *const names[3][5] = {{"red", "b4", "b04", "sr_b4", "band 4"}, {"green", "b3", "b03", "sr_b3", "band 3"}, {"blue", "b2", "b02", "sr_b2", "band 2"}};
	const char *s;
	uint32_t n = text(v->tif, TAG_GDAL_METADATA, &s), i;
	int found[3] = {-1, -1, -1}, k, j;
	for (i = 0; i + 10 < n; i++)
	{
		uint32_t a, b;
		unsigned long at = 0;
		if (memcmp(s + i, "sample=\"", 8) != 0)
			continue;
		for (a = i + 8; a < n && s[a] >= '0' && s[a] <= '9' && at < 100000; a++)
			at = at * 10 + (unsigned long)(s[a] - '0');
		for (; a < n && s[a] != '>'; a++)
			;
		for (b = ++a; b < n && s[b] != '<'; b++)
			;
		if (b >= n || at >= v->level.samples)
			continue;
		for (k = 0; k < 3; k++)
			for (j = 0; j < 5; j++)
				if (found[k] < 0 && same_word(s + a, b - a, names[k][j]))
					found[k] = (int)at;
	}
	if (found[0] >= 0 && found[1] >= 0 && found[2] >= 0)
		for (k = 0; k < 3; k++)
			v->band[k] = found[k];
}

static void no_data(View *v)
{
	const char *s;
	char copy[64];
	const uint32_t n = text(v->tif, TAG_GDAL_NODATA, &s);
	char *end;
	if (!n)
		return;
	memset(copy, 0, sizeof(copy));
	memcpy(copy, s, n < sizeof(copy) - 1 ? n : sizeof(copy) - 1);
	v->nodata = strtod(copy, &end);
	v->has_nodata = end != copy;
}

/* Colours, once everything was read; closes the view if it does not wait. */
static int finish(View *v, TiffJpeg *jpeg, TiffView *out)
{
	int res = read_values(v, jpeg);
	TIFF *tif = v->tif;
	if (res == 2)
		return 2;
	if (res == 1)
	{
		out->rgb = malloc((size_t)v->w * v->h * 3);
		if (!out->rgb || !colour(v, out->rgb, v->narrow))
		{
			free(out->rgb);
			out->rgb = NULL;
			res = -1;
		}
	}
	if (res == 1)
	{
		out->width = v->w;
		out->height = v->h;
		if (v->flip)
		{
			unsigned int y;
			size_t i;
			for (y = 0; y < v->h / 2; y++)
				for (i = 0; i < (size_t)v->w * 3; i++)
				{
					unsigned char *a = out->rgb + (size_t)y * v->w * 3 + i, *b = out->rgb + (size_t)(v->h - 1 - y) * v->w * 3 + i, t = *a;
					*a = *b;
					*b = t;
				}
		}
	}
	tiff_view_stop(out);
	TIFFSetDirectory(tif, 0);
	return res;
}

void tiff_view_stop(TiffView *out)
{
	View *v = out->begun;
	if (!v)
		return;
	free(v->mask);
	free(v->buf);
	free(v->sum);
	free(v->weight);
	free(v);
	out->begun = NULL;
}

int tiff_view(TIFF *tif, TiffJpeg *jpeg, TiffView *out)
{
	View v;
	Level first;
	const double *scale = NULL, *tie = NULL, *matrix = NULL;
	const void *keys = NULL;
	uint32_t nscale, ntie, nmatrix, nkeys, want;
	uint64_t mask = 0;
	uint16_t nextra = 0, *extra = NULL, how = 0;
	double narrow = 1;
	int flip = 0, usual, k;
	char why[1024];

	if (out->begun)
		return finish(out->begun, jpeg, out);
	memset(out, 0, sizeof(*out));
	memset(&v, 0, sizeof(v));
	v.tif = tif;
	read_level(tif, &first);
	if (!first.width || !first.height)
		return -2;
	nscale = doubles(tif, TAG_PIXEL_SCALE, &scale);
	ntie = doubles(tif, TAG_TIE_POINTS, &tie);
	nmatrix = doubles(tif, TAG_TRANSFORMATION, &matrix);
	nkeys = unknown_tag(tif, TAG_GEO_KEYS, &keys);
	v.geo = nscale >= 2 || nmatrix >= 16 || nkeys >= 4;
	usual = TIFFRGBAImageOK(tif, why);
	/* (which comes in one piece, whatever its strips) */
	if (TIFFGetField(tif, TIFFTAG_COMPRESSION, &how) && how == COMPRESSION_OJPEG)
		return 0;
	if (usual && !v.geo && (uint64_t)first.width * first.height <= LARGE)
		return 0;
	/* what only libtiff turns into colours */
	v.level = first;
	v.kind = kind_of(&first);
	switch (first.photometric)
	{
	case PHOTOMETRIC_MINISBLACK:
	case PHOTOMETRIC_MINISWHITE:
	case PHOTOMETRIC_RGB: break;
	case PHOTOMETRIC_PALETTE:
		if (v.kind != S_U8 || first.samples != 1)
			return usual ? 0 : -2;
		break;
	case PHOTOMETRIC_YCBCR:
	{
		uint16_t how = 0;
		TIFFGetField(tif, TIFFTAG_COMPRESSION, &how);
		if (how != COMPRESSION_JPEG || v.kind != S_U8 || first.samples < 3)
			return usual ? 0 : -2;
		break;
	}
	default: return usual ? 0 : -2;
	}
	if (v.kind == S_NONE)
		return usual ? 0 : -2;

	if (nscale >= 2)
		flip = scale[1] < 0;
	else if (nmatrix >= 16)
		flip = matrix[5] > 0;
	/* degrees of longitude are shorter away from the equator */
	if (nkeys >= 4 && ntie >= 6 && nscale >= 2)
	{
		const uint16_t *g = keys;
		uint32_t i;
		for (i = 4; i + 3 < nkeys; i += 4)
			if (g[i] == 1024 && g[i + 1] == 0 && g[i + 3] == 2)
			{
				const double lat = (tie[4] - scale[1] * (first.height / 2.0 - tie[1])) * 3.14159265358979 / 180, c = cos(lat);
				narrow = c > 0.05 && c <= 1 ? 1 / c : 1;
			}
	}

	v.nb = first.photometric == PHOTOMETRIC_PALETTE || first.samples >= 3 ? 3 : 1;
	v.alpha = -1;
	for (k = 0; k < 3; k++)
		v.band[k] = first.photometric == PHOTOMETRIC_PALETTE ? 0 : k;
	if (first.photometric != PHOTOMETRIC_PALETTE && TIFFGetFieldDefaulted(tif, TIFFTAG_EXTRASAMPLES, &nextra, &extra))
		for (k = 0; k < nextra; k++)
			if (extra[k] == EXTRASAMPLE_ASSOCALPHA || extra[k] == EXTRASAMPLE_UNASSALPHA)
			{
				const int at = first.samples - nextra + k;
				/* (three bands of which one is an alpha are one band) */
				if (at >= (int)v.nb)
					v.alpha = at;
				else if (at > 0)
				{
					v.nb = 1;
					v.alpha = at;
				}
				break;
			}
	if (v.nb == 3 && first.photometric == PHOTOMETRIC_MINISBLACK)
		named_bands(&v);
	no_data(&v);
	v.elevation = v.nb == 1 && (v.kind == S_I16 || v.kind == S_I32 || (v.kind >= S_F16 && v.kind <= S_F64));

	want = longest(&first) < SIDE ? longest(&first) : SIDE;
	choose(tif, &v.level, want, &mask);
	if (mask && !read_mask(&v, mask))
	{
		free(v.mask);
		TIFFSetDirectory(tif, 0);
		return -1;
	}
	if (!TIFFSetSubDirectory(tif, v.level.offset))
	{
		free(v.mask);
		return -2;
	}
	if (v.level.photometric == PHOTOMETRIC_YCBCR)
		TIFFSetField(tif, TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB);
	if (v.level.photometric == PHOTOMETRIC_PALETTE)
	{
		uint16_t *r, *g, *b;
		if (!TIFFGetField(tif, TIFFTAG_COLORMAP, &r, &g, &b))
		{
			free(v.mask);
			TIFFSetDirectory(tif, 0);
			return -2;
		}
		v.map[0] = r;
		v.map[1] = g;
		v.map[2] = b;
	}
	v.step = v.geo ? (longest(&v.level) - 1) / SIDE + 1 : (uint64_t)v.level.width * v.level.height > LARGE ? (longest(&v.level) - 1) / 8192 + 1 : 1;
	v.w = (v.level.width - 1) / v.step + 1;
	v.h = (v.level.height - 1) / v.step + 1;
	v.narrow = narrow;
	v.flip = flip;
	out->begun = (uint64_t)v.w * v.h > LARGE ? NULL : malloc(sizeof(v));
	if (!out->begun)
	{
		free(v.mask);
		TIFFSetDirectory(tif, 0);
		return -1;
	}
	memcpy(out->begun, &v, sizeof(v));
	return finish(out->begun, jpeg, out);
}
