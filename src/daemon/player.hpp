#pragma once
#include "daemon/library.hpp"
#include "miniaudio.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <vector>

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
    };

    bool init();
    void uninit();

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
    // Play a specific set of library indices as a self-contained queue
    // (next/prev stay within it; repeat-all loops it). Empty clears the queue.
    void play_queue(const std::vector<int>& indices);
    // Replace the queue without interrupting the current track.
    void set_queue(const std::vector<int>& indices);
    const std::vector<int>& queue() const { return queue_; }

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
    void load_and_play(int index);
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
    int order_pos_ = -1;       // position within order_ of the current track

    Play play_ = Play::Stopped;
    int index_ = -1;
    int volume_ = 70;
    bool muted_ = false;
    Repeat repeat_ = Repeat::Off;
    bool shuffle_ = false;
};
