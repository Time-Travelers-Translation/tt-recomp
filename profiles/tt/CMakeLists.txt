set(TT_PROFILE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

# Time Travelers (PSP, NPJH50597 v1.04) profile. Host code started from the VCS profile's generic PSP host (HLE, GE
# renderer, DX12 backend, display, audio, FFmpeg media); the VCS-only features were not carried over.

# Keep the generated AOT corpus out of MSVC whole-program/LTCG IR by default: all units at once make the final link
# extremely memory hungry. The units stay fully optimized per translation unit; host/runtime code may use PSPRECOMP_LTO.
option(PSPRECOMP_TT_AOT_LTO "Include generated TT AOT units in MSVC whole-program optimization" OFF)

set(PSPRECOMP_GENERATED_INLINE_LEVEL "0" CACHE STRING "MSVC /Ob level for generated TT AOT units (0, 1, 2 or 3)")
set_property(CACHE PSPRECOMP_GENERATED_INLINE_LEVEL PROPERTY STRINGS 0 1 2 3)
if(NOT PSPRECOMP_GENERATED_INLINE_LEVEL MATCHES "^[0-3]$")
    message(FATAL_ERROR "PSPRECOMP_GENERATED_INLINE_LEVEL must be 0, 1, 2 or 3")
endif()

file(GLOB TT_GENERATED CONFIGURE_DEPENDS "${TT_PROFILE_DIR}/generated/*.cpp")
set(TT_HAVE_CORPUS ON)
if(NOT TT_GENERATED)
    set(TT_HAVE_CORPUS OFF)
    message(WARNING "profiles/tt/generated has no AOT corpus: TTNative is skipped, host tests and probes still build. "
        "Generate it with the tt_generate target or:\n"
        "  psp_recomp <data/extract/PSP_GAME/SYSDIR/EBOOT.elf> --auto profiles/tt/generated 0x08804000 0x4000\n"
        "(see profiles/tt/README.md)")
endif()
if(MSVC)
    if(PSPRECOMP_GENERATED_OPT_LEVEL STREQUAL "0")
        set(TT_GENERATED_MSVC_OPT "/Od")
    elseif(PSPRECOMP_GENERATED_OPT_LEVEL STREQUAL "3")
        set(TT_GENERATED_MSVC_OPT "/Ox")
    else()
        set(TT_GENERATED_MSVC_OPT "/O${PSPRECOMP_GENERATED_OPT_LEVEL}")
    endif()
    set(TT_GENERATED_MSVC_OPTIONS "${TT_GENERATED_MSVC_OPT};/Ob${PSPRECOMP_GENERATED_INLINE_LEVEL};/bigobj;${PSPRECOMP_MSVC_MP_FLAG}")
    if(PSPRECOMP_LTO AND NOT PSPRECOMP_TT_AOT_LTO)
        string(APPEND TT_GENERATED_MSVC_OPTIONS ";/GL-")
    endif()
    set_source_files_properties(${TT_GENERATED} PROPERTIES COMPILE_OPTIONS "${TT_GENERATED_MSVC_OPTIONS}")
else()
    set_source_files_properties(${TT_GENERATED} PROPERTIES COMPILE_OPTIONS "-O${PSPRECOMP_GENERATED_OPT_LEVEL};-g0")
endif()

set(TT_HOST_SOURCES
    host/tt_bootstrap_paths.cpp
    host/tt_cpk_folder.cpp
    host/tt_profile.cpp
    host/framebuffer_capture.cpp
    host/display_window.cpp
    host/audio_output.cpp
    host/tt_config.cpp
    host/tt_overlay.cpp
    host/tt_media_decoder.cpp
    host/tt_runtime_log.cpp
    host/ge_renderer.cpp
    host/ge_gpu_backend_dawn.cpp
    host/tt_icon.cpp
)

include("${TT_PROFILE_DIR}/cmake/TtDependencies.cmake")

# Executables that ship: no toolchain runtime DLLs (MinGW links libc++/libunwind statically) and the libraries copied
# beside them are found there (Linux $ORIGIN, macOS @executable_path).
function(tt_portable_runtime target)
    if(MINGW)
        target_link_options(${target} PRIVATE -static)
    elseif(APPLE)
        set_target_properties(${target} PROPERTIES BUILD_RPATH "@executable_path" INSTALL_RPATH "@executable_path")
    elseif(UNIX)
        set_target_properties(${target} PROPERTIES BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN")
    endif()
endfunction()

function(tt_target_common target)
    target_include_directories(${target} PRIVATE
        "${TT_PROFILE_DIR}/host"
        "${TT_PROFILE_DIR}/generated"
        "${TT_FFMPEG_INCLUDE_DIR}")
    target_link_libraries(${target} PRIVATE psprecomp_core ${CMAKE_DL_LIBS})
    target_link_libraries(${target} PRIVATE tt_imgui dawn::webgpu_dawn ${TT_SDL3_TARGET} Threads::Threads)
    if(APPLE)
        target_link_libraries(${target} PRIVATE "-framework QuartzCore" "-framework Metal" "-framework Foundation")
    endif()
    target_link_libraries(${target} PRIVATE ${TT_FFMPEG_LIBRARIES})
    tt_portable_runtime(${target})
    psprecomp_enable_host_avx(${target})
endfunction()

function(tt_set_runtime_output target)
    set_target_properties(${target} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>")
endfunction()

set(TT_APP_RESOURCES)
if(WIN32)
    # TTNative.exe's icon comes from the game's own PSP icon, generated at build time so no game artwork is stored in
    # the repository (host/tt_icon.cpp). Without the extracted game the exe has no icon resource (the Windows default).
    set(TT_ICON0 "${PROJECT_SOURCE_DIR}/../../data/extract/PSP_GAME/ICON0.PNG" CACHE FILEPATH
        "The game's PSP icon (PSP_GAME/ICON0.PNG); TTNative.exe's icon is made from it")
    add_executable(tt_make_icon tools/make_icon_main.cpp host/tt_icon.cpp)
    target_include_directories(tt_make_icon PRIVATE host)
    target_link_libraries(tt_make_icon PRIVATE ${TT_SDL3_TARGET})
    tt_portable_runtime(tt_make_icon)
    if(EXISTS "${TT_ICON0}")
        set(TT_APP_ICON "${CMAKE_CURRENT_BINARY_DIR}/ttnative_game.ico")
        add_custom_command(OUTPUT "${TT_APP_ICON}"
            COMMAND tt_make_icon "${TT_ICON0}" "${TT_APP_ICON}"
            DEPENDS tt_make_icon "${TT_ICON0}"
            COMMENT "Making the application icon from ${TT_ICON0}"
            VERBATIM)
        message(STATUS "TT: application icon from ${TT_ICON0}")
        configure_file(resources/TTNative.rc.in "${CMAKE_CURRENT_BINARY_DIR}/TTNative.rc" @ONLY)
        set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/TTNative.rc" PROPERTIES OBJECT_DEPENDS "${TT_APP_ICON}")
        list(APPEND TT_APP_RESOURCES "${CMAKE_CURRENT_BINARY_DIR}/TTNative.rc" "${TT_APP_ICON}")
    else()
        message(STATUS "TT: ${TT_ICON0} not found; TTNative.exe gets no icon resource (set TT_ICON0 to the game's ICON0.PNG)")
    endif()
endif()

if(TT_HAVE_CORPUS)
    add_executable(TTNative ${TT_APP_RESOURCES} host/main.cpp ${TT_HOST_SOURCES} ${TT_GENERATED})
    tt_target_common(TTNative)
    tt_set_runtime_output(TTNative)
    if(MSVC)
        # /Ob3 on the host sources only: a target-wide /Ob3 would override the generated corpus' /Ob level (D9025).
        target_compile_options(TTNative PRIVATE ${PSPRECOMP_MSVC_MP_FLAG})
        set_source_files_properties(host/main.cpp ${TT_HOST_SOURCES} DIRECTORY "${TT_PROFILE_DIR}" PROPERTIES COMPILE_OPTIONS
            "$<$<CONFIG:Release>:/Ob3>;$<$<CONFIG:RelWithDebInfo>:/Ob3>")
        target_link_options(TTNative PRIVATE /STACK:67108864)
        if(PSPRECOMP_LTO)
            target_link_options(TTNative PRIVATE /LTCG:STATUS /INCREMENTAL:NO)
            if(NOT PSPRECOMP_MSVC_CGTHREADS STREQUAL "0")
                target_link_options(TTNative PRIVATE "/CGTHREADS:${PSPRECOMP_MSVC_CGTHREADS}")
            endif()
        endif()
    endif()

    # FFmpeg's licence travels with its libraries.
    if(EXISTS "${TT_FFMPEG_DIR}/COPYING.LGPLv3")
        add_custom_command(TARGET TTNative POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${TT_FFMPEG_DIR}/COPYING.LGPLv3"
                "$<TARGET_FILE_DIR:TTNative>/COPYING.LGPLv3")
    elseif(EXISTS "${TT_FFMPEG_DIR}/LICENSE.txt")
        add_custom_command(TARGET TTNative POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${TT_FFMPEG_DIR}/LICENSE.txt"
                "$<TARGET_FILE_DIR:TTNative>/FFMPEG-LICENSE.txt")
    endif()
    tt_copy_gpu_runtime(TTNative)
    # The TTNative.ini next to the executable. config/TTNative.ini is the development configuration (2x internal
    # rendering, to compare frames with PPSSPP); the setup builds with TT_PLAYER_CONFIG=ON and installs a copy with
    # the players' defaults: native internal resolution (1x) and the FPS counter shown.
    option(TT_PLAYER_CONFIG "Ship TTNative.ini with the players' defaults (1x internal resolution, FPS counter on)" OFF)
    set(TT_CONFIG_SOURCE "${TT_PROFILE_DIR}/config/TTNative.ini")
    if(TT_PLAYER_CONFIG)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${TT_CONFIG_SOURCE}")
        file(READ "${TT_CONFIG_SOURCE}" tt_config_text)
        foreach(tt_key IN ITEMS "InternalScale=1" "ShowFPS=true")
            string(REGEX MATCH "^[^=]+" tt_name "${tt_key}")
            string(REGEX REPLACE "\n${tt_name}=[^\n]*" "\n${tt_key}" tt_new_text "${tt_config_text}")
            if(tt_new_text STREQUAL tt_config_text AND NOT tt_config_text MATCHES "\n${tt_key}\n")
                message(FATAL_ERROR "TT_PLAYER_CONFIG: ${TT_CONFIG_SOURCE} has no ${tt_name}= line")
            endif()
            set(tt_config_text "${tt_new_text}")
        endforeach()
        string(REPLACE "; Defaults: a 960x544 window (2x PSP) and 2x internal rendering on the GPU GE (Dawn, graphics API Auto),\n; so a frame can be compared with the same moment in PPSSPP (programs/PpssppHarness).\n"
                       "; Defaults: a 960x544 window (2x PSP), native internal rendering (1x) on the GPU GE (Dawn, graphics API\n; Auto) and the FPS counter shown. F10 changes them and saves the choices here.\n"
                       tt_config_text "${tt_config_text}")
        set(TT_CONFIG_SOURCE "${CMAKE_CURRENT_BINARY_DIR}/TTNative.player.ini")
        file(WRITE "${TT_CONFIG_SOURCE}" "${tt_config_text}")
        message(STATUS "TT: TTNative.ini with the players' defaults (1x internal resolution, FPS counter on)")
    endif()
    add_custom_command(TARGET TTNative POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${TT_CONFIG_SOURCE}" "$<TARGET_FILE_DIR:TTNative>/TTNative.ini")

endif()

# Regenerate the AOT corpus from the local decrypted EBOOT with the game-neutral root generator (not part of ALL).
set(TT_EBOOT "${PROJECT_SOURCE_DIR}/../../data/extract/PSP_GAME/SYSDIR/EBOOT.elf" CACHE FILEPATH
    "Decrypted Time Travelers EBOOT (SHA-256 384d0903...af62636)")
add_custom_target(tt_generate
    COMMAND psp_recomp "${TT_EBOOT}" --auto "${TT_PROFILE_DIR}/generated" 0x08804000 0x4000
            "${TT_PROFILE_DIR}/config/tt_symbols.tsv"
    DEPENDS psp_recomp
    COMMENT "Regenerating profiles/tt/generated from ${TT_EBOOT}"
    VERBATIM)

if(PSPRECOMP_BUILD_PROFILE_TESTS)
    if(NOT PSPRECOMP_BUILD_TESTS)
        enable_testing()
    endif()
    add_executable(tt_profile_tests tests/tt_profile_tests.cpp ${TT_HOST_SOURCES})
    tt_target_common(tt_profile_tests)
    tt_set_runtime_output(tt_profile_tests)
    add_test(NAME tt_profile_tests COMMAND tt_profile_tests)
    tt_copy_gpu_runtime(tt_profile_tests)

    add_executable(tt_config_tests tests/tt_config_tests.cpp host/tt_config.cpp)
    target_include_directories(tt_config_tests PRIVATE host)
    add_test(NAME tt_config_tests COMMAND tt_config_tests)

    add_executable(audio_resampler_tests tests/audio_resampler_tests.cpp)
    target_include_directories(audio_resampler_tests PRIVATE host)
    add_test(NAME audio_resampler_tests COMMAND audio_resampler_tests)

    add_executable(tt_bootstrap_paths_tests tests/tt_bootstrap_paths_tests.cpp host/tt_bootstrap_paths.cpp)
    target_include_directories(tt_bootstrap_paths_tests PRIVATE host)
    target_link_libraries(tt_bootstrap_paths_tests PRIVATE psprecomp_core)
    add_test(NAME tt_bootstrap_paths_tests COMMAND tt_bootstrap_paths_tests)

    add_executable(tt_cpk_folder_tests tests/tt_cpk_folder_tests.cpp host/tt_cpk_folder.cpp)
    target_include_directories(tt_cpk_folder_tests PRIVATE host)
    add_test(NAME tt_cpk_folder_tests COMMAND tt_cpk_folder_tests)
endif()

# Headless GPU probe: lists the graphics APIs and adapters Dawn finds and draws the GE backend's self-test scenes
# (framebuffer feedback, self-feedback, depth, blend) on each, reading the result back.
add_executable(tt_gpu_probe tools/gpu_probe_main.cpp host/ge_gpu_backend_dawn.cpp host/tt_overlay.cpp
    host/display_window.cpp host/framebuffer_capture.cpp host/tt_icon.cpp host/tt_runtime_log.cpp host/tt_config.cpp)
target_include_directories(tt_gpu_probe PRIVATE host "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(tt_gpu_probe PRIVATE psprecomp_core tt_imgui dawn::webgpu_dawn ${TT_SDL3_TARGET} Threads::Threads)
tt_portable_runtime(tt_gpu_probe)
if(APPLE)
    target_link_libraries(tt_gpu_probe PRIVATE "-framework QuartzCore" "-framework Metal" "-framework Foundation")
endif()
tt_set_runtime_output(tt_gpu_probe)
tt_copy_gpu_runtime(tt_gpu_probe)
