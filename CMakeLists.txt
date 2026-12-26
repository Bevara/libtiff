cmake_minimum_required(VERSION 3.7)
project(Filters)

include(filters.cmake)

add_definitions(-fpic)

SET(LIBTIFF_SRC
        ${CMAKE_CURRENT_SOURCE_DIR}/reframe_tiff.c
        ${CMAKE_CURRENT_SOURCE_DIR}/dec_tiff.c
        ${CMAKE_CURRENT_SOURCE_DIR}/tile_pipe.c
        ${CMAKE_CURRENT_SOURCE_DIR}/tiff_jpeg.c
        ${CMAKE_CURRENT_SOURCE_DIR}/jpeg_join.c
        ${CMAKE_CURRENT_SOURCE_DIR}/tiff_view.c
        ${CMAKE_CURRENT_SOURCE_DIR}/tiff_stubs.c
        ${CMAKE_CURRENT_SOURCE_DIR}/zstddeclib.c
)

# libtiff.a is built without its JPEG codec: tiff_jpeg.c has another one, that
# leaves the JPEG strips and tiles to the decoder of that format, and stands for
# libjpeg under the old-style JPEG. zstd's decoder is zstddeclib.c, in a single
# file, and zlib is in the solver.
SET(LIBTIFF_LIB
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/libtiff.a
)

SET(LIBTIFF_INC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}
)

# the codec is written with the private headers of libtiff
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/tiff_jpeg.c PROPERTIES
        COMPILE_FLAGS "-I${CMAKE_CURRENT_SOURCE_DIR}/include/tiff -I${CMAKE_CURRENT_SOURCE_DIR}/include/tiff/private -I${CMAKE_CURRENT_SOURCE_DIR}/include/jpeg")

add_filter(libtiff
        "${LIBTIFF_SRC}"
        "${LIBTIFF_LIB}"
        []
        ""
        "${LIBTIFF_INC}"
        "-Wl,-Bsymbolic"
        "1")
