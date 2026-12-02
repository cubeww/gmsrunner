# Third-party git submodule integration for gmsrunner.

set(GMS_THIRD_PARTY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party")

# ---------------------------------------------------------------------------
# SDL3 (static library)
# ---------------------------------------------------------------------------
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
set(SDL_DISABLE_UNINSTALL ON CACHE BOOL "" FORCE)
set(SDL_OPENGL ON CACHE BOOL "" FORCE)
set(SDL_OPENGLES ON CACHE BOOL "" FORCE)
set(SDL_VULKAN OFF CACHE BOOL "" FORCE)
set(SDL_GPU OFF CACHE BOOL "" FORCE)
set(SDL_CAMERA OFF CACHE BOOL "" FORCE)

add_subdirectory("${GMS_THIRD_PARTY_DIR}/SDL" "${CMAKE_BINARY_DIR}/third_party/SDL" EXCLUDE_FROM_ALL)

# ---------------------------------------------------------------------------
# glad (Desktop OpenGL 3.3 Core only; Emscripten uses native <GLES3/gl3.h>)
# ---------------------------------------------------------------------------
if(NOT EMSCRIPTEN)
    add_library(gms_glad STATIC
        "${GMS_THIRD_PARTY_DIR}/glad/src/gl.c"
    )
    target_include_directories(gms_glad PUBLIC
        "${GMS_THIRD_PARTY_DIR}/glad/include"
    )
    if(WIN32)
        target_link_libraries(gms_glad PUBLIC opengl32)
    elseif(APPLE)
        find_library(OPENGL_FRAMEWORK OpenGL REQUIRED)
        target_link_libraries(gms_glad PUBLIC "${OPENGL_FRAMEWORK}")
    else()
        find_package(OpenGL REQUIRED)
        target_link_libraries(gms_glad PUBLIC OpenGL::GL)
    endif()
endif()

# ---------------------------------------------------------------------------
# stb (header-only include path; implementation TUs live in gms_wad/gms_audio/gms_gfx)
# ---------------------------------------------------------------------------
add_library(gms_stb INTERFACE)
target_include_directories(gms_stb SYSTEM INTERFACE
    "${GMS_THIRD_PARTY_DIR}/stb"
)

add_library(gms_stb_vorbis STATIC
    "${GMS_THIRD_PARTY_DIR}/stb/stb_vorbis.c"
)
target_include_directories(gms_stb_vorbis SYSTEM PUBLIC
    "${GMS_THIRD_PARTY_DIR}/stb"
)
if(MSVC)
    target_compile_options(gms_stb_vorbis PRIVATE /W0)
else()
    target_compile_options(gms_stb_vorbis PRIVATE -w)
endif()

# ---------------------------------------------------------------------------
# dr_libs (header-only include path for dr_wav.h / dr_mp3.h)
# ---------------------------------------------------------------------------
add_library(gms_dr_libs INTERFACE)
target_include_directories(gms_dr_libs SYSTEM INTERFACE
    "${GMS_THIRD_PARTY_DIR}/dr_libs"
)

# ---------------------------------------------------------------------------
# miniz (zlib-compatible deflate/inflate + zip archive support)
# ---------------------------------------------------------------------------
set(GMS_MINIZ_GEN_DIR "${CMAKE_BINARY_DIR}/generated/miniz")
file(MAKE_DIRECTORY "${GMS_MINIZ_GEN_DIR}")
file(WRITE "${GMS_MINIZ_GEN_DIR}/miniz_export.h"
    "#pragma once\n#ifndef MINIZ_EXPORT\n#define MINIZ_EXPORT\n#endif\n"
)

add_library(gms_miniz STATIC
    "${GMS_THIRD_PARTY_DIR}/miniz/miniz.c"
    "${GMS_THIRD_PARTY_DIR}/miniz/miniz_tdef.c"
    "${GMS_THIRD_PARTY_DIR}/miniz/miniz_tinfl.c"
    "${GMS_THIRD_PARTY_DIR}/miniz/miniz_zip.c"
)
target_include_directories(gms_miniz SYSTEM PUBLIC
    "${GMS_THIRD_PARTY_DIR}/miniz"
    "${GMS_MINIZ_GEN_DIR}"
)
if(MSVC)
    target_compile_options(gms_miniz PRIVATE /W0)
else()
    target_compile_options(gms_miniz PRIVATE -w)
endif()

# ---------------------------------------------------------------------------
# bzip2 (required for WAD 17 2zoq compressed QOI textures)
# ---------------------------------------------------------------------------
add_library(gms_bzip2 STATIC
    "${GMS_THIRD_PARTY_DIR}/bzip2/blocksort.c"
    "${GMS_THIRD_PARTY_DIR}/bzip2/bzlib.c"
    "${GMS_THIRD_PARTY_DIR}/bzip2/compress.c"
    "${GMS_THIRD_PARTY_DIR}/bzip2/crctable.c"
    "${GMS_THIRD_PARTY_DIR}/bzip2/decompress.c"
    "${GMS_THIRD_PARTY_DIR}/bzip2/huffman.c"
    "${GMS_THIRD_PARTY_DIR}/bzip2/randtable.c"
)
target_include_directories(gms_bzip2 SYSTEM PUBLIC
    "${GMS_THIRD_PARTY_DIR}/bzip2"
)
if(MSVC)
    target_compile_options(gms_bzip2 PRIVATE /W0)
else()
    target_compile_options(gms_bzip2 PRIVATE -w)
endif()

# ---------------------------------------------------------------------------
# yyjson (fast C JSON parser/writer)
# ---------------------------------------------------------------------------
add_library(gms_yyjson STATIC
    "${GMS_THIRD_PARTY_DIR}/yyjson/src/yyjson.c"
)
target_include_directories(gms_yyjson SYSTEM PUBLIC
    "${GMS_THIRD_PARTY_DIR}/yyjson/src"
)
if(MSVC)
    target_compile_options(gms_yyjson PRIVATE /W0)
else()
    target_compile_options(gms_yyjson PRIVATE -w)
endif()

# ---------------------------------------------------------------------------
# Box2D v2.4.2 (2D rigid body physics engine matching GameMaker Box2D model)
# ---------------------------------------------------------------------------
file(GLOB_RECURSE GMS_BOX2D_SOURCES CONFIGURE_DEPENDS
    "${GMS_THIRD_PARTY_DIR}/box2d/src/*.cpp"
)
add_library(gms_box2d STATIC ${GMS_BOX2D_SOURCES})
target_include_directories(gms_box2d SYSTEM PUBLIC
    "${GMS_THIRD_PARTY_DIR}/box2d/include"
)
target_include_directories(gms_box2d SYSTEM PRIVATE
    "${GMS_THIRD_PARTY_DIR}/box2d/src"
)
target_compile_features(gms_box2d PUBLIC cxx_std_17)
if(MSVC)
    target_compile_options(gms_box2d PRIVATE /W0)
else()
    target_compile_options(gms_box2d PRIVATE -w)
endif()

# ---------------------------------------------------------------------------
# Yoga v3.2.1 (Flexbox layout engine for WAD 17 UILR / flexpanel_*)
# ---------------------------------------------------------------------------
file(GLOB_RECURSE GMS_YOGA_SOURCES CONFIGURE_DEPENDS
    "${GMS_THIRD_PARTY_DIR}/yoga/yoga/*.cpp"
)
add_library(gms_yoga STATIC ${GMS_YOGA_SOURCES})
target_include_directories(gms_yoga SYSTEM PUBLIC
    "${GMS_THIRD_PARTY_DIR}/yoga"
)
target_compile_features(gms_yoga PUBLIC cxx_std_20)
set_target_properties(gms_yoga PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)
if(MSVC)
    target_compile_options(gms_yoga PRIVATE /W0 /EHsc /permissive- /Zc:__cplusplus)
else()
    target_compile_options(gms_yoga PRIVATE -w)
endif()
