/*
 *			GPAC - Multimedia Framework C SDK
 *
 *  This file is part of GPAC / TIFF image decoder filter
 *  based on libtiff (http://www.libtiff.org/)
 *
 */

#include <gpac/filters.h>
#include <stdlib.h>
#include <string.h>
#include "tiff_mem_io.h"
#include "tiff_view.h"
#include "tiff_jpeg.h"
#include "tile_pipe.h"

typedef enum
{
	STEP_VIEW,   /* tiff_view() draws it, or says that it does not */
	STEP_PIECES, /* its strips or tiles in JPEG are away */
	STEP_OLD     /* its old-style JPEG is */
} Step;

typedef struct
{
	GF_FilterPid *ipid, *opid;

	Bool is_playing;
	u32 src_timescale;
	u32 codec_id;
	u32 ofmt;

	/* the picture that is being read */
	TIFF *tif;
	TiffMemHandle handle;
	TiffView view;
	Step step;
	u32 taken, good;

	TilePipe *pipe;    /* to the JPEG decoder and back */
	TiffJpeg jpeg;
	u32 base;          /* pieces of the pictures before */
} GF_TIFFDecCtx;

static void tiffdec_send(void *udta);

static GF_Err tiffdec_configure_pid(GF_Filter *filter, GF_FilterPid *pid, Bool is_remove)
{
	const GF_PropertyValue *prop;
	GF_TIFFDecCtx *ctx = (GF_TIFFDecCtx *)gf_filter_get_udta(filter);

	if (tile_pipe_configure(ctx->pipe, pid, is_remove))
		return GF_OK;
	if (is_remove)
	{
		if (pid != ctx->ipid)
			return GF_OK;
		if (ctx->opid)
		{
			gf_filter_pid_remove(ctx->opid);
			ctx->opid = NULL;
		}
		ctx->ipid = NULL;
		return GF_OK;
	}
	if (!gf_filter_pid_check_caps(pid))
		return GF_NOT_SUPPORTED;

	prop = gf_filter_pid_get_property(pid, GF_PROP_PID_CODECID);
	if (!prop)
		return GF_NOT_SUPPORTED;
	if (ctx->ipid && ctx->ipid != pid)
		return GF_REQUIRES_NEW_INSTANCE;
	ctx->ipid = pid;

	if (!ctx->opid)
	{
		ctx->opid = gf_filter_pid_new(filter);
	}

	// copy properties at init or reconfig
	gf_filter_pid_copy_properties(ctx->opid, ctx->ipid);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CODECID, &PROP_UINT(GF_CODECID_RAW));

	if (!ctx->ofmt)
	{
		ctx->ofmt = GF_PIXEL_RGB;
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_PIXFMT, &PROP_UINT(GF_PIXEL_RGB));
	}
	else
	{
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_PIXFMT, &PROP_UINT(ctx->ofmt));
	}

	if (!ctx->pipe)
	{
		GF_Err e;
		ctx->pipe = tile_pipe_new(filter, "tiffpieces", tiffdec_send, ctx, &e);
		return e;
	}
	return GF_OK;
}

static GF_Err tiffdec_reconfigure_output(GF_Filter *filter, GF_FilterPid *pid)
{
	const GF_PropertyValue *p;
	GF_TIFFDecCtx *ctx = gf_filter_get_udta(filter);
	if (ctx->opid != pid)
		return GF_BAD_PARAM;

	p = gf_filter_pid_caps_query(pid, GF_PROP_PID_PIXFMT);
	if (p)
		ctx->ofmt = p->value.uint;
	return GF_OK;
}

/* ---- the pieces in JPEG, which another filter decodes ---- */

static void tiffdec_wake(void *udta)
{
	tile_pipe_wake(((GF_TIFFDecCtx *)udta)->pipe);
}

static void tiffdec_send(void *udta)
{
	GF_TIFFDecCtx *ctx = (GF_TIFFDecCtx *)udta;
	TiffJpeg *j = &ctx->jpeg;
	Bool room = GF_TRUE;

	if (!j->count || j->next >= j->count)
		return;
	while (room && j->next < j->count)
	{
		size_t size = 0;
		u8 *piece = tiff_jpeg_next(j, &size);
		if (piece)
			room = tile_pipe_send(ctx->pipe, GF_CODECID_JPEG, 0, 0, ctx->base + j->next, piece, (u32)size);
		free(piece);
	}
	if (j->next == j->count)
		tile_pipe_end(ctx->pipe);
}

