#pragma once
#include "daemon/library.hpp"
#include "miniaudio.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

struct NetStream;

class Player {
public:
    enum class Play { Stopped, Playing, Paused };
    enum class Repeat { Off, All, One };

    struct Snapshot {
        Play play = Play::Stopped;
        int index = -1;       // index into library()
        int count = 0;
        long pos_ms = 0;
        long dur_ms = 0;
        int volume = 70;      // 0..100
        bool muted = false;
        Repeat repeat = Repeat::Off;
        bool shuffle = false;
        bool buffering = false;  // network stream connecting or refilling
        std::string stream_title;  // radio "now playing", if the station sends it
    };

    bool init();
    void uninit();

    // Where a track's audio comes from: a file path, or an http(s) URL that is
    // opened off the main thread and buffered. Defaults to Track::path.
    void set_resolver(std::function<std::string(const Track&)> r) { resolver_ = std::move(r); }
    void set_buffer_ms(int ms) { buffer_ms_ = ms; }
    // Last playback error (e.g. "could not connect"); cleared when read.
    std::string take_error();

    void set_library(std::vector<Track> tracks);
    const std::vector<Track>& library() const { return lib_; }
    const Track* current() const;

    void play();
    void pause();
    void toggle();
    void stop();
    void next();
    void prev();
    void play_index(int i);
    // Load track `i`, seek to `pos_ms`, and either start playing or stay paused.
    void cue(int i, long pos_ms, bool start);
    // "Previous" restarts the current song if more than this many seconds in (0 = never).
    void set_prev_restart(int seconds) { prev_restart_s_ = seconds; }
    // Play a specific set of library indices as a self-contained queue
    // (next/prev stay within it; repeat-all loops it). Empty clears the queue.
    void play_queue(const std::vector<int>& indices);
    // Replace the queue without interrupting the current track.
    void set_queue(const std::vector<int>& indices);
    const std::vector<int>& queue() const { return queue_; }

    // "Up next": songs that play right after the current one, before the
    // context (library / album / playlist) continues.
    const std::vector<int>& upnext() const { return upnext_; }
    void upnext_add(int i);              // to the end
    void upnext_play_next(int i);        // to the front
    void upnext_remove(int pos);
    void upnext_move(int from, int to);
    void upnext_jump(int pos);           // play item `pos` now, dropping those before it
    void upnext_clear() { upnext_.clear(); }

    void seek_abs(double seconds);
    void seek_rel(double delta_seconds);
    void set_volume(int vol);     // 0..100
    void volume_rel(int delta);
    void mute_toggle();
    void set_repeat(Repeat r);
    void set_shuffle(bool on);

    // Call periodically from the main loop; advances to the next track when the
    // current one finishes. Returns true if the snapshot meaningfully changed.
    bool tick();

    Snapshot snapshot() const;

    // Audio visualizer: tap the mixed output and expose frequency-band levels.
    void set_visualizer(bool on) { viz_on_ = on; }
    bool visualizer() const { return viz_on_; }
    void compute_bands(std::vector<int>& out, int nbands);

    // Headset-button detection via the mic line (the driver reports no button
    // events; a press shorts the mic, which shows up as sudden near-silence).
    bool start_mic();            // begin monitoring (while headset plugged)
    void stop_mic();
    // Main thread: returns a finalized gesture once the press window closes.
    // 0 = none, 1 = single (play/pause), 2 = double (next), 3 = triple (prev).
    int poll_button();

private:
    void load_and_play(int index, bool start = true);
    void start_net_load(const std::string& url, bool start);
    void finish_net_load();      // main thread: attach a stream the loader opened
    void unload();
    void rebuild_order();
    int order_pos_of(int index) const;
    void apply_engine_volume();

    static void device_data(ma_device* dev, void* out, const void* in, ma_uint32 frames);
    void feed_analysis(const float* interleaved, ma_uint32 frames);
    static void capture_data(ma_device* dev, void* out, const void* in, ma_uint32 frames);
    void on_mic_rms(float rms);

    ma_engine engine_{};
    ma_device device_{};
    ma_device capture_{};
    ma_sound sound_{};
    ma_decoder decoder_{};
    bool engine_ready_ = false;
    bool device_ready_ = false;
    bool capture_ready_ = false;
    bool sound_ready_ = false;
    bool decoder_ready_ = false;
    bool ended_handled_ = false;

    // Network playback.
    struct LoadJob;                        // a connect running on a helper thread
    std::function<std::string(const Track&)> resolver_;
    std::shared_ptr<LoadJob> job_;
    NetStream* net_ = nullptr;             // attached stream (owned)
    bool loading_ = false;
    long pending_seek_ms_ = 0;             // seek to apply once the stream attaches
    int buffer_ms_ = 4000;
    int failures_ = 0;                     // consecutive tracks that failed to open
    std::string error_;

    // Visualizer analysis ring (mono) written by the audio thread.
    bool viz_on_ = false;
    std::mutex analysis_mutex_;
    float analysis_[1024] = {0};
    size_t analysis_pos_ = 0;
    std::vector<float> band_smooth_;

    // Headset-button (mic-short) press counting for single/double/triple taps.
    std::atomic<int> press_count_{0};
    std::atomic<long long> last_press_ms_{0};
    bool mic_armed_ = false;
    std::chrono::steady_clock::time_point last_edge_{};

    std::vector<Track> lib_;
    std::vector<int> order_;   // playback order (identity, or shuffled)
    std::vector<int> queue_;   // active queue (library indices); empty = whole library
    std::vector<int> upnext_;  // user-added songs to play next (library indices)
    int order_pos_ = -1;       // position within order_ of the current track

    Play play_ = Play::Stopped;
    int index_ = -1;
    int volume_ = 70;
    bool muted_ = false;
    Repeat repeat_ = Repeat::Off;
    bool shuffle_ = false;
    int prev_restart_s_ = 3;
};
