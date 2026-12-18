#pragma once
// FFmpeg-backed decoding backend for miniaudio. Registering this with a
// ma_decoder gives near-universal format support (AAC/M4A, Opus, Vorbis, WMA,
// ALAC, ...) on top of miniaudio's built-in WAV/MP3/FLAC.
#include "miniaudio.h"

#ifdef __cplusplus
extern "C" {
#endif

extern ma_decoding_backend_vtable g_ma_ffmpeg_backend;

#ifdef __cplusplus
}
#endif
