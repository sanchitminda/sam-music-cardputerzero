<p align="center">
  <img src="assets/sam-music.png" width="112" alt="SaM Music icon">
</p>

<h1 align="center">SaM Music player</h1>

<p align="center">
  A music player for the <b>M5Stack CardputerZero</b>, written in C++.<br>
  Background playback, themes, animated now-playing visuals, playlists, and a Wi-Fi web streamer.
</p>

<p align="center"><b>Version 1.0.0</b> · MIT · by <a href="https://github.com/sanchitminda">Sanchit Minda</a></p>

---

## Sponsor this project

SaM Music is built in the open for the CardputerZero community, and **I'm looking
for sponsors** to keep improving it: more formats, better streaming, new
themes, and support for more devices.

If it's useful to you, please consider sponsoring:

- **GitHub Sponsors:** https://github.com/sponsors/sanchitminda
- **Contact:** sanchitminda@gmail.com

Even a ⭐ on the repo helps. Thank you!

---

## Features

- **Background playback.** Music keeps playing after you leave the app, and
  **fn+Q** plays/pauses from any screen, including the launcher.
- **Plays almost anything.** MP3, FLAC, WAV, AAC/M4A, OGG/Vorbis, Opus, WMA,
  ALAC, AC3, APE and more via FFmpeg. Titles, artists and cover art come from the
  file's tags.
- **Browse your library** by album, artist, folder or playlist. Picking one plays
  only those songs, and the song list shows just that group.
- **Playlists.** Create them on the device, add and remove songs, or drop in your
  own `.m3u` / `.m3u8` files.
- **Appearance.** 5 color schemes × 5 icon sets (Soft, Modern, Techno, Soothing,
  Sharp) and 5 animated now-playing styles (spinning vinyl, CD, cassette,
  speaker, equalizer). Animations can be Off, Subtle or Full.
- **Visualizer.** Live frequency bars on the device and in the browser.
- **Web streamer.** Open the player in a phone's browser on the same Wi-Fi to
  stream songs, control playback, and upload music.
- **Headset support.** Unplugging pauses; the inline button does
  play/pause, next, and previous.
- **Split-screen or single-screen** layouts, a battery/volume status bar,
  a smart cached library that loads instantly, and multiple library folders.

## Controls

The screen lines up with number keys **4–8**; the icons along the bottom map to
them. **F / X / Z / C** work as arrow keys.

| Key | What it does |
| --- | --- |
| **Space** / **5** | play / pause |
| **fn+Q** | play / pause from any app |
| **4** / **6** | previous / next song |
| **F** / **X** | move up / down |
| **Z** / **C** | seek −5 s / +5 s (in Help: previous / next section) |
| **Enter** | play the highlighted song / choose |
| **7** | show the song list (split layout: play the highlighted song) |
| **+** / **−** | volume up / down |
| **fn+A** | mute / unmute |
| **r** | repeat: off → all → one |
| **s** | shuffle on / off |
| **a** | add the song to a playlist |
| **d** | remove the song from the playlist that's playing |
| **8** | open the Menu |
| **fn+H** | open Help |
| **Esc** | back one screen (exits the app from the player) |

The app has a full **Help** screen (**fn+H**) with how-tos for everything below.

## The Menu (key 8)

```
Menu
├── Browse library ›
│   ├── All songs        (default — the whole library)
│   ├── Albums ›
│   ├── Artists ›
│   ├── Folders ›
│   └── Playlists ›
├── Add to playlist
├── Settings ›
│   ├── Layout           Split / Single
│   ├── Album art        on / off
│   ├── Visualizer       on / off
│   ├── Appearance ›     color scheme, icon set, now-playing style, animations
│   ├── Web streamer     on / off
│   ├── Library folders ›
│   └── Rescan library
├── Help
├── About                version, credits, QR code to this GitHub page
└── Close
```

A green dot in **Browse library** marks the source the song list is showing.
Choosing **All songs** brings back the full library without interrupting the
current song.

## Playlists

- **Create / add:** press **a** on a song (or **Menu › Add to playlist**). Pick
  an existing playlist or **+ New playlist**, type a name, and press **Enter**.
- **Remove a song:** while a playlist is playing, press **d** on the song.
- **Delete a playlist:** in **Browse library › Playlists**, press **d** twice.
- Playlists are saved as `.m3u` files in a `Playlists` folder inside your first
  library folder (by default `~/Music/Playlists/`). Any other `.m3u` / `.m3u8`
  file in your library folders shows up too.

## Web streamer

Turn it on in **Menu › Settings › Web streamer**. The menu then shows an address
such as `http://192.168.1.20:8080`; open it on a phone or laptop on the same
Wi-Fi. From the browser you can:

- **stream** any song to the browser with a seekable player, album art and a
  visualizer,
- **control the device** (play/pause, next/previous, seek, volume, shuffle,
  repeat, play a specific song),
- **upload** music files into your library.

