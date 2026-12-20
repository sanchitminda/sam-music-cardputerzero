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

// Minimal page served at "/". Streaming to the browser is the primary action
// with a full player (album art, Web-Audio visualizer, draggable seek bar);
// device playback control lives in a collapsible "Device" menu. Kept inline so
// there is nothing extra to install.
const char* kIndexHtml = R"HTML(<!doctype html><html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>SaM Music</title>
<style>
:root{--bg:#0b0d14;--fg:#e8eaf0;--mut:#8a90a2;--sur:#161a26;--sur2:#222838;--acc:#5ad1a0}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--fg);font:15px/1.4 system-ui,sans-serif;padding-bottom:250px}
header{padding:14px 16px;background:var(--sur);position:sticky;top:0;z-index:5;display:flex;align-items:center;gap:10px}
header b{font-size:18px}.sp{flex:1}
button{background:var(--sur2);color:var(--fg);border:0;border-radius:8px;padding:8px 12px;font-size:15px;cursor:pointer}
button:active{background:var(--acc);color:#000}
.hidden{display:none}
#dev{padding:12px 16px;background:var(--sur2);border-bottom:1px solid #000}
#dev .dh{display:flex;align-items:center;gap:10px;margin-bottom:8px}#dev .dh b{flex:1}
#dev .t{font-weight:600}.a{color:var(--acc);font-size:13px}
.bar{height:6px;background:#0008;border-radius:3px;cursor:pointer;position:relative}
.bar>i{display:block;height:100%;background:var(--acc);border-radius:3px;width:0}
.ctl{display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin-top:8px}
input[type=range]{flex:1;min-width:100px}
.up{padding:12px 16px;background:var(--sur);display:flex;gap:8px;align-items:center}
ul{list-style:none;margin:0;padding:0}
li{padding:10px 16px;border-bottom:1px solid #0006;display:flex;gap:10px;align-items:center}
li .m{flex:1;min-width:0;cursor:pointer}
li .m .s{font-size:12px;color:var(--mut);white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
li.on .m>div:first-child{color:var(--acc)}
li .cast{padding:6px 9px;font-size:13px}
small{color:var(--mut)}
#player{position:fixed;left:0;right:0;bottom:0;background:var(--sur);border-top:1px solid #000;padding:10px 14px;display:flex;flex-direction:column;gap:6px;z-index:6}
#player .nm{font-weight:600;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.pl-top{display:flex;gap:10px;align-items:center;height:72px}
#art{width:72px;height:72px;border-radius:8px;object-fit:cover;background:var(--sur2);flex:none}
#disc{width:72px;height:72px;border-radius:50%;background:radial-gradient(circle,var(--bg) 18%,var(--sur2) 20%);flex:none}
#viz{flex:1;height:72px;display:block;background:#0006;border-radius:8px}
.seek{display:flex;gap:8px;align-items:center}.seek .bar{flex:1;height:8px}
.seek span{font-size:12px;color:var(--mut);min-width:38px;text-align:center}
.pctl{display:flex;gap:8px;align-items:center}
.pctl button{min-width:64px}
</style></head><body>
<header><b>SaM Music</b><span class="sp"></span>
<button onclick="toggleDev()">Device</button></header>

<div id="dev" class="hidden"><div class="dh"><b>Device playback</b>
<button onclick="toggleDev()">Close</button></div>
<div class="t" id="t">&mdash;</div><div class="a" id="ar"></div>
<div class="bar" id="bar" style="height:8px;margin-top:6px"><i id="fill"></i></div>
<div class="ctl">
<button onclick="cmd('prev')">Prev</button>
<button onclick="cmd('toggle')" id="pp">Play/Pause</button>
<button onclick="cmd('next')">Next</button>
<span id="tm" style="min-width:90px"></span>
Vol<input type="range" id="vol" min="0" max="100" value="70" onchange="cmd('vol',this.value)">
</div>
<div class="ctl">
<button id="bsh" onclick="tgShuffle()">Shuffle: Off</button>
<button id="brp" onclick="tgRepeat()">Repeat: Off</button>
</div></div>

<div class="up"><input type="file" id="f" accept="audio/*" multiple>
<button onclick="up()">Upload</button><small id="us"></small></div>

<ul id="list"></ul>

<div id="player">
<div class="nm" id="now">Tap a song to stream here</div>
<div class="a" id="nowa"></div>
<div class="pl-top"><div id="disc"></div><img id="art" alt="" class="hidden"><canvas id="viz"></canvas></div>
<div class="seek"><span id="cur">0:00</span><div class="bar" id="sbar"><i id="sfill"></i></div><span id="dur">0:00</span></div>
<div class="pctl"><button onclick="bprev()">Prev</button>
<button id="pplay" onclick="bplay()">Play</button>
<button onclick="bnext()">Next</button><span class="sp"></span>
Vol<input type="range" id="bvol" min="0" max="100" value="100"></div>
<audio id="au"></audio>
</div>

<script>
let S={},cur=-1,L=[],bi=-1,AC,an,dataA;
const au=document.getElementById('au');
function fmt(ms){ms=Math.max(0,ms/1000|0);return (ms/60|0)+':'+('0'+(ms%60)).slice(-2)}
function esc(s){return (s||'').replace(/[&<>]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;'}[c]))}
function toggleDev(){document.getElementById('dev').classList.toggle('hidden')}
function cmd(c,v){let u='/api/cmd?c='+c;if(v!==undefined)u+='&v='+encodeURIComponent(v);fetch(u,{method:'POST'}).then(poll)}
function initAudio(){if(AC)return;try{AC=new (window.AudioContext||window.webkitAudioContext)();
 let sn=AC.createMediaElementSource(au);an=AC.createAnalyser();an.fftSize=128;
 dataA=new Uint8Array(an.frequencyBinCount);sn.connect(an);an.connect(AC.destination);drawViz()}catch(e){}}
function drawViz(){requestAnimationFrame(drawViz);if(!an)return;
 let c=document.getElementById('viz'),w=c.width=c.offsetWidth||200,h=c.height=c.offsetHeight||72,x=c.getContext('2d');
 an.getByteFrequencyData(dataA);x.clearRect(0,0,w,h);let n=dataA.length,bw=w/n;
 for(let i=0;i<n;i++){let v=dataA[i]/255,bh=Math.max(1,v*h);
  x.fillStyle='rgba(90,209,160,'+(0.3+0.7*v)+')';x.fillRect(i*bw,h-bh,bw-1,bh)}}
function streamIdx(i){bi=i;au.src='/stream/'+i;initAudio();if(AC)AC.resume();au.play();
 document.getElementById('now').textContent=(L[i]&&L[i].title)||('#'+i);
 document.getElementById('nowa').textContent=(L[i]&&L[i].artist)||'';
 let im=document.getElementById('art'),dc=document.getElementById('disc');
 im.onerror=()=>{im.classList.add('hidden');dc.classList.remove('hidden')};
 im.onload=()=>{im.classList.remove('hidden');dc.classList.add('hidden')};
 im.src='/art/'+i+'?t='+Date.now()}
function bplay(){if(au.paused){if(AC)AC.resume();au.play()}else au.pause()}
function bprev(){if(bi>0)streamIdx(bi-1)}
function bnext(){if(bi>=0&&bi+1<L.length)streamIdx(bi+1)}
function castIdx(i,e){e.stopPropagation();cmd('playindex',i)}
function tgShuffle(){cmd('shuffle',S.shuffle?'off':'on')}
function tgRepeat(){cmd('repeat',S.repeat=='off'?'all':S.repeat=='all'?'one':'off')}
function up(){let fs=document.getElementById('f').files;if(!fs.length)return;let n=0;
 [...fs].forEach(file=>{fetch('/upload/'+encodeURIComponent(file.name),{method:'PUT',body:file})
 .then(()=>{if(++n==fs.length){document.getElementById('us').textContent='uploaded '+n;cmd('rescan');tracks()}})})}
function tracks(){fetch('/api/tracks').then(r=>r.json()).then(t=>{L=t;let h='';
 t.forEach((x,i)=>{h+='<li id="li'+i+'"><div class="m" onclick="streamIdx('+i+')"><div>'+
 esc(x.title)+'</div><div class="s">'+esc(x.artist)+'</div></div><small>'+fmt(x.dur)+'</small>'+
 '<button class="cast" onclick="castIdx('+i+',event)" title="Play on device">&#9654; Dev</button></li>'});
 document.getElementById('list').innerHTML=h;mark()})}
function mark(){document.querySelectorAll('#list li').forEach(l=>l.classList.remove('on'));
 let e=document.getElementById('li'+S.index);if(e)e.classList.add('on')}
function poll(){fetch('/api/state').then(r=>r.json()).then(s=>{S=s;
 document.getElementById('t').textContent=s.title||'\u2014';
 document.getElementById('ar').textContent=s.artist||'';
 document.getElementById('tm').textContent=fmt(s.pos)+' / '+fmt(s.dur);
 document.getElementById('fill').style.width=(s.dur>0?100*s.pos/s.dur:0)+'%';
 if(cur!=s.index){cur=s.index;mark()}
 let bs=document.getElementById('bsh');bs.textContent='Shuffle: '+(s.shuffle?'On':'Off');bs.style.color=s.shuffle?'var(--acc)':'';
 let br=document.getElementById('brp'),rp=s.repeat=='all'?'All':s.repeat=='one'?'One':'Off';
 br.textContent='Repeat: '+rp;br.style.color=(s.repeat&&s.repeat!='off')?'var(--acc)':'';
 let v=document.getElementById('vol');if(document.activeElement!=v)v.value=s.volume})}
document.getElementById('bar').onclick=e=>{let b=e.currentTarget,x=(e.clientX-b.getBoundingClientRect().left)/b.offsetWidth;
 if(S.dur>0)cmd('seek',(x*S.dur/1000).toFixed(1))}
au.addEventListener('timeupdate',()=>{let d=au.duration||0,c2=au.currentTime||0;
 document.getElementById('sfill').style.width=(d>0?100*c2/d:0)+'%';
 document.getElementById('cur').textContent=fmt(c2*1000)});
au.addEventListener('loadedmetadata',()=>{document.getElementById('dur').textContent=fmt((au.duration||0)*1000)});
au.addEventListener('play',()=>document.getElementById('pplay').textContent='Pause');
au.addEventListener('pause',()=>document.getElementById('pplay').textContent='Play');
au.addEventListener('ended',bnext);
function seekTo(e){let b=document.getElementById('sbar'),r=b.getBoundingClientRect();
 let cx=(e.touches?e.touches[0].clientX:e.clientX),f=Math.min(1,Math.max(0,(cx-r.left)/r.width));
 if(au.duration)au.currentTime=f*au.duration}
let sb=document.getElementById('sbar'),drag=false;
sb.addEventListener('pointerdown',e=>{drag=true;seekTo(e)});
window.addEventListener('pointermove',e=>{if(drag)seekTo(e)});
window.addEventListener('pointerup',()=>drag=false);
document.getElementById('bvol').addEventListener('input',e=>{au.volume=e.target.value/100});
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