static PieceState tiffdec_take(void *udta, uint32_t n, TiffPiece *p)
{
	GF_TIFFDecCtx *ctx = (GF_TIFFDecCtx *)udta;
	TilePixels t;
	/* (the ones that are not in the file were not sent) */
	if (n >= ctx->jpeg.next)
		return PIECE_WAIT;
	switch (tile_pipe_take(ctx->pipe, ctx->base + n + 1, &t))
	{
	case TILE_WAIT:
		return PIECE_WAIT;
	case TILE_LOST:
		return PIECE_LOST;
	case TILE_HERE:
		break;
	}
	p->px = t.data;
	p->w = t.width;
	p->h = t.height;
	p->stride = t.stride;
	p->comps = t.pixfmt == GF_PIXEL_GREYSCALE ? 1 : t.pixfmt == GF_PIXEL_RGB ? 3 : 4;
	return PIECE_HERE;
}

static void tiffdec_drop(void *udta)
{
	tile_pipe_drop(((GF_TIFFDecCtx *)udta)->pipe);
}

/* ---- the picture ---- */

static void tiffdec_close(GF_TIFFDecCtx *ctx)
{
	if (ctx->jpeg.count)
	{
		if (ctx->jpeg.next < ctx->jpeg.count)
			tile_pipe_end(ctx->pipe);
		ctx->base += ctx->jpeg.count;
	}
	tiff_jpeg_end(&ctx->jpeg);
	tiff_view_stop(&ctx->view);
	if (ctx->tif)
		TIFFClose(ctx->tif);
	ctx->tif = NULL;
	ctx->step = STEP_VIEW;
	ctx->taken = ctx->good = 0;
}

static GF_Err tiffdec_refuse(GF_TIFFDecCtx *ctx, GF_Err e, const char *why)
{
	GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[TIFF] %s\n", why));
	tiffdec_close(ctx);
	gf_filter_pid_drop_packet(ctx->ipid);
	gf_filter_pid_set_eos(ctx->opid);
	return e;
}

/* An output packet for the picture, with the properties that go with it. */
static GF_FilterPacket *tiffdec_output(GF_TIFFDecCtx *ctx, GF_FilterPacket *pck, u32 width, u32 height, u32 *bpp, u8 **output)
{
	GF_FilterPacket *dst;
	*bpp = ctx->ofmt == GF_PIXEL_RGB ? 3 : 4;
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_PIXFMT, &PROP_UINT(*bpp == 3 ? GF_PIXEL_RGB : GF_PIXEL_RGBA));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_WIDTH, &PROP_UINT(width));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_HEIGHT, &PROP_UINT(height));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STRIDE, &PROP_UINT(width * *bpp));
	dst = gf_filter_pck_new_alloc(ctx->opid, width * height * *bpp, output);
	if (dst)
	{
		gf_filter_pck_merge_properties(pck, dst);
		gf_filter_pck_set_dependency_flags(dst, 0);
	}
	return dst;
}

/* An old-style JPEG: one piece has the whole picture. */
static void tiffdec_place(TIFF *tif, const TiffPiece *p, u8 *out, u32 width, u32 height, u32 bpp)
{
	uint16_t turn = ORIENTATION_TOPLEFT;
	TIFFYCbCrToRGB *colours = p->comps == 3 ? tiff_jpeg_colours(tif) : NULL;
	u32 x, y;
	Bool right, below;
	TIFFGetFieldDefaulted(tif, TIFFTAG_ORIENTATION, &turn);
	right = turn == ORIENTATION_TOPRIGHT || turn == ORIENTATION_BOTRIGHT || turn == ORIENTATION_RIGHTTOP || turn == ORIENTATION_RIGHTBOT;
	below = turn == ORIENTATION_BOTRIGHT || turn == ORIENTATION_BOTLEFT || turn == ORIENTATION_RIGHTBOT || turn == ORIENTATION_LEFTBOT;
	memset(out, 0, (size_t)width * height * bpp);
	for (y = 0; y < height; y++)
		for (x = 0; x < width; x++, out += bpp)
		{
			const u32 sx = right ? width - 1 - x : x, sy = below ? height - 1 - y : y;
			if (bpp == 4)
				out[3] = 255;
			if (sx < p->w && sy < p->h)
			{
				const u8 *from = p->px + (size_t)sy * p->stride + (size_t)sx * p->comps;
				out[0] = from[0];
				out[1] = from[p->comps == 1 ? 0 : 1];
				out[2] = from[p->comps == 1 ? 0 : 2];
				if (colours)
				{
					uint32_t r, g, b;
					TIFFYCbCrtoRGB(colours, out[0], out[1], out[2], &r, &g, &b);
					out[0] = (u8)r;
					out[1] = (u8)g;
					out[2] = (u8)b;
				}
			}
		}
	free(colours);
}

