#include "daemon/net_stream.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <new>
#include <thread>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}

struct NetStream {
    ma_data_source_base ds;   // MUST be first
    AVFormatContext* fmt = nullptr;
    AVCodecContext* codec = nullptr;
    SwrContext* swr = nullptr;
    AVPacket* pkt = nullptr;
    AVFrame* frame = nullptr;
    int si = -1;
    ma_uint32 ch = 2, rate = 48000;
    ma_uint64 length = 0;

    // Ring buffer of interleaved f32 frames, guarded by `mu`.
    std::mutex mu;
    std::condition_variable cv;
    std::vector<float> ring;
    size_t cap = 0, rpos = 0, wpos = 0, count = 0;   // in frames
    unsigned gen = 0;                                 // bumped on seek; stale writes dropped
    size_t resume_at = 0;                             // frames needed to leave buffering
    ma_uint64 cursor = 0;                             // frames handed to the audio thread

    std::thread th;
    std::atomic<bool> stop{false}, eof{false}, buffering{true};
    std::atomic<long long> seek_to{-1};

    std::mutex title_mu;
    std::string title;
};

namespace {

int interrupt_cb(void* p) { return ((NetStream*)p)->stop.load() ? 1 : 0; }

void free_ffmpeg(NetStream* s) {
    if (s->swr) swr_free(&s->swr);
    if (s->codec) avcodec_free_context(&s->codec);
    if (s->fmt) avformat_close_input(&s->fmt);
    if (s->pkt) av_packet_free(&s->pkt);
    if (s->frame) av_frame_free(&s->frame);
}

// Copy `n` frames into the ring if `g` is still the current generation.
void push(NetStream* s, const float* src, size_t n, unsigned g) {
    std::unique_lock<std::mutex> lk(s->mu);
    while (n > 0 && !s->stop) {
        if (g != s->gen) return;                       // a seek happened meanwhile
        const size_t free = s->cap - s->count;
        if (free == 0) { s->cv.wait_for(lk, std::chrono::milliseconds(50)); continue; }
        size_t k = std::min(n, free);
        size_t first = std::min(k, s->cap - s->wpos);
        std::memcpy(&s->ring[s->wpos * s->ch], src, first * s->ch * sizeof(float));
        if (k > first) std::memcpy(&s->ring[0], src + first * s->ch, (k - first) * s->ch * sizeof(float));
        s->wpos = (s->wpos + k) % s->cap;
        s->count += k;
        src += k * s->ch;
        n -= k;
    }
}

void update_title(NetStream* s) {
    if (!s->fmt || !s->fmt->pb) return;
    uint8_t* meta = nullptr;
    if (av_opt_get(s->fmt->pb, "icy_metadata_packet", AV_OPT_SEARCH_CHILDREN, &meta) < 0 || !meta) return;
    std::string m((const char*)meta);
    av_free(meta);
    const size_t a = m.find("StreamTitle='");
    if (a == std::string::npos) return;
    const size_t b = m.find("';", a + 13);
    std::lock_guard<std::mutex> lk(s->title_mu);
    s->title = m.substr(a + 13, b == std::string::npos ? std::string::npos : b - (a + 13));
}

void decode_loop(NetStream* s) {
    std::vector<float> tmp;
    auto last_title = std::chrono::steady_clock::now();
    while (!s->stop) {
        const long long sk = s->seek_to.exchange(-1);
        if (sk >= 0) {
            AVRational tb = s->fmt->streams[s->si]->time_base;
            int64_t ts = av_rescale_q(sk, AVRational{1, (int)s->rate}, tb);
            av_seek_frame(s->fmt, s->si, ts, AVSEEK_FLAG_BACKWARD);   // radio can't seek: ignored
            avcodec_flush_buffers(s->codec);
            s->eof = false;
        }
        unsigned g;
        { std::lock_guard<std::mutex> lk(s->mu); g = s->gen; }
        if (s->eof) { std::this_thread::sleep_for(std::chrono::milliseconds(50)); continue; }

        const int r = av_read_frame(s->fmt, s->pkt);
        if (r < 0) {
            if (s->stop) break;
            avcodec_send_packet(s->codec, nullptr);   // drain what's left, then stop
        } else if (s->pkt->stream_index != s->si) {
            av_packet_unref(s->pkt);
            continue;
        } else {
            avcodec_send_packet(s->codec, s->pkt);
            av_packet_unref(s->pkt);
        }
        for (;;) {
            const int rr = avcodec_receive_frame(s->codec, s->frame);
            if (rr < 0) break;
            int maxOut = swr_get_out_samples(s->swr, s->frame->nb_samples);
            if (maxOut <= 0) maxOut = s->frame->nb_samples;
            tmp.resize((size_t)maxOut * s->ch);
            uint8_t* out = (uint8_t*)tmp.data();
            const int conv = swr_convert(s->swr, &out, maxOut,
                                         (const uint8_t**)s->frame->extended_data, s->frame->nb_samples);
            av_frame_unref(s->frame);
            if (conv > 0) push(s, tmp.data(), (size_t)conv, g);
        }
        if (r < 0) s->eof = true;

        const auto now = std::chrono::steady_clock::now();
        if (now - last_title > std::chrono::seconds(2)) { update_title(s); last_title = now; }
    }
}

// ---- miniaudio data source (audio thread) ----

ma_result ns_read(ma_data_source* pDS, void* pOut, ma_uint64 frameCount, ma_uint64* pRead) {
    NetStream* s = (NetStream*)pDS;
    float* o = (float*)pOut;
    size_t got = 0;
    bool at_end = false;
    {
        std::lock_guard<std::mutex> lk(s->mu);
        // While buffering, play silence until enough audio has arrived.
        if (s->buffering && (s->count >= s->resume_at || s->eof)) s->buffering = false;
        if (!s->buffering) {
            got = std::min((size_t)frameCount, s->count);
            size_t first = std::min(got, s->cap - s->rpos);
            std::memcpy(o, &s->ring[s->rpos * s->ch], first * s->ch * sizeof(float));
            if (got > first) std::memcpy(o + first * s->ch, &s->ring[0], (got - first) * s->ch * sizeof(float));
            s->rpos = (s->rpos + got) % s->cap;
            s->count -= got;
            s->cursor += got;
            if (got < frameCount) {
                if (s->eof) at_end = (got == 0);
                else s->buffering = true;              // ran dry mid-stream
            }
        }
    }
    s->cv.notify_one();
    if (at_end) { if (pRead) *pRead = 0; return MA_AT_END; }
    if (got < frameCount && !s->eof)                     // pad the gap with silence
        std::memset(o + got * s->ch, 0, (size_t)(frameCount - got) * s->ch * sizeof(float));
    if (pRead) *pRead = s->eof ? got : frameCount;
    return MA_SUCCESS;
}

ma_result ns_seek(ma_data_source* pDS, ma_uint64 frameIndex) {
    NetStream* s = (NetStream*)pDS;
    {
        std::lock_guard<std::mutex> lk(s->mu);
        ++s->gen;
        s->rpos = s->wpos = s->count = 0;
        s->cursor = frameIndex;
        s->buffering = true;
    }
    s->seek_to = (long long)frameIndex;
    s->eof = false;
    s->cv.notify_all();
    return MA_SUCCESS;
}

ma_result ns_format(ma_data_source* pDS, ma_format* pFormat, ma_uint32* pCh, ma_uint32* pRate,
                    ma_channel* pMap, size_t mapCap) {
    NetStream* s = (NetStream*)pDS;
    if (pFormat) *pFormat = ma_format_f32;
    if (pCh) *pCh = s->ch;
    if (pRate) *pRate = s->rate;
    if (pMap) ma_channel_map_init_standard(ma_standard_channel_map_default, pMap, mapCap, s->ch);
    return MA_SUCCESS;
}

ma_result ns_cursor(ma_data_source* pDS, ma_uint64* pCursor) {
    NetStream* s = (NetStream*)pDS;
    std::lock_guard<std::mutex> lk(s->mu);
    if (pCursor) *pCursor = s->cursor;
    return MA_SUCCESS;
}

ma_result ns_length(ma_data_source* pDS, ma_uint64* pLength) {
    NetStream* s = (NetStream*)pDS;
    if (pLength) *pLength = s->length;
    return s->length > 0 ? MA_SUCCESS : MA_NOT_IMPLEMENTED;
}

ma_data_source_vtable g_ns_vtable = {ns_read, ns_seek, ns_format, ns_cursor, ns_length, nullptr, 0};

} // namespace

