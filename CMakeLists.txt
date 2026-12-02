cmake_minimum_required(VERSION 3.25)

project(gmsrunner
    VERSION 0.1.0
    DESCRIPTION "Cross-platform GameMaker Studio VM runner (Windows, Linux, macOS, WebAssembly)"
    LANGUAGES C CXX
)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/CompilerOptions.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/ThirdParty.cmake")

set(GMS_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src")

# ---------------------------------------------------------------------------
# gms_core: platform-independent foundational utilities
# ---------------------------------------------------------------------------
add_library(gms_core STATIC
    "${GMS_SRC_DIR}/core/binary_reader.cpp"
    "${GMS_SRC_DIR}/core/binary_reader.h"
    "${GMS_SRC_DIR}/core/log.cpp"
    "${GMS_SRC_DIR}/core/log.h"
    "${GMS_SRC_DIR}/core/math_utils.h"
    "${GMS_SRC_DIR}/core/result.h"
    "${GMS_SRC_DIR}/core/utf8.cpp"
    "${GMS_SRC_DIR}/core/utf8.h"
)
target_include_directories(gms_core PUBLIC "${GMS_SRC_DIR}")
gms_apply_compiler_options(gms_core)

# ---------------------------------------------------------------------------
# gms_platform: VFS, monotonic clock/pacer, SDL3 window + GL/WebGL2 host
# ---------------------------------------------------------------------------
add_library(gms_platform STATIC
    "${GMS_SRC_DIR}/platform/clock.cpp"
    "${GMS_SRC_DIR}/platform/clock.h"
    "${GMS_SRC_DIR}/platform/net.cpp"
    "${GMS_SRC_DIR}/platform/net.h"
    "${GMS_SRC_DIR}/platform/vfs.cpp"
    "${GMS_SRC_DIR}/platform/vfs.h"
)
target_link_libraries(gms_platform PUBLIC gms_core)
if(WIN32)
    target_link_libraries(gms_platform PRIVATE shell32 winhttp ws2_32)
elseif(UNIX AND NOT EMSCRIPTEN)
    find_package(CURL REQUIRED)
    target_link_libraries(gms_platform PRIVATE CURL::libcurl)
endif()
gms_apply_compiler_options(gms_platform)

add_library(gms_platform_sdl STATIC
    "${GMS_SRC_DIR}/platform/sdl_host.cpp"
    "${GMS_SRC_DIR}/platform/sdl_host.h"
)
target_link_libraries(gms_platform_sdl PUBLIC
    gms_platform
    SDL3::SDL3-static
)
if(NOT EMSCRIPTEN)
    target_link_libraries(gms_platform_sdl PUBLIC gms_glad)
endif()
gms_apply_compiler_options(gms_platform_sdl)

# ---------------------------------------------------------------------------
# gms_wad: Multi-version WAD 8-17 IFF parser, FormatProfile, asset decoders
# ---------------------------------------------------------------------------
add_library(gms_wad STATIC
    "${GMS_SRC_DIR}/wad/chunk_core.cpp"
    "${GMS_SRC_DIR}/wad/chunk_core.h"
    "${GMS_SRC_DIR}/wad/chunk_media.cpp"
    "${GMS_SRC_DIR}/wad/chunk_media.h"
    "${GMS_SRC_DIR}/wad/chunk_modern.cpp"
    "${GMS_SRC_DIR}/wad/chunk_modern.h"
    "${GMS_SRC_DIR}/wad/chunk_vm.cpp"
    "${GMS_SRC_DIR}/wad/chunk_vm.h"
    "${GMS_SRC_DIR}/wad/chunk_world.cpp"
    "${GMS_SRC_DIR}/wad/chunk_world.h"
    "${GMS_SRC_DIR}/wad/format_profile.cpp"
    "${GMS_SRC_DIR}/wad/format_profile.h"
    "${GMS_SRC_DIR}/wad/game_data.cpp"
    "${GMS_SRC_DIR}/wad/game_data.h"
    "${GMS_SRC_DIR}/wad/iff_container.cpp"
    "${GMS_SRC_DIR}/wad/iff_container.h"
    "${GMS_SRC_DIR}/wad/image_decoder.cpp"
    "${GMS_SRC_DIR}/wad/image_decoder.h"
    "${GMS_SRC_DIR}/wad/options_ini.cpp"
    "${GMS_SRC_DIR}/wad/options_ini.h"
    "${GMS_SRC_DIR}/wad/wad_loader.cpp"
    "${GMS_SRC_DIR}/wad/wad_loader.h"
)
target_link_libraries(gms_wad PUBLIC
    gms_platform
    gms_stb
    gms_bzip2
)
gms_apply_compiler_options(gms_wad)

# ---------------------------------------------------------------------------
# gms_vm: Canonical VM IR, WAD 8-17 bytecode linker, disassembler & GML VM
# ---------------------------------------------------------------------------
add_library(gms_vm STATIC
    "${GMS_SRC_DIR}/vm/bytecode_linker.cpp"
    "${GMS_SRC_DIR}/vm/bytecode_linker.h"
    "${GMS_SRC_DIR}/vm/disassembler.cpp"
    "${GMS_SRC_DIR}/vm/disassembler.h"
    "${GMS_SRC_DIR}/vm/instruction.cpp"
    "${GMS_SRC_DIR}/vm/instruction.h"
    "${GMS_SRC_DIR}/vm/rvalue.cpp"
    "${GMS_SRC_DIR}/vm/rvalue.h"
    "${GMS_SRC_DIR}/vm/vm.cpp"
    "${GMS_SRC_DIR}/vm/vm.h"
    "${GMS_SRC_DIR}/vm/vm_intrinsics.cpp"
    "${GMS_SRC_DIR}/vm/vm_intrinsics.h"
    "${GMS_SRC_DIR}/vm/yy_object.cpp"
    "${GMS_SRC_DIR}/vm/yy_object.h"
)
target_link_libraries(gms_vm PUBLIC
    gms_wad
)
gms_apply_compiler_options(gms_vm)

# ---------------------------------------------------------------------------
# gms_gfx: OpenGL 3.3 Core / WebGL 2.0 2D batch renderer & state cache
# ---------------------------------------------------------------------------
set(GMS_FONT_ATLAS "${GMS_SRC_DIR}/gfx/builtin_font/FONT_builtin.png")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${GMS_FONT_ATLAS}")
file(READ "${GMS_FONT_ATLAS}" GMS_FONT_PNG_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," GMS_FONT_PNG_BYTES "${GMS_FONT_PNG_HEX}")
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/builtin_font_png.inc"
    CONTENT "${GMS_FONT_PNG_BYTES}\n")

add_library(gms_gfx STATIC
    "${GMS_SRC_DIR}/gfx/d3d_model.cpp"
    "${GMS_SRC_DIR}/gfx/d3d_model.h"
    "${GMS_SRC_DIR}/gfx/gl_headers.h"
    "${GMS_SRC_DIR}/gfx/gl_state.cpp"
    "${GMS_SRC_DIR}/gfx/gl_state.h"
    "${GMS_SRC_DIR}/gfx/mat4.h"
    "${GMS_SRC_DIR}/gfx/renderer_2d.cpp"
    "${GMS_SRC_DIR}/gfx/renderer_2d.h"
    "${GMS_SRC_DIR}/gfx/renderer_3d.cpp"
    "${GMS_SRC_DIR}/gfx/renderer_phase5.cpp"
    "${GMS_SRC_DIR}/gfx/shader_manager.cpp"
    "${GMS_SRC_DIR}/gfx/shader_manager.h"
    "${GMS_SRC_DIR}/gfx/shader_translator.cpp"
    "${GMS_SRC_DIR}/gfx/shader_translator.h"
    "${GMS_SRC_DIR}/gfx/vertex_buffer.cpp"
    "${GMS_SRC_DIR}/gfx/vertex_buffer.h"
    "${GMS_SRC_DIR}/runtime/asset_manager.cpp"
    "${GMS_SRC_DIR}/runtime/asset_manager.h"
)
target_include_directories(gms_gfx PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(gms_gfx PUBLIC
    gms_wad
    gms_stb
)
if(NOT EMSCRIPTEN)
    target_link_libraries(gms_gfx PUBLIC gms_glad)
endif()
gms_apply_compiler_options(gms_gfx)

# ---------------------------------------------------------------------------
# gms_audio: Software audio mixer (WAV/OGG/MP3) + SDL3 audio stream output
# ---------------------------------------------------------------------------
add_library(gms_audio STATIC
    "${GMS_SRC_DIR}/audio/audio_engine.cpp"
    "${GMS_SRC_DIR}/audio/audio_engine.h"
)
target_link_libraries(gms_audio PUBLIC
    gms_wad
    gms_stb
    gms_stb_vorbis
    gms_dr_libs
    SDL3::SDL3-static
)
target_compile_definitions(gms_audio PRIVATE GMS_HAS_SDL_AUDIO=1)
gms_apply_compiler_options(gms_audio)

# ---------------------------------------------------------------------------
# gms_physics: Box2D 2D physics world, fixtures, joints & particles (Phase 6)
# ---------------------------------------------------------------------------
add_library(gms_physics STATIC
    "${GMS_SRC_DIR}/physics/physics_world.cpp"
    "${GMS_SRC_DIR}/physics/physics_world.h"
)
target_link_libraries(gms_physics PUBLIC
    gms_vm
    gms_gfx
    gms_box2d
)
gms_apply_compiler_options(gms_physics)

# ---------------------------------------------------------------------------
# gms_ext: Extension bridge, cross-platform shims & opt-in native FFI (Phase 6)
# ---------------------------------------------------------------------------
add_library(gms_ext STATIC
    "${GMS_SRC_DIR}/ext/extension_registry.cpp"
    "${GMS_SRC_DIR}/ext/extension_registry.h"
    "${GMS_SRC_DIR}/ext/shims_window_frame.cpp"
)
target_link_libraries(gms_ext PUBLIC
    gms_vm
    gms_gfx
    gms_audio
    gms_physics
    gms_platform
)
if(UNIX AND NOT APPLE AND NOT EMSCRIPTEN)
    target_link_libraries(gms_ext PRIVATE dl)
endif()
gms_apply_compiler_options(gms_ext)

# ---------------------------------------------------------------------------
# gms_runtime: Game loop, input, 2D collisions, views, backgrounds & builtins
# ---------------------------------------------------------------------------
add_library(gms_runtime STATIC
    "${GMS_SRC_DIR}/runtime/builtins_2d.cpp"
    "${GMS_SRC_DIR}/runtime/builtins_2d.h"
    "${GMS_SRC_DIR}/runtime/builtins_dnd.cpp"
    "${GMS_SRC_DIR}/runtime/builtins_dnd.h"
    "${GMS_SRC_DIR}/runtime/builtins_phase4.h"
    "${GMS_SRC_DIR}/runtime/builtins_phase4_gfx.cpp"
    "${GMS_SRC_DIR}/runtime/builtins_phase4_sys.cpp"
    "${GMS_SRC_DIR}/runtime/builtins_phase5.h"
    "${GMS_SRC_DIR}/runtime/builtins_phase5_gfx.cpp"
    "${GMS_SRC_DIR}/runtime/builtins_phase5_std.cpp"
    "${GMS_SRC_DIR}/runtime/builtins_phase6.h"
    "${GMS_SRC_DIR}/runtime/builtins_phase6_compat.cpp"
    "${GMS_SRC_DIR}/runtime/builtins_phase6_fx_ui.cpp"
    "${GMS_SRC_DIR}/runtime/builtins_phase6_net_ext.cpp"
    "${GMS_SRC_DIR}/runtime/builtins_phase6_phy.cpp"
    "${GMS_SRC_DIR}/runtime/builtins_phase6_seq.cpp"
    "${GMS_SRC_DIR}/runtime/camera_manager.cpp"
    "${GMS_SRC_DIR}/runtime/camera_manager.h"
    "${GMS_SRC_DIR}/runtime/collision.cpp"
    "${GMS_SRC_DIR}/runtime/collision.h"
    "${GMS_SRC_DIR}/runtime/ds_manager.cpp"
    "${GMS_SRC_DIR}/runtime/ds_json.cpp"
    "${GMS_SRC_DIR}/runtime/ds_serialization.cpp"
    "${GMS_SRC_DIR}/runtime/ds_manager.h"
    "${GMS_SRC_DIR}/runtime/ds_secure_save.cpp"
    "${GMS_SRC_DIR}/runtime/file_ini_manager.cpp"
    "${GMS_SRC_DIR}/runtime/file_ini_manager.h"
    "${GMS_SRC_DIR}/runtime/fx_manager.cpp"
    "${GMS_SRC_DIR}/runtime/fx_manager.h"
    "${GMS_SRC_DIR}/runtime/game_runtime.cpp"
    "${GMS_SRC_DIR}/runtime/game_save.cpp"
    "${GMS_SRC_DIR}/runtime/game_save.h"
    "${GMS_SRC_DIR}/runtime/game_save_instances.cpp"
    "${GMS_SRC_DIR}/runtime/game_save_room.cpp"
    "${GMS_SRC_DIR}/runtime/game_runtime.h"
    "${GMS_SRC_DIR}/runtime/input_state.cpp"
    "${GMS_SRC_DIR}/runtime/input_state.h"
    "${GMS_SRC_DIR}/runtime/layer_manager.cpp"
    "${GMS_SRC_DIR}/runtime/layer_manager.h"
    "${GMS_SRC_DIR}/runtime/motion_planning.cpp"
    "${GMS_SRC_DIR}/runtime/motion_planning.h"
    "${GMS_SRC_DIR}/runtime/particle_system.cpp"
    "${GMS_SRC_DIR}/runtime/particle_system.h"
    "${GMS_SRC_DIR}/runtime/runner_random.h"
    "${GMS_SRC_DIR}/runtime/path_manager.cpp"
    "${GMS_SRC_DIR}/runtime/path_manager.h"
    "${GMS_SRC_DIR}/runtime/sequence_manager.cpp"
    "${GMS_SRC_DIR}/runtime/sequence_manager.h"
    "${GMS_SRC_DIR}/runtime/tag_manager.cpp"
    "${GMS_SRC_DIR}/runtime/tag_manager.h"
    "${GMS_SRC_DIR}/runtime/time_source_manager.cpp"
    "${GMS_SRC_DIR}/runtime/time_source_manager.h"
    "${GMS_SRC_DIR}/runtime/timeline_manager.cpp"
    "${GMS_SRC_DIR}/runtime/timeline_manager.h"
    "${GMS_SRC_DIR}/runtime/ui_layer_manager.cpp"
    "${GMS_SRC_DIR}/runtime/ui_layer_manager.h"
)
target_link_libraries(gms_runtime PRIVATE gms_miniz PUBLIC
    gms_vm
    gms_gfx
    gms_audio
    gms_physics
    gms_ext
    gms_yoga
    gms_yyjson
)
gms_apply_compiler_options(gms_runtime)
if(WIN32)
    target_link_libraries(gms_runtime PRIVATE advapi32)
endif()

# ---------------------------------------------------------------------------
# Host executables
# ---------------------------------------------------------------------------
if(EMSCRIPTEN)
    add_executable(gmsrunner
        "${GMS_SRC_DIR}/apps/wasm/main_wasm.cpp"
    )
    target_link_libraries(gmsrunner PRIVATE
        gms_platform_sdl
        gms_runtime
    )
    gms_apply_compiler_options(gmsrunner)
    gms_configure_wasm_executable(gmsrunner "${GMS_SRC_DIR}/apps/wasm/shell.html")
else()
    add_executable(gmsrunner
        "${GMS_SRC_DIR}/apps/desktop/main_desktop.cpp"
    )
    target_link_libraries(gmsrunner PRIVATE
        gms_platform_sdl
        gms_runtime
    )
    gms_apply_compiler_options(gmsrunner)

    add_executable(gmsrunner-cli
        "${GMS_SRC_DIR}/apps/cli/main_cli.cpp"
    )
    target_link_libraries(gmsrunner-cli PRIVATE
        gms_runtime
        gms_miniz
        gms_yyjson
    )
    gms_apply_compiler_options(gmsrunner-cli)

    if(WIN32)
        target_sources(gmsrunner PRIVATE "${GMS_SRC_DIR}/apps/windows.manifest")
        target_sources(gmsrunner-cli PRIVATE "${GMS_SRC_DIR}/apps/windows.manifest")
    endif()
endif()
