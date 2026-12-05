# Third-party libraries of the TT host: Dawn (WebGPU, the GE renderer on D3D12 / Vulkan / Metal), SDL3 (window,
# input, audio) and Dear ImGui (overlay). Versions follow Aurora (encounter/aurora), the renderer of the One Piece
# Unlimited Cruise recompilations, so both projects run the same Dawn and SDL builds.
#
# Both come through FetchContent. To build without network access, point FetchContent at copies on disk:
#   -DFETCHCONTENT_SOURCE_DIR_TT_DAWN=<extracted Dawn package: include/, lib/cmake/Dawn, bin/>
#   -DFETCHCONTENT_SOURCE_DIR_TT_SDL3=<SDL 3.4.10 source tree>
# TT_SDL3_PROVIDER=system uses an installed SDL3 (find_package) instead of building it.

include(FetchContent)

set(TT_DAWN_VERSION "v20260807.225922" CACHE STRING "Prebuilt Dawn release (https://github.com/encounter/dawn/releases)")
set(TT_SDL3_VERSION "3.4.10" CACHE STRING "SDL3 release (https://github.com/libsdl-org/SDL/releases)")
set(TT_SDL3_PROVIDER "source" CACHE STRING "SDL3 provider: source (build release ${TT_SDL3_VERSION}) or system")
set_property(CACHE TT_SDL3_PROVIDER PROPERTY STRINGS source system)

# ---- Dawn -----------------------------------------------------------------------------------------------------------
if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
    set(_tt_dawn_system windows)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    set(_tt_dawn_system darwin)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(_tt_dawn_system linux)
else()
    message(FATAL_ERROR "No prebuilt Dawn package for ${CMAKE_SYSTEM_NAME}")
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND CMAKE_OSX_ARCHITECTURES)
    set(_tt_arch "${CMAKE_OSX_ARCHITECTURES}")
else()
    set(_tt_arch "${CMAKE_SYSTEM_PROCESSOR}")
endif()
string(TOLOWER "${_tt_arch}" _tt_arch)
if(_tt_arch MATCHES "^(amd64|x86_64|x64)$")
    if(WIN32)
        set(_tt_dawn_arch amd64)
    else()
        set(_tt_dawn_arch x86_64)
    endif()
elseif(_tt_arch MATCHES "^(arm64|aarch64)$")
    if(_tt_dawn_system STREQUAL "linux")
        set(_tt_dawn_arch aarch64)
    else()
        set(_tt_dawn_arch arm64)
    endif()
else()
    message(FATAL_ERROR "No prebuilt Dawn package for architecture ${_tt_arch}")
endif()
set(_tt_dawn_url
    "https://github.com/encounter/dawn/releases/download/${TT_DAWN_VERSION}/dawn-${_tt_dawn_system}-${_tt_dawn_arch}.tar.gz")
set(_tt_dawn_hash "")
if(TT_DAWN_VERSION STREQUAL "v20260807.225922" AND _tt_dawn_system STREQUAL "windows" AND _tt_dawn_arch STREQUAL "amd64")
    # Same digest Aurora pins for this release.
    set(_tt_dawn_hash URL_HASH "SHA256=42a7a295c87b2e8a36312e2f84a5823aac63325e8e1d271bc7ced6f83bfb075f")
endif()
FetchContent_Declare(tt_dawn URL "${_tt_dawn_url}" ${_tt_dawn_hash} DOWNLOAD_EXTRACT_TIMESTAMP FALSE)
FetchContent_MakeAvailable(tt_dawn)
set(TT_DAWN_DIR "${tt_dawn_SOURCE_DIR}")
foreach(_tt_sub IN ITEMS dawn-install)
    if(IS_DIRECTORY "${tt_dawn_SOURCE_DIR}/${_tt_sub}")
        set(TT_DAWN_DIR "${tt_dawn_SOURCE_DIR}/${_tt_sub}")
    endif()
endforeach()
find_package(Threads QUIET)
set(_tt_dawn_config "")
foreach(_tt_path "${TT_DAWN_DIR}/lib/cmake/Dawn" "${TT_DAWN_DIR}/lib64/cmake/Dawn" "${TT_DAWN_DIR}/cmake/Dawn")
    if(EXISTS "${_tt_path}/DawnConfig.cmake")
        set(_tt_dawn_config "${_tt_path}")
        break()
    endif()
endforeach()
if(NOT _tt_dawn_config)
    message(FATAL_ERROR "Dawn package at ${TT_DAWN_DIR} has no DawnConfig.cmake")
