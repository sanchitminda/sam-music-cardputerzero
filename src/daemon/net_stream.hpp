#pragma once
#include "miniaudio.h"

#include <string>

// Network audio stream: FFmpeg decodes on its own thread into a ring buffer, and
// the audio thread only reads that buffer, so a slow network can never block
// playback. Underruns output silence and report "buffering".
struct NetStream;

// Connects to `url` and starts decoding; keeps about `buffer_ms` of audio ready.
// Blocks while connecting, so call it off the main thread. nullptr + `err` on failure.
NetStream* net_open(const std::string& url, int buffer_ms, std::string& err);
void net_close(NetStream* ns);          // safe to call from any thread

ma_data_source* net_source(NetStream* ns);
bool net_buffering(NetStream* ns);
std::string net_title(NetStream* ns);   // radio "now playing" (ICY StreamTitle), or ""
