#include "ui/settings_pages.hpp"

#include <chrono>
#include <vector>

namespace {

struct Choice { int value; const char* label; };

// Daemon toggle rows.
struct ToggleRow { const char* label; const char* key; };
// Daemon choice rows.
struct ChoiceRow { const char* label; const char* key; std::vector<Choice> choices; };

const std::vector<Choice> kVolumes = {
    {10, "10"}, {20, "20"}, {30, "30"}, {40, "40"}, {50, "50"},
    {60, "60"}, {70, "70"}, {80, "80"}, {90, "90"}, {100, "100"}};
const std::vector<Choice> kVolSteps = {{1, "1"}, {2, "2"}, {5, "5"}, {10, "10"}};
const std::vector<Choice> kSeekSteps = {{5, "5 s"}, {10, "10 s"}, {15, "15 s"}, {30, "30 s"}};
const std::vector<Choice> kPrevRestart = {{0, "Off"}, {3, "3 s"}, {5, "5 s"}, {10, "10 s"}};
const std::vector<Choice> kSleep = {{0, "Off"}, {15, "15 min"}, {30, "30 min"},
                                    {45, "45 min"}, {60, "60 min"}, {90, "90 min"}};
const std::vector<Choice> kQuality = {{0, "Original"}, {96, "96 kbps"}, {128, "128 kbps"},
                                      {192, "192 kbps"}, {320, "320 kbps"}};
const std::vector<Choice> kBuffer = {{2, "2 s"}, {4, "4 s"}, {8, "8 s"}};

// Playback page layout.
enum {
    PB_RESUME, PB_POSITION, PB_MODES, PB_AUTOPLAY, PB_DEFVOL, PB_VOLSTEP, PB_SEEKSTEP,
    PB_PREV, PB_UNPLUG, PB_HEADSET, PB_SLEEP, PB_BACK, PB_COUNT
};
const ToggleRow kPbToggles[] = {
    {"Resume last session", "resume_session"},
    {"Resume position", "resume_position"},
    {"Restore shuffle & repeat", "resume_modes"},
    {"Play on launch", "autoplay"},
};
const ChoiceRow kPbChoices[] = {
    {"Default volume", "default_volume", kVolumes},
    {"Volume step", "volume_step", kVolSteps},
    {"Seek step", "seek_step", kSeekSteps},
    {"Prev restarts after", "prev_restart", kPrevRestart},
};

int g_sleep_choice = 0;   // last sleep-timer choice picked (index into kSleep)

long long steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Label for `value` from `choices`; falls back to the number.
std::string choice_label(const std::vector<Choice>& choices, int value) {
    for (const Choice& c : choices) if (c.value == value) return c.label;
    return std::to_string(value);
}

// Next value after `cur` in `choices` (wrapping), moving by `dir`.
int step_choice(const std::vector<Choice>& choices, int cur, int dir) {
    int idx = 0;
    for (int i = 0; i < (int)choices.size(); ++i)
        if (choices[i].value <= cur) idx = i;   // nearest at or below
    const int n = (int)choices.size();
    return choices[((idx + dir) % n + n) % n].value;
}

SRow toggle(const char* label, bool on) { SRow r; r.label = label; r.ctl = SCtl::Toggle; r.on = on; return r; }
SRow choice(const char* label, std::string v) { SRow r; r.label = label; r.ctl = SCtl::Choice; r.value = std::move(v); return r; }
SRow nav(const char* label) { SRow r; r.label = label; r.ctl = SCtl::Nav; return r; }
SRow action(const char* label) { SRow r; r.label = label; return r; }

} // namespace

int spage_count(int page) {
    switch (page) {
        case SP_PLAYBACK:  return PB_COUNT;
        case SP_DISPLAY:   return 5;
        case SP_LIBRARY:   return 3;
        case SP_STREAMING: return 5;
        default:           return 6;   // root
    }
}

const char* spage_title(int page) {
    switch (page) {
        case SP_PLAYBACK:  return "Playback";
        case SP_DISPLAY:   return "Display";
        case SP_LIBRARY:   return "Library";
        case SP_STREAMING: return "Streaming";
        default:           return "Settings";
    }
}

int spage_root_row(int page) {
    switch (page) {
        case SP_PLAYBACK:  return 0;
        case SP_STREAMING: return 1;
        case SP_DISPLAY:   return 2;
        case SP_LIBRARY:   return 3;
        default:           return 0;
    }
}