NetStream* net_open(const std::string& url, int buffer_ms, std::string& err) {
    NetStream* s = new (std::nothrow) NetStream();
    if (!s) { err = "out of memory"; return nullptr; }
    auto fail = [&](const char* why) { err = why; free_ffmpeg(s); delete s; return (NetStream*)nullptr; };

    s->fmt = avformat_alloc_context();
    if (!s->fmt) return fail("out of memory");
    s->fmt->interrupt_callback.callback = interrupt_cb;
    s->fmt->interrupt_callback.opaque = s;

    AVDictionary* opts = nullptr;
    av_dict_set(&opts, "reconnect", "1", 0);
    av_dict_set(&opts, "reconnect_streamed", "1", 0);
    av_dict_set(&opts, "reconnect_delay_max", "5", 0);
    av_dict_set(&opts, "rw_timeout", "15000000", 0);   // microseconds
    av_dict_set(&opts, "user_agent", "SaM-Music/2.0", 0);
    av_dict_set(&opts, "icy", "1", 0);
    const int orc = avformat_open_input(&s->fmt, url.c_str(), nullptr, &opts);
    av_dict_free(&opts);
    if (orc < 0) { s->fmt = nullptr; return fail("could not connect"); }
    if (avformat_find_stream_info(s->fmt, nullptr) < 0) return fail("unreadable stream");

    s->si = av_find_best_stream(s->fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (s->si < 0) return fail("no audio in stream");
    AVStream* st = s->fmt->streams[s->si];
    const AVCodec* dec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!dec) return fail("unsupported format");
    s->codec = avcodec_alloc_context3(dec);
    if (!s->codec) return fail("out of memory");
    avcodec_parameters_to_context(s->codec, st->codecpar);
    if (avcodec_open2(s->codec, dec, nullptr) < 0) return fail("decoder failed");

    s->ch = s->codec->ch_layout.nb_channels > 0 ? (ma_uint32)s->codec->ch_layout.nb_channels : 2;
    if (s->ch > 2) s->ch = 2;
    s->rate = s->codec->sample_rate > 0 ? (ma_uint32)s->codec->sample_rate : 48000;

    AVChannelLayout outL, inL;
    av_channel_layout_default(&outL, (int)s->ch);
    if (av_channel_layout_check(&s->codec->ch_layout)) av_channel_layout_copy(&inL, &s->codec->ch_layout);
    else av_channel_layout_default(&inL, s->codec->ch_layout.nb_channels > 0 ? s->codec->ch_layout.nb_channels : 2);
    const bool swr_ok = swr_alloc_set_opts2(&s->swr, &outL, AV_SAMPLE_FMT_FLT, (int)s->rate, &inL,
                                            s->codec->sample_fmt, s->codec->sample_rate, 0, nullptr) >= 0 &&
                        swr_init(s->swr) >= 0;
    av_channel_layout_uninit(&outL);
    av_channel_layout_uninit(&inL);
    if (!swr_ok) return fail("resampler failed");

    s->pkt = av_packet_alloc();
    s->frame = av_frame_alloc();
    if (!s->pkt || !s->frame) return fail("out of memory");

    if (st->duration != AV_NOPTS_VALUE && st->duration > 0)
        s->length = (ma_uint64)av_rescale_q(st->duration, st->time_base, AVRational{1, (int)s->rate});
    else if (s->fmt->duration > 0)
        s->length = (ma_uint64)(s->fmt->duration * (int64_t)s->rate / AV_TIME_BASE);

    const size_t want = (size_t)s->rate * (size_t)(buffer_ms > 500 ? buffer_ms : 500) / 1000;
    s->cap = want + 16384;                       // room for one decoded frame on top
    s->ring.assign(s->cap * s->ch, 0.0f);
    s->resume_at = std::min(want, (size_t)s->rate);   // start once ~1 s is ready

    ma_data_source_config dsc = ma_data_source_config_init();
    dsc.vtable = &g_ns_vtable;
    if (ma_data_source_init(&dsc, &s->ds) != MA_SUCCESS) return fail("audio setup failed");

    s->th = std::thread(decode_loop, s);
    return s;
}

void net_close(NetStream* s) {
    if (!s) return;
    s->stop = true;
    s->cv.notify_all();
    if (s->th.joinable()) s->th.join();
    ma_data_source_uninit(&s->ds);
    free_ffmpeg(s);
    delete s;
}

ma_data_source* net_source(NetStream* s) { return &s->ds; }
bool net_buffering(NetStream* s) { return s && s->buffering.load(); }
std::string net_title(NetStream* s) {
    if (!s) return "";
    std::lock_guard<std::mutex> lk(s->title_mu);
    return s->title;
}
