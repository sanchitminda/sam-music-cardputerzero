#include "daemon/player.hpp"
#include "daemon/net_stream.hpp"

#ifdef HAVE_FFMPEG
#include "daemon/ma_ffmpeg.h"
#endif

#include <algorithm>
#include <cmath>
#include <complex>
#include <numeric>
#include <random>
#include <thread>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// A connect running on a helper thread. The main thread picks up `ns` once
// `done`; if the job was cancelled first, the helper closes the stream itself.
struct Player::LoadJob {
    std::mutex mu;
    bool done = false;
    bool cancelled = false;
    NetStream* ns = nullptr;
    std::string err;
};

namespace {
bool is_url(const std::string& s) {
    return s.rfind("http://", 0) == 0 || s.rfind("https://", 0) == 0;
}
}  // namespace

bool Player::init() {
    // noDevice engine: we own a ma_device and pull mixed frames ourselves, which
    // lets us tap the output for the visualizer. Large period keeps the slow CM0
    // from underrunning (see the earlier dropout fix).
    ma_engine_config ecfg = ma_engine_config_init();
    ecfg.noDevice = MA_TRUE;
    ecfg.channels = 2;
    ecfg.sampleRate = 48000;
    if (ma_engine_init(&ecfg, &engine_) != MA_SUCCESS) return false;
    engine_ready_ = true;

    ma_device_config dcfg = ma_device_config_init(ma_device_type_playback);
    dcfg.playback.format = ma_format_f32;
    dcfg.playback.channels = 2;
    dcfg.sampleRate = 48000;
    dcfg.periodSizeInMilliseconds = 100;
    dcfg.dataCallback = &Player::device_data;
    dcfg.pUserData = this;
    if (ma_device_init(nullptr, &dcfg, &device_) != MA_SUCCESS) return false;
    device_ready_ = true;
    if (ma_device_start(&device_) != MA_SUCCESS) return false;

    apply_engine_volume();
    return true;
}

void Player::device_data(ma_device* dev, void* out, const void* in, ma_uint32 frames) {
    (void)in;
    Player* self = static_cast<Player*>(dev->pUserData);
    ma_engine_read_pcm_frames(&self->engine_, out, frames, nullptr);
    if (self->viz_on_) self->feed_analysis(static_cast<const float*>(out), frames);
}

void Player::feed_analysis(const float* x, ma_uint32 frames) {
    std::unique_lock<std::mutex> lk(analysis_mutex_, std::try_to_lock);
    if (!lk.owns_lock()) return;  // never block the audio thread
    for (ma_uint32 i = 0; i < frames; ++i) {
        analysis_[analysis_pos_] = 0.5f * (x[2 * i] + x[2 * i + 1]);
        analysis_pos_ = (analysis_pos_ + 1) & 1023;
    }
}

namespace {
void fft(std::vector<std::complex<float>>& a) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const float ang = -2.0f * (float)M_PI / (float)len;
        std::complex<float> wlen(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<float> w(1, 0);
            for (size_t k = 0; k < len / 2; ++k) {
                std::complex<float> u = a[i + k];
                std::complex<float> v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wlen;
            }
        }
    }
}
}  // namespace

void Player::compute_bands(std::vector<int>& out, int nbands) {
    out.assign(nbands, 0);
    float win[1024];
    {
        std::lock_guard<std::mutex> lk(analysis_mutex_);
        for (int i = 0; i < 1024; ++i) win[i] = analysis_[(analysis_pos_ + i) & 1023];
    }
    std::vector<std::complex<float>> a(1024);
    for (int i = 0; i < 1024; ++i) {
        const float w = 0.5f * (1.0f - std::cos(2.0f * (float)M_PI * i / 1023.0f));  // Hann
        a[i] = std::complex<float>(win[i] * w, 0.0f);
    }
    fft(a);

    const int bins = 512;
    if ((int)band_smooth_.size() != nbands) band_smooth_.assign(nbands, 0.0f);
    for (int b = 0; b < nbands; ++b) {
        const float f0 = std::pow((float)bins, (float)b / nbands);
        const float f1 = std::pow((float)bins, (float)(b + 1) / nbands);
        int lo = std::max(1, (int)f0);
        int hi = std::min(bins, (int)f1);
        if (hi <= lo) hi = lo + 1;
        float sum = 0.0f;
        for (int k = lo; k < hi; ++k) sum += std::abs(a[k]);
        const float avg = sum / (hi - lo);
        float v = std::log10(1.0f + avg * 8.0f) / 2.0f;
        if (v > 1.0f) v = 1.0f;
        if (v < 0.0f) v = 0.0f;
        const float prev = band_smooth_[b];
        const float s = v > prev ? v : prev * 0.80f + v * 0.20f;  // fast attack, slow decay
        band_smooth_[b] = s;
        out[b] = (int)(s * 100.0f);
    }
}

