#include "daemon/webserver.hpp"
#include "daemon/library.hpp"
#include "protocol.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <strings.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

std::string url_decode(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            auto hex = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            int hi = hex(s[i + 1]), lo = hex(s[i + 2]);
            if (hi >= 0 && lo >= 0) { out.push_back((char)(hi * 16 + lo)); i += 2; continue; }
        }
        if (s[i] == '+') out.push_back(' ');
        else out.push_back(s[i]);
    }
    return out;
}

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if ((unsigned char)c < 0x20) { char b[8]; std::snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
                else out.push_back(c);
        }
    }
    return out;
}

const char* mime_for(const std::string& path) {
    auto ends = [&](const char* e) {
        size_t n = std::strlen(e);
        return path.size() >= n && strcasecmp(path.c_str() + path.size() - n, e) == 0;
    };
    if (ends(".mp3"))  return "audio/mpeg";
    if (ends(".flac")) return "audio/flac";
    if (ends(".wav"))  return "audio/wav";
    if (ends(".ogg") || ends(".oga")) return "audio/ogg";
    if (ends(".opus")) return "audio/ogg";
    if (ends(".m4a") || ends(".aac") || ends(".m4b") || ends(".alac")) return "audio/mp4";
    if (ends(".wma"))  return "audio/x-ms-wma";
    if (ends(".aiff") || ends(".aif")) return "audio/aiff";
    if (ends(".png"))  return "image/png";
    if (ends(".jpg") || ends(".jpeg")) return "image/jpeg";
    return "application/octet-stream";
}

void send_all(int fd, const char* p, size_t n) {
    size_t off = 0;
    while (off < n) {
        ssize_t w = ::send(fd, p + off, n - off, MSG_NOSIGNAL);
        if (w > 0) { off += (size_t)w; continue; }
        if (w < 0 && (errno == EINTR)) continue;
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        break;
    }
}
void send_str(int fd, const std::string& s) { send_all(fd, s.data(), s.size()); }

void send_simple(int fd, const char* status, const char* ctype, const std::string& body) {
    std::string h = std::string("HTTP/1.1 ") + status + "\r\n";
    h += "Content-Type: " + std::string(ctype) + "\r\n";
    h += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    h += "Access-Control-Allow-Origin: *\r\n";
    h += "Connection: close\r\n\r\n";
    send_str(fd, h);
    send_all(fd, body.data(), body.size());
}

