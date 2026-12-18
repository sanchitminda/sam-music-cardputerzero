cmake_minimum_required(VERSION 3.16)
project(cardputer-music LANGUAGES C CXX)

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

# Optional: FFmpeg for universal format support (AAC/M4A, Opus, Vorbis, WMA, ...).
# Without it the daemon still handles WAV/MP3/FLAC via miniaudio's built-in decoders.
pkg_check_modules(FFMPEG IMPORTED_TARGET libavformat libavcodec libavutil libswresample)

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
  src/daemon/miniaudio_impl.c
)
if(FFMPEG_FOUND)
  list(APPEND MUSICD_SRC src/daemon/ma_ffmpeg.cpp)
endif()
add_executable(cardputer-musicd ${MUSICD_SRC})
target_include_directories(cardputer-musicd PRIVATE
  ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/third_party)
target_link_libraries(cardputer-musicd PRIVATE Threads::Threads ${CMAKE_DL_LIBS} m)

# miniaudio is one huge translation unit. On low-RAM devices (e.g. the CM0 with
# ~350MB) compiling it at -O2 can invoke the OOM killer. Build it at -O1 and make
# GCC garbage-collect aggressively to keep peak compiler memory low.
set_source_files_properties(src/daemon/miniaudio_impl.c PROPERTIES
  COMPILE_OPTIONS "-O1;--param;ggc-min-expand=10;--param;ggc-min-heapsize=8192")

if(TAGLIB_FOUND)
  target_compile_definitions(cardputer-musicd PRIVATE HAVE_TAGLIB=1)
  target_link_libraries(cardputer-musicd PRIVATE PkgConfig::TAGLIB)
endif()
if(FFMPEG_FOUND)
  target_compile_definitions(cardputer-musicd PRIVATE HAVE_FFMPEG=1)
  target_link_libraries(cardputer-musicd PRIVATE PkgConfig::FFMPEG)
endif()

# ---- music : framebuffer UI client --------------------------------------
add_executable(cardputer-music
  src/ui/main.cpp
  src/ui/client.cpp
  src/ui/draw.cpp
  src/ui/text.cpp
  src/ui/input.cpp
  src/ui/views.cpp
  src/ui/art.cpp
  src/ui/settings.cpp
  src/ui/theme.cpp
  src/ui/stb_impl.cpp
)
target_include_directories(cardputer-music PRIVATE
  ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/third_party)
target_link_libraries(cardputer-music PRIVATE PkgConfig::FREETYPE Threads::Threads m)

install(TARGETS cardputer-music cardputer-musicd RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
# Icon lives under a package-named directory so it is submission-path-compliant.
# The launcher entry itself is created by the .deb postinst (see packaging/build-deb.sh).
install(FILES assets/sam-music.png DESTINATION ${CMAKE_INSTALL_DATADIR}/cardputer-music RENAME icon.png OPTIONAL)