void Player::uninit() {
    stop_mic();
    if (device_ready_) { ma_device_uninit(&device_); device_ready_ = false; }
    unload();
    if (engine_ready_) {
        ma_engine_uninit(&engine_);
        engine_ready_ = false;
    }
}

bool Player::start_mic() {
    if (capture_ready_) return true;
    ma_device_config cfg = ma_device_config_init(ma_device_type_capture);
    cfg.capture.format = ma_format_f32;
    cfg.capture.channels = 1;
    cfg.sampleRate = 16000;
    cfg.periodSizeInMilliseconds = 100;
    cfg.dataCallback = &Player::capture_data;
    cfg.pUserData = this;
    if (ma_device_init(nullptr, &cfg, &capture_) != MA_SUCCESS) return false;
    if (ma_device_start(&capture_) != MA_SUCCESS) { ma_device_uninit(&capture_); return false; }
    capture_ready_ = true;
    mic_armed_ = false;
    return true;
}

void Player::stop_mic() {
    if (!capture_ready_) return;
    ma_device_uninit(&capture_);
    capture_ready_ = false;
}

void Player::capture_data(ma_device* dev, void* out, const void* in, ma_uint32 frames) {
    (void)out;
    Player* self = static_cast<Player*>(dev->pUserData);
    const float* x = static_cast<const float*>(in);
    if (!x || frames == 0) return;
    double sum = 0.0;
    for (ma_uint32 i = 0; i < frames; ++i) sum += (double)x[i] * x[i];
    self->on_mic_rms((float)std::sqrt(sum / frames));
}

void Player::on_mic_rms(float rms) {
    // Ambient mic noise sits ~0.03; a button short collapses it to ~0.
    const float LOW = 0.006f, HIGH = 0.015f;
    if (rms > HIGH) {
        mic_armed_ = true;
    } else if (rms < LOW && mic_armed_) {
        mic_armed_ = false;  // falling edge = one press
        auto now = std::chrono::steady_clock::now();
        if (now - last_edge_ > std::chrono::milliseconds(150)) {  // debounce one physical tap
            last_edge_ = now;
            press_count_.fetch_add(1);
            last_press_ms_.store(
                std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count());
        }
    }
}

int Player::poll_button() {
    int c = press_count_.load();
    if (c == 0) return 0;
    const long long now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    if (now - last_press_ms_.load() < 400) return 0;  // still collecting taps
    press_count_.store(0);
    return c >= 3 ? 3 : c;  // 1=play/pause, 2=next, 3=prev
}

void Player::set_library(std::vector<Track> tracks) {
    const std::string prev_path = (index_ >= 0 && index_ < (int)lib_.size()) ? lib_[index_].path : "";
    lib_ = std::move(tracks);
    queue_.clear();            // indices are no longer valid after a rescan
    upnext_.clear();
    rebuild_order();

    // Keep playing the same file across a rescan if it still exists.
    index_ = -1;
    order_pos_ = -1;
    if (!prev_path.empty()) {
        for (int i = 0; i < (int)lib_.size(); ++i)
            if (lib_[i].path == prev_path) { index_ = i; order_pos_ = order_pos_of(i); break; }
    }
    if (index_ < 0) {
        unload();
        play_ = Play::Stopped;
    }
}

const Track* Player::current() const {
    if (index_ < 0 || index_ >= (int)lib_.size()) return nullptr;
    return &lib_[index_];
}

void Player::rebuild_order() {
    if (!queue_.empty()) {
        order_ = queue_;       // play only the queued subset
    } else {
        order_.resize(lib_.size());
        std::iota(order_.begin(), order_.end(), 0);
    }
    if (shuffle_ && order_.size() > 1) {
        std::mt19937 rng(std::random_device{}());
        std::shuffle(order_.begin(), order_.end(), rng);
        // Put the current track first so "next" moves forward from here.
        if (index_ >= 0) {
            auto it = std::find(order_.begin(), order_.end(), index_);
            if (it != order_.end()) std::iter_swap(order_.begin(), it);
        }
    }
    order_pos_ = order_pos_of(index_);
}