static GF_Err tiffdec_process(GF_Filter *filter)
{
	GF_FilterPacket *pck, *dst_pck;
	u8 *data, *output;
	u32 size, width = 0, height = 0, bpp, i;
	uint32_t *rgba;
	uint16_t how = 0;
	int drawn;
	TiffPiece piece;
	GF_TIFFDecCtx *ctx = (GF_TIFFDecCtx *)gf_filter_get_udta(filter);

	if (!ctx->ipid)
		return GF_OK;
	pck = gf_filter_pid_get_packet(ctx->ipid);
	if (!pck)
	{
		if (gf_filter_pid_is_eos(ctx->ipid))
		{
			gf_filter_pid_set_eos(ctx->opid);
			return GF_EOS;
		}
		return GF_OK;
	}
	data = (u8 *)gf_filter_pck_get_data(pck, &size);
	if (!data)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		return GF_IO_ERR;
	}

	if (!ctx->tif)
	{
		ctx->tif = tiffmem_open(&ctx->handle, data, size);
		if (!ctx->tif)
			return tiffdec_refuse(ctx, GF_NON_COMPLIANT_BITSTREAM, "TIFFClientOpen failed");
		ctx->handle.jpeg = &ctx->jpeg;
		ctx->jpeg.file = data;
		ctx->jpeg.size = size;
	}

	/* maps, elevations, measures and very large pictures; the others go on below */
	if (ctx->step == STEP_VIEW)
	{
		drawn = tiff_view(ctx->tif, &ctx->jpeg, &ctx->view);
		if (drawn == 2)
			return GF_OK;
		if (drawn < 0)
			return tiffdec_refuse(ctx, drawn == -1 ? GF_OUT_OF_MEM : GF_NON_COMPLIANT_BITSTREAM,
			                      drawn == -1 ? "not enough memory for this picture" : "damaged picture, or of a kind that is not read");
		if (drawn)
		{
			u8 *rgb = ctx->view.rgb;
			width = ctx->view.width;
			height = ctx->view.height;
			dst_pck = tiffdec_output(ctx, pck, width, height, &bpp, &output);
			if (dst_pck && bpp == 3)
				memcpy(output, rgb, (size_t)width * height * 3);
			else if (dst_pck)
				for (i = 0; i < width * height; i++)
				{
					memcpy(output + (size_t)i * 4, rgb + (size_t)i * 3, 3);
					output[(size_t)i * 4 + 3] = 255;
				}
			free(rgb);
			goto done;
		}
	}

	TIFFGetField(ctx->tif, TIFFTAG_IMAGEWIDTH, &width);
	TIFFGetField(ctx->tif, TIFFTAG_IMAGELENGTH, &height);
	TIFFGetField(ctx->tif, TIFFTAG_COMPRESSION, &how);
	/* (four bytes a pixel, which must fit in 32 bits) */
	if (!width || !height || (u64)width * height > 1u << 28)
		return tiffdec_refuse(ctx, GF_NON_COMPLIANT_BITSTREAM, "invalid image dimensions");

	if (ctx->step == STEP_VIEW && how == COMPRESSION_JPEG)
	{
		ctx->step = STEP_PIECES;
		if (!tiff_jpeg_begin_all(&ctx->jpeg, ctx->tif))
			return tiffdec_refuse(ctx, GF_OUT_OF_MEM, "not enough memory for this picture");
	}
	else if (ctx->step == STEP_VIEW && how == COMPRESSION_OJPEG)
	{
		ctx->step = STEP_OLD;
		if (!tiff_jpeg_begin_old(&ctx->jpeg, ctx->tif))
			return tiffdec_refuse(ctx, GF_NON_COMPLIANT_BITSTREAM, "damaged old-style JPEG, or of a kind that is not read");
	}

	if (ctx->step == STEP_OLD)
	{
		const PieceState state = tiffdec_take(ctx, 0, &piece);
		if (state == PIECE_WAIT)
			return GF_OK;
		if (state == PIECE_LOST)
			return tiffdec_refuse(ctx, GF_NON_COMPLIANT_BITSTREAM, "the JPEG data were not decoded");
		dst_pck = tiffdec_output(ctx, pck, width, height, &bpp, &output);
		if (dst_pck)
			tiffdec_place(ctx->tif, &piece, output, width, height, bpp);
		tile_pipe_drop(ctx->pipe);
		goto done;
	}

	if (ctx->step == STEP_PIECES)
	{
		for (; ctx->taken < ctx->jpeg.count; ctx->taken++)
		{
			const PieceState state = tiffdec_take(ctx, ctx->taken, &piece);
			if (state == PIECE_WAIT)
				return GF_OK;
			if (state == PIECE_LOST)
				continue;
			ctx->good++;
			drawn = tiff_jpeg_keep(&ctx->jpeg, ctx->taken, &piece);
			tile_pipe_drop(ctx->pipe);
			if (!drawn)
				return tiffdec_refuse(ctx, GF_OUT_OF_MEM, "not enough memory for this picture");
		}
		if (!ctx->good)
			return tiffdec_refuse(ctx, GF_NON_COMPLIANT_BITSTREAM, "the JPEG data were not decoded");
	}

	/* TIFFReadRGBAImageOriented only ever produces a packed R,G,B,A (little-endian uint32)
	 * raster - decode into a temporary RGBA buffer, then narrow to RGB if that is what
	 * was negotiated with the downstream filter (e.g. plain "out=rgb" with no encoder) */
	rgba = (uint32_t *)gf_malloc(sizeof(uint32_t) * width * height);
	if (!rgba)
		return tiffdec_refuse(ctx, GF_OUT_OF_MEM, "not enough memory for this picture");
	if (!TIFFReadRGBAImageOriented(ctx->tif, width, height, rgba, ORIENTATION_TOPLEFT, 0))
	{
		gf_free(rgba);
		return tiffdec_refuse(ctx, GF_NON_COMPLIANT_BITSTREAM, "TIFFReadRGBAImageOriented failed");
	}
	tiffdec_close(ctx);
	dst_pck = tiffdec_output(ctx, pck, width, height, &bpp, &output);
	if (dst_pck && bpp == 4)
		memcpy(output, rgba, (size_t)width * height * 4);
	else if (dst_pck)
		for (i = 0; i < width * height; i++)
			memcpy(output + (size_t)i * 3, (const u8 *)rgba + (size_t)i * 4, 3);
	gf_free(rgba);