// Serve a file, honoring a single Range request for audio seeking.
void send_file(int fd, const std::string& path, const std::string& range, bool head_only) {
    int ffd = ::open(path.c_str(), O_RDONLY);
    if (ffd < 0) { send_simple(fd, "404 Not Found", "text/plain", "not found"); return; }
    struct stat st{};
    if (fstat(ffd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(ffd);
        send_simple(fd, "404 Not Found", "text/plain", "not found");
        return;
    }
    const long long total = st.st_size;
    long long start = 0, end = total - 1;
    bool partial = false;
    if (range.rfind("bytes=", 0) == 0) {
        const std::string r = range.substr(6);
        size_t dash = r.find('-');
        if (dash != std::string::npos) {
            std::string a = r.substr(0, dash), b = r.substr(dash + 1);
            if (!a.empty()) start = std::atoll(a.c_str());
            if (!b.empty()) end = std::atoll(b.c_str());
            if (start < 0) start = 0;
            if (end >= total) end = total - 1;
            if (start <= end) partial = true;
        }
    }
    const long long len = partial ? (end - start + 1) : total;

    std::string h = partial ? "HTTP/1.1 206 Partial Content\r\n" : "HTTP/1.1 200 OK\r\n";
    h += "Content-Type: " + std::string(mime_for(path)) + "\r\n";
    h += "Content-Length: " + std::to_string(len) + "\r\n";
    h += "Accept-Ranges: bytes\r\n";
    if (partial)
        h += "Content-Range: bytes " + std::to_string(start) + "-" +
             std::to_string(end) + "/" + std::to_string(total) + "\r\n";
    h += "Access-Control-Allow-Origin: *\r\n";
    h += "Connection: close\r\n\r\n";
    send_str(fd, h);

    if (head_only) { ::close(ffd); return; }

    if (partial) ::lseek(ffd, (off_t)start, SEEK_SET);
    long long remaining = len;
    char buf[64 * 1024];
    while (remaining > 0) {
        size_t want = (size_t)std::min<long long>(remaining, (long long)sizeof(buf));
        ssize_t r = ::read(ffd, buf, want);
        if (r <= 0) break;
        send_all(fd, buf, (size_t)r);
        remaining -= r;
    }
    ::close(ffd);
}

bool read_request(int fd, std::string& head, std::string& leftover) {
    char buf[8192];
    for (;;) {
        size_t pos = head.find("\r\n\r\n");
        if (pos != std::string::npos) {
            leftover = head.substr(pos + 4);
            head.resize(pos + 4);
            return true;
        }
        ssize_t r = ::recv(fd, buf, sizeof(buf), 0);
        if (r <= 0) return !head.empty();
        head.append(buf, (size_t)r);
        if (head.size() > 64 * 1024) return true;  // guard against runaway headers
    }
}

std::string header_value(const std::string& head, const char* name) {
    std::string key = std::string("\r\n") + name + ":";
    size_t p = head.find(key);
    if (p == std::string::npos) {
        // maybe first line (won't happen for headers) — also try case variants
        std::string lower = head, lkey = key;
        for (char& c : lower) c = (char)tolower(c);
        for (char& c : lkey)  c = (char)tolower(c);
        p = lower.find(lkey);
        if (p == std::string::npos) return "";
    }
    p += key.size();
    size_t e = head.find("\r\n", p);
    std::string v = head.substr(p, e - p);
    size_t s = v.find_first_not_of(" \t");
    if (s == std::string::npos) return "";
    return v.substr(s);
}

// Page served at "/": a frosted-glass ("crystal") player in soft pastels.
// Streaming to the browser is the primary action (album art, Web-Audio
// visualizer, draggable seek bar); device playback control lives in a
// slide-down "Device" sheet. Kept inline so there is nothing extra to install.
const char* kIndexHtml = R"HTML(<!doctype html><html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover">
<meta name="theme-color" content="#e9e4f7">
<title>SaM Music</title>
<style>
:root{
 --bg1:#f3eefc;--bg2:#e6f3f6;--b1:#c9b8f5;--b2:#ffcfc2;--b3:#b5ead7;--b4:#bcd7ff;
 --fg:#2d2a3e;--mut:#7c7893;--glass:rgba(255,255,255,.42);--glass2:rgba(255,255,255,.62);
 --line:rgba(255,255,255,.7);--edge:rgba(120,110,170,.14);--sh:0 10px 40px rgba(90,70,150,.16);
 --acc:#8b7cf6;--acc2:#f29bb2;--acc3:#6cc8b0;--hover:rgba(255,255,255,.55)}
@media (prefers-color-scheme:dark){:root{
 --bg1:#17152a;--bg2:#101c26;--b1:#5b4bb0;--b2:#a35a74;--b3:#2f7f72;--b4:#35538f;
 --fg:#ece9fb;--mut:#a7a2c3;--glass:rgba(40,36,70,.42);--glass2:rgba(52,47,88,.62);
 --line:rgba(255,255,255,.12);--edge:rgba(0,0,0,.25);--sh:0 10px 40px rgba(0,0,0,.4);
 --acc:#a99bff;--acc2:#ff9fbd;--acc3:#7fdcc4;--hover:rgba(255,255,255,.08)}}
*{box-sizing:border-box;-webkit-tap-highlight-color:transparent}
html,body{height:100%}
body{margin:0;color:var(--fg);font:15px/1.45 "Inter","SF Pro Text",system-ui,-apple-system,"Segoe UI",sans-serif;
 background:linear-gradient(135deg,var(--bg1),var(--bg2));background-attachment:fixed;padding-bottom:240px;overflow-x:hidden}
.blobs{position:fixed;inset:0;z-index:-1;overflow:hidden;pointer-events:none}
.blobs i{position:absolute;width:46vmax;height:46vmax;border-radius:50%;filter:blur(70px);opacity:.55;animation:float 26s ease-in-out infinite alternate}
.blobs i:nth-child(1){background:var(--b1);left:-12vmax;top:-14vmax}
.blobs i:nth-child(2){background:var(--b2);right:-14vmax;top:8vmax;animation-delay:-8s}
.blobs i:nth-child(3){background:var(--b3);left:10vmax;bottom:-18vmax;animation-delay:-15s}
.blobs i:nth-child(4){background:var(--b4);right:6vmax;bottom:-10vmax;animation-delay:-4s;opacity:.4}
@keyframes float{to{transform:translate(6vmax,4vmax) scale(1.12)}}
.glass{background:var(--glass);backdrop-filter:blur(22px) saturate(160%);-webkit-backdrop-filter:blur(22px) saturate(160%);
 border:1px solid var(--line);box-shadow:var(--sh),inset 0 1px 0 rgba(255,255,255,.35);border-radius:22px}
.wrap{max-width:860px;margin:0 auto;padding:0 14px}
header{position:sticky;top:10px;z-index:8;margin:10px auto 14px;display:flex;align-items:center;gap:12px;padding:10px 12px 10px 16px}
.logo{width:34px;height:34px;border-radius:11px;flex:none;display:grid;place-items:center;
 background:linear-gradient(135deg,var(--acc),var(--acc2));color:#fff;box-shadow:0 4px 14px rgba(139,124,246,.4)}
.logo svg{width:19px;height:19px}
.brand{font-weight:700;font-size:17px;letter-spacing:.2px}.brand small{display:block;font-weight:500;font-size:11.5px;color:var(--mut);letter-spacing:.3px}
.sp{flex:1}
svg{fill:currentColor;display:block}
.ib{border:1px solid var(--line);background:var(--glass2);color:var(--fg);width:40px;height:40px;border-radius:14px;
 display:grid;place-items:center;cursor:pointer;transition:transform .15s,background .2s,box-shadow .2s;flex:none;padding:0}
.ib svg{width:20px;height:20px}
.ib:hover{background:var(--hover);box-shadow:0 4px 16px rgba(120,100,200,.18)}
.ib:active{transform:scale(.92)}
.ib.on{color:var(--acc);box-shadow:inset 0 0 0 1.5px var(--acc)}
.ib.pill{width:auto;padding:0 14px;gap:8px;display:flex;align-items:center;font-weight:600;font-size:13.5px}
.hidden{display:none!important}
/* device sheet */
#dev{padding:16px 18px;margin-bottom:14px;animation:drop .25s ease}
@keyframes drop{from{opacity:0;transform:translateY(-8px)}}
.dh{display:flex;align-items:center;gap:10px;margin-bottom:12px}
.chip{font-weight:600;font-size:11px;line-height:1;text-transform:uppercase;letter-spacing:1px;color:var(--acc);background:rgba(139,124,246,.14);padding:6px 9px;border-radius:999px}
.dt{font-weight:650;font-size:16px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.da{color:var(--mut);font-size:13px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.row{display:flex;align-items:center;gap:10px;flex-wrap:wrap}
.track{height:8px;border-radius:99px;background:rgba(127,120,170,.18);position:relative;cursor:pointer;flex:1;touch-action:none}
.track>i{position:absolute;left:0;top:0;bottom:0;border-radius:99px;width:0;
 background:linear-gradient(90deg,var(--acc),var(--acc2));box-shadow:0 0 12px rgba(242,155,178,.5)}
.track>b{position:absolute;top:50%;width:16px;height:16px;margin:-8px 0 0 -8px;border-radius:50%;left:0;
 background:#fff;box-shadow:0 2px 8px rgba(80,60,150,.35);transition:transform .15s}
.track:hover>b{transform:scale(1.15)}
.tm{font-size:12px;color:var(--mut);font-variant-numeric:tabular-nums;min-width:38px;text-align:center}
input[type=range]{-webkit-appearance:none;appearance:none;height:6px;border-radius:99px;outline:0;width:110px;
 background:linear-gradient(90deg,var(--acc) var(--p,70%),rgba(127,120,170,.2) var(--p,70%))}
input[type=range]::-webkit-slider-thumb{-webkit-appearance:none;width:15px;height:15px;border-radius:50%;background:#fff;box-shadow:0 2px 6px rgba(80,60,150,.35);cursor:pointer}
input[type=range]::-moz-range-thumb{width:15px;height:15px;border:0;border-radius:50%;background:#fff;box-shadow:0 2px 6px rgba(80,60,150,.35);cursor:pointer}
.vol{display:flex;align-items:center;gap:6px;color:var(--mut)}.vol svg{width:18px;height:18px}
/* toolbar */
.tools{display:flex;gap:10px;align-items:center;padding:10px;margin-bottom:14px}
.search{flex:1;display:flex;align-items:center;gap:8px;padding:0 12px;height:40px;border-radius:14px;background:var(--glass2);border:1px solid var(--line);color:var(--mut)}
.search svg{width:18px;height:18px;flex:none}
.search input{flex:1;border:0;background:none;outline:0;color:var(--fg);font:inherit;min-width:0}
#f{display:none}
#us{font-size:12px;color:var(--mut)}
/* list */
.listc{padding:6px}
.lh{display:flex;justify-content:space-between;padding:10px 14px 6px;color:var(--mut);font-size:12px;letter-spacing:.6px;text-transform:uppercase;font-weight:600}
ul{list-style:none;margin:0;padding:0}
li{display:flex;align-items:center;gap:12px;padding:8px 10px;border-radius:16px;cursor:pointer;transition:background .18s}
li:hover{background:var(--hover)}
.n{width:38px;height:38px;border-radius:12px;flex:none;display:grid;place-items:center;font-size:12px;color:var(--mut);
 background:linear-gradient(135deg,rgba(201,184,245,.35),rgba(181,234,215,.35));font-variant-numeric:tabular-nums}
li .m{flex:1;min-width:0}
li .tt{font-weight:600;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
li .s{font-size:12.5px;color:var(--mut);white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
li small{color:var(--mut);font-variant-numeric:tabular-nums;font-size:12px}
li .ib{width:34px;height:34px;border-radius:11px;opacity:.75}li .ib svg{width:17px;height:17px}
li:hover .ib{opacity:1}
li.on{background:linear-gradient(90deg,rgba(139,124,246,.16),rgba(242,155,178,.12))}
li.on .tt{color:var(--acc)}
li.web .n,li.on .n{background:linear-gradient(135deg,var(--acc),var(--acc2));color:#fff}
.eq{display:flex;gap:2px;align-items:flex-end;height:14px}.eq i{width:3px;background:#fff;border-radius:2px;animation:eq 1s ease-in-out infinite}
.eq i:nth-child(2){animation-delay:-.4s}.eq i:nth-child(3){animation-delay:-.7s}
@keyframes eq{0%,100%{height:4px}50%{height:14px}}
.paused .eq i{animation-play-state:paused}
.empty{padding:28px;text-align:center;color:var(--mut)}
/* player dock */
#player{position:fixed;left:50%;transform:translateX(-50%);bottom:12px;width:min(860px,calc(100% - 24px));z-index:9;
 padding:14px 16px 12px;overflow:hidden;border-radius:26px}
#amb{position:absolute;inset:-40px;background-size:cover;background-position:center;filter:blur(40px) saturate(150%);opacity:0;transition:opacity .6s;z-index:-1}
#amb.show{opacity:.38}
.pt{display:flex;gap:14px;align-items:center}
.cover{width:76px;height:76px;border-radius:18px;flex:none;position:relative;overflow:hidden;
 background:linear-gradient(135deg,var(--acc),var(--acc2) 60%,var(--acc3));box-shadow:0 8px 22px rgba(90,70,150,.28);display:grid;place-items:center;color:#fff}
.cover svg{width:30px;height:30px;opacity:.85}
.cover img{position:absolute;inset:0;width:100%;height:100%;object-fit:cover}
.cover::after{content:"";position:absolute;inset:0;border-radius:inherit;background:linear-gradient(160deg,rgba(255,255,255,.35),transparent 45%);pointer-events:none}
.meta{flex:1;min-width:0}
#now{font-weight:700;font-size:16px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
#nowa{color:var(--mut);font-size:13px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;min-height:18px}
#viz{width:100%;height:34px;display:block;margin-top:4px}
.seek{display:flex;gap:10px;align-items:center;margin:10px 0 8px}
.pc{display:flex;align-items:center;gap:10px}
.pc .mid{flex:1;display:flex;justify-content:center;align-items:center;gap:14px}
.play{width:56px;height:56px;border-radius:50%;border:0;cursor:pointer;color:#fff;display:grid;place-items:center;
 background:linear-gradient(135deg,var(--acc),var(--acc2));box-shadow:0 8px 24px rgba(139,124,246,.45),inset 0 1px 0 rgba(255,255,255,.45);transition:transform .15s}
.play svg{width:26px;height:26px}.play:active{transform:scale(.92)}
@media (max-width:560px){.pc .lsp{display:none}.pc .vol{width:auto!important}.pc .vol input{width:64px}.pc .mid{gap:10px}.cover{width:64px;height:64px}#viz{height:28px}.brand small{display:none}}
</style></head><body>
<div class="blobs"><i></i><i></i><i></i><i></i></div>
<div class="wrap">
<header class="glass"><div class="logo" data-i="note"></div>
<div class="brand">SaM Music<small>Listen from your Cardputer</small></div><span class="sp"></span>
<button class="ib pill" onclick="toggleDev()" title="Control the Cardputer"><span data-i="dev" style="width:18px"></span>Device</button></header>

<section id="dev" class="glass hidden">
<div class="dh"><span class="chip" id="dst">Device</span><span class="sp"></span>
<button class="ib" onclick="toggleDev()" title="Close" data-i="close"></button></div>
<div class="dt" id="t">&mdash;</div><div class="da" id="ar"></div>
<div class="row" style="margin:12px 0"><span class="tm" id="dpos">0:00</span>
<div class="track" id="bar"><i id="fill"></i><b id="knob"></b></div><span class="tm" id="ddur">0:00</span></div>
<div class="row">
<button class="ib" id="bsh" onclick="tgShuffle()" title="Shuffle" data-i="shuf"></button>
<button class="ib" onclick="cmd('prev')" title="Previous" data-i="prev"></button>
<button class="play" style="width:48px;height:48px" onclick="cmd('toggle')" id="pp" title="Play / pause" data-i="play"></button>
<button class="ib" onclick="cmd('next')" title="Next" data-i="next"></button>
<button class="ib" id="brp" onclick="tgRepeat()" title="Repeat" data-i="rep"></button>
<span class="sp"></span>
<div class="vol"><span data-i="vol"></span><input type="range" id="vol" min="0" max="100" value="70" onchange="cmd('vol',this.value)" oninput="fillR(this)"></div>
</div></section>

<div class="tools glass">
<label class="search"><span data-i="search"></span><input id="q" placeholder="Search songs or artists" oninput="filter()"></label>
<input type="file" id="f" accept="audio/*" multiple onchange="up()">
<button class="ib pill" onclick="document.getElementById('f').click()" title="Upload songs to the Cardputer"><span data-i="upl" style="width:18px"></span>Upload</button>
</div><div id="us" style="margin:-6px 0 10px 6px"></div>

<section class="glass listc"><div class="lh"><span>Library</span><span id="cnt"></span></div>
<ul id="list"><li class="empty">Loading…</li></ul></section>
</div>

<div id="player" class="glass"><div id="amb"></div>
<div class="pt"><div class="cover"><span data-i="note"></span><img id="art" alt="" class="hidden"></div>
<div class="meta"><div id="now">Tap a song to stream here</div><div id="nowa">Plays on this phone or computer</div><canvas id="viz"></canvas></div></div>
<div class="seek"><span class="tm" id="cur">0:00</span><div class="track" id="sbar"><i id="sfill"></i><b id="sknob"></b></div><span class="tm" id="dur">0:00</span></div>
<div class="pc"><span class="lsp" style="width:110px"></span><div class="mid">
<button class="ib" onclick="bprev()" title="Previous" data-i="prev"></button>
<button class="play" id="pplay" onclick="bplay()" title="Play / pause" data-i="play"></button>
<button class="ib" onclick="bnext()" title="Next" data-i="next"></button></div>
<div class="vol" style="width:110px;justify-content:flex-end"><span data-i="vol"></span><input type="range" id="bvol" min="0" max="100" value="100" oninput="fillR(this)"></div></div>
<audio id="au"></audio></div>

<script>
const I={play:'M8 5.5v13a1 1 0 001.5.86l10.5-6.5a1 1 0 000-1.72L9.5 4.64A1 1 0 008 5.5z',
pause:'M7 5h3.2a1 1 0 011 1v12a1 1 0 01-1 1H7a1 1 0 01-1-1V6a1 1 0 011-1zm6.8 0H17a1 1 0 011 1v12a1 1 0 01-1 1h-3.2a1 1 0 01-1-1V6a1 1 0 011-1z',
prev:'M6 6h2v12H6zm3.5 6l8.5 6V6z',next:'M16 6h2v12h-2zM6 18l8.5-6L6 6z',
shuf:'M10.59 9.17L5.41 4 4 5.41l5.17 5.17 1.42-1.41zM14.5 4l2.04 2.04L4 18.59 5.41 20 17.96 7.46 20 9.5V4h-5.5zm.33 9.41l-1.41 1.41 3.13 3.13L14.5 20H20v-5.5l-2.04 2.04-3.13-3.13z',
rep:'M7 7h10v3l4-4-4-4v3H5v6h2V7zm10 10H7v-3l-4 4 4 4v-3h12v-6h-2v4z',
rep1:'M7 7h10v3l4-4-4-4v3H5v6h2V7zm10 10H7v-3l-4 4 4 4v-3h12v-6h-2v4zm-4-2V9h-1l-2 1v1h1.5v4H13z',
vol:'M3 9v6h4l5 5V4L7 9H3zm13.5 3A4.5 4.5 0 0014 7.97v8.05c1.48-.73 2.5-2.25 2.5-4.02zM14 3.23v2.06a7 7 0 010 13.42v2.06A9 9 0 0014 3.23z',
search:'M15.5 14h-.79l-.28-.27A6.47 6.47 0 0016 9.5 6.5 6.5 0 109.5 16c1.61 0 3.09-.59 4.23-1.57l.27.28v.79l5 4.99L20.49 19l-4.99-5zm-6 0C7.01 14 5 11.99 5 9.5S7.01 5 9.5 5 14 7.01 14 9.5 11.99 14 9.5 14z',
upl:'M9 16h6v-6h4l-7-7-7 7h4zm-4 2h14v2H5z',note:'M12 3v10.55A4 4 0 1014 17V7h4V3h-6z',
dev:'M17 2H7a2 2 0 00-2 2v16a2 2 0 002 2h10a2 2 0 002-2V4a2 2 0 00-2-2zm-5 2a2 2 0 110 4 2 2 0 010-4zm0 16a5 5 0 110-10 5 5 0 010 10zm0-8a3 3 0 100 6 3 3 0 000-6z',
close:'M19 6.41L17.59 5 12 10.59 6.41 5 5 6.41 10.59 12 5 17.59 6.41 19 12 13.41 17.59 19 19 17.59 13.41 12z',
cast:'M17 2H7a2 2 0 00-2 2v16a2 2 0 002 2h10a2 2 0 002-2V4a2 2 0 00-2-2zm-5 18a5 5 0 110-10 5 5 0 010 10zm0-8a3 3 0 100 6 3 3 0 000-6zm0-8a2 2 0 110 4 2 2 0 010-4z'};
function svg(n){return '<svg viewBox="0 0 24 24"><path d="'+I[n]+'"/></svg>'}
function ic(el,n){el.innerHTML=svg(n)}
document.querySelectorAll('[data-i]').forEach(e=>ic(e,e.dataset.i));
const $=id=>document.getElementById(id);
let S={},cur=-1,L=[],bi=-1,AC,an,dataA;
const au=$('au');
function fmt(ms){ms=Math.max(0,ms/1000|0);return (ms/60|0)+':'+('0'+(ms%60)).slice(-2)}
function esc(s){return (s||'').replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]))}
function fillR(r){r.style.setProperty('--p',(100*(r.value-r.min)/(r.max-r.min))+'%')}
function setBar(fill,knob,f){f=Math.min(1,Math.max(0,f||0));$(fill).style.width=(100*f)+'%';$(knob).style.left=(100*f)+'%'}
function toggleDev(){$('dev').classList.toggle('hidden')}
function cmd(c,v){let u='/api/cmd?c='+c;if(v!==undefined)u+='&v='+encodeURIComponent(v);fetch(u,{method:'POST'}).then(poll)}
function initAudio(){if(AC)return;try{AC=new (window.AudioContext||window.webkitAudioContext)();
 let sn=AC.createMediaElementSource(au);an=AC.createAnalyser();an.fftSize=128;an.smoothingTimeConstant=.82;
 dataA=new Uint8Array(an.frequencyBinCount);sn.connect(an);an.connect(AC.destination);drawViz()}catch(e){}}
function drawViz(){requestAnimationFrame(drawViz);if(!an)return;
 let c=$('viz'),dpr=window.devicePixelRatio||1,w=c.offsetWidth||200,h=c.offsetHeight||34;
 if(c.width!=w*dpr){c.width=w*dpr;c.height=h*dpr}let x=c.getContext('2d');x.setTransform(dpr,0,0,dpr,0,0);
 an.getByteFrequencyData(dataA);x.clearRect(0,0,w,h);
 let n=40,gap=3,bw=(w-gap*(n-1))/n,cs=getComputedStyle(document.documentElement),
  g=x.createLinearGradient(0,0,w,0);g.addColorStop(0,cs.getPropertyValue('--acc'));
  g.addColorStop(.5,cs.getPropertyValue('--acc2'));g.addColorStop(1,cs.getPropertyValue('--acc3'));x.fillStyle=g;
 for(let i=0;i<n;i++){let v=dataA[Math.floor(i*dataA.length*.8/n)]/255,bh=Math.max(3,v*h);
  x.globalAlpha=.45+.55*v;x.beginPath();
  if(x.roundRect)x.roundRect(i*(bw+gap),h-bh,bw,bh,Math.min(bw/2,3));else x.rect(i*(bw+gap),h-bh,bw,bh);x.fill()}
 x.globalAlpha=1}
function streamIdx(i){bi=i;au.src='/stream/'+i;initAudio();if(AC)AC.resume();au.play();
 $('now').textContent=(L[i]&&L[i].title)||('#'+i);
 $('nowa').textContent=(L[i]&&L[i].artist)||'';
 let im=$('art'),src='/art/'+i+'?t='+Date.now();
 im.onerror=()=>{im.classList.add('hidden');$('amb').classList.remove('show')};
 im.onload=()=>{im.classList.remove('hidden');$('amb').style.backgroundImage='url("'+src+'")';$('amb').classList.add('show')};
 im.src=src;mark()}
function bplay(){if(bi<0){if(L.length)streamIdx(0);return}if(au.paused){if(AC)AC.resume();au.play()}else au.pause()}
function bprev(){if(au.currentTime>3){au.currentTime=0;return}if(bi>0)streamIdx(bi-1)}
function bnext(){if(bi>=0&&bi+1<L.length)streamIdx(bi+1)}
function castIdx(i,e){e.stopPropagation();cmd('playindex',i)}
function tgShuffle(){cmd('shuffle',S.shuffle?'off':'on')}
function tgRepeat(){cmd('repeat',S.repeat=='off'?'all':S.repeat=='all'?'one':'off')}
function up(){let fs=$('f').files;if(!fs.length)return;let n=0;$('us').textContent='Uploading '+fs.length+'…';
 [...fs].forEach(file=>{fetch('/upload/'+encodeURIComponent(file.name),{method:'PUT',body:file})
 .then(()=>{if(++n==fs.length){$('us').textContent='Uploaded '+n+' song'+(n>1?'s':'');cmd('rescan');setTimeout(tracks,1500)}})})}
function render(){let q=$('q').value.trim().toLowerCase(),h='',shown=0;
 L.forEach((x,i)=>{if(q&&!((x.title||'')+' '+(x.artist||'')).toLowerCase().includes(q))return;shown++;
  h+='<li id="li'+i+'" onclick="streamIdx('+i+')"><div class="n">'+(i+1)+'</div><div class="m"><div class="tt">'+
  esc(x.title)+'</div><div class="s">'+esc(x.artist)+'</div></div><small>'+fmt(x.dur)+'</small>'+
  '<button class="ib" onclick="castIdx('+i+',event)" title="Play on the Cardputer">'+svg('cast')+'</button></li>'});
 $('list').innerHTML=h||'<li class="empty">'+(L.length?'No matches':'No songs yet. Upload some!')+'</li>';
 $('cnt').textContent=q?shown+' of '+L.length:L.length+' songs';mark()}
let ft;function filter(){clearTimeout(ft);ft=setTimeout(render,120)}
function tracks(){fetch('/api/tracks').then(r=>r.json()).then(t=>{L=t;render()})}
function badge(i,on,paused){let e=$('li'+i);if(!e)return;let n=e.querySelector('.n');
 n.innerHTML=on?'<span class="eq'+(paused?' paused':'')+'"><i></i><i></i><i></i></span>':(i+1)}
let marked=[];
function mark(){marked.forEach(i=>{let e=$('li'+i);if(e){e.classList.remove('on','web');badge(i,false)}});marked=[];
 if(bi>=0){let e=$('li'+bi);if(e){e.classList.add('web');badge(bi,true,au.paused);marked.push(bi)}}
 let d=$('li'+S.index);if(d&&S.index!==bi){d.classList.add('on');badge(S.index,true,S.state!='playing');marked.push(S.index)}}
function poll(){fetch('/api/state').then(r=>r.json()).then(s=>{let ch=s.index!==S.index||s.state!==S.state;S=s;
 $('t').textContent=s.title||'\u2014';$('ar').textContent=[s.artist,s.album].filter(Boolean).join(' \u00b7 ');
 $('dst').textContent=s.state=='playing'?'Playing on device':s.state=='paused'?'Paused on device':'Device idle';
 $('dpos').textContent=fmt(s.pos);$('ddur').textContent=fmt(s.dur);
 if(!dragD)setBar('fill','knob',s.dur>0?s.pos/s.dur:0);
 ic($('pp'),s.state=='playing'?'pause':'play');
 $('bsh').classList.toggle('on',!!s.shuffle);
 ic($('brp'),s.repeat=='one'?'rep1':'rep');$('brp').classList.toggle('on',s.repeat&&s.repeat!='off');
 let v=$('vol');if(document.activeElement!=v){v.value=s.volume;fillR(v)}
 if(ch)mark()}).catch(()=>{$('dst').textContent='Offline'})}
function frac(e,el){let r=el.getBoundingClientRect(),cx=(e.touches?e.touches[0].clientX:e.clientX);return Math.min(1,Math.max(0,(cx-r.left)/r.width))}
let dragS=false,dragD=false,dF=0;
$('sbar').addEventListener('pointerdown',e=>{dragS=true;seekTo(e)});
$('bar').addEventListener('pointerdown',e=>{dragD=true;dF=frac(e,$('bar'));setBar('fill','knob',dF)});
window.addEventListener('pointermove',e=>{if(dragS)seekTo(e);if(dragD){dF=frac(e,$('bar'));setBar('fill','knob',dF)}});
window.addEventListener('pointerup',()=>{dragS=false;if(dragD){dragD=false;if(S.dur>0)cmd('seek',(dF*S.dur/1000).toFixed(1))}});
function seekTo(e){let f=frac(e,$('sbar'));if(au.duration){au.currentTime=f*au.duration;setBar('sfill','sknob',f)}}
au.addEventListener('timeupdate',()=>{let d=au.duration||0,c2=au.currentTime||0;
 if(!dragS)setBar('sfill','sknob',d>0?c2/d:0);$('cur').textContent=fmt(c2*1000)});
au.addEventListener('loadedmetadata',()=>{$('dur').textContent=fmt((au.duration||0)*1000)});
au.addEventListener('play',()=>{ic($('pplay'),'pause');mark()});
au.addEventListener('pause',()=>{ic($('pplay'),'play');mark()});
au.addEventListener('ended',bnext);
$('bvol').addEventListener('input',e=>{au.volume=e.target.value/100});
fillR($('bvol'));fillR($('vol'));
tracks();poll();setInterval(poll,1000);
</script></body></html>)HTML";

} // namespace

WebServer::~WebServer() { stop(); }

std::string WebServer::local_ip() {
    struct ifaddrs* ifaddr = nullptr;
    if (getifaddrs(&ifaddr) != 0) return "";
    std::string best;
    for (struct ifaddrs* ifa = ifaddr; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
        if (!(ifa->ifa_flags & IFF_UP) || (ifa->ifa_flags & IFF_LOOPBACK)) continue;
        char ip[INET_ADDRSTRLEN] = {0};
        auto* sin = (struct sockaddr_in*)ifa->ifa_addr;
        inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip));
        std::string s(ip);
        if (s.rfind("127.", 0) == 0) continue;
        // Prefer wlan/AP interfaces; otherwise keep the first candidate.
        if (ifa->ifa_name && (std::strncmp(ifa->ifa_name, "wl", 2) == 0 ||
                              std::strncmp(ifa->ifa_name, "ap", 2) == 0)) { best = s; break; }
        if (best.empty()) best = s;
    }
    freeifaddrs(ifaddr);
    return best;
}

bool WebServer::start() {
    if (running_.load()) return true;
    stop_ = false;
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) return false;
    int one = 1;
    setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port_);
    if (::bind(listen_fd_, (sockaddr*)&addr, sizeof(addr)) != 0) {
        ::close(listen_fd_); listen_fd_ = -1; return false;
    }
    if (::listen(listen_fd_, 8) != 0) {
        ::close(listen_fd_); listen_fd_ = -1; return false;
    }
    running_ = true;
    thread_ = std::thread([this]() { loop(); });
    return true;
}

void WebServer::stop() {
    if (!running_.load() && listen_fd_ < 0) return;
    stop_ = true;
    if (listen_fd_ >= 0) { ::shutdown(listen_fd_, SHUT_RDWR); ::close(listen_fd_); listen_fd_ = -1; }
    if (thread_.joinable()) thread_.join();
    running_ = false;
}

void WebServer::loop() {
    while (!stop_.load()) {
        int cfd = ::accept(listen_fd_, nullptr, nullptr);
        if (cfd < 0) {
            if (stop_.load()) break;
            if (errno == EINTR) continue;
            break;
        }
        struct timeval tv{15, 0};
        setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        handle(cfd);
        ::close(cfd);
    }
}

void WebServer::handle(int cfd) {
    std::string head, body;
    if (!read_request(cfd, head, body)) return;

    // Request line: METHOD PATH HTTP/1.1
    size_t sp1 = head.find(' ');
    size_t sp2 = head.find(' ', sp1 == std::string::npos ? 0 : sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos) return;
    std::string method = head.substr(0, sp1);
    std::string target = head.substr(sp1 + 1, sp2 - sp1 - 1);

    std::string path = target, query;
    size_t q = target.find('?');
    if (q != std::string::npos) { path = target.substr(0, q); query = target.substr(q + 1); }

    auto qparam = [&](const std::string& key) -> std::string {
        std::string k = key + "=";
        size_t p = 0;
        while (p < query.size()) {
            size_t amp = query.find('&', p);
            std::string kv = query.substr(p, amp == std::string::npos ? std::string::npos : amp - p);
            if (kv.rfind(k, 0) == 0) return url_decode(kv.substr(k.size()));
            if (amp == std::string::npos) break;
            p = amp + 1;
        }
        return "";
    };

    const bool is_head = (method == "HEAD");

    // --- index ---
    if (path == "/" && (method == "GET" || is_head)) {
        send_simple(cfd, "200 OK", "text/html; charset=utf-8", kIndexHtml);
        return;
    }

    // --- state ---
    if (path == "/api/state" && method == "GET") {
        std::string body2;
        { std::lock_guard<std::mutex> lk(shared_->mtx); body2 = shared_->state_json; }
        if (body2.empty()) body2 = "{}";
        send_simple(cfd, "200 OK", "application/json", body2);
        return;
    }

    // --- tracks ---
    if (path == "/api/tracks" && method == "GET") {
        std::string out = "[";
        {
            std::lock_guard<std::mutex> lk(shared_->mtx);
            for (size_t i = 0; i < shared_->tracks.size(); ++i) {
                const auto& t = shared_->tracks[i];
                if (i) out += ',';
                out += "{\"title\":\"" + json_escape(t.title) + "\",\"artist\":\"" +
                       json_escape(t.artist) + "\",\"dur\":" + std::to_string(t.dur_ms) + "}";
            }
        }
        out += "]";
        send_simple(cfd, "200 OK", "application/json", out);
        return;
    }

    // --- control ---
    if (path == "/api/cmd" && method == "POST") {
        std::string c = qparam("c"), v = qparam("v");
        std::string line;
        if      (c == "toggle") line = "TOGGLE";
        else if (c == "play")   line = "PLAY";
        else if (c == "pause")  line = "PAUSE";
        else if (c == "next")   line = "NEXT";
        else if (c == "prev")   line = "PREV";
        else if (c == "rescan") line = "RESCAN";
        else if (c == "playindex" && !v.empty()) line = "PLAYINDEX " + std::to_string(std::atoi(v.c_str()));
        else if (c == "vol"  && !v.empty())      line = "VOL " + std::to_string(std::atoi(v.c_str()));
        else if (c == "seek" && !v.empty())      line = "SEEK " + v;
        else if (c == "shuffle" && !v.empty())   line = "SHUFFLE " + std::string(v == "on" ? "on" : "off");
        else if (c == "repeat"  && !v.empty())   line = "REPEAT " + std::string(v == "all" ? "all" : v == "one" ? "one" : "off");
        if (!line.empty()) shared_->push_cmd(line);
        send_simple(cfd, "200 OK", "application/json", "{\"ok\":true}");
        return;
    }

    // --- stream / download a track by index ---
    if ((path.rfind("/stream/", 0) == 0 || path.rfind("/download/", 0) == 0) &&
        (method == "GET" || is_head)) {
        int idx = std::atoi(path.c_str() + path.rfind('/') + 1);
        std::string file;
        {
            std::lock_guard<std::mutex> lk(shared_->mtx);
            if (idx >= 0 && idx < (int)shared_->tracks.size()) file = shared_->tracks[idx].path;
        }
        if (file.empty()) { send_simple(cfd, "404 Not Found", "text/plain", "no such track"); return; }
        send_file(cfd, file, header_value(head, "Range"), is_head);
        return;
    }

    // --- current cover art (device track) ---
    if (path == "/cover" && (method == "GET" || is_head)) {
        std::string cover;
        { std::lock_guard<std::mutex> lk(shared_->mtx); cover = shared_->cover_path; }
        if (cover.empty()) { send_simple(cfd, "404 Not Found", "text/plain", "no art"); return; }
        send_file(cfd, cover, "", is_head);
        return;
    }

    // --- album art for a specific track, extracted on demand ---
    if (path.rfind("/art/", 0) == 0 && (method == "GET" || is_head)) {
        int idx = std::atoi(path.c_str() + 5);
        std::string file;
        {
            std::lock_guard<std::mutex> lk(shared_->mtx);
            if (idx >= 0 && idx < (int)shared_->tracks.size()) file = shared_->tracks[idx].path;
        }
        if (file.empty()) { send_simple(cfd, "404 Not Found", "text/plain", "no track"); return; }
        const char* rt = std::getenv("XDG_RUNTIME_DIR");
        std::string out = (rt && *rt ? std::string(rt) + "/sam-web-art-"
                                     : std::string("/tmp/sam-web-art-")) + std::to_string(idx);
        if (!extract_cover(file, out)) { send_simple(cfd, "404 Not Found", "text/plain", "no art"); return; }
        std::string data;
        if (FILE* fp = std::fopen(out.c_str(), "rb")) {
            char b[65536]; size_t r;
            while ((r = std::fread(b, 1, sizeof(b), fp)) > 0) data.append(b, r);
            std::fclose(fp);
        }
        if (data.empty()) { send_simple(cfd, "404 Not Found", "text/plain", "no art"); return; }
        const unsigned char* u = (const unsigned char*)data.data();
        const char* ctype = "application/octet-stream";
        if (data.size() >= 3 && u[0] == 0xFF && u[1] == 0xD8 && u[2] == 0xFF) ctype = "image/jpeg";
        else if (data.size() >= 8 && u[0] == 0x89 && u[1] == 'P' && u[2] == 'N' && u[3] == 'G') ctype = "image/png";
        send_simple(cfd, "200 OK", ctype, is_head ? std::string() : data);
        return;
    }

    // --- NAS upload: PUT /upload/<filename> with the raw file as the body ---
    if (path.rfind("/upload/", 0) == 0 && method == "PUT") {
        std::string name = url_decode(path.substr(8));
        // Reject path traversal / separators; keep just a bare filename.
        size_t slash = name.find_last_of("/\\");
        if (slash != std::string::npos) name = name.substr(slash + 1);
        if (name.empty() || name == "." || name == "..") {
            send_simple(cfd, "400 Bad Request", "text/plain", "bad name"); return;
        }
        long long clen = -1;
        { std::string c = header_value(head, "Content-Length"); if (!c.empty()) clen = std::atoll(c.c_str()); }

        ::mkdir(upload_dir_.c_str(), 0755);
        std::string dest = upload_dir_ + "/" + name;
        int out = ::open(dest.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (out < 0) { send_simple(cfd, "500 Internal Error", "text/plain", "cannot write"); return; }

        long long written = 0;
        if (!body.empty()) { (void)!::write(out, body.data(), body.size()); written += body.size(); }
        char buf[64 * 1024];
        while (clen < 0 || written < clen) {
            ssize_t r = ::recv(cfd, buf, sizeof(buf), 0);
            if (r <= 0) break;
            (void)!::write(out, buf, (size_t)r);
            written += r;
        }
        ::close(out);
        send_simple(cfd, "200 OK", "application/json",
                    "{\"ok\":true,\"bytes\":" + std::to_string(written) + "}");
        return;
    }

    send_simple(cfd, "404 Not Found", "text/plain", "not found");
}
