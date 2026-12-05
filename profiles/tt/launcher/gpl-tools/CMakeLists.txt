# The setup's decryption helpers, GPL-3.0 (LICENSE): built against pspdecrypt (https://github.com/John-K/pspdecrypt,
# GPL-3.0) at a pinned commit. A separate project, not part of the MIT build: the setup runs them as programs.
#
#   cmake -S profiles/tt/launcher/gpl-tools -B out/gpl-tools -G Ninja -DCMAKE_BUILD_TYPE=Release
#   cmake --build out/gpl-tools
#
# Offline: -DFETCHCONTENT_SOURCE_DIR_PSPDECRYPT=<checkout of that commit>.
cmake_minimum_required(VERSION 3.24)
project(tt_gpl_tools C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

set(TT_PSPDECRYPT_COMMIT "c156627db7634d395c380c0a9589130f603307fc" CACHE STRING "pspdecrypt commit (2024-06-07)")
include(FetchContent)
FetchContent_Declare(pspdecrypt
    URL "https://github.com/John-K/pspdecrypt/archive/${TT_PSPDECRYPT_COMMIT}.tar.gz"
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE)
FetchContent_GetProperties(pspdecrypt)
if(NOT pspdecrypt_POPULATED)
    FetchContent_Populate(pspdecrypt)
endif()
set(PSPDECRYPT_DIR "${pspdecrypt_SOURCE_DIR}")

add_library(tt_libkirk STATIC
    "${PSPDECRYPT_DIR}/libkirk/AES.c"
    "${PSPDECRYPT_DIR}/libkirk/amctrl.c"
    "${PSPDECRYPT_DIR}/libkirk/bn.c"
    "${PSPDECRYPT_DIR}/libkirk/ec.c"
    "${PSPDECRYPT_DIR}/libkirk/kirk_engine.c"
    "${PSPDECRYPT_DIR}/libkirk/SHA1.c")
target_include_directories(tt_libkirk PUBLIC "${PSPDECRYPT_DIR}")

# EBOOT.BIN / PRX -> ELF (KIRK).
add_executable(psp_prxdec psp_prxdec.cpp
    "${PSPDECRYPT_DIR}/PrxDecrypter.cpp"
    "${PSPDECRYPT_DIR}/kl4e.c"
    "${PSPDECRYPT_DIR}/libLZR.c")
target_link_libraries(psp_prxdec PRIVATE tt_libkirk)

# PGD (DNAS) file -> plaintext (amctrl).
add_executable(tt_pgd_decrypt tt_pgd_decrypt.cpp)
target_link_libraries(tt_pgd_decrypt PRIVATE tt_libkirk)

foreach(tool psp_prxdec tt_pgd_decrypt)
    if(MINGW)
        # Self-contained: no libc++ / libunwind DLLs next to it.
        target_link_options(${tool} PRIVATE -static)
    endif()
endforeach()
install(TARGETS psp_prxdec tt_pgd_decrypt RUNTIME DESTINATION bin)
install(FILES LICENSE README.md DESTINATION share/tt-gpl-tools)
