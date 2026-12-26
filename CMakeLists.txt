cmake_minimum_required(VERSION 3.7)
project(Filters)

include(filters.cmake)

add_definitions(-fpic)

SET(LIBTIFF_SRC
        ${CMAKE_CURRENT_SOURCE_DIR}/reframe_tiff.c
        ${CMAKE_CURRENT_SOURCE_DIR}/dec_tiff.c
        ${CMAKE_CURRENT_SOURCE_DIR}/tiff_view.c
        ${CMAKE_CURRENT_SOURCE_DIR}/tiff_stubs.c
        ${CMAKE_CURRENT_SOURCE_DIR}/zstddeclib.c
)

# libtiff.a calls libjpeg for the pictures in JPEG, and zstd, whose decoder is
# zstddeclib.c, in a single file; zlib is emscripten's port.
#
# Its JPEG part refuses damaged data with setjmp/longjmp. With
# SUPPORT_LONGJMP=wasm, when compiling libtiff as when linking, and the two
# objects of libruntime.a that implement it, all of it stays in the module: the
# solvers export nothing for it. -Bsymbolic keeps the module on its own symbols
# when the solver has some of the same name.
SET(LIBTIFF_LIB
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/libtiff.a
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/libjpeg.a
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/libruntime.a
)

SET(LIBTIFF_INC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}
)

add_filter(libtiff
        "${LIBTIFF_SRC}"
        "${LIBTIFF_LIB}"
        []
        ""
        "${LIBTIFF_INC}"
        "-s USE_ZLIB=1 -lz -s SUPPORT_LONGJMP=wasm -Wl,-Bsymbolic"
        "1")
