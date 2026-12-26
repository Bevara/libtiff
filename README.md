# libtiff
This filter decodes TIFF pictures using libtiff: scans, photographs, and the maps, elevations and satellite pictures of GeoTIFF.

## What is read

| | Read | Not read |
|---|---|---|
| Compression | none, PackBits, CCITT (fax), LZW, deflate, JPEG, Zstandard, PixarLog, LogLuv, ThunderScan | WebP, LERC, LZMA, JBIG, JPEG 2000, JPEG XL |
| Files | TIFF and BigTIFF, in strips or tiles, in planes or not | over about 1 GB: the whole file is loaded |
| Numbers | integers of 1, 2, 4, 8, 16, 32 and 64 bits, floating point on 16, 32 and 64 bits, complex numbers (their size) | integers of other sizes, such as 12 bits |

The first picture of the file is shown.

JPEG is not decoded here: the strips or tiles are sent to the filter `libjpeg`, which is
loaded for them only, and come back as pixels. Old-style JPEG (compression 6) is put back
together as one JPEG first; it is not read when its colours are in separate planes.

## Maps and measures

A file with a place on Earth (GeoTIFF, cloud optimized or not), a picture whose
numbers are not colours, and one of more than 100 million pixels are drawn by
`tiff_view.c`:

- **Size**: at most 2048 pixels for the longest side of a map. The smallest of the
  sizes kept in the file that is fine enough is read, then reduced by the mean of
  the surface.
- **Elevations** (one band, whose neighbours are alike): a relief with a light from
  the north-west. Below 0, the sea.
- **Satellites**: the bands named red, green and blue, or `B04`, `B03` and `B02` as
  Sentinel-2 and Landsat 8 name them; the first three without names. Each is
  stretched, without 2 % of the pixels at each end.
- **Other measures**: a scale of colours from violet to yellow, on a map; greys
  elsewhere.
- **What is not data** (the value the file gives, its mask, its transparency) is
  light grey.

There is no legend, no scale and no change of projection: this is a view of the
file, not a measure of it.

**Checked** against GDAL 3.12: the means of 235 files are the same, before colours
(GDAL's and rasterio's test files, and the signals). Two damaged files are read
further than GDAL does, and two differ on infinite or extreme values. 28,000 damaged
files were read under AddressSanitizer without a fault, and 24,000 more with their JPEG
strips and tiles. 59 pictures, among them the samples of LibTIFF, are the same as when the filter had
its own JPEG decoder; two in old-style JPEG have smoother colours.

## Requirements

[CMake](https://cmake.org/) is used as a build system. To install it, follow
[Debian build instructions](developing_in_debian.md).

[Emscripten SDK](https://emscripten.org/) is required for building
WebAssembly artifacts. To install it, follow the
[Download and Install](https://emscripten.org/docs/getting_started/downloads.html)
guide:

```bash
cd $OPT

# Get the emsdk repo.
git clone https://github.com/emscripten-core/emsdk.git

# Enter that directory.
cd emsdk

# Download and install the latest SDK tools.
./emsdk install latest

# Make the "latest" SDK "active" for the current user. (writes ~/.emscripten file)
./emsdk activate latest
```

## Building the accessor

```bash
# Setup EMSDK and other environment variables. In practice EMSDK is set to be
# $OPT/emsdk.
source $OPT/emsdk/emsdk_env.sh

# Assuming you are in the root level of the cloned repo :
emcmake cmake .
emmake make
```

Once built, you can use and distribute libtiff_1.wasm with your universal tags.

## Documentation

For more details, please visit our documentation at https://bevara.com/documentation/develop/.
