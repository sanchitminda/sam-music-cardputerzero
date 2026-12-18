#include "daemon/ma_ffmpeg.h"

#include <new>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}

namespace {

struct Ffmpeg {
    ma_data_source_base ds;  // MUST be first
    AVFormatContext* fmt = nullptr;
    AVCodecContext* codec = nullptr;
    SwrContext* swr = nullptr;
    AVPacket* pkt = nullptr;
    AVFrame* frame = nullptr;
    int stream_index = -1;
    ma_uint32 channels = 2;
    ma_uint32 sampleRate = 48000;
    ma_uint64 cursor = 0;
    ma_uint64 length = 0;
    std::vector<float> buf;  // interleaved f32 leftover
    size_t buf_pos = 0;      // in frames
    bool eof = false;
};

// Decode more audio into buf. Returns true if buf has unread frames afterwards.
bool fill(Ffmpeg* f) {
    if (f->buf_pos < f->buf.size() / f->channels) return true;
    f->buf.clear();
    f->buf_pos = 0;

    while (f->buf.empty()) {
        int r = av_read_frame(f->fmt, f->pkt);
        if (r < 0) {
            avcodec_send_packet(f->codec, nullptr);  // enter drain mode
        } else if (f->pkt->stream_index != f->stream_index) {
            av_packet_unref(f->pkt);
            continue;
        } else {
            if (avcodec_send_packet(f->codec, f->pkt) < 0) { av_packet_unref(f->pkt); continue; }
            av_packet_unref(f->pkt);
        }

        bool drained = false;
        for (;;) {
            int rr = avcodec_receive_frame(f->codec, f->frame);
            if (rr == AVERROR(EAGAIN)) break;
            if (rr == AVERROR_EOF || rr < 0) { f->eof = true; drained = true; break; }

            int maxOut = swr_get_out_samples(f->swr, f->frame->nb_samples);
            if (maxOut < 0) maxOut = f->frame->nb_samples;
            size_t base = f->buf.size();
            f->buf.resize(base + (size_t)maxOut * f->channels);
            uint8_t* out = (uint8_t*)(f->buf.data() + base);
            int conv = swr_convert(f->swr, &out, maxOut,
                                   (const uint8_t**)f->frame->extended_data, f->frame->nb_samples);
            if (conv < 0) { f->buf.resize(base); }
            else f->buf.resize(base + (size_t)conv * f->channels);
            av_frame_unref(f->frame);
        }

        if (!f->buf.empty()) return true;
        if (r < 0 || drained) return false;  // genuine EOF with nothing left
    }
    return !f->buf.empty();
}

ma_result ff_read(ma_data_source* pDS, void* pOut, ma_uint64 frameCount, ma_uint64* pRead) {
    Ffmpeg* f = (Ffmpeg*)pDS;
    float* o = (float*)pOut;
    ma_uint64 done = 0;
    while (done < frameCount) {
        size_t avail = f->buf.size() / f->channels - f->buf_pos;
        if (avail == 0) {
            if (!fill(f)) break;
            avail = f->buf.size() / f->channels - f->buf_pos;
            if (avail == 0) break;
        }
        ma_uint64 n = avail < (frameCount - done) ? avail : (frameCount - done);
        memcpy(o + done * f->channels, f->buf.data() + f->buf_pos * f->channels,
               (size_t)n * f->channels * sizeof(float));
        f->buf_pos += (size_t)n;
        done += n;
    }
    f->cursor += done;
    if (pRead) *pRead = done;
    return done > 0 ? MA_SUCCESS : MA_AT_END;
}

ma_result ff_seek(ma_data_source* pDS, ma_uint64 frameIndex) {
    Ffmpeg* f = (Ffmpeg*)pDS;
    AVRational tb = f->fmt->streams[f->stream_index]->time_base;
    int64_t ts = av_rescale_q((int64_t)frameIndex, AVRational{1, (int)f->sampleRate}, tb);
    if (av_seek_frame(f->fmt, f->stream_index, ts, AVSEEK_FLAG_BACKWARD) < 0)
        return MA_ERROR;
    avcodec_flush_buffers(f->codec);
    f->buf.clear();
    f->buf_pos = 0;
    f->eof = false;
    f->cursor = frameIndex;
    return MA_SUCCESS;
}

ma_result ff_get_format(ma_data_source* pDS, ma_format* pFormat, ma_uint32* pCh,
                        ma_uint32* pRate, ma_channel* pMap, size_t mapCap) {
    Ffmpeg* f = (Ffmpeg*)pDS;
    if (pFormat) *pFormat = ma_format_f32;
    if (pCh) *pCh = f->channels;
    if (pRate) *pRate = f->sampleRate;
    if (pMap) ma_channel_map_init_standard(ma_standard_channel_map_default, pMap, mapCap, f->channels);
    return MA_SUCCESS;
}

ma_result ff_get_cursor(ma_data_source* pDS, ma_uint64* pCursor) {
    Ffmpeg* f = (Ffmpeg*)pDS;
    if (pCursor) *pCursor = f->cursor;
    return MA_SUCCESS;
}

ma_result ff_get_length(ma_data_source* pDS, ma_uint64* pLength) {
    Ffmpeg* f = (Ffmpeg*)pDS;
    if (pLength) *pLength = f->length;
    return f->length > 0 ? MA_SUCCESS : MA_NOT_IMPLEMENTED;
}

ma_data_source_vtable g_ff_ds_vtable = {
    ff_read, ff_seek, ff_get_format, ff_get_cursor, ff_get_length, nullptr, 0,
};

void ff_cleanup(Ffmpeg* f) {
    if (f->swr) swr_free(&f->swr);
    if (f->codec) avcodec_free_context(&f->codec);
    if (f->fmt) avformat_close_input(&f->fmt);
    if (f->pkt) av_packet_free(&f->pkt);
    if (f->frame) av_frame_free(&f->frame);
    delete f;
}

ma_result ff_init_file(void* pUser, const char* path, const ma_decoding_backend_config* pConfig,
                       const ma_allocation_callbacks* pAC, ma_data_source** ppBackend) {
    (void)pUser; (void)pConfig; (void)pAC;
    Ffmpeg* f = new (std::nothrow) Ffmpeg();
    if (!f) return MA_OUT_OF_MEMORY;

    if (avformat_open_input(&f->fmt, path, nullptr, nullptr) < 0) { delete f; return MA_INVALID_FILE; }
    if (avformat_find_stream_info(f->fmt, nullptr) < 0) { ff_cleanup(f); return MA_INVALID_FILE; }

    int si = av_find_best_stream(f->fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (si < 0) { ff_cleanup(f); return MA_NO_DATA_AVAILABLE; }
    f->stream_index = si;
    AVStream* st = f->fmt->streams[si];

    const AVCodec* dec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!dec) { ff_cleanup(f); return MA_NOT_IMPLEMENTED; }
    f->codec = avcodec_alloc_context3(dec);
    if (!f->codec) { ff_cleanup(f); return MA_OUT_OF_MEMORY; }
    avcodec_parameters_to_context(f->codec, st->codecpar);
    if (avcodec_open2(f->codec, dec, nullptr) < 0) { ff_cleanup(f); return MA_ERROR; }

    f->channels = f->codec->ch_layout.nb_channels > 0 ? (ma_uint32)f->codec->ch_layout.nb_channels : 2;
    f->sampleRate = f->codec->sample_rate > 0 ? (ma_uint32)f->codec->sample_rate : 48000;

    AVChannelLayout outLayout, inLayout;
    av_channel_layout_default(&outLayout, (int)f->channels);
    if (av_channel_layout_check(&f->codec->ch_layout))
        av_channel_layout_copy(&inLayout, &f->codec->ch_layout);
    else
        av_channel_layout_default(&inLayout, (int)f->channels);

    if (swr_alloc_set_opts2(&f->swr, &outLayout, AV_SAMPLE_FMT_FLT, (int)f->sampleRate,
                            &inLayout, f->codec->sample_fmt, f->codec->sample_rate, 0, nullptr) < 0 ||
        swr_init(f->swr) < 0) {
        av_channel_layout_uninit(&outLayout);
        av_channel_layout_uninit(&inLayout);
        ff_cleanup(f);
        return MA_ERROR;
    }
    av_channel_layout_uninit(&outLayout);
    av_channel_layout_uninit(&inLayout);

    f->pkt = av_packet_alloc();
    f->frame = av_frame_alloc();
    if (!f->pkt || !f->frame) { ff_cleanup(f); return MA_OUT_OF_MEMORY; }

    if (st->duration != AV_NOPTS_VALUE && st->duration > 0)
        f->length = (ma_uint64)av_rescale_q(st->duration, st->time_base, AVRational{1, (int)f->sampleRate});
    else if (f->fmt->duration > 0)
        f->length = (ma_uint64)(f->fmt->duration * (int64_t)f->sampleRate / AV_TIME_BASE);

    ma_data_source_config dsc = ma_data_source_config_init();
    dsc.vtable = &g_ff_ds_vtable;
    if (ma_data_source_init(&dsc, &f->ds) != MA_SUCCESS) { ff_cleanup(f); return MA_ERROR; }

    *ppBackend = &f->ds;
    return MA_SUCCESS;
}

void ff_uninit(void* pUser, ma_data_source* pBackend, const ma_allocation_callbacks* pAC) {
    (void)pUser; (void)pAC;
    Ffmpeg* f = (Ffmpeg*)pBackend;
    if (!f) return;
    ma_data_source_uninit(&f->ds);
    ff_cleanup(f);
}

}  // namespace

ma_decoding_backend_vtable g_ma_ffmpeg_backend = {
    nullptr,        // onInit (streaming via callbacks) — not supported
    ff_init_file,   // onInitFile — FFmpeg opens the path directly
    nullptr,        // onInitFileW
    nullptr,        // onInitMemory
    ff_uninit,
};
