cmake_minimum_required(VERSION 3.16)
project(sam-music LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_FLAGS_RELEASE "-O2")

include(GNUInstallDirs)
find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)

# UI renders directly to the Linux framebuffer and uses FreeType for text.
# (This device's launcher and native apps draw to /dev/fb0, not via SDL/Wayland.)
pkg_check_modules(FREETYPE REQUIRED IMPORTED_TARGET freetype2)

# Optional: real audio tags (title/artist/album). Falls back to filename if absent.
pkg_check_modules(TAGLIB IMPORTED_TARGET taglib)

# FFmpeg decodes every format (AAC/M4A, Opus, Vorbis, WMA, ...) and plays network
# streams (servers, internet radio), so it is required.
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libavutil libswresample)

# cJSON reads/writes the sources file and server API replies; libcurl talks to servers.
pkg_check_modules(CJSON REQUIRED IMPORTED_TARGET libcjson)
pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)

set(MINIAUDIO_HEADER "${CMAKE_SOURCE_DIR}/third_party/miniaudio.h")
if(NOT EXISTS "${MINIAUDIO_HEADER}")
  message(FATAL_ERROR
    "third_party/miniaudio.h is missing. Run ./scripts/fetch_deps.sh first.")
endif()

# ---- musicd : headless audio daemon -------------------------------------
set(MUSICD_SRC
  src/daemon/main.cpp
  src/daemon/library.cpp
  src/daemon/player.cpp
  src/daemon/server.cpp
  src/daemon/config.cpp
  src/daemon/source.cpp
  src/daemon/source_subsonic.cpp
  src/daemon/source_jellyfin.cpp
  src/daemon/http.cpp
  src/daemon/net_stream.cpp
  src/daemon/webserver.cpp
  src/daemon/ma_ffmpeg.cpp
  src/daemon/miniaudio_impl.c
)
add_executable(cardputer-musicd ${MUSICD_SRC})
set_target_properties(cardputer-musicd PROPERTIES OUTPUT_NAME sam-musicd)
target_include_directories(cardputer-musicd PRIVATE
  ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/third_party)
target_link_libraries(cardputer-musicd PRIVATE Threads::Threads ${CMAKE_DL_LIBS} m
  PkgConfig::FFMPEG PkgConfig::CJSON PkgConfig::CURL)
target_compile_definitions(cardputer-musicd PRIVATE HAVE_FFMPEG=1)

# miniaudio is one huge translation unit. On low-RAM devices (e.g. the CM0 with
# ~350MB) compiling it at -O2 can invoke the OOM killer. Build it at -O1 and make
# GCC garbage-collect aggressively to keep peak compiler memory low.
set_source_files_properties(src/daemon/miniaudio_impl.c PROPERTIES
  COMPILE_OPTIONS "-O1;--param;ggc-min-expand=10;--param;ggc-min-heapsize=8192")

if(TAGLIB_FOUND)
  target_compile_definitions(cardputer-musicd PRIVATE HAVE_TAGLIB=1)
  target_link_libraries(cardputer-musicd PRIVATE PkgConfig::TAGLIB)
endif()

# ---- music : framebuffer UI client --------------------------------------
add_executable(cardputer-music
  src/ui/main.cpp
  src/ui/client.cpp
  src/ui/draw.cpp
  src/ui/text.cpp
  src/ui/input.cpp
  src/ui/views.cpp
  src/ui/icons.cpp
  src/ui/centerpiece.cpp
  src/ui/art.cpp
  src/ui/settings.cpp
  src/ui/settings_pages.cpp
  src/ui/theme.cpp
  src/ui/stb_impl.cpp
)
set_target_properties(cardputer-music PROPERTIES OUTPUT_NAME sam-music)
target_include_directories(cardputer-music PRIVATE
  ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/third_party)
target_link_libraries(cardputer-music PRIVATE PkgConfig::FREETYPE Threads::Threads m)

install(TARGETS cardputer-music cardputer-musicd RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
# Ship the launcher entry + icon directly (store apps must provide the APPLaunch
# .desktop; names are package-name-prefixed to satisfy the path policy). dpkg
# installs/removes them, so no maintainer scripts are needed.
install(FILES packaging/sam-music.desktop
        DESTINATION ${CMAKE_INSTALL_DATADIR}/APPLaunch/applications)
install(FILES assets/sam-music.png
        DESTINATION ${CMAKE_INSTALL_DATADIR}/APPLaunch/share/images
        RENAME sam-music.png)