SRow spage_row(int page, int i, const Settings& s, const Model& m) {
    if (page == SP_PLAYBACK) {
        if (i <= PB_AUTOPLAY) return toggle(kPbToggles[i].label, m.cfg(kPbToggles[i].key, 0) != 0);
        if (i <= PB_PREV) {
            const ChoiceRow& c = kPbChoices[i - PB_DEFVOL];
            return choice(c.label, choice_label(c.choices, m.cfg(c.key, 0)));
        }
        if (i == PB_UNPLUG)  return toggle("Pause on unplug", m.cfg("pause_on_unplug", 1) != 0);
        if (i == PB_HEADSET) return toggle("Headset button", m.cfg("headset_button", 1) != 0);
        if (i == PB_SLEEP) {
            const long long left = m.sleep_deadline_ms ? (m.sleep_deadline_ms - steady_ms()) / 1000 : 0;
            if (left > 0) return choice("Sleep timer", std::to_string((left + 59) / 60) + " min left");
            return choice("Sleep timer", "Off");
        }
        return action("Back");
    }
    if (page == SP_DISPLAY) {
        switch (i) {
            case 0: return choice("Layout", s.split_screen ? "Split" : "Single");
            case 1: return toggle("Album art", s.show_art);
            case 2: return toggle("Visualizer", s.visualizer);
            case 3: return nav("Appearance");
            default: return action("Back");
        }
    }
    if (page == SP_LIBRARY) {
        switch (i) {
            case 0: return nav("Library folders");
            case 1: return action("Rescan library");
            default: return action("Back");
        }
    }
    if (page == SP_STREAMING) {
        switch (i) {
            case 0: return choice("Server quality", choice_label(kQuality, m.cfg("stream_quality", 0)));
            case 1: return choice("Buffer", choice_label(kBuffer, m.cfg("stream_buffer", 4)));
            case 2: return toggle("Report plays", m.cfg("scrobble", 1) != 0);
            case 3: return toggle("Sync on start", m.cfg("sync_on_start", 1) != 0);
            default: return action("Back");
        }
    }
    switch (i) {   // root
        case 0: return nav("Playback");
        case 1: return nav("Streaming");
        case 2: return nav("Display");
        case 3: return nav("Library");
        case 4: return toggle("Web streamer", s.web_streamer);
        default: return action("Back");
    }
}

SResult spage_activate(int page, int i, int dir, Settings& s, const Model& m,
                       const std::function<void(const std::string&)>& send) {
    SResult res;
    auto set = [&](const char* key, int v) { send(std::string("SET ") + key + " " + std::to_string(v)); };

    if (page == SP_PLAYBACK) {
        if (i <= PB_AUTOPLAY) { set(kPbToggles[i].key, m.cfg(kPbToggles[i].key, 0) ? 0 : 1); return res; }
        if (i <= PB_PREV) {
            const ChoiceRow& c = kPbChoices[i - PB_DEFVOL];
            set(c.key, step_choice(c.choices, m.cfg(c.key, 0), dir));
            return res;
        }
        if (i == PB_UNPLUG)  { set("pause_on_unplug", m.cfg("pause_on_unplug", 1) ? 0 : 1); return res; }
        if (i == PB_HEADSET) { set("headset_button", m.cfg("headset_button", 1) ? 0 : 1); return res; }
        if (i == PB_SLEEP) {
            const int n = (int)kSleep.size();
            g_sleep_choice = ((g_sleep_choice + dir) % n + n) % n;
            send("SLEEP " + std::to_string(kSleep[g_sleep_choice].value));
            return res;
        }
        res.act = SAct::Back;
        return res;
    }
    if (page == SP_DISPLAY) {
        switch (i) {
            case 0: s.split_screen = !s.split_screen; break;
            case 1: s.show_art = !s.show_art; break;
            case 2: s.visualizer = !s.visualizer; send(s.visualizer ? "VIZ on" : "VIZ off"); break;
            case 3: res.act = SAct::Appearance; break;
            default: res.act = SAct::Back; break;
        }
        return res;
    }
    if (page == SP_LIBRARY) {
        switch (i) {
            case 0: res.act = SAct::Folders; break;
            case 1: send("RESCAN"); res.act = SAct::Rescan; break;
            default: res.act = SAct::Back; break;
        }
        return res;
    }
    if (page == SP_STREAMING) {
        switch (i) {
            case 0: set("stream_quality", step_choice(kQuality, m.cfg("stream_quality", 0), dir)); break;
            case 1: set("stream_buffer", step_choice(kBuffer, m.cfg("stream_buffer", 4), dir)); break;
            case 2: set("scrobble", m.cfg("scrobble", 1) ? 0 : 1); break;
            case 3: set("sync_on_start", m.cfg("sync_on_start", 1) ? 0 : 1); break;
            default: res.act = SAct::Back; break;
        }
        return res;
    }
    switch (i) {   // root
        case 0: res.act = SAct::OpenPage; res.page = SP_PLAYBACK; break;
        case 1: res.act = SAct::OpenPage; res.page = SP_STREAMING; break;
        case 2: res.act = SAct::OpenPage; res.page = SP_DISPLAY; break;
        case 3: res.act = SAct::OpenPage; res.page = SP_LIBRARY; break;
        case 4: s.web_streamer = !s.web_streamer; send(s.web_streamer ? "WEB on" : "WEB off"); break;
        default: res.act = SAct::Back; break;
    }
    return res;
}