> **Note:** the web streamer has no password. Anyone on the same Wi-Fi network
> can control playback and upload files while it is on, so only enable it on
> networks you trust.

<details>
<summary>HTTP endpoints</summary>

| Method | Path | Purpose |
| --- | --- | --- |
| GET | `/` | web player page |
| GET | `/api/state` | playback state (JSON) |
| GET | `/api/tracks` | library list (JSON) |
| POST | `/api/cmd?c=<cmd>&v=<value>` | `toggle`, `play`, `pause`, `next`, `prev`, `seek`, `vol`, `playindex`, `shuffle`, `repeat`, `rescan` |
| GET | `/stream/<index>` | audio, with HTTP Range support for seeking |
| GET | `/download/<index>` | download a track |
| GET | `/art/<index>` | a track's cover art |
| GET | `/cover` | cover of the song playing on the device |
| PUT | `/upload/<filename>` | upload a file into the first library folder |

</details>

## Install

Download `sam-music_1.0.0-1_arm64.deb` from the releases page (or build it, see
below), copy it to the CardputerZero, and run:

```sh
sudo apt install ./sam-music_1.0.0-1_arm64.deb
```

The package adds **SaM Music player** to the launcher. If it doesn't appear,
restart the launcher:

```sh
systemctl --user restart APPLaunch.service
```

Put your music in `~/Music`, or add other folders in
**Menu › Settings › Library folders**.

## Build from source

Build on the CardputerZero itself or on any arm64 Debian machine (a Raspberry Pi
4 works well).

```sh
sudo apt install build-essential cmake pkg-config \
     libfreetype6-dev libtag1-dev \
     libavformat-dev libavcodec-dev libavutil-dev libswresample-dev \
     fonts-dejavu fonts-jetbrains-mono

./scripts/build.sh                  # builds build/sam-music and build/sam-musicd
./packaging/build-deb.sh 1.0.0      # builds sam-music_1.0.0-1_arm64.deb
```

`scripts/fetch_deps.sh` (run automatically) downloads the single-header
libraries `miniaudio.h` and `stb_image.h` into `third_party/`.

**Building on the CardputerZero:** it has only about 350 MB of RAM, so compile
one file at a time or the device can run out of memory and freeze:

```sh
JOBS=1 ./packaging/build-deb.sh 1.0.0
```

The large `miniaudio` file is already compiled with reduced optimization to keep
memory use down. On a PC, `packaging/build-deb-docker.sh` builds the arm64
package in an emulated Debian container (slow, but no device needed).

TagLib and FFmpeg are optional: without TagLib, titles come from file names;
without FFmpeg, only WAV, MP3 and FLAC play.

## How it works

Two programs talk over a Unix socket:

- **`sam-musicd`**, the audio daemon. It owns playback ([miniaudio](https://miniaud.io)
  with an FFmpeg decoding backend), the library, queues and playlists, the
  visualizer, the global media keys, headset detection and the web streamer.
  Because it is a separate process, **music keeps playing after the UI exits**.
- **`sam-music`**, the UI. It draws straight to the Linux framebuffer
  (`/dev/fb0`, 320×170, RGB565) with FreeType text and reads the keyboard through
  evdev, the same way native CardputerZero apps do (no SDL or Wayland). It starts
  the daemon if needed and renders whatever state the daemon reports.

```
  sam-music (framebuffer UI) ──commands──▶ sam-musicd (miniaudio + FFmpeg)
          ▲                                       │   ▲
          └──── state / songs / queue / art ◀─────┘   └── web browser (port 8080)
```

The line-based protocol is documented in [`src/protocol.h`](src/protocol.h).

### Files it uses

| Path | Contents |
| --- | --- |
| `~/.config/SaM-Music/settings` | layout, theme, icon set, animations, toggles |
| `~/.config/SaM-Music/folders` | library folders |
| `~/.cache/SaM-Music/playlist.tsv` | cached library scan (fast startup) |
| `~/Music/Playlists/*.m3u` | playlists you create |
| `$XDG_RUNTIME_DIR/cardputer-music.sock` | UI ↔ daemon socket |

Set `CP_MUSIC_DIR` to use a different default music folder.

## Troubleshooting

- **No sound:** the default audio output may be HDMI instead of the ES8389
  speaker. Check `pactl list short sinks` and set the right one with
  `pactl set-default-sink <name>`.
- **Stop background playback:** `pkill -x sam-musicd`.
- **Keep playing after logout:** `loginctl enable-linger`.
- **A letter doesn't type** when naming a playlist: some keys on this keyboard
  send unusual codes. Please open an issue saying which key.

## Credits

Made by **Sanchit Minda**, sanchitminda@gmail.com,
[github.com/sanchitminda](https://github.com/sanchitminda).

Built with [miniaudio](https://miniaud.io), [FFmpeg](https://ffmpeg.org),
[TagLib](https://taglib.org), [FreeType](https://freetype.org) and
[stb_image](https://github.com/nothings/stb).

Licensed under the [MIT License](LICENSE).