done:
	tiffdec_close(ctx);
	gf_filter_pid_drop_packet(ctx->ipid);
	if (!dst_pck)
		return GF_OUT_OF_MEM;
	gf_filter_pck_send(dst_pck);
	return GF_OK;
}

static GF_Err tiffdec_initialize(GF_Filter *filter)
{
	GF_TIFFDecCtx *ctx = (GF_TIFFDecCtx *)gf_filter_get_udta(filter);
	ctx->jpeg.udta = ctx;
	ctx->jpeg.wake = tiffdec_wake;
	ctx->jpeg.take = tiffdec_take;
	ctx->jpeg.drop = tiffdec_drop;
	tile_pipe_accept(filter);
	return tiff_jpeg_register() ? GF_OK : GF_OUT_OF_MEM;
}

static void tiffdec_finalize(GF_Filter *filter)
{
	GF_TIFFDecCtx *ctx = (GF_TIFFDecCtx *)gf_filter_get_udta(filter);
	tile_pipe_del(ctx->pipe);
	ctx->pipe = NULL;
	ctx->jpeg.count = 0;
	tiffdec_close(ctx);
}

static const GF_FilterCapability TIFFDecCaps[] =
	{
		CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_VISUAL),
		CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_4CC('T', 'I', 'F', 'F')),
		CAP_BOOL(GF_CAPS_INPUT_EXCLUDED, GF_PROP_PID_UNFRAMED, GF_TRUE),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_VISUAL),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_RAW),
		{0},
		TILE_CAPS_DECODED,
};

static const GF_FilterCapability TIFFPiecesCaps[] =
	{
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_VISUAL),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_JPEG),
};

GF_FilterRegister TIFFPiecesRegister = {
	.name = "tiffpieces",
	GF_FS_SET_DESCRIPTION("JPEG strips and tiles of a TIFF")
		GF_FS_SET_HELP("This filter is loaded by tiffdec, and sends the strips and tiles in JPEG to the decoder of that format.")
			.flags = GF_FS_REG_EXPLICIT_ONLY,
	.private_size = sizeof(TileSourceCtx),
	SETCAPS(TIFFPiecesCaps),
	.process = tile_source_process,
	.finalize = tile_source_finalize,
};

GF_FilterRegister TIFFDecoderRegister = {
	.name = "tiffdec",
	GF_FS_SET_DESCRIPTION("TIFF image decoder")
		GF_FS_SET_HELP("This filter decodes TIFF images using libtiff.")
			.private_size = sizeof(GF_TIFFDecCtx),
	SETCAPS(TIFFDecCaps),
	.configure_pid = tiffdec_configure_pid,
	.reconfigure_output = tiffdec_reconfigure_output,
	.process = tiffdec_process,
	.initialize = tiffdec_initialize,
	.finalize = tiffdec_finalize,
};

const GF_FilterRegister * EMSCRIPTEN_KEEPALIVE tiffdec_register(GF_FilterSession *session)
{
	return &TIFFDecoderRegister;
}

const GF_FilterRegister * EMSCRIPTEN_KEEPALIVE tiffpieces_register(GF_FilterSession *session)
{
	return &TIFFPiecesRegister;
}


#include "filter_register.h"
__attribute__((constructor))
void register_tiffdec(void) {
	gf_filter_auto_register("tiffdec", tiffdec_register);
	gf_filter_auto_register("tiffpieces", tiffpieces_register);
}