int Player::order_pos_of(int index) const {
    if (index < 0) return -1;
    for (int i = 0; i < (int)order_.size(); ++i)
        if (order_[i] == index) return i;
    return -1;
}

void Player::apply_engine_volume() {
    if (!engine_ready_) return;
    const float gain = muted_ ? 0.0f : (float)volume_ / 100.0f;
    ma_engine_set_volume(&engine_, gain);
}

void Player::unload() {
    if (job_) {   // abandon a connect still in flight
        NetStream* leftover = nullptr;
        {
            std::lock_guard<std::mutex> lk(job_->mu);
            job_->cancelled = true;
            if (job_->done) { leftover = job_->ns; job_->ns = nullptr; }
        }
        if (leftover) net_close(leftover);
        job_.reset();
    }
    loading_ = false;
    pending_seek_ms_ = 0;
    if (sound_ready_) {
        ma_sound_uninit(&sound_);
        sound_ready_ = false;
    }
    if (net_) { net_close(net_); net_ = nullptr; }
    if (decoder_ready_) {
        ma_decoder_uninit(&decoder_);
        decoder_ready_ = false;
    }
}

void Player::start_net_load(const std::string& url, bool start) {
    auto job = std::make_shared<LoadJob>();
    job_ = job;
    loading_ = true;
    play_ = start ? Play::Playing : Play::Paused;
    const int buf = buffer_ms_;
    std::thread([job, url, buf]() {
        std::string err;
        NetStream* ns = net_open(url, buf, err);
        bool drop;
        {
            std::lock_guard<std::mutex> lk(job->mu);
            drop = job->cancelled;
            if (!drop) { job->ns = ns; job->err = err; }
            job->done = true;
        }
        if (drop && ns) net_close(ns);
    }).detach();
}

void Player::finish_net_load() {
    if (!job_) return;
    NetStream* ns = nullptr;
    std::string err;
    {
        std::lock_guard<std::mutex> lk(job_->mu);
        if (!job_->done) return;
        ns = job_->ns;
        job_->ns = nullptr;
        err = job_->err;
    }
    job_.reset();
    loading_ = false;

    if (!ns || ma_sound_init_from_data_source(&engine_, net_source(ns), 0, nullptr, &sound_) != MA_SUCCESS) {
        if (ns) net_close(ns);
        error_ = err.empty() ? "stream failed" : err;
        play_ = Play::Stopped;
        if (++failures_ < 3) next();   // skip a dead track, but don't loop forever
        return;
    }
    failures_ = 0;
    net_ = ns;
    sound_ready_ = true;
    ended_handled_ = false;
    if (pending_seek_ms_ > 0) { seek_abs(pending_seek_ms_ / 1000.0); pending_seek_ms_ = 0; }
    apply_engine_volume();
    if (play_ == Play::Playing) ma_sound_start(&sound_);
}

std::string Player::take_error() {
    std::string e;
    e.swap(error_);
    return e;
}

void Player::load_and_play(int index, bool start) {
    if (index < 0 || index >= (int)lib_.size()) return;
    unload();
    const std::string src = resolver_ ? resolver_(lib_[index]) : lib_[index].path;
    index_ = index;
    order_pos_ = order_pos_of(index);
    ended_handled_ = false;
    if (is_url(src)) { start_net_load(src, start); return; }
    const char* path = src.c_str();

#ifdef HAVE_FFMPEG
    // Decode through FFmpeg (universal formats) with miniaudio's built-in
    // WAV/MP3/FLAC as fallback. The engine resamples to the device rate.
    static ma_decoding_backend_vtable* backends[] = {&g_ma_ffmpeg_backend};
    ma_decoder_config dcfg = ma_decoder_config_init(ma_format_f32, 0, 0);
    dcfg.ppCustomBackendVTables = backends;
    dcfg.customBackendCount = 1;
    dcfg.pCustomBackendUserData = nullptr;
    if (ma_decoder_init_file(path, &dcfg, &decoder_) != MA_SUCCESS) {
        play_ = Play::Stopped;
        return;
    }
    decoder_ready_ = true;
    if (ma_sound_init_from_data_source(&engine_, &decoder_, 0, nullptr, &sound_) != MA_SUCCESS) {
        ma_decoder_uninit(&decoder_);
        decoder_ready_ = false;
        play_ = Play::Stopped;
        return;
    }
#else
    if (ma_sound_init_from_file(&engine_, path, MA_SOUND_FLAG_STREAM,
                                nullptr, nullptr, &sound_) != MA_SUCCESS) {
        sound_ready_ = false;
        play_ = Play::Stopped;
        return;
    }
#endif
    sound_ready_ = true;
    ended_handled_ = false;
    index_ = index;
    order_pos_ = order_pos_of(index);

    // Backfill duration for the library entry if tags didn't provide it.
    if (lib_[index].duration_ms <= 0) {
        float len = 0.0f;
        if (ma_sound_get_length_in_seconds(&sound_, &len) == MA_SUCCESS && len > 0.0f)
            lib_[index].duration_ms = (long)std::lround(len * 1000.0);
    }

    apply_engine_volume();
    if (start) {
        ma_sound_start(&sound_);
        play_ = Play::Playing;
    } else {
        play_ = Play::Paused;
    }
}

