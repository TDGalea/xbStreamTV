cmake_minimum_required(VERSION 3.16)
project(xboxstream C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

# SS4S (hardware A/V output via webOS NDL, as used by Moonlight). Fetched into third_party/.
set(SS4S_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(SS4S_ENABLE_SAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../third_party/ss4s ss4s EXCLUDE_FROM_ALL)

# SDL2 with the webOS Wayland driver (webosbrew/SDL-webOS release, fetched into third_party/).
# The SDK's own SDL2 only has the dummy video driver, and the TV's system SDL2 is 2.0.4.
set(SDL2_WEBOS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/sdl2-webos)
add_library(SDL2 SHARED IMPORTED)
set_target_properties(SDL2 PROPERTIES
        IMPORTED_LOCATION ${SDL2_WEBOS_DIR}/lib/libSDL2-2.0.so.0
        INTERFACE_INCLUDE_DIRECTORIES ${SDL2_WEBOS_DIR}/include)

# Milestone test: SDL window + NDL hardware decode of an Annex B H.264 file.
add_executable(decode_test src/decode_test.c)
target_link_libraries(decode_test PRIVATE ss4s SDL2)

# The app runs bin/<program> directly, so find bundled libs (SDL2, SS4S modules) in ../lib.
# DT_RPATH (not RUNPATH) so it also applies to dlopen()ed SS4S modules' dependencies.
set_target_properties(decode_test PROPERTIES BUILD_RPATH "\$ORIGIN/../lib" INSTALL_RPATH "\$ORIGIN/../lib")
target_link_options(decode_test PRIVATE -Wl,--disable-new-dtags)