endif()
set(CMAKE_FIND_PACKAGE_TARGETS_GLOBAL ON)
find_package(Dawn REQUIRED CONFIG PATHS "${_tt_dawn_config}" NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
set(CMAKE_FIND_PACKAGE_TARGETS_GLOBAL OFF)
if(NOT TARGET dawn::webgpu_dawn)
    message(FATAL_ERROR "Dawn package at ${TT_DAWN_DIR} does not define dawn::webgpu_dawn")
endif()
# Runtime files to put next to the executables (webgpu_dawn.dll, dxcompiler.dll, dxil.dll on Windows).
file(GLOB TT_DAWN_RUNTIME_FILES "${TT_DAWN_DIR}/bin/*.dll" "${TT_DAWN_DIR}/lib/*.dylib" "${TT_DAWN_DIR}/lib/*.so*")
message(STATUS "TT: Dawn ${TT_DAWN_VERSION} from ${TT_DAWN_DIR}")

# ---- SDL3 -----------------------------------------------------------------------------------------------------------
if(TT_SDL3_PROVIDER STREQUAL "system")
    find_package(SDL3 REQUIRED CONFIG)
    if(TARGET SDL3::SDL3-static)
        set(TT_SDL3_TARGET SDL3::SDL3-static)
    else()
        set(TT_SDL3_TARGET SDL3::SDL3)
    endif()
else()
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    set(SDL_TESTS OFF CACHE BOOL "" FORCE)
    set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
    set(SDL_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
    # TTNative needs video, events, audio, gamepads and threads; the camera, GPU and sensor subsystems stay out.
    set(SDL_CAMERA OFF CACHE BOOL "" FORCE)
    set(SDL_GPU OFF CACHE BOOL "" FORCE)
    set(SDL_RENDER ON CACHE BOOL "" FORCE)
    set(_tt_sdl3_hash "")
    if(TT_SDL3_VERSION STREQUAL "3.4.10")
        set(_tt_sdl3_hash URL_HASH "SHA256=12b34280415ec8418c864408b93d008a20a6530687ee613d60bfbd20411f2785")
    endif()
    FetchContent_Declare(tt_sdl3
        URL "https://github.com/libsdl-org/SDL/releases/download/release-${TT_SDL3_VERSION}/SDL3-${TT_SDL3_VERSION}.tar.gz"
        ${_tt_sdl3_hash}
        DOWNLOAD_EXTRACT_TIMESTAMP FALSE)
    FetchContent_MakeAvailable(tt_sdl3)
    set(TT_SDL3_TARGET SDL3::SDL3-static)
endif()
message(STATUS "TT: SDL3 (${TT_SDL3_PROVIDER}) target ${TT_SDL3_TARGET}")

# ---- FFmpeg 7.1 (movies, ATRAC3) -------------------------------------------------------------------------------------
# Windows: the LGPL shared build in third_party/ffmpeg (fetched when a clean checkout has only its headers). Linux: the same BtbN build (autobuild-2026-07-31-14-10)
# for the target architecture, fetched like Dawn. macOS: an installed FFmpeg 7 (Homebrew `ffmpeg@7`), found through
# TT_FFMPEG_DIR or the default prefixes. TT_FFMPEG_DIR=<dir with include/ and lib/> overrides all of them.
set(TT_FFMPEG_DIR "" CACHE PATH "FFmpeg 7 install (include/, lib/); empty = the platform default")
set(_tt_ffmpeg_libs avcodec avformat avutil swresample swscale)
if(NOT TT_FFMPEG_DIR)
    if(WIN32 AND EXISTS "${TT_PROFILE_DIR}/third_party/ffmpeg/lib/avcodec.lib")
        set(TT_FFMPEG_DIR "${TT_PROFILE_DIR}/third_party/ffmpeg")
    elseif(WIN32)
        # A clean checkout has only the headers there (.lib/.dll are not committed): fetch the same build.
        FetchContent_Declare(tt_ffmpeg
            URL "https://github.com/BtbN/FFmpeg-Builds/releases/download/autobuild-2026-07-31-14-10/ffmpeg-n7.1.5-12-g1fdbca85aa-win64-lgpl-shared-7.1.zip"
            URL_HASH "SHA256=0f376f96fb38554ccefb1b2ae9c7c6a7b351f0e60a372b38262c320e8392c5d0"
            DOWNLOAD_EXTRACT_TIMESTAMP FALSE)
        FetchContent_MakeAvailable(tt_ffmpeg)
        set(TT_FFMPEG_DIR "${tt_ffmpeg_SOURCE_DIR}")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        if(_tt_arch MATCHES "^(arm64|aarch64)$")
            set(_tt_ffmpeg_platform linuxarm64)
        else()
            set(_tt_ffmpeg_platform linux64)
        endif()
        FetchContent_Declare(tt_ffmpeg
            URL "https://github.com/BtbN/FFmpeg-Builds/releases/download/autobuild-2026-07-31-14-10/ffmpeg-n7.1.5-12-g1fdbca85aa-${_tt_ffmpeg_platform}-lgpl-shared-7.1.tar.xz"
            DOWNLOAD_EXTRACT_TIMESTAMP FALSE)
        FetchContent_MakeAvailable(tt_ffmpeg)
        set(TT_FFMPEG_DIR "${tt_ffmpeg_SOURCE_DIR}")
    endif()
endif()
set(TT_FFMPEG_INCLUDE_DIR "")
set(TT_FFMPEG_LIBRARIES "")
set(TT_FFMPEG_RUNTIME_FILES "")
if(WIN32)
    set(TT_FFMPEG_INCLUDE_DIR "${TT_FFMPEG_DIR}/include")
    foreach(_lib IN LISTS _tt_ffmpeg_libs)
        list(APPEND TT_FFMPEG_LIBRARIES "${TT_FFMPEG_DIR}/lib/${_lib}.lib")
    endforeach()
    file(GLOB TT_FFMPEG_RUNTIME_FILES "${TT_FFMPEG_DIR}/bin/*.dll")
else()
    set(_tt_ffmpeg_hints "")
    if(TT_FFMPEG_DIR)
        list(APPEND _tt_ffmpeg_hints "${TT_FFMPEG_DIR}")
    endif()
    if(APPLE)
        list(APPEND _tt_ffmpeg_hints /opt/homebrew/opt/ffmpeg@7 /usr/local/opt/ffmpeg@7 /opt/homebrew /usr/local)
    endif()
    # The empty normal variable set above would count as a result: find_path (CMP0125) would then skip the search and
    # leave the include directory empty. Search with only the cache entry in play.
    unset(TT_FFMPEG_INCLUDE_DIR)
    find_path(TT_FFMPEG_INCLUDE_DIR libavcodec/avcodec.h HINTS ${_tt_ffmpeg_hints} PATH_SUFFIXES include REQUIRED)
    foreach(_lib IN LISTS _tt_ffmpeg_libs)
        find_library(TT_FFMPEG_${_lib} NAMES ${_lib} HINTS ${_tt_ffmpeg_hints} PATH_SUFFIXES lib REQUIRED)
        list(APPEND TT_FFMPEG_LIBRARIES "${TT_FFMPEG_${_lib}}")
    endforeach()
    if(TT_FFMPEG_DIR)
        file(GLOB TT_FFMPEG_RUNTIME_FILES "${TT_FFMPEG_DIR}/lib/lib*.so*" "${TT_FFMPEG_DIR}/lib/lib*.dylib")
    endif()
endif()
message(STATUS "TT: FFmpeg from ${TT_FFMPEG_INCLUDE_DIR}")

# ---- Dear ImGui (vendored, third_party/imgui) -------------------------------------------------------------------------
set(TT_IMGUI_DIR "${TT_PROFILE_DIR}/third_party/imgui")
add_library(tt_imgui STATIC
    "${TT_IMGUI_DIR}/imgui.cpp"
    "${TT_IMGUI_DIR}/imgui_draw.cpp"
    "${TT_IMGUI_DIR}/imgui_tables.cpp"
    "${TT_IMGUI_DIR}/imgui_widgets.cpp"
    "${TT_IMGUI_DIR}/backends/imgui_impl_wgpu.cpp")
target_include_directories(tt_imgui PUBLIC "${TT_IMGUI_DIR}")
target_compile_definitions(tt_imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS PRIVATE IMGUI_IMPL_WEBGPU_BACKEND_DAWN)
target_link_libraries(tt_imgui PUBLIC dawn::webgpu_dawn)
set_target_properties(tt_imgui PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Copies the Dawn runtime next to a target's executable.
function(tt_copy_gpu_runtime target)
    foreach(_tt_file IN LISTS TT_DAWN_RUNTIME_FILES TT_FFMPEG_RUNTIME_FILES)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_tt_file}" "$<TARGET_FILE_DIR:${target}>")
    endforeach()
endfunction()
