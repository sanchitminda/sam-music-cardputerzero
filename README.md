# SaM Music player

A music player for **CardputerZero** (Raspberry Pi CM0 / ARM64 Debian, 320×170
display) written in C++. Clean full-screen UI with cover art, a battery/volume
status bar, and background playback that continues after you leave the app.

## How it works

Two binaries talk over a Unix socket:

- **`cardputer-musicd`** — a headless audio daemon. It owns playback
  ([miniaudio](https://miniaud.io) + an FFmpeg decode backend), the library and
  the playlist, and exposes a tiny line protocol on
  `$XDG_RUNTIME_DIR/cardputer-music.sock`. Because it is a separate process,
  **audio keeps playing when the UI exits** — this is what the
  `background_service` permission is for. It also extracts embedded cover art.
- **`cardputer-music`** — the UI. It renders directly to the Linux framebuffer
  (`/dev/fb0`, RGB565) with FreeType text and reads the keyboard via evdev — the
  native CardputerZero app model (NOT SDL/Wayland). It auto-spawns the daemon,
  sends commands and renders state. Closing it (Esc) leaves the daemon playing.

```
  cardputer-music (framebuffer UI) ──commands──▶ cardputer-musicd (miniaudio+ffmpeg)
          ▲                                             │
          └──────── state / tracks / cover art ◀────────┘
```

## Supported formats

With FFmpeg present: **MP3, FLAC, WAV, AAC/M4A, OGG/Vorbis, Opus, WMA, ALAC,
AC3, APE** and essentially anything FFmpeg decodes. Without FFmpeg it falls back
to miniaudio's built-in **WAV, MP3, FLAC**. Titles/artists/cover art come from
file tags via `taglib` (falling back to the filename).

## Build (on the device, or any arm64 Debian host)

```sh
sudo apt install build-essential cmake pkg-config \
     libfreetype6-dev libtag1-dev \
     libavformat-dev libavcodec-dev libavutil-dev libswresample-dev
# fonts (usually already present):
sudo apt install fonts-dejavu fonts-jetbrains-mono

./scripts/build.sh
```

`scripts/build.sh` downloads `third_party/miniaudio.h` and `stb_image.h`,
configures CMake and builds `build/cardputer-music` and `build/cardputer-musicd`.
On the ~350MB CM0 the big miniaudio file is compiled at `-O1` with aggressive GC
flags to avoid the OOM killer.

## Run

```sh
export CP_MUSIC_DIR=~/Music      # defaults to ~/Music
./build/cardputer-music          # draws to /dev/fb0, reads the keyboard
pkill -f cardputer-musicd        # stop background playback
```

On CardputerZero it is normally launched from the app launcher — see
"Launcher integration" below.

## Controls

The screen aligns with number keys **4–8**; soft-key icons at the bottom map to
them. Arrow letters **F/Z/X/C** act as arrows directly (no `fn` needed).

| Key | Now Playing | Library |
| --- | --- | --- |
| **4** | previous track | previous track |
| **5** / Space | play / pause | play / pause |
| **6** | next track | next track |
| **7** | open Library | back to Now Playing |
| **8** / Enter | cycle repeat | play selected song |
| **F / X** (Up/Down) | volume ± | move cursor |
| **Z / C** (Left/Right) | seek ∓5s | page up / down |
| `r` | cycle repeat (off → all → one) | |
| `s` | toggle shuffle | |
| `m` | mute | |
| `+` / `-` | volume | |
| `h` | help overlay | |
| **Esc** | exit UI (music keeps playing) | back to Now Playing |

Hardware media keys (fn+Q play/pause, fn+W/E prev/next, fn+A mute, fn+S/D
volume) are also handled.

## Launcher integration (CardputerZero)

The M5CardputerZero launcher reads `.desktop` files from
`/usr/share/APPLaunch/applications/` (NOT the standard `/usr/share/applications`).
To register the app:

```sh
sudo install -m755 build/cardputer-music  /usr/bin/cardputer-music
sudo install -m755 build/cardputer-musicd /usr/bin/cardputer-musicd
sudo cp assets/sam-music.png /usr/share/APPLaunch/share/images/sam-music.png
sudo tee /usr/share/APPLaunch/applications/cardputer-music.desktop >/dev/null <<'EOF'
[Desktop Entry]
Name=SaM Music player
Exec=/usr/bin/cardputer-music
Terminal=false
Icon=share/images/sam-music.png
Type=Application
EOF
systemctl --user restart APPLaunch.service   # rescan apps
```

## Package as a `.deb`

The official route is the developer portal / `czdev`, which consumes
[`app-builder.json`](app-builder.json). Add the required images under `assets/`
(icon 128–512 px; screenshots exactly 320×170). For local side-loading:

```sh
./packaging/build-deb.sh 0.1.0
sudo apt install ./cardputer-music_0.1.0-1_arm64.deb
```

(Note: the `.deb` installs to `/usr/bin` + `/usr/share/applications`; the
launcher entry under `/usr/share/APPLaunch/applications/` is currently set up
manually as shown above.)

## Notes

- If there's no sound, the session's default audio sink may be HDMI instead of
  the ES8389 speaker: `pactl set-default-sink <es8389-sink>`.
- For background playback to persist across logins: `loginctl enable-linger`.
