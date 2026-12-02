# Compiler flags and target helper functions for gmsrunner.

option(GMS_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer (non-MSVC/non-WASM)" OFF)
option(GMS_WARNINGS_AS_ERRORS "Treat compiler warnings as errors on gmsrunner targets" OFF)

function(gms_apply_compiler_options target_name)
    target_compile_features(${target_name} PUBLIC cxx_std_20)
    set_target_properties(${target_name} PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )

    if(MSVC)
        target_compile_options(${target_name} PRIVATE
            /W4
            /EHsc
            /permissive-
            /utf-8
            /Zc:__cplusplus
            /wd4100 # unreferenced formal parameter
        )
        if(GMS_WARNINGS_AS_ERRORS)
            target_compile_options(${target_name} PRIVATE /WX)
        endif()
        target_compile_definitions(${target_name} PRIVATE
            _CRT_SECURE_NO_WARNINGS
            NOMINMAX
            WIN32_LEAN_AND_MEAN
        )
    else()
        target_compile_options(${target_name} PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Wconversion
            -Wsign-conversion
            -Wno-unused-parameter
        )
        if(GMS_WARNINGS_AS_ERRORS)
            target_compile_options(${target_name} PRIVATE -Werror)
        endif()

        if(GMS_ENABLE_SANITIZERS AND NOT EMSCRIPTEN)
            target_compile_options(${target_name} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
            target_link_options(${target_name} PRIVATE -fsanitize=address,undefined)
        endif()
    endif()
endfunction()

function(gms_configure_wasm_executable target_name shell_file)
    if(NOT EMSCRIPTEN)
        return()
    endif()

    set_target_properties(${target_name} PROPERTIES SUFFIX ".html")
    target_link_options(${target_name} PRIVATE
        "-sUSE_WEBGL2=1"
        "-sFULL_ES3=1"
        "-sMIN_WEBGL_VERSION=2"
        "-sMAX_WEBGL_VERSION=2"
        "-sALLOW_MEMORY_GROWTH=1"
        "-sINITIAL_MEMORY=67108864"
        "-sFETCH=1"
        "-sEXPORTED_RUNTIME_METHODS=['FS','IDBFS','cwrap']"
        "-lidbfs.js"
        "-lwebsocket.js"
        "--shell-file=${shell_file}"
    )
endfunction()
