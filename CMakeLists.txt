cmake_minimum_required(VERSION 3.7)
project(Filters)

include(filters.cmake)

add_definitions(-fpic)

SET(LIBDV_SRC
        ${CMAKE_CURRENT_SOURCE_DIR}/dmx_dv.c
        ${CMAKE_CURRENT_SOURCE_DIR}/dec_dv.c
        ${CMAKE_CURRENT_SOURCE_DIR}/dv_decode.c
        ${CMAKE_CURRENT_SOURCE_DIR}/dvcpro.c
)

# libdv.a is the decoder half of libdv 1.0.0, built with libdv.patch
# (third_parties/build_thirdparties.sh).
SET(LIBDV_LIBS
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/libdv.a
)

SET(LIBDV_INC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

add_filter(libdv
        "${LIBDV_SRC}"
        "${LIBDV_LIBS}"
        []
        ""
        "${LIBDV_INC}"
        ""
        "1")