void Player::play() {
    if (loading_) { play_ = Play::Playing; return; }   // starts once connected
    if (index_ < 0 && !lib_.empty()) { play_index(order_.empty() ? 0 : order_[0]); return; }
    if (!sound_ready_ && index_ >= 0) { load_and_play(index_); return; }   // e.g. after a failed stream
    if (sound_ready_ && play_ != Play::Playing) {
        ma_sound_start(&sound_);
        play_ = Play::Playing;
    }
}

void Player::pause() {
    if (loading_) { if (play_ == Play::Playing) play_ = Play::Paused; return; }
    if (sound_ready_ && play_ == Play::Playing) {
        ma_sound_stop(&sound_);   // keeps the cursor in place
        play_ = Play::Paused;
    }
}

void Player::toggle() {
    if (play_ == Play::Playing) pause();
    else play();
}

void Player::stop() {
    if (sound_ready_) {
        ma_sound_stop(&sound_);
        ma_sound_seek_to_pcm_frame(&sound_, 0);
    }
    play_ = Play::Stopped;
}

void Player::next() {
    if (!upnext_.empty()) {
        // Play the next queued song without losing our place in the context.
        const int idx = upnext_.front();
        upnext_.erase(upnext_.begin());
        const int keep = order_pos_;
        load_and_play(idx);
        order_pos_ = keep;
        return;
    }
    if (order_.empty()) return;
    int pos = order_pos_ >= 0 ? order_pos_ : -1;
    pos += 1;
    if (pos >= (int)order_.size()) {
        if (repeat_ == Repeat::Off) { stop(); return; }
        pos = 0; // wrap for Repeat::All (and One falls through to reload same track anyway)
    }
    load_and_play(order_[pos]);
}

void Player::prev() {
    if (order_.empty()) return;
    float cur = 0.0f;
    if (prev_restart_s_ > 0 && sound_ready_ &&
        ma_sound_get_cursor_in_seconds(&sound_, &cur) == MA_SUCCESS && cur > (float)prev_restart_s_) {
        ma_sound_seek_to_pcm_frame(&sound_, 0);
        if (play_ != Play::Playing) { ma_sound_start(&sound_); play_ = Play::Playing; }
        return;
    }
    int pos = order_pos_ >= 0 ? order_pos_ : 0;
    pos -= 1;
    if (pos < 0) pos = (repeat_ == Repeat::Off) ? 0 : (int)order_.size() - 1;
    load_and_play(order_[pos]);
}

void Player::play_index(int i) {
    if (i < 0 || i >= (int)lib_.size()) return;
    // Picking a song outside the active queue drops back to whole-library playback.
    if (!queue_.empty() && std::find(queue_.begin(), queue_.end(), i) == queue_.end()) {
        queue_.clear();
        rebuild_order();
    }
    load_and_play(i);
}

void Player::set_queue(const std::vector<int>& indices) {
    queue_.clear();
    for (int i : indices)
        if (i >= 0 && i < (int)lib_.size()) queue_.push_back(i);
    rebuild_order();
}

void Player::cue(int i, long pos_ms, bool start) {
    if (i < 0 || i >= (int)lib_.size()) return;
    load_and_play(i, start);
    if (pos_ms > 0) seek_abs(pos_ms / 1000.0);
}

void Player::upnext_add(int i) {
    if (i >= 0 && i < (int)lib_.size()) upnext_.push_back(i);
}

void Player::upnext_play_next(int i) {
    if (i >= 0 && i < (int)lib_.size()) upnext_.insert(upnext_.begin(), i);
}

void Player::upnext_remove(int pos) {
    if (pos >= 0 && pos < (int)upnext_.size()) upnext_.erase(upnext_.begin() + pos);
}

void Player::upnext_move(int from, int to) {
    const int n = (int)upnext_.size();
    if (from < 0 || from >= n || to < 0 || to >= n || from == to) return;
    const int v = upnext_[from];
    upnext_.erase(upnext_.begin() + from);
    upnext_.insert(upnext_.begin() + to, v);
}

void Player::upnext_jump(int pos) {
    if (pos < 0 || pos >= (int)upnext_.size()) return;
    upnext_.erase(upnext_.begin(), upnext_.begin() + pos);
    next();
}

void Player::play_queue(const std::vector<int>& indices) {
    queue_.clear();
    for (int i : indices)
        if (i >= 0 && i < (int)lib_.size()) queue_.push_back(i);
    if (queue_.empty()) return;
    rebuild_order();               // order_ := queue_ (optionally shuffled)
    order_pos_ = 0;
    load_and_play(order_[0]);
}

void Player::seek_abs(double seconds) {
    if (loading_) { pending_seek_ms_ = (long)(seconds * 1000.0); return; }
    if (!sound_ready_) return;
    if (seconds < 0) seconds = 0;
    // Frames are counted at the song's own sample rate (often 44.1 kHz), not the
    // 48 kHz output rate.
    ma_uint32 sr = 0;
    ma_sound_get_data_format(&sound_, nullptr, nullptr, &sr, nullptr, 0);
    if (sr == 0) sr = ma_engine_get_sample_rate(&engine_);
    ma_sound_seek_to_pcm_frame(&sound_, (ma_uint64)std::llround(seconds * (double)sr));
    ended_handled_ = false;
}

void Player::seek_rel(double delta_seconds) {
    if (!sound_ready_) return;
    float cur = 0.0f;
    ma_sound_get_cursor_in_seconds(&sound_, &cur);
    seek_abs((double)cur + delta_seconds);
}

void Player::set_volume(int vol) {
    volume_ = std::clamp(vol, 0, 100);
    if (volume_ > 0) muted_ = false;
    apply_engine_volume();
}

void Player::volume_rel(int delta) { set_volume(volume_ + delta); }

void Player::mute_toggle() {
    muted_ = !muted_;
    apply_engine_volume();
}

void Player::set_repeat(Repeat r) { repeat_ = r; }

void Player::set_shuffle(bool on) {
    if (shuffle_ == on) return;
    shuffle_ = on;
    rebuild_order();
}

bool Player::tick() {
    finish_net_load();
    if (!sound_ready_ || play_ != Play::Playing) return false;
    if (ma_sound_at_end(&sound_) && !ended_handled_) {
        ended_handled_ = true;
        if (repeat_ == Repeat::One) {
            ma_sound_seek_to_pcm_frame(&sound_, 0);
            ma_sound_start(&sound_);
            ended_handled_ = false;
        } else {
            next();
        }
        return true;
    }
    return false;
}

Player::Snapshot Player::snapshot() const {
    Snapshot s;
    s.play = play_;
    s.index = index_;
    s.count = (int)lib_.size();
    s.volume = volume_;
    s.muted = muted_;
    s.repeat = repeat_;
    s.shuffle = shuffle_;
    s.buffering = loading_ || net_buffering(net_);
    if (net_) s.stream_title = net_title(net_);
    if (loading_) s.pos_ms = pending_seek_ms_;
    if (sound_ready_) {
        float cur = 0.0f, len = 0.0f;
        ma_sound_get_cursor_in_seconds(const_cast<ma_sound*>(&sound_), &cur);
        ma_sound_get_length_in_seconds(const_cast<ma_sound*>(&sound_), &len);
        s.pos_ms = (long)std::lround(cur * 1000.0);
        s.dur_ms = (long)std::lround(len * 1000.0);
    }
    if (s.dur_ms <= 0 && index_ >= 0 && index_ < (int)lib_.size())
        s.dur_ms = lib_[index_].duration_ms;
    return s;
}
