#include "net/radio_service.hpp"

#include "audio/audio_engine.hpp"
#include "core/version.hpp"
#include "db/library_scanner.hpp"
#include "net/lan_service.hpp"
#include "net/mini_json.hpp"
#include "net/net_identity.hpp"
#include "net/net_socket.hpp"
#include "platform/platform_fs.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

namespace xcm::net {

namespace {

constexpr int64_t kPairingCodeTtlSec     = 600; // 10 minutes
constexpr int     kMaxPairFailsPerMinute = 8;
constexpr size_t  kMaxEventLogEntries    = 64;

int64_t now_unix_sec() {
    return static_cast<int64_t>(std::time(nullptr));
}

bool read_entire_text_file(const std::string& path, std::string& out) {
    out.clear();
    if (path.empty()) return false;
    FILE* f = fopen_utf8(path, "rb");
    if (!f) return false;
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        out.append(buf, n);
        if (out.size() > 2u * 1024u * 1024u) {
            std::fclose(f);
            out.clear();
            return false;
        }
    }
    std::fclose(f);
    return !out.empty();
}

std::string get_query_param(const std::string& query, const std::string& key) {
    size_t pos = 0;
    while (pos < query.size()) {
        size_t amp = query.find('&', pos);
        if (amp == std::string::npos) amp = query.size();
        const std::string pair = query.substr(pos, amp - pos);
        const size_t eq = pair.find('=');
        if (eq != std::string::npos) {
            const std::string k = RadioService::url_decode(pair.substr(0, eq));
            if (k == key) {
                return RadioService::url_decode(pair.substr(eq + 1));
            }
        }
        pos = amp + 1;
    }
    return {};
}

std::string sanitize_download_filename(const std::string& raw, const std::string& fallback_ext) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char c : raw) {
        if (c < 0x20 || c == '"' || c == '\\' || c == '/' || c == ';' || c == '\r' || c == '\n') {
            out.push_back('_');
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    if (out.empty()) {
        out = "track" + (fallback_ext.empty() ? ".bin" : fallback_ext);
    }
    return out;
}

std::string mime_type_for_codec_or_ext(const std::string& codec, const std::string& ext) {
    std::string low = ext;
    for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (low == ".flac" || codec == "FLAC") return "audio/flac";
    if (low == ".mp3"  || codec == "MP3")  return "audio/mpeg";
    if (low == ".ogg"  || codec == "Vorbis") return "audio/ogg";
    if (low == ".opus" || codec == "Opus") return "audio/ogg; codecs=opus";
    if (low == ".wav"  || codec == "WAV")  return "audio/wav";
    if (low == ".aiff" || low == ".aif" || codec == "AIFF") return "audio/aiff";
    return "application/octet-stream";
}

bool contains_ci(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return true;
    auto it = std::search(haystack.begin(), haystack.end(),
                          needle.begin(), needle.end(),
                          [](unsigned char a, unsigned char b) {
                              return std::tolower(a) == std::tolower(b);
                          });
    return it != haystack.end();
}

std::string camelot_label(uint8_t key) {
    static constexpr const char* kLabels[24] = {
        "1A", "2A", "3A", "4A", "5A", "6A", "7A", "8A", "9A", "10A", "11A", "12A",
        "1B", "2B", "3B", "4B", "5B", "6B", "7B", "8B", "9B", "10B", "11B", "12B"
    };
    return (key < 24) ? kLabels[key] : "8A";
}

JsonValue track_to_json(const RadioTrackView& t, bool can_download) {
    JsonValue obj = JsonValue::make_object();
    obj.set_uint("track_id", t.track_id);
    obj.set_str("title", t.title);
    obj.set_str("artist", t.artist);
    obj.set_str("album", t.album);
    obj.set_str("album_artist", t.album_artist);
    obj.set_str("genre", t.genre);
    obj.set_str("codec", t.codec_type);
    obj.set_int("year", t.year);
    obj.set_int("track_num", t.track_num);
    obj.set_int("disc_num", t.disc_num);
    obj.set_double("duration_sec", t.duration_sec);
    obj.set_int("bitrate_kbps", t.bitrate_kbps);
    obj.set_int("sample_rate_hz", t.sample_rate_hz);
    obj.set_uint("file_size_bytes", t.file_size_bytes);
    obj.set_double("bpm", static_cast<double>(t.bpm));
    obj.set_int("camelot_key", static_cast<int>(t.camelot_key));
    obj.set_str("key_label", camelot_label(t.camelot_key));
    obj.set_bool("has_mir", t.has_mir);
    obj.set_str("source", t.source_label);
    obj.set_bool("can_download", can_download && (t.is_local || !t.remote_peer_uuid.empty()));
    return obj;
}

void set_json_error(RadioHttpResponse& resp, int status, const char* code, const std::string& detail = {}) {
    resp.status       = status;
    resp.content_type = "application/json; charset=utf-8";
    JsonValue obj = JsonValue::make_object();
    obj.set_bool("ok", false);
    obj.set_str("error", code ? code : "error");
    if (!detail.empty()) obj.set_str("detail", detail);
    resp.body = obj.dump();
}

bool is_forbidden_mutation_route(const std::string& method, const std::string& path) {
    // Unconditionally enforce strict read-only library & host boundaries on Companion API
    if (method == "DELETE" || method == "PUT" || method == "PATCH") {
        return true;
    }
    if (path.rfind("/radio/v1/metadata", 0) == 0 ||
        path.rfind("/radio/v1/tags", 0) == 0 ||
        path.rfind("/radio/v1/rating", 0) == 0 ||
        path.rfind("/radio/v1/settings", 0) == 0 ||
        path.rfind("/radio/v1/users", 0) == 0 ||
        path.rfind("/radio/v1/firewall", 0) == 0 ||
        path.rfind("/radio/v1/folders", 0) == 0) {
        return true;
    }
    if (method == "POST" &&
        (path.rfind("/radio/v1/library", 0) == 0 ||
         path.rfind("/radio/v1/tracks", 0) == 0 ||
         path.rfind("/radio/v1/playlists", 0) == 0)) {
        return true;
    }
    return false;
}

std::string build_web_listener_html_page(const std::string& station_name,
                                         bool public_stream,
                                         int bitrate_kbps) {
    std::string esc_name;
    esc_name.reserve(station_name.size());
    for (char c : station_name) {
        if (c == '<') esc_name += "&lt;";
        else if (c == '>') esc_name += "&gt;";
        else if (c == '&') esc_name += "&amp;";
        else if (c == '"') esc_name += "&quot;";
        else esc_name.push_back(c);
    }

    std::ostringstream html;
    html << R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta http-equiv="Cache-Control" content="no-store, no-cache, must-revalidate">
<meta http-equiv="Pragma" content="no-cache">
<meta http-equiv="Expires" content="0">
<title>)HTML" << esc_name << R"HTML( — xcMusic Live Radio</title>
<style>
:root{--bg:#10141c;--card:#181f2b;--bdr:#2a3548;--fg:#e8eef8;--mut:#93a4bd;--acc:#39c6a8;--live:#e5484d;}
*{box-sizing:border-box}
body{margin:0;min-height:100vh;display:flex;align-items:center;justify-content:center;background:var(--bg);color:var(--fg);font:15px/1.5 system-ui,-apple-system,Segoe UI,Roboto,sans-serif;padding:18px}
.card{width:100%;max-width:460px;background:var(--card);border:1px solid var(--bdr);border-radius:12px;padding:20px;box-shadow:0 16px 40px rgba(0,0,0,.45)}
.hdr{display:flex;align-items:center;justify-content:space-between;gap:10px;margin-bottom:14px}
.stn{font-size:18px;font-weight:700;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.pill{display:inline-flex;align-items:center;gap:6px;padding:3px 9px;border-radius:999px;font-size:12px;font-weight:700;background:rgba(229,72,77,.18);color:#ff868a;border:1px solid rgba(229,72,77,.45)}
.dot{width:8px;height:8px;border-radius:50%;background:var(--live)}
.np{display:flex;gap:14px;align-items:center;margin-bottom:14px}
.art{width:96px;height:96px;border-radius:8px;background:#0b0e14;border:1px solid var(--bdr);object-fit:cover;flex:0 0 96px}
.meta{min-width:0;flex:1}
.title{font-size:17px;font-weight:700;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.artist{color:var(--acc);font-weight:600;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.album,.sub{color:var(--mut);font-size:13px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.bar{height:5px;border-radius:3px;background:#0c1017;overflow:hidden;margin:10px 0 6px}
.fill{height:100%;width:0;background:var(--acc);transition:width .4s linear}
.times{display:flex;justify-content:space-between;font-size:12px;color:var(--mut);margin-bottom:12px}
audio{width:100%;margin:4px 0 8px}
.foot{display:flex;align-items:center;justify-content:space-between;gap:8px;font-size:12px;color:var(--mut);border-top:1px solid var(--bdr);padding-top:10px;margin-top:8px}
.foot-r{display:flex;align-items:center;gap:8px}
.rejoin{padding:3px 8px;border-radius:5px;border:1px solid var(--bdr);background:#121824;color:var(--fg);font-size:11px;font-weight:600;cursor:pointer}
.rejoin:hover{border-color:var(--acc);color:var(--acc)}
.auth{margin-top:12px;padding:12px;border-radius:8px;background:#121824;border:1px solid var(--bdr)}
.auth input{width:100%;padding:8px 10px;margin:6px 0 8px;border-radius:6px;border:1px solid var(--bdr);background:#0c1017;color:var(--fg);font-family:monospace}
.auth button{width:100%;padding:8px 12px;border:0;border-radius:6px;background:var(--acc);color:#061a16;font-weight:700;cursor:pointer}
.err{color:#ff868a;font-size:13px;margin-top:6px}
.hide{display:none}
</style>
</head>
<body>
<div class="card">
  <div class="hdr">
    <div class="stn">)HTML" << esc_name << R"HTML(</div>
    <div class="pill"><span class="dot"></span>LIVE</div>
  </div>
  <div id="playerWrap" class=")HTML" << (public_stream ? "" : "hide") << R"HTML(">
    <div class="np">
      <img id="art" class="art" alt="Cover" src="">
      <div class="meta">
        <div id="title" class="title">Connecting...</div>
        <div id="artist" class="artist">---</div>
        <div id="album" class="album">---</div>
        <div id="mode" class="sub">Ogg/Opus )HTML" << bitrate_kbps << R"HTML( kbps</div>
      </div>
    </div>
    <div class="bar"><div id="fill" class="fill"></div></div>
    <div class="times"><span id="el">00:00</span><span id="dur">00:00</span></div>
    <audio id="aud" controls preload="none"></audio>
    <div class="foot">
      <span id="status">Stream ready</span>
      <span class="foot-r">
        <span id="listeners">0 listeners</span>
        <button id="rejoinBtn" class="rejoin" type="button" title="Flush buffered audio and reconnect to the live broadcast edge">Rejoin Live</button>
      </span>
    </div>
  </div>
  <div id="authBox" class="auth )HTML" << (public_stream ? "hide" : "") << R"HTML(">
    <div><strong>Private Stream</strong> — Enter your pairing code to listen:</div>
    <input id="codeIn" placeholder="XXXX-XXXX" autocomplete="off">
    <button id="pairBtn" type="button">Connect</button>
    <div id="authErr" class="err"></div>
  </div>
</div>
<script>
const isPublic = )HTML" << (public_stream ? "true" : "false") << R"HTML(;
let tok = sessionStorage.getItem('xcm_radio_tok') || '';
let curState = {elapsed_sec:0,duration_sec:0,playback_status:'stopped',track_id:0};
let es = null;
let streamGen = 0;
let wantPlaying = false;
let reloading = false;
let streamDropped = false;
let reconnectTimer = null;
const aud = document.getElementById('aud');
function fmt(s){s=Math.max(0,Math.floor(s||0));const m=Math.floor(s/60),r=s%60;return String(m).padStart(2,'0')+':'+String(r).padStart(2,'0');}
function qs(){return tok ? ('?token='+encodeURIComponent(tok)) : '';}
function buildStreamUrl(){
  streamGen += 1;
  const bust = 'continuous=1&_=' + Date.now() + '-' + streamGen;
  return '/stream.ogg' + (tok ? ('?token='+encodeURIComponent(tok)+'&'+bust) : ('?'+bust));
}
function clearReconnect(){ if(reconnectTimer){ clearTimeout(reconnectTimer); reconnectTimer = null; } }
function resetAudioToLiveEdge(autoPlay){
  clearReconnect();
  reloading = true;
  try { aud.pause(); } catch(e){}
  aud.removeAttribute('src');
  aud.load();
  aud.src = buildStreamUrl();
  streamDropped = false;
  reloading = false;
  if(autoPlay){
    wantPlaying = true;
    const p = aud.play();
    if(p && p.catch){ p.catch(()=>{}); }
  }
}
function scheduleReconnect(delayMs){
  if(!wantPlaying || reconnectTimer) return;
  document.getElementById('status').textContent = 'Reconnecting live stream...';
  reconnectTimer = setTimeout(()=>{
    reconnectTimer = null;
    if(wantPlaying){ resetAudioToLiveEdge(true); }
  }, delayMs);
}
aud.addEventListener('play', ()=>{
  if(reloading) return;
  wantPlaying = true;
  if(streamDropped || aud.ended || aud.error){
    resetAudioToLiveEdge(true);
  }
});
aud.addEventListener('playing', ()=>{
  streamDropped = false;
  clearReconnect();
});
aud.addEventListener('pause', ()=>{
  if(reloading) return;
  // Ignore automatic pause fired right before ended/error
  if(aud.ended || aud.error) return;
  wantPlaying = false;
  // Immediately close the stale HTTP stream and flush browser MediaCache buffer,
  // then arm a brand-new unused cache-busted URL (preload="none" fetches 0 bytes until Play).
  resetAudioToLiveEdge(false);
});
aud.addEventListener('ended', ()=>{
  if(reloading) return;
  streamDropped = true;
  if(wantPlaying){ scheduleReconnect(1200); }
  else { resetAudioToLiveEdge(false); }
});
aud.addEventListener('error', ()=>{
  if(reloading) return;
  streamDropped = true;
  if(wantPlaying){ scheduleReconnect(1500); }
});
document.getElementById('rejoinBtn').onclick = () => { resetAudioToLiveEdge(true); };
function applyState(d){
  if(!d) return;
  const tid = (d.track && d.track.track_id) || 0;
  document.getElementById('title').textContent = (d.track && d.track.title) || 'Idle / Waiting for playback';
  document.getElementById('artist').textContent = (d.track && d.track.artist) || '---';
  document.getElementById('album').textContent = (d.track && d.track.album) || '';
  const adj = d.autodj_enabled ? (' | AutoDJ' + (d.music_square_enabled ? ' + Mood' : '')) : '';
  document.getElementById('mode').textContent = 'Ogg/Opus ' + (d.bitrate_kbps||128) + ' kbps' + adj;
  document.getElementById('status').textContent = (d.playback_status||'stopped').toUpperCase();
  const n = d.listeners || 0;
  document.getElementById('listeners').textContent = n + (n===1 ? ' listener' : ' listeners');
  if(tid !== curState.track_id){
    const img = document.getElementById('art');
    img.src = '/radio/v1/artwork/current' + (qs() ? qs()+'&v='+tid : '?v='+tid);
  }
  curState = {elapsed_sec:d.elapsed_sec||0,duration_sec:d.duration_sec||0,playback_status:d.playback_status||'stopped',track_id:tid};
  renderTime();
  if(d.broadcasting && wantPlaying && (streamDropped || aud.ended || aud.error)){
    resetAudioToLiveEdge(true);
  }
}
function renderTime(){
  document.getElementById('el').textContent = fmt(curState.elapsed_sec);
  document.getElementById('dur').textContent = fmt(curState.duration_sec);
  const pct = curState.duration_sec > 0 ? Math.min(100, (curState.elapsed_sec/curState.duration_sec)*100) : 0;
  document.getElementById('fill').style.width = pct.toFixed(1) + '%';
}
setInterval(()=>{if(curState.playback_status==='playing' && curState.duration_sec>0){curState.elapsed_sec=Math.min(curState.duration_sec,curState.elapsed_sec+0.5);renderTime();}},500);
function startStream(){
  document.getElementById('playerWrap').classList.remove('hide');
  document.getElementById('authBox').classList.add('hide');
  resetAudioToLiveEdge(false);
  if(es) es.close();
  es = new EventSource('/radio/v1/events' + (tok ? ('?token='+encodeURIComponent(tok)+'&_='+Date.now()) : ('?_='+Date.now())));
  es.addEventListener('state', ev => { try{applyState(JSON.parse(ev.data));}catch(e){} });
  es.onerror = () => {
    document.getElementById('status').textContent = 'Reconnecting...';
    if(wantPlaying){ streamDropped = true; }
  };
}
window.addEventListener('pageshow', ev => { if(ev.persisted && (isPublic || tok)){ startStream(); } });
window.addEventListener('pagehide', () => {
  wantPlaying = false;
  clearReconnect();
  if(es){ es.close(); es = null; }
  reloading = true;
  try { aud.pause(); } catch(e){}
  aud.removeAttribute('src');
  aud.load();
  reloading = false;
});
document.getElementById('pairBtn').onclick = async () => {
  const code = document.getElementById('codeIn').value.trim();
  const errEl = document.getElementById('authErr');
  errEl.textContent = '';
  try{
    const r = await fetch('/radio/v1/auth/pair',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({code,device_name:'Web Listener'})});
    const j = await r.json();
    if(!r.ok || !j.ok){errEl.textContent = j.error || 'Pairing failed'; return;}
    tok = j.token; sessionStorage.setItem('xcm_radio_tok', tok);
    startStream();
  }catch(e){errEl.textContent='Network error';}
};
if(isPublic || tok){ startStream(); }
</script>
</body>
</html>)HTML";
    return html.str();
}

} // namespace

RadioService::~RadioService() {
    shutdown();
}

std::string RadioService::generate_pairing_code() {
    static constexpr char kAlphabet[] = "23456789ABCDEFGHJKLMNPQRSTUVWXYZ"; // 32 unambiguous symbols
    unsigned char rnd[8] = {0};
    generate_random_bytes(rnd, sizeof(rnd));
    std::string out;
    out.reserve(9);
    for (int i = 0; i < 8; ++i) {
        if (i == 4) out.push_back('-');
        out.push_back(kAlphabet[rnd[i] & 31u]);
    }
    return out;
}

std::string RadioService::normalize_pairing_code(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char c : raw) {
        if (c == '-' || c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        out.push_back(static_cast<char>(std::toupper(c)));
    }
    return out;
}

std::string RadioService::url_encode(const std::string& raw) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(raw.size() * 2);
    for (unsigned char c : raw) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0xF]);
            out.push_back(kHex[c & 0xF]);
        }
    }
    return out;
}

std::string RadioService::url_decode(const std::string& raw) {
    auto hex_val = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '%' && i + 2 < raw.size()) {
            const int hi = hex_val(raw[i + 1]);
            const int lo = hex_val(raw[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        } else if (raw[i] == '+') {
            out.push_back(' ');
            continue;
        }
        out.push_back(raw[i]);
    }
    return out;
}

bool RadioService::init(DatabaseManager* db, AudioEngine* audio, LanMeshService* lan_service) {
    shutdown();
    db_          = db;
    audio_       = audio;
    lan_service_ = lan_service;

    DbRadioConfig loaded{};
    if (db_ && db_->load_radio_config(loaded)) {
        if (loaded.station_name.empty()) {
            const std::string host = get_local_hostname();
            loaded.station_name = host.empty() ? "xcMusic Radio" : (host + " Radio");
        }
        if (loaded.port == 0) loaded.port = kDefaultRadioPort;
        if (loaded.bind_address.empty()) loaded.bind_address = "0.0.0.0";
        loaded.bitrate_kbps = std::clamp(loaded.bitrate_kbps, 96, 192);
    } else {
        const std::string host = get_local_hostname();
        loaded.station_name = host.empty() ? "xcMusic Radio" : (host + " Radio");
        loaded.port         = kDefaultRadioPort;
        loaded.bind_address = "0.0.0.0";
        loaded.bitrate_kbps = 128;
        loaded.public_stream = true;
    }

    {
        std::lock_guard<std::mutex> lk(cfg_mtx_);
        cfg_ = loaded;
        refresh_firewall_capabilities_locked();
    }
    if (audio_) {
        audio_->set_local_speakers_muted(loaded.mute_local_speakers);
    }
    if (db_) {
        db_->prune_expired_radio_pairing_tokens(now_unix_sec());
    }
    return true;
}

void RadioService::shutdown() {
    // Preserve persisted radio_enabled preference across normal shutdown / Headless->GUI handoff
    stop_broadcast(false);
    {
        std::lock_guard<std::mutex> flk(firewall_thread_mtx_);
        if (firewall_op_thread_.joinable()) {
            firewall_op_thread_.join();
        }
    }
    {
        std::lock_guard<std::mutex> lk(sse_mtx_);
        ++sse_seq_;
    }
    sse_cv_.notify_all();
    {
        std::lock_guard<std::mutex> lk(snap_mtx_);
        catalog_snap_.reset();
        now_playing_snap_.reset();
        catalog_filter_fn_ = nullptr;
    }
    db_          = nullptr;
    audio_       = nullptr;
    lan_service_ = nullptr;
}

void RadioService::apply_cli_overrides(uint16_t override_port, const std::string& override_public_url) {
    std::lock_guard<std::mutex> lk(cfg_mtx_);
    cli_override_port_       = override_port;
    cli_override_public_url_ = override_public_url;
    refresh_firewall_capabilities_locked();
}

DbRadioConfig RadioService::get_config_snapshot() const {
    std::lock_guard<std::mutex> lk(cfg_mtx_);
    DbRadioConfig c = cfg_;
    if (cli_override_port_ != 0) c.port = cli_override_port_;
    if (!cli_override_public_url_.empty()) c.public_url = cli_override_public_url_;
    return c;
}

bool RadioService::update_config(const DbRadioConfig& new_cfg,
                                 bool restart_if_running,
                                 std::string* out_err) {
    DbRadioConfig clean = new_cfg;
    if (clean.station_name.empty()) {
        const std::string host = get_local_hostname();
        clean.station_name = host.empty() ? "xcMusic Radio" : (host + " Radio");
    }
    if (clean.bind_address.empty()) clean.bind_address = "0.0.0.0";
    if (clean.port == 0) clean.port = kDefaultRadioPort;
    clean.bitrate_kbps = std::clamp(clean.bitrate_kbps, 96, 192);
    clean.tls_mode     = std::clamp(clean.tls_mode, 0, 2);

    // Enforce strict port isolation from LAN Mesh port (default 42871)
    if (lan_service_) {
        const auto lan_cfg = lan_service_->get_node_config_snapshot();
        if (lan_cfg.https_port != 0 && clean.port == lan_cfg.https_port) {
            if (out_err) {
                *out_err = "Radio port (" + std::to_string(clean.port) +
                           ") must differ from LAN Mesh port (" + std::to_string(lan_cfg.https_port) + ")";
            }
            return false;
        }
    }

    bool need_restart = false;
    {
        std::lock_guard<std::mutex> lk(cfg_mtx_);
        // Preserve generated self-signed radio TLS material & firewall ack if caller didn't supply them
        if (clean.cert_pem.empty() && !cfg_.cert_pem.empty()) {
            clean.cert_pem         = cfg_.cert_pem;
            clean.privkey_pem      = cfg_.privkey_pem;
            clean.cert_fingerprint = cfg_.cert_fingerprint;
        }
        if (clean.firewall_ack_sig.empty() && !cfg_.firewall_ack_sig.empty()) {
            clean.firewall_ack_sig = cfg_.firewall_ack_sig;
        }
        need_restart = (clean.bind_address != cfg_.bind_address ||
                        clean.port != cfg_.port ||
                        clean.tls_mode != cfg_.tls_mode ||
                        clean.custom_cert_path != cfg_.custom_cert_path ||
                        clean.custom_key_path != cfg_.custom_key_path);
        cfg_ = clean;
        refresh_firewall_capabilities_locked();
    }

    if (db_) {
        db_->save_radio_config(clean);
    }
    if (audio_) {
        audio_->set_local_speakers_muted(clean.mute_local_speakers);
    }
    broadcaster_.set_bitrate_kbps(clean.bitrate_kbps);
    notify_sse_state_changed();

    if (restart_if_running && is_broadcasting() && need_restart) {
        stop_broadcast(false);
        return start_broadcast(out_err);
    }
    return true;
}

bool RadioService::ensure_radio_tls_material_locked(std::string& out_cert_pem,
                                                    std::string& out_key_pem,
                                                    std::string& out_fp,
                                                    std::string* out_err) {
    out_cert_pem.clear();
    out_key_pem.clear();
    out_fp.clear();

    const auto mode = static_cast<RadioTlsMode>(cfg_.tls_mode);
    if (mode == RadioTlsMode::DirectCustomPem) {
        if (!read_entire_text_file(cfg_.custom_cert_path, out_cert_pem) ||
            !read_entire_text_file(cfg_.custom_key_path, out_key_pem)) {
            if (out_err) *out_err = "Failed to read custom HTTPS PEM certificate or private key file";
            return false;
        }
        NodeIdentityMaterial mat;
        mat.cert_pem    = out_cert_pem;
        mat.privkey_pem = out_key_pem;
        if (!validate_node_identity(mat, out_fp, out_err)) {
            return false;
        }
        cfg_.cert_fingerprint = out_fp;
        return true;
    }

    if (mode == RadioTlsMode::DirectSelfSigned) {
        if (!cfg_.cert_pem.empty() && !cfg_.privkey_pem.empty()) {
            NodeIdentityMaterial mat;
            mat.cert_pem    = cfg_.cert_pem;
            mat.privkey_pem = cfg_.privkey_pem;
            if (validate_node_identity(mat, out_fp, nullptr)) {
                out_cert_pem = cfg_.cert_pem;
                out_key_pem  = cfg_.privkey_pem;
                cfg_.cert_fingerprint = out_fp;
                return true;
            }
        }
        NodeIdentityMaterial fresh;
        if (!generate_node_identity(cfg_.station_name.empty() ? "xcMusic-Radio" : cfg_.station_name,
                                    fresh, out_err)) {
            return false;
        }
        cfg_.cert_pem         = fresh.cert_pem;
        cfg_.privkey_pem      = fresh.privkey_pem;
        cfg_.cert_fingerprint = fresh.cert_fingerprint;
        out_cert_pem          = fresh.cert_pem;
        out_key_pem           = fresh.privkey_pem;
        out_fp                = fresh.cert_fingerprint;
        if (db_) {
            db_->save_radio_config(cfg_);
        }
        return true;
    }

    return true;
}

bool RadioService::start_broadcast(std::string* out_err) {
    if (is_broadcasting()) return true;
    if (!audio_) {
        if (out_err) *out_err = "AudioEngine is not initialized";
        return false;
    }

    RadioServerConfig scfg;
    int bitrate = 128;
    std::string station_name;

    {
        std::lock_guard<std::mutex> lk(cfg_mtx_);
        const uint16_t effective_port = (cli_override_port_ != 0) ? cli_override_port_ : cfg_.port;
        if (lan_service_) {
            const auto lan_cfg = lan_service_->get_node_config_snapshot();
            if (effective_port != 0 && lan_cfg.https_port != 0 && effective_port == lan_cfg.https_port) {
                if (out_err) {
                    *out_err = "Radio port conflicts with LAN Mesh port (" +
                               std::to_string(lan_cfg.https_port) + ")";
                }
                return false;
            }
        }

        scfg.bind_ip = cfg_.bind_address.empty() ? "0.0.0.0" : cfg_.bind_address;
        scfg.port    = effective_port;
        scfg.use_tls = (cfg_.tls_mode != static_cast<int>(RadioTlsMode::ReverseProxyHttp));
        if (scfg.use_tls) {
            std::string fp;
            if (!ensure_radio_tls_material_locked(scfg.cert_pem, scfg.privkey_pem, fp, out_err)) {
                return false;
            }
        }
        bitrate      = std::clamp(cfg_.bitrate_kbps, 96, 192);
        station_name = cfg_.station_name.empty() ? "xcMusic Radio" : cfg_.station_name;
    }

    RadioTrackMeta init_meta;
    init_meta.station_name = station_name;
    {
        std::lock_guard<std::mutex> lk(snap_mtx_);
        if (now_playing_snap_ && now_playing_snap_->has_current_track) {
            init_meta.track_id = now_playing_snap_->current_track.track_id;
            init_meta.title    = now_playing_snap_->current_track.title;
            init_meta.artist   = now_playing_snap_->current_track.artist;
            init_meta.album    = now_playing_snap_->current_track.album;
        }
    }

    broadcaster_.set_listener_count_callback([this](int /*cnt*/) {
        notify_sse_state_changed();
    });

    sse_stopping_.store(false, std::memory_order_release);

    if (!broadcaster_.start(audio_, bitrate, init_meta, out_err)) {
        return false;
    }

    if (!server_.start(scfg,
                       [this](const HttpRequest& req, RadioHttpResponse& resp) {
                           handle_http_request(req, resp);
                       },
                       out_err)) {
        broadcaster_.stop();
        return false;
    }

    {
        std::lock_guard<std::mutex> lk(cfg_mtx_);
        cfg_.radio_enabled = true;
        refresh_firewall_capabilities_locked();
        if (db_) db_->save_radio_config(cfg_);
    }

    push_event_log("Live Radio started (" + effective_stream_url() + ", " +
                   std::to_string(bitrate) + " kbps Opus)");
    notify_sse_state_changed();
    return true;
}

void RadioService::stop_broadcast(bool persist_disabled) {
    const bool was_running = is_broadcasting() || server_.is_running() || broadcaster_.is_running();

    // Signal SSE streams, HTTP keep-alive sockets, and Ogg broadcaster simultaneously BEFORE joining
    // so stop_broadcast() never blocks waiting on 15s SSE keepalive or idle Keep-Alive timeouts.
    sse_stopping_.store(true, std::memory_order_release);
    server_.signal_stop();
    {
        std::lock_guard<std::mutex> lk(sse_mtx_);
        ++sse_seq_;
    }
    sse_cv_.notify_all();
    broadcaster_.stop();
    server_.stop();

    if (was_running) {
        if (persist_disabled) {
            std::lock_guard<std::mutex> lk(cfg_mtx_);
            cfg_.radio_enabled = false;
            if (db_) db_->save_radio_config(cfg_);
        }
        push_event_log("Live Radio stopped.");
    }
}

std::string RadioService::effective_base_url() const {
    const DbRadioConfig c = get_config_snapshot();
    if (!c.public_url.empty()) {
        std::string u = c.public_url;
        while (!u.empty() && u.back() == '/') u.pop_back();
        return u;
    }
    const bool tls = (c.tls_mode != static_cast<int>(RadioTlsMode::ReverseProxyHttp));
    const uint16_t port = server_.is_running() ? server_.bound_port() : c.port;
    std::string host = "127.0.0.1";
    if (c.bind_address != "127.0.0.1") {
        const auto ifaces = list_local_ipv4_interfaces();
        for (const auto& iface : ifaces) {
            if (!iface.is_loopback && !iface.is_virtual_bridge && !iface.ip.empty()) {
                host = iface.ip;
                break;
            }
        }
        if (host == "127.0.0.1") {
            for (const auto& iface : ifaces) {
                if (!iface.is_loopback && !iface.ip.empty()) {
                    host = iface.ip;
                    break;
                }
            }
        }
    }
    return std::string(tls ? "https://" : "http://") + host + ":" + std::to_string(port);
}

std::string RadioService::effective_stream_url() const {
    return effective_base_url() + "/stream.ogg";
}

std::vector<std::string> RadioService::local_lan_base_urls() const {
    const DbRadioConfig c = get_config_snapshot();
    const bool tls = (c.tls_mode != static_cast<int>(RadioTlsMode::ReverseProxyHttp));
    const uint16_t port = server_.is_running() ? server_.bound_port() : c.port;
    const std::string scheme = tls ? "https://" : "http://";
    std::vector<std::string> urls;
    if (c.bind_address == "127.0.0.1") {
        urls.push_back(scheme + "127.0.0.1:" + std::to_string(port));
        return urls;
    }
    const auto ifaces = list_local_ipv4_interfaces();
    for (const auto& iface : ifaces) {
        if (!iface.is_loopback && !iface.is_virtual_bridge && !iface.ip.empty()) {
            urls.push_back(scheme + iface.ip + ":" + std::to_string(port));
        }
    }
    if (urls.empty()) {
        for (const auto& iface : ifaces) {
            if (!iface.is_loopback && !iface.ip.empty()) {
                urls.push_back(scheme + iface.ip + ":" + std::to_string(port));
            }
        }
    }
    if (urls.empty()) {
        urls.push_back(scheme + "127.0.0.1:" + std::to_string(port));
    }
    return urls;
}

void RadioService::refresh_firewall_capabilities_locked() {
    const uint16_t port = server_.is_running()
                              ? server_.bound_port()
                              : ((cli_override_port_ != 0) ? cli_override_port_ : cfg_.port);
    const bool was_busy   = firewall_status_.busy;
    const std::string msg = firewall_status_.last_action_msg;
    firewall_status_ = get_passive_linux_radio_firewall_capabilities(port);
    firewall_status_.busy            = was_busy;
    firewall_status_.last_action_msg = msg;
    const std::string want_sig = "radio:" + std::to_string(port);
    if (cfg_.firewall_ack_sig == want_sig) {
        firewall_status_.verified_working = true;
    }
}

void RadioService::note_remote_lan_peer_reached(const std::string& peer_ip) {
    if (peer_ip.empty() || peer_ip == "127.0.0.1" || peer_ip == "::1") return;
    DatabaseManager* db_to_save = nullptr;
    DbRadioConfig cfg_snap;
    {
        std::lock_guard<std::mutex> lk(cfg_mtx_);
        if (firewall_status_.verified_working) return;
        firewall_status_.verified_working = true;
        const uint16_t port = server_.is_running()
                                  ? server_.bound_port()
                                  : ((cli_override_port_ != 0) ? cli_override_port_ : cfg_.port);
        const std::string ack = "radio:" + std::to_string(port);
        if (cfg_.firewall_ack_sig != ack) {
            cfg_.firewall_ack_sig = ack;
            cfg_snap              = cfg_;
            db_to_save            = db_;
        }
    }
    if (db_to_save) {
        db_to_save->save_radio_config(cfg_snap);
    }
}

LanFirewallStatus RadioService::get_firewall_status() const {
    std::lock_guard<std::mutex> lk(cfg_mtx_);
    return firewall_status_;
}

void RadioService::allow_radio_port_in_firewall_async() {
    uint16_t port = server_.bound_port();
    {
        std::lock_guard<std::mutex> lk(cfg_mtx_);
        if (firewall_status_.busy) return;
        if (port == 0) port = (cli_override_port_ != 0) ? cli_override_port_ : cfg_.port;
        firewall_status_.busy            = true;
        firewall_status_.last_action_msg = "Waiting for Linux firewall authorization (Polkit)...";
    }

    std::lock_guard<std::mutex> flk(firewall_thread_mtx_);
    if (firewall_op_thread_.joinable()) {
        firewall_op_thread_.join();
    }

    firewall_op_thread_ = std::thread([this, port]() {
        std::string action_msg;
        const bool ok = allow_radio_port_via_polkit(port, &action_msg);

        DatabaseManager* db_to_save = nullptr;
        DbRadioConfig cfg_snap;
        {
            std::lock_guard<std::mutex> lk(cfg_mtx_);
            firewall_status_.busy            = false;
            firewall_status_.last_action_msg = action_msg;
            if (ok) {
                firewall_status_.verified_working = true;
                const std::string ack = "radio:" + std::to_string(port);
                if (cfg_.firewall_ack_sig != ack) {
                    cfg_.firewall_ack_sig = ack;
                    cfg_snap              = cfg_;
                    db_to_save            = db_;
                }
            }
        }
        if (db_to_save) {
            db_to_save->save_radio_config(cfg_snap);
        }
        if (ok) {
            push_event_log(action_msg);
        }
    });
}

void RadioService::dismiss_firewall_tip() {
    DatabaseManager* db_to_save = nullptr;
    DbRadioConfig cfg_snap;
    {
        std::lock_guard<std::mutex> lk(cfg_mtx_);
        const uint16_t port = server_.is_running()
                                  ? server_.bound_port()
                                  : ((cli_override_port_ != 0) ? cli_override_port_ : cfg_.port);
        firewall_status_.verified_working = true;
        cfg_.firewall_ack_sig             = "radio:" + std::to_string(port);
        cfg_snap                          = cfg_;
        db_to_save                        = db_;
    }
    if (db_to_save) {
        db_to_save->save_radio_config(cfg_snap);
    }
}

bool RadioService::create_user_and_pairing_ticket(const std::string& username,
                                                  bool can_control,
                                                  bool can_download,
                                                  RadioPairingTicket& out_ticket,
                                                  std::string* out_err) {
    out_ticket = RadioPairingTicket{};
    if (!db_) {
        if (out_err) *out_err = "Database is not open";
        return false;
    }
    std::string trimmed = username;
    while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.front()))) trimmed.erase(trimmed.begin());
    while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.back()))) trimmed.pop_back();
    if (trimmed.empty() || trimmed.size() > 64) {
        if (out_err) *out_err = "Username must be 1..64 characters";
        return false;
    }

    DbRadioUser existing{};
    int64_t user_id = 0;
    if (db_->get_radio_user_by_name(trimmed, existing)) {
        user_id = existing.user_id;
        if (existing.revoked) {
            db_->set_radio_user_revoked(user_id, false);
        }
        db_->update_radio_user_permissions(user_id, can_control, can_download);
    } else {
        if (!db_->create_radio_user(trimmed, can_control, can_download, user_id)) {
            if (out_err) *out_err = "Failed to create radio user '" + trimmed + "'";
            return false;
        }
        push_event_log("Created radio user '" + trimmed + "' (Control=" +
                       (can_control ? "Yes" : "No") + ", Download=" + (can_download ? "Yes" : "No") + ")");
    }
    return generate_pairing_ticket_for_user(user_id, out_ticket, out_err);
}

bool RadioService::generate_pairing_ticket_for_user(int64_t user_id,
                                                    RadioPairingTicket& out_ticket,
                                                    std::string* out_err) {
    out_ticket = RadioPairingTicket{};
    if (!db_) {
        if (out_err) *out_err = "Database is not open";
        return false;
    }
    DbRadioUser user{};
    if (!db_->get_radio_user_by_id(user_id, user)) {
        if (out_err) *out_err = "Radio user not found";
        return false;
    }
    if (user.revoked) {
        if (out_err) *out_err = "Cannot generate pairing code for a revoked user";
        return false;
    }
    if (!ensure_crypto_initialized()) {
        if (out_err) *out_err = "Crypto RNG initialization failed";
        return false;
    }

    const int64_t now_ts     = now_unix_sec();
    const int64_t expires_at = now_ts + kPairingCodeTtlSec;
    db_->prune_expired_radio_pairing_tokens(now_ts);

    const std::string code      = generate_pairing_code();
    const std::string norm_code = normalize_pairing_code(code);
    const std::string code_hash = compute_sha256_hex(norm_code.data(), norm_code.size());

    if (!db_->create_radio_pairing_token(user.user_id, code_hash, expires_at)) {
        if (out_err) *out_err = "Failed to store pairing token";
        return false;
    }

    const DbRadioConfig cfg = get_config_snapshot();
    std::string uri = "xcmusic-radio://pair?url=" + url_encode(effective_base_url()) +
                      "&code=" + url_encode(code);
    if (cfg.tls_mode == static_cast<int>(RadioTlsMode::DirectSelfSigned) && !cfg.cert_fingerprint.empty()) {
        uri += "&fp=" + cfg.cert_fingerprint;
    }

    out_ticket.user_id    = user.user_id;
    out_ticket.username   = user.username;
    out_ticket.code       = code;
    out_ticket.pair_uri   = uri;
    out_ticket.expires_at = expires_at;
    encode_qr_text(uri, out_ticket.qr, QrEccLevel::Low);

    push_event_log("Generated pairing code for '" + user.username + "' (valid 10m)");
    return true;
}

std::vector<DbRadioUser> RadioService::list_users() const {
    return db_ ? db_->list_radio_users() : std::vector<DbRadioUser>{};
}

std::vector<DbRadioSession> RadioService::list_sessions(int64_t filter_user_id) const {
    return db_ ? db_->list_radio_sessions(filter_user_id) : std::vector<DbRadioSession>{};
}

bool RadioService::update_user_permissions(int64_t user_id, bool can_control, bool can_download) {
    if (!db_) return false;
    const bool ok = db_->update_radio_user_permissions(user_id, can_control, can_download);
    if (ok) {
        push_event_log("Updated permissions for user #" + std::to_string(user_id));
    }
    return ok;
}

bool RadioService::set_user_revoked(int64_t user_id, bool revoked) {
    if (!db_) return false;
    const bool ok = db_->set_radio_user_revoked(user_id, revoked);
    if (ok) {
        push_event_log(std::string(revoked ? "Revoked" : "Restored") + " radio user #" + std::to_string(user_id));
    }
    return ok;
}

bool RadioService::delete_user(int64_t user_id) {
    if (!db_) return false;
    const bool ok = db_->delete_radio_user(user_id);
    if (ok) {
        push_event_log("Deleted radio user #" + std::to_string(user_id));
    }
    return ok;
}

bool RadioService::revoke_session(int64_t session_id) {
    if (!db_) return false;
    return db_->revoke_radio_session(session_id);
}

void RadioService::set_catalog_filter_fn(CatalogFilterFn fn) {
    std::lock_guard<std::mutex> lk(snap_mtx_);
    catalog_filter_fn_ = std::move(fn);
}

void RadioService::publish_catalog_snapshot(std::shared_ptr<const RadioCatalogSnapshot> catalog) {
    std::lock_guard<std::mutex> lk(snap_mtx_);
    catalog_snap_ = std::move(catalog);
}

void RadioService::publish_now_playing_snapshot(std::shared_ptr<const RadioNowPlayingSnapshot> now_playing,
                                                bool major_change) {
    std::string stn;
    {
        std::lock_guard<std::mutex> lk(cfg_mtx_);
        stn = cfg_.station_name.empty() ? "xcMusic Radio" : cfg_.station_name;
    }

    if (now_playing && now_playing->has_current_track) {
        RadioTrackMeta m;
        m.track_id     = now_playing->current_track.track_id;
        m.title        = now_playing->current_track.title;
        m.artist       = now_playing->current_track.artist;
        m.album        = now_playing->current_track.album;
        m.station_name = stn;
        broadcaster_.update_track_metadata(m);
    }

    {
        std::lock_guard<std::mutex> lk(snap_mtx_);
        now_playing_snap_ = std::move(now_playing);
    }
    if (major_change) {
        notify_sse_state_changed();
    }
}

std::vector<RadioControlCommand> RadioService::poll_control_commands() {
    std::lock_guard<std::mutex> lk(cmd_mtx_);
    std::vector<RadioControlCommand> out;
    out.swap(pending_cmds_);
    return out;
}

void RadioService::push_event_log(const std::string& msg) {
    if (msg.empty()) return;
    std::lock_guard<std::mutex> lk(log_mtx_);
    event_log_.push_back(RadioEventLogEntry{now_unix_sec(), msg});
    while (event_log_.size() > kMaxEventLogEntries) {
        event_log_.pop_front();
    }
}

std::vector<RadioEventLogEntry> RadioService::recent_events(size_t max_count) const {
    std::lock_guard<std::mutex> lk(log_mtx_);
    std::vector<RadioEventLogEntry> out;
    if (event_log_.empty() || max_count == 0) return out;
    const size_t start = (event_log_.size() > max_count) ? (event_log_.size() - max_count) : 0u;
    out.assign(event_log_.begin() + static_cast<std::ptrdiff_t>(start), event_log_.end());
    return out;
}

void RadioService::notify_sse_state_changed() {
    {
        std::lock_guard<std::mutex> lk(sse_mtx_);
        ++sse_seq_;
    }
    sse_cv_.notify_all();
}

std::string RadioService::extract_bearer_token(const HttpRequest& req) const {
    const std::string auth = req.get_header("Authorization");
    if (auth.size() > 7 &&
        (auth.rfind("Bearer ", 0) == 0 || auth.rfind("bearer ", 0) == 0)) {
        return auth.substr(7);
    }
    const std::string qtok = get_query_param(req.query, "token");
    if (!qtok.empty()) return qtok;
    return {};
}

bool RadioService::authenticate_request(const HttpRequest& req,
                                        DbRadioUser& out_user,
                                        DbRadioSession& out_session) const {
    out_user    = DbRadioUser{};
    out_session = DbRadioSession{};
    if (!db_) return false;
    const std::string tok = extract_bearer_token(req);
    if (tok.size() < 16) return false;
    const std::string tok_hash = compute_sha256_hex(tok.data(), tok.size());
    return db_->validate_radio_session(tok_hash, now_unix_sec(), out_user, out_session);
}

bool RadioService::check_pair_rate_limit(const std::string& client_ip) {
    const int64_t now_ts = now_unix_sec();
    std::lock_guard<std::mutex> lk(rate_mtx_);
    auto& dq = pair_fail_times_[client_ip];
    while (!dq.empty() && (now_ts - dq.front()) > 60) {
        dq.pop_front();
    }
    return static_cast<int>(dq.size()) < kMaxPairFailsPerMinute;
}

void RadioService::record_pair_failure(const std::string& client_ip) {
    const int64_t now_ts = now_unix_sec();
    std::lock_guard<std::mutex> lk(rate_mtx_);
    auto& dq = pair_fail_times_[client_ip];
    while (!dq.empty() && (now_ts - dq.front()) > 60) {
        dq.pop_front();
    }
    dq.push_back(now_ts);
}

std::string RadioService::build_now_playing_json(const RadioNowPlayingSnapshot* np,
                                                 bool include_download_flag) const {
    const DbRadioConfig cfg = get_config_snapshot();
    JsonValue obj = JsonValue::make_object();
    obj.set_bool("ok", true);
    obj.set_str("station_name", cfg.station_name.empty() ? "xcMusic Radio" : cfg.station_name);
    obj.set_bool("broadcasting", is_broadcasting());
    obj.set_bool("public_stream", cfg.public_stream);
    obj.set_int("bitrate_kbps", cfg.bitrate_kbps);
    obj.set_int("listeners", active_listener_count());

    if (np) {
        obj.set_str("playback_status", np->playback_status);
        obj.set_double("elapsed_sec", np->elapsed_sec);
        obj.set_double("duration_sec", np->duration_sec);
        obj.set_bool("shuffle", np->shuffle_enabled);
        obj.set_str("repeat_mode", np->repeat_mode);
        obj.set_bool("autodj_enabled", np->autodj_enabled);
        obj.set_bool("autodj_pool_ready", np->autodj_pool_ready);
        obj.set_str("autodj_block_reason", np->autodj_block_reason);
        obj.set_int("autodj_source_idx", np->autodj_source_idx);
        obj.set_bool("autodj_allow_fx", np->autodj_allow_fx);
        obj.set_str("autodj_active_template", np->autodj_active_tpl);
        obj.set_bool("autodj_has_plan", np->autodj_has_plan);
        obj.set_bool("autodj_transition_active", np->autodj_transition_active);
        obj.set_double("autodj_transition_progress", static_cast<double>(np->autodj_transition_progress));
        obj.set_str("autodj_planned_template", np->autodj_planned_tpl);
        obj.set_double("autodj_out_cue_sec", np->autodj_out_cue_sec);
        obj.set_double("autodj_in_cue_sec", np->autodj_in_cue_sec);
        obj.set_int("autodj_overlap_bars", np->autodj_overlap_bars);
        if (np->has_autodj_next_track) {
            obj.set("autodj_next_track", track_to_json(np->autodj_next_track, include_download_flag));
        } else {
            obj.set("autodj_next_track", JsonValue::make_null());
        }
        obj.set_bool("music_square_enabled", np->music_square_enabled);
        obj.set_double("music_square_valence", static_cast<double>(np->music_square_valence));
        obj.set_double("music_square_arousal", static_cast<double>(np->music_square_arousal));
        obj.set_double("music_square_sharpness", static_cast<double>(np->music_square_sharpness));
        obj.set_bool("mute_local_speakers", np->mute_local_speakers);
        obj.set_int("active_queue_pos", np->active_queue_pos);
        obj.set_int("queue_length", static_cast<int>(np->queue.size()));
        if (np->has_current_track) {
            obj.set("track", track_to_json(np->current_track, include_download_flag));
        } else {
            obj.set("track", JsonValue::make_null());
        }
    } else {
        obj.set_str("playback_status", "stopped");
        obj.set_double("elapsed_sec", 0.0);
        obj.set_double("duration_sec", 0.0);
        obj.set("track", JsonValue::make_null());
    }
    return obj.dump();
}

// =============================================================================
// HTTP Request Router
// =============================================================================
void RadioService::handle_http_request(const HttpRequest& req, RadioHttpResponse& resp) {
    note_remote_lan_peer_reached(req.peer_ip);

    // 1. Strict Read-Only Library & Host Boundary Guard (runs first for every request!)
    if (is_forbidden_mutation_route(req.method, req.path)) {
        set_json_error(resp, 403, "read_only_library_enforced",
                       "Companion API strictly forbids editing metadata/ratings, deleting files, or changing host settings.");
        return;
    }

    // 2. Built-in Minimal Web Listener & Live Ogg/Opus Stream
    if ((req.method == "GET" || req.method == "HEAD") &&
        (req.path == "/" || req.path == "/index.html")) {
        handle_web_listener_html(req, resp);
        return;
    }
    if ((req.method == "GET" || req.method == "HEAD") &&
        (req.path == "/stream.ogg" || req.path == "/stream")) {
        handle_stream_ogg(req, resp);
        return;
    }

    // 3. Public info & Pairing endpoints
    if (req.method == "GET" && req.path == "/radio/v1/info") {
        handle_info(req, resp);
        return;
    }
    if (req.method == "POST" && req.path == "/radio/v1/auth/pair") {
        handle_auth_pair(req, resp);
        return;
    }
    if (req.method == "GET" && req.path == "/radio/v1/auth/me") {
        handle_auth_me(req, resp);
        return;
    }
    if (req.method == "POST" && req.path == "/radio/v1/auth/logout") {
        handle_auth_logout(req, resp);
        return;
    }

    // 4. Live Now Playing, SSE & Artwork
    if (req.method == "GET" && req.path == "/radio/v1/events") {
        handle_sse_events(req, resp);
        return;
    }
    if (req.method == "GET" && req.path == "/radio/v1/now-playing") {
        handle_now_playing(req, resp);
        return;
    }
    static constexpr const char kArtPrefix[] = "/radio/v1/artwork/";
    if ((req.method == "GET" || req.method == "HEAD") &&
        req.path.rfind(kArtPrefix, 0) == 0) {
        handle_artwork(req, req.path.substr(sizeof(kArtPrefix) - 1), resp);
        return;
    }

    // 5. Read-Only Federated Library, Playlists & Queue Browsing
    if (req.method == "GET" && req.path == "/radio/v1/library/tracks") {
        handle_library_tracks(req, resp);
        return;
    }
    if (req.method == "GET" && req.path == "/radio/v1/library/artists") {
        handle_library_artists(req, resp);
        return;
    }
    if (req.method == "GET" && req.path == "/radio/v1/library/albums") {
        handle_library_albums(req, resp);
        return;
    }
    if (req.method == "GET" && req.path == "/radio/v1/playlists") {
        handle_playlists(req, resp);
        return;
    }
    static constexpr const char kPlPrefix[] = "/radio/v1/playlists/";
    if (req.method == "GET" && req.path.rfind(kPlPrefix, 0) == 0) {
        const std::string id_str = req.path.substr(sizeof(kPlPrefix) - 1);
        char* endp = nullptr;
        const long long pl_id = std::strtoll(id_str.c_str(), &endp, 10);
        if (!endp || *endp != '\0' || pl_id <= 0) {
            set_json_error(resp, 400, "invalid_playlist_id");
            return;
        }
        handle_playlist_detail(req, static_cast<int64_t>(pl_id), resp);
        return;
    }
    if (req.method == "GET" && req.path == "/radio/v1/queue") {
        handle_queue_get(req, resp);
        return;
    }

    // 6. Opt-In Track Downloads (GET /radio/v1/tracks/<id>/download or /radio/v1/download/<id>)
    if (req.method == "GET" || req.method == "HEAD") {
        uint64_t dl_track_id = 0;
        static constexpr const char kTrkPrefix[] = "/radio/v1/tracks/";
        static constexpr const char kDlPrefix[]  = "/radio/v1/download/";
        if (req.path.rfind(kTrkPrefix, 0) == 0) {
            const std::string rest = req.path.substr(sizeof(kTrkPrefix) - 1);
            const size_t slash = rest.find('/');
            if (slash != std::string::npos && rest.substr(slash) == "/download") {
                const std::string id_s = rest.substr(0, slash);
                char* endp = nullptr;
                const unsigned long long v = std::strtoull(id_s.c_str(), &endp, 10);
                if (endp && *endp == '\0' && v > 0) dl_track_id = static_cast<uint64_t>(v);
            }
        } else if (req.path.rfind(kDlPrefix, 0) == 0) {
            const std::string id_s = req.path.substr(sizeof(kDlPrefix) - 1);
            char* endp = nullptr;
            const unsigned long long v = std::strtoull(id_s.c_str(), &endp, 10);
            if (endp && *endp == '\0' && v > 0) dl_track_id = static_cast<uint64_t>(v);
        }
        if (dl_track_id != 0) {
            handle_track_download(req, dl_track_id, resp);
            return;
        }
    }

    // 7. Authenticated Remote Controls (POST /radio/v1/control/*)
    static constexpr const char kCtrlPrefix[] = "/radio/v1/control/";
    if (req.method == "POST" && req.path.rfind(kCtrlPrefix, 0) == 0) {
        handle_control_route(req, req.path.substr(sizeof(kCtrlPrefix) - 1), resp);
        return;
    }

    set_json_error(resp, 404, "not_found");
}

void RadioService::handle_web_listener_html(const HttpRequest& /*req*/, RadioHttpResponse& resp) {
    const DbRadioConfig cfg = get_config_snapshot();
    resp.status       = 200;
    resp.content_type = "text/html; charset=utf-8";
    resp.set_header("Cache-Control", "no-store, no-cache, must-revalidate, max-age=0");
    resp.set_header("Pragma", "no-cache");
    resp.set_header("Expires", "0");
    resp.body = build_web_listener_html_page(
        cfg.station_name.empty() ? "xcMusic Radio" : cfg.station_name,
        cfg.public_stream,
        cfg.bitrate_kbps);
}

void RadioService::handle_info(const HttpRequest& /*req*/, RadioHttpResponse& resp) {
    const DbRadioConfig cfg = get_config_snapshot();
    JsonValue obj = JsonValue::make_object();
    obj.set_bool("ok", true);
    obj.set_str("app", "xcMusic");
    obj.set_str("version", XCMUSIC_VERSION_STRING);
    obj.set_str("api_version", XCMUSIC_RADIO_API_VERSION_STRING);
    obj.set_int("api_major", XCMUSIC_RADIO_API_VERSION_MAJOR);
    obj.set_int("api_minor", XCMUSIC_RADIO_API_VERSION_MINOR);
    obj.set_str("station_name", cfg.station_name.empty() ? "xcMusic Radio" : cfg.station_name);
    obj.set_bool("broadcasting", is_broadcasting());
    obj.set_bool("public_stream", cfg.public_stream);
    obj.set_int("bitrate_kbps", cfg.bitrate_kbps);
    obj.set_str("codec", "opus");
    obj.set_str("container", "ogg");
    obj.set_int("listeners", active_listener_count());
    obj.set_str("stream_path", "/stream.ogg");
    obj.set_str("events_path", "/radio/v1/events");
    obj.set_bool("tls", is_tls_active());
    if (cfg.tls_mode == static_cast<int>(RadioTlsMode::DirectSelfSigned) && !cfg.cert_fingerprint.empty()) {
        obj.set_str("cert_fingerprint", cfg.cert_fingerprint);
    }
    resp.status       = 200;
    resp.content_type = "application/json; charset=utf-8";
    resp.set_header("Cache-Control", "no-store, no-cache, max-age=0");
    resp.body         = obj.dump();
}

void RadioService::handle_stream_ogg(const HttpRequest& req, RadioHttpResponse& resp) {
    const DbRadioConfig cfg = get_config_snapshot();
    if (!cfg.public_stream) {
        DbRadioUser u{};
        DbRadioSession s{};
        if (!authenticate_request(req, u, s)) {
            set_json_error(resp, 401, "auth_required", "This radio stream is private. Pair a device to listen.");
            return;
        }
    }
    if (!broadcaster_.is_running()) {
        set_json_error(resp, 503, "broadcast_offline");
        return;
    }

    resp.status         = 200;
    resp.content_type   = "audio/ogg; codecs=opus";
    resp.is_live_stream = true;
    resp.set_header("Cache-Control", "no-store, no-cache, must-revalidate, max-age=0, private");
    resp.set_header("Pragma", "no-cache");
    resp.set_header("Expires", "0");
    resp.set_header("Accept-Ranges", "none");
    resp.set_header("X-Accel-Buffering", "no");
    resp.set_header("icy-name", cfg.station_name.empty() ? "xcMusic Radio" : cfg.station_name);
    resp.set_header("icy-br", std::to_string(cfg.bitrate_kbps));
    const std::string cont_param = get_query_param(req.query, "continuous");
    const bool continuous_unchained = (cont_param == "1" || cont_param == "true");
    resp.stream_producer = [this, continuous_unchained](const RadioHttpResponse::ChunkSinkFn& sink,
                                                        const std::atomic<bool>& stop_flag) -> bool {
        return broadcaster_.stream_to_listener(sink, &stop_flag, continuous_unchained);
    };
}

void RadioService::handle_sse_events(const HttpRequest& req, RadioHttpResponse& resp) {
    const DbRadioConfig cfg = get_config_snapshot();
    DbRadioUser u{};
    DbRadioSession s{};
    const bool authed = authenticate_request(req, u, s);
    if (!cfg.public_stream && !authed) {
        set_json_error(resp, 401, "auth_required");
        return;
    }
    const bool can_dl = authed && u.can_download;

    resp.status         = 200;
    resp.content_type   = "text/event-stream; charset=utf-8";
    resp.is_live_stream = true;
    resp.set_header("Cache-Control", "no-store, no-cache, must-revalidate, max-age=0, private");
    resp.set_header("Pragma", "no-cache");
    resp.set_header("Expires", "0");
    resp.set_header("Accept-Ranges", "none");
    resp.set_header("X-Accel-Buffering", "no");

    resp.stream_producer = [this, can_dl](const RadioHttpResponse::ChunkSinkFn& sink,
                                          const std::atomic<bool>& stop_flag) -> bool {
        uint64_t seen_seq = 0;
        {
            std::lock_guard<std::mutex> lk(sse_mtx_);
            seen_seq = sse_seq_;
        }

        auto send_state = [&]() -> bool {
            std::shared_ptr<const RadioNowPlayingSnapshot> np;
            {
                std::lock_guard<std::mutex> lk(snap_mtx_);
                np = now_playing_snap_;
            }
            const std::string payload = "event: state\ndata: " + build_now_playing_json(np.get(), can_dl) + "\n\n";
            return sink(reinterpret_cast<const uint8_t*>(payload.data()), payload.size());
        };

        if (!send_state()) return false;

        while (!sse_stopping_.load(std::memory_order_acquire) &&
               !stop_flag.load(std::memory_order_acquire) &&
               server_.is_running()) {
            bool changed = false;
            {
                std::unique_lock<std::mutex> lk(sse_mtx_);
                changed = sse_cv_.wait_for(lk, std::chrono::seconds(15), [&]() {
                    return sse_stopping_.load(std::memory_order_acquire) ||
                           stop_flag.load(std::memory_order_acquire) ||
                           !server_.is_running() ||
                           sse_seq_ != seen_seq;
                });
                seen_seq = sse_seq_;
            }
            if (sse_stopping_.load(std::memory_order_acquire) ||
                stop_flag.load(std::memory_order_acquire) ||
                !server_.is_running()) {
                break;
            }
            if (changed) {
                if (!send_state()) return false;
            } else {
                static constexpr char kKeepAlive[] = ": keepalive\n\n";
                if (!sink(reinterpret_cast<const uint8_t*>(kKeepAlive), sizeof(kKeepAlive) - 1)) {
                    return false;
                }
            }
        }
        return true;
    };
}

void RadioService::handle_auth_pair(const HttpRequest& req, RadioHttpResponse& resp) {
    if (!db_) {
        set_json_error(resp, 503, "db_unavailable");
        return;
    }
    if (!check_pair_rate_limit(req.peer_ip)) {
        resp.set_header("Retry-After", "60");
        set_json_error(resp, 429, "rate_limited", "Too many failed pairing attempts. Please wait 60 seconds.");
        return;
    }

    JsonValue body_json;
    if (!JsonValue::parse(req.body, body_json) || !body_json.is_object()) {
        set_json_error(resp, 400, "invalid_json");
        return;
    }

    const std::string raw_code = body_json.get_str("code");
    std::string device_name    = body_json.get_str("device_name", "Companion Device");
    if (device_name.size() > 80) device_name.resize(80);
    const std::string norm_code = normalize_pairing_code(raw_code);
    if (norm_code.size() < 6) {
        record_pair_failure(req.peer_ip);
        set_json_error(resp, 400, "invalid_pairing_code");
        return;
    }

    if (!ensure_crypto_initialized()) {
        set_json_error(resp, 500, "crypto_error");
        return;
    }

    const std::string code_hash  = compute_sha256_hex(norm_code.data(), norm_code.size());
    const std::string raw_token  = generate_random_hex(32); // 256-bit bearer token
    const std::string token_hash = compute_sha256_hex(raw_token.data(), raw_token.size());

    DbRadioUser user{};
    int64_t session_id = 0;
    if (!db_->consume_radio_pairing_token(code_hash, now_unix_sec(), device_name, token_hash, user, session_id)) {
        record_pair_failure(req.peer_ip);
        set_json_error(resp, 401, "invalid_or_expired_code", "Pairing code is invalid, expired, or already used.");
        return;
    }

    push_event_log("Device '" + device_name + "' paired as '" + user.username + "' (" + req.peer_ip + ")");

    const DbRadioConfig cfg = get_config_snapshot();
    JsonValue out = JsonValue::make_object();
    out.set_bool("ok", true);
    out.set_str("token", raw_token);
    out.set_int("session_id", session_id);
    out.set_str("station_name", cfg.station_name.empty() ? "xcMusic Radio" : cfg.station_name);
    JsonValue uobj = JsonValue::make_object();
    uobj.set_int("user_id", user.user_id);
    uobj.set_str("username", user.username);
    uobj.set_bool("can_control", user.can_control);
    uobj.set_bool("can_download", user.can_download);
    out.set("user", std::move(uobj));

    resp.status       = 200;
    resp.content_type = "application/json; charset=utf-8";
    resp.set_header("Cache-Control", "no-store");
    resp.body = out.dump();
}

void RadioService::handle_auth_me(const HttpRequest& req, RadioHttpResponse& resp) {
    DbRadioUser u{};
    DbRadioSession s{};
    if (!authenticate_request(req, u, s)) {
        set_json_error(resp, 401, "unauthorized");
        return;
    }
    JsonValue out = JsonValue::make_object();
    out.set_bool("ok", true);
    out.set_int("session_id", s.session_id);
    out.set_str("device_name", s.device_name);
    JsonValue uobj = JsonValue::make_object();
    uobj.set_int("user_id", u.user_id);
    uobj.set_str("username", u.username);
    uobj.set_bool("can_control", u.can_control);
    uobj.set_bool("can_download", u.can_download);
    out.set("user", std::move(uobj));
    resp.status       = 200;
    resp.content_type = "application/json; charset=utf-8";
    resp.body         = out.dump();
}

void RadioService::handle_auth_logout(const HttpRequest& req, RadioHttpResponse& resp) {
    const std::string tok = extract_bearer_token(req);
    if (tok.size() < 16 || !db_) {
        set_json_error(resp, 401, "unauthorized");
        return;
    }
    const std::string tok_hash = compute_sha256_hex(tok.data(), tok.size());
    db_->revoke_radio_session_by_hash(tok_hash);
    resp.status       = 200;
    resp.content_type = "application/json; charset=utf-8";
    resp.body         = "{\"ok\":true}";
}

void RadioService::handle_now_playing(const HttpRequest& req, RadioHttpResponse& resp) {
    const DbRadioConfig cfg = get_config_snapshot();
    DbRadioUser u{};
    DbRadioSession s{};
    const bool authed = authenticate_request(req, u, s);
    if (!cfg.public_stream && !authed) {
        set_json_error(resp, 401, "auth_required");
        return;
    }
    std::shared_ptr<const RadioNowPlayingSnapshot> np;
    {
        std::lock_guard<std::mutex> lk(snap_mtx_);
        np = now_playing_snap_;
    }
    resp.status       = 200;
    resp.content_type = "application/json; charset=utf-8";
    resp.body         = build_now_playing_json(np.get(), authed && u.can_download);
}

void RadioService::handle_artwork(const HttpRequest& req,
                                  const std::string& id_segment,
                                  RadioHttpResponse& resp) {
    const DbRadioConfig cfg = get_config_snapshot();
    DbRadioUser u{};
    DbRadioSession s{};
    const bool authed = authenticate_request(req, u, s);
    const bool is_current = (id_segment == "current");
    if (is_current) {
        if (!cfg.public_stream && !authed) {
            set_json_error(resp, 401, "auth_required");
            return;
        }
    } else if (!authed) {
        set_json_error(resp, 401, "unauthorized");
        return;
    }

    RadioTrackView target{};
    bool found = false;
    if (is_current) {
        std::lock_guard<std::mutex> lk(snap_mtx_);
        if (now_playing_snap_ && now_playing_snap_->has_current_track) {
            target = now_playing_snap_->current_track;
            found  = true;
        }
    } else {
        char* endp = nullptr;
        const unsigned long long tid = std::strtoull(id_segment.c_str(), &endp, 10);
        if (endp && *endp == '\0' && tid > 0) {
            std::lock_guard<std::mutex> lk(snap_mtx_);
            if (catalog_snap_) {
                auto it = catalog_snap_->id_to_index.find(static_cast<uint64_t>(tid));
                if (it != catalog_snap_->id_to_index.end() && it->second < catalog_snap_->tracks.size()) {
                    target = catalog_snap_->tracks[it->second];
                    found  = true;
                }
            }
        }
    }

    if (!found) {
        set_json_error(resp, 404, "artwork_not_found");
        return;
    }

    std::vector<uint8_t> bytes;
    std::string mime = "image/jpeg";
    bool ok = false;
    if (target.is_local && !target.local_filepath.empty()) {
        CoverArtSource art_src = CoverArtSource::None;
        ok = LibraryScanner::extract_raw_cover_art_bytes(target.local_filepath, bytes, mime, art_src);
    } else if (!target.remote_peer_uuid.empty() && target.remote_track_id != 0 && lan_service_) {
        ok = lan_service_->fetch_peer_artwork(target.remote_peer_uuid, target.remote_track_id, bytes, &mime);
    }

    if (!ok || bytes.empty()) {
        set_json_error(resp, 404, "artwork_not_found");
        return;
    }

    resp.status       = 200;
    resp.content_type = mime.empty() ? "image/jpeg" : mime;
    resp.set_header("Cache-Control", is_current ? "no-cache" : "public, max-age=3600");
    resp.body.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

void RadioService::handle_library_tracks(const HttpRequest& req, RadioHttpResponse& resp) {
    DbRadioUser u{};
    DbRadioSession s{};
    if (!authenticate_request(req, u, s)) {
        set_json_error(resp, 401, "unauthorized");
        return;
    }

    std::shared_ptr<const RadioCatalogSnapshot> cat;
    CatalogFilterFn filter_fn;
    {
        std::lock_guard<std::mutex> lk(snap_mtx_);
        cat       = catalog_snap_;
        filter_fn = catalog_filter_fn_;
    }

    const std::string q          = get_query_param(req.query, "q");
    const std::string artist_flt = get_query_param(req.query, "artist");
    const std::string album_flt  = get_query_param(req.query, "album");
    const int offset = std::max(0, std::atoi(get_query_param(req.query, "offset").c_str()));
    int limit = std::atoi(get_query_param(req.query, "limit").c_str());
    if (limit <= 0) limit = 100;
    limit = std::clamp(limit, 1, 500);

    std::vector<size_t> indices;
    if (cat) {
        if (!q.empty() && filter_fn) {
            indices = filter_fn(q, cat->tracks);
        } else {
            indices.reserve(cat->tracks.size());
            for (size_t i = 0; i < cat->tracks.size(); ++i) {
                const auto& t = cat->tracks[i];
                if (!q.empty() &&
                    !contains_ci(t.title, q) && !contains_ci(t.artist, q) &&
                    !contains_ci(t.album, q) && !contains_ci(t.genre, q) &&
                    !contains_ci(t.filename, q)) {
                    continue;
                }
                indices.push_back(i);
            }
        }
        if (!artist_flt.empty() || !album_flt.empty()) {
            std::vector<size_t> filtered;
            filtered.reserve(indices.size());
            for (size_t idx : indices) {
                const auto& t = cat->tracks[idx];
                if (!artist_flt.empty() && !contains_ci(t.artist, artist_flt)) continue;
                if (!album_flt.empty()  && !contains_ci(t.album, album_flt)) continue;
                filtered.push_back(idx);
            }
            indices.swap(filtered);
        }
    }

    JsonValue out = JsonValue::make_object();
    out.set_bool("ok", true);
    out.set_int("total", static_cast<int64_t>(indices.size()));
    out.set_int("offset", offset);
    out.set_int("limit", limit);
    JsonValue arr = JsonValue::make_array();
    if (cat && static_cast<size_t>(offset) < indices.size()) {
        const size_t end = std::min<size_t>(indices.size(), static_cast<size_t>(offset + limit));
        for (size_t i = static_cast<size_t>(offset); i < end; ++i) {
            arr.push_back(track_to_json(cat->tracks[indices[i]], u.can_download));
        }
    }
    out.set("tracks", std::move(arr));

    resp.status       = 200;
    resp.content_type = "application/json; charset=utf-8";
    resp.body         = out.dump();
}

void RadioService::handle_library_artists(const HttpRequest& req, RadioHttpResponse& resp) {
    DbRadioUser u{};
    DbRadioSession s{};
    if (!authenticate_request(req, u, s)) {
        set_json_error(resp, 401, "unauthorized");
        return;
    }

    std::shared_ptr<const RadioCatalogSnapshot> cat;
    {
        std::lock_guard<std::mutex> lk(snap_mtx_);
        cat = catalog_snap_;
    }

    struct ArtistAgg {
        std::string name;
        int         track_count = 0;
        double      duration    = 0.0;
    };
    std::map<std::string, ArtistAgg> by_key;
    if (cat) {
        for (const auto& t : cat->tracks) {
            std::string name = t.artist.empty() ? "Unknown Artist" : t.artist;
            std::string key  = name;
            for (char& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            auto& agg = by_key[key];
            if (agg.name.empty()) agg.name = name;
            agg.track_count++;
            agg.duration += t.duration_sec;
        }
    }

    JsonValue out = JsonValue::make_object();
    out.set_bool("ok", true);
    JsonValue arr = JsonValue::make_array();
    for (const auto& kv : by_key) {
        JsonValue item = JsonValue::make_object();
        item.set_str("artist", kv.second.name);
        item.set_int("tracks", kv.second.track_count);
        item.set_double("duration_sec", kv.second.duration);
        arr.push_back(std::move(item));
    }
    out.set("artists", std::move(arr));
    resp.status       = 200;
    resp.content_type = "application/json; charset=utf-8";
    resp.body         = out.dump();
}

void RadioService::handle_library_albums(const HttpRequest& req, RadioHttpResponse& resp) {
    DbRadioUser u{};
    DbRadioSession s{};
    if (!authenticate_request(req, u, s)) {
        set_json_error(resp, 401, "unauthorized");
        return;
    }

    const std::string artist_flt = get_query_param(req.query, "artist");
    std::shared_ptr<const RadioCatalogSnapshot> cat;
    {
        std::lock_guard<std::mutex> lk(snap_mtx_);
        cat = catalog_snap_;
    }

    struct AlbumAgg {
        std::string album;
        std::string artist;
        int         year        = 0;
        int         track_count = 0;
        double      duration    = 0.0;
    };
    std::map<std::string, AlbumAgg> by_key;
    if (cat) {
        for (const auto& t : cat->tracks) {
            if (!artist_flt.empty() && !contains_ci(t.artist, artist_flt)) continue;
            std::string alb = t.album.empty() ? "Unknown Album" : t.album;
            std::string key = alb + "|" + std::to_string(t.year);
            for (char& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            auto& agg = by_key[key];
            if (agg.album.empty()) {
                agg.album  = alb;
                agg.artist = t.album_artist.empty() ? t.artist : t.album_artist;
                agg.year   = t.year;
            }
            agg.track_count++;
            agg.duration += t.duration_sec;
        }
    }

    JsonValue out = JsonValue::make_object();
    out.set_bool("ok", true);
    JsonValue arr = JsonValue::make_array();
    for (const auto& kv : by_key) {
        JsonValue item = JsonValue::make_object();
        item.set_str("album", kv.second.album);
        item.set_str("artist", kv.second.artist);
        item.set_int("year", kv.second.year);
        item.set_int("tracks", kv.second.track_count);
        item.set_double("duration_sec", kv.second.duration);
        arr.push_back(std::move(item));
    }
    out.set("albums", std::move(arr));
    resp.status       = 200;
    resp.content_type = "application/json; charset=utf-8";
    resp.body         = out.dump();
}

void RadioService::handle_playlists(const HttpRequest& req, RadioHttpResponse& resp) {
    DbRadioUser u{};
    DbRadioSession s{};
    if (!authenticate_request(req, u, s)) {
        set_json_error(resp, 401, "unauthorized");
        return;
    }

    std::shared_ptr<const RadioCatalogSnapshot> cat;
    {
        std::lock_guard<std::mutex> lk(snap_mtx_);
        cat = catalog_snap_;
    }

    JsonValue out = JsonValue::make_object();
    out.set_bool("ok", true);
    JsonValue arr = JsonValue::make_array();
    if (cat) {
        for (const auto& pl : cat->playlists) {
            JsonValue item = JsonValue::make_object();
            item.set_int("playlist_id", pl.playlist_id);
            item.set_str("name", pl.name);
            item.set_int("track_count", static_cast<int64_t>(pl.track_ids.size()));
            arr.push_back(std::move(item));
        }
    }
    out.set("playlists", std::move(arr));
    resp.status       = 200;
    resp.content_type = "application/json; charset=utf-8";
    resp.body         = out.dump();
}

void RadioService::handle_playlist_detail(const HttpRequest& req, int64_t playlist_id, RadioHttpResponse& resp) {
    DbRadioUser u{};
    DbRadioSession s{};
    if (!authenticate_request(req, u, s)) {
        set_json_error(resp, 401, "unauthorized");
        return;
    }

    std::shared_ptr<const RadioCatalogSnapshot> cat;
    {
        std::lock_guard<std::mutex> lk(snap_mtx_);
        cat = catalog_snap_;
    }
    if (!cat) {
        set_json_error(resp, 404, "playlist_not_found");
        return;
    }

    const RadioPlaylistView* found = nullptr;
    for (const auto& pl : cat->playlists) {
        if (pl.playlist_id == playlist_id) {
            found = &pl;
            break;
        }
    }
    if (!found) {
        set_json_error(resp, 404, "playlist_not_found");
        return;
    }

    JsonValue out = JsonValue::make_object();
    out.set_bool("ok", true);
    out.set_int("playlist_id", found->playlist_id);
    out.set_str("name", found->name);
    JsonValue arr = JsonValue::make_array();
    for (uint64_t tid : found->track_ids) {
        auto it = cat->id_to_index.find(tid);
        if (it != cat->id_to_index.end() && it->second < cat->tracks.size()) {
            arr.push_back(track_to_json(cat->tracks[it->second], u.can_download));
        }
    }
    out.set("tracks", std::move(arr));
    resp.status       = 200;
    resp.content_type = "application/json; charset=utf-8";
    resp.body         = out.dump();
}

void RadioService::handle_queue_get(const HttpRequest& req, RadioHttpResponse& resp) {
    DbRadioUser u{};
    DbRadioSession s{};
    if (!authenticate_request(req, u, s)) {
        set_json_error(resp, 401, "unauthorized");
        return;
    }

    std::shared_ptr<const RadioNowPlayingSnapshot> np;
    {
        std::lock_guard<std::mutex> lk(snap_mtx_);
        np = now_playing_snap_;
    }

    JsonValue out = JsonValue::make_object();
    out.set_bool("ok", true);
    out.set_int("active_queue_pos", np ? np->active_queue_pos : -1);
    JsonValue arr = JsonValue::make_array();
    if (np) {
        for (size_t i = 0; i < np->queue.size(); ++i) {
            JsonValue item = track_to_json(np->queue[i], u.can_download);
            item.set_int("index", static_cast<int64_t>(i));
            arr.push_back(std::move(item));
        }
    }
    out.set("queue", std::move(arr));
    resp.status       = 200;
    resp.content_type = "application/json; charset=utf-8";
    resp.body         = out.dump();
}

void RadioService::handle_control_route(const HttpRequest& req,
                                        const std::string& subroute,
                                        RadioHttpResponse& resp) {
    DbRadioUser u{};
    DbRadioSession s{};
    if (!authenticate_request(req, u, s)) {
        set_json_error(resp, 401, "unauthorized");
        return;
    }
    if (!u.can_control) {
        set_json_error(resp, 403, "control_permission_required",
                       "User '" + u.username + "' does not have remote control permission.");
        return;
    }

    JsonValue body;
    if (!req.body.empty()) {
        if (!JsonValue::parse(req.body, body) || !body.is_object()) {
            set_json_error(resp, 400, "invalid_json");
            return;
        }
    } else {
        body = JsonValue::make_object();
    }

    RadioControlCommand cmd;
    cmd.actor_username = u.username;

    if (subroute == "playback") {
        const std::string act = body.get_str("action");
        if (act == "play")        cmd.action = RadioControlAction::PlaybackPlay;
        else if (act == "pause")  cmd.action = RadioControlAction::PlaybackPause;
        else if (act == "toggle") cmd.action = RadioControlAction::PlaybackToggle;
        else if (act == "stop")   cmd.action = RadioControlAction::PlaybackStop;
        else if (act == "next")   cmd.action = RadioControlAction::PlaybackNext;
        else if (act == "prev")   cmd.action = RadioControlAction::PlaybackPrev;
        else if (act == "seek") {
            cmd.action   = RadioControlAction::PlaybackSeek;
            cmd.seek_sec = std::max(0.0, body.get_double("position_sec", 0.0));
        } else {
            set_json_error(resp, 400, "invalid_playback_action");
            return;
        }
    } else if (subroute == "modes") {
        cmd.action = RadioControlAction::SetModes;
        if (const JsonValue* sv = body.find("shuffle")) {
            cmd.has_shuffle = true;
            cmd.shuffle     = sv->as_bool(false);
        }
        if (const JsonValue* rv = body.find("repeat_mode")) {
            cmd.has_repeat = true;
            const std::string rm = rv->as_string();
            if (rm == "off" || rm == "0")      cmd.repeat_mode = 0;
            else if (rm == "one" || rm == "2") cmd.repeat_mode = 2;
            else                               cmd.repeat_mode = 1;
        }
        if (!cmd.has_shuffle && !cmd.has_repeat) {
            set_json_error(resp, 400, "missing_mode_fields");
            return;
        }
    } else if (subroute == "queue") {
        const std::string act = body.get_str("action");
        if (act == "play_track") {
            cmd.action   = RadioControlAction::QueuePlayTrack;
            cmd.track_id = body.get_uint64("track_id", 0);
            if (cmd.track_id == 0) {
                set_json_error(resp, 400, "missing_track_id");
                return;
            }
        } else if (act == "play_tracks") {
            cmd.action = RadioControlAction::QueuePlayTracks;
            if (const JsonValue* arr = body.find("track_ids"); arr && arr->is_array()) {
                for (const auto& el : arr->as_array()) {
                    const uint64_t tid = el.as_uint64(0);
                    if (tid != 0) cmd.track_ids.push_back(tid);
                }
            }
            if (cmd.track_ids.empty()) {
                set_json_error(resp, 400, "missing_track_ids");
                return;
            }
        } else if (act == "enqueue" || act == "play_next") {
            cmd.action = (act == "enqueue")
                             ? RadioControlAction::QueueEnqueueTracks
                             : RadioControlAction::QueuePlayNextTracks;
            if (const JsonValue* arr = body.find("track_ids"); arr && arr->is_array()) {
                for (const auto& el : arr->as_array()) {
                    const uint64_t tid = el.as_uint64(0);
                    if (tid != 0) cmd.track_ids.push_back(tid);
                }
            } else if (const uint64_t single_id = body.get_uint64("track_id", 0); single_id != 0) {
                cmd.track_ids.push_back(single_id);
            }
            if (cmd.track_ids.empty()) {
                set_json_error(resp, 400, "missing_track_ids");
                return;
            }
        } else if (act == "play_playlist") {
            cmd.action      = RadioControlAction::QueuePlayPlaylist;
            cmd.playlist_id = body.get_int64("playlist_id", 0);
            if (cmd.playlist_id <= 0) {
                set_json_error(resp, 400, "missing_playlist_id");
                return;
            }
        } else if (act == "jump") {
            cmd.action  = RadioControlAction::QueueJumpIndex;
            cmd.index_a = static_cast<int>(body.get_int64("index", -1));
            if (cmd.index_a < 0) {
                set_json_error(resp, 400, "invalid_index");
                return;
            }
        } else if (act == "remove") {
            cmd.action  = RadioControlAction::QueueRemoveIndex;
            cmd.index_a = static_cast<int>(body.get_int64("index", -1));
            if (cmd.index_a < 0) {
                set_json_error(resp, 400, "invalid_index");
                return;
            }
        } else if (act == "remove_indices") {
            cmd.action = RadioControlAction::QueueRemoveIndices;
            if (const JsonValue* arr = body.find("indices"); arr && arr->is_array()) {
                for (const auto& el : arr->as_array()) {
                    const int idx = static_cast<int>(el.as_int64(-1));
                    if (idx >= 0) cmd.indices.push_back(idx);
                }
            }
            if (cmd.indices.empty()) {
                set_json_error(resp, 400, "missing_indices");
                return;
            }
        } else if (act == "clear") {
            cmd.action = RadioControlAction::QueueClear;
        } else if (act == "move") {
            cmd.action  = RadioControlAction::QueueMoveItem;
            cmd.index_a = static_cast<int>(body.get_int64("from", -1));
            cmd.index_b = static_cast<int>(body.get_int64("to", -1));
            if (cmd.index_a < 0 || cmd.index_b < 0) {
                set_json_error(resp, 400, "invalid_move_indices");
                return;
            }
        } else if (act == "move_indices") {
            cmd.action  = RadioControlAction::QueueMoveIndices;
            cmd.index_b = static_cast<int>(body.get_int64("to", -1));
            if (const JsonValue* arr = body.find("indices"); arr && arr->is_array()) {
                for (const auto& el : arr->as_array()) {
                    const int idx = static_cast<int>(el.as_int64(-1));
                    if (idx >= 0) cmd.indices.push_back(idx);
                }
            }
            if (cmd.indices.empty() || cmd.index_b < 0) {
                set_json_error(resp, 400, "invalid_move_indices");
                return;
            }
        } else {
            set_json_error(resp, 400, "invalid_queue_action");
            return;
        }
    } else if (subroute == "autodj") {
        cmd.action = RadioControlAction::SetAutoDj;
        if (const JsonValue* ev = body.find("enabled")) {
            cmd.has_autodj_en  = true;
            cmd.autodj_enabled = ev->as_bool(false);
        }
        if (const JsonValue* sv = body.find("source_idx")) {
            cmd.has_autodj_src    = true;
            cmd.autodj_source_idx = std::clamp(static_cast<int>(sv->as_int64(0)), 0, 2);
        }
        if (const JsonValue* fxv = body.find("allow_fx")) {
            cmd.has_autodj_fx   = true;
            cmd.autodj_allow_fx = fxv->as_bool(true);
        }
        if (cmd.has_autodj_en && cmd.autodj_enabled && !cmd.has_autodj_src) {
            std::shared_ptr<const RadioNowPlayingSnapshot> np;
            {
                std::lock_guard<std::mutex> lk(snap_mtx_);
                np = now_playing_snap_;
            }
            if (np && !np->autodj_enabled && !np->autodj_pool_ready) {
                set_json_error(resp, 409, "autodj_pool_not_ready", np->autodj_block_reason);
                return;
            }
        }
    } else if (subroute == "music-squares") {
        cmd.action = RadioControlAction::SetMusicSquares;
        if (const JsonValue* ev = body.find("enabled")) {
            cmd.has_ms_enabled = true;
            cmd.ms_enabled     = ev->as_bool(false);
        }
        if (body.find("valence") || body.find("arousal")) {
            cmd.has_ms_coords = true;
            cmd.ms_valence    = std::clamp(static_cast<float>(body.get_double("valence", 0.5)), 0.0f, 1.0f);
            cmd.ms_arousal    = std::clamp(static_cast<float>(body.get_double("arousal", 0.5)), 0.0f, 1.0f);
        }
        if (const JsonValue* shv = body.find("sharpness")) {
            cmd.has_ms_sharp = true;
            cmd.ms_sharpness = std::clamp(static_cast<float>(shv->as_double(0.35)), 0.0f, 1.0f);
        }
    } else {
        set_json_error(resp, 404, "unknown_control_route");
        return;
    }

    {
        std::lock_guard<std::mutex> lk(cmd_mtx_);
        pending_cmds_.push_back(std::move(cmd));
    }

    push_event_log("Remote control '/" + subroute + "' by '" + u.username + "'");
    resp.status       = 200;
    resp.content_type = "application/json; charset=utf-8";
    resp.body         = "{\"ok\":true}";
}

void RadioService::handle_track_download(const HttpRequest& req,
                                         uint64_t track_id,
                                         RadioHttpResponse& resp) {
    DbRadioUser u{};
    DbRadioSession s{};
    if (!authenticate_request(req, u, s)) {
        set_json_error(resp, 401, "unauthorized");
        return;
    }
    if (!u.can_download) {
        set_json_error(resp, 403, "download_permission_required",
                       "Track downloads are disabled for user '" + u.username + "'.");
        return;
    }

    RadioTrackView target{};
    bool found = false;
    {
        std::lock_guard<std::mutex> lk(snap_mtx_);
        if (catalog_snap_) {
            auto it = catalog_snap_->id_to_index.find(track_id);
            if (it != catalog_snap_->id_to_index.end() && it->second < catalog_snap_->tracks.size()) {
                target = catalog_snap_->tracks[it->second];
                found  = true;
            }
        }
    }
    if (!found) {
        set_json_error(resp, 404, "track_not_found");
        return;
    }

    const std::string safe_name = sanitize_download_filename(target.filename, target.extension);
    const std::string mime      = mime_type_for_codec_or_ext(target.codec_type, target.extension);
    const std::string range_hdr = req.get_header("Range");

    // Case 1: Serve directly from local disk
    if (target.is_local && !target.local_filepath.empty()) {
        std::error_code ec;
        const auto fpath = fs_from_utf8(target.local_filepath);
        if (!std::filesystem::is_regular_file(fpath, ec)) {
            set_json_error(resp, 404, "file_missing_on_disk");
            return;
        }
        const uint64_t total_size = static_cast<uint64_t>(std::filesystem::file_size(fpath, ec));
        if (ec || total_size == 0) {
            set_json_error(resp, 404, "file_unreadable");
            return;
        }

        uint64_t first_byte = 0;
        uint64_t last_byte  = total_size - 1;
        const auto rres = resolve_http_byte_range(range_hdr, total_size, first_byte, last_byte);
        if (rres == RangeParseResult::Unsatisfiable) {
            resp.status = 416;
            resp.set_header("Content-Range", "bytes */" + std::to_string(total_size));
            set_json_error(resp, 416, "range_not_satisfiable");
            return;
        }

        const uint64_t send_len = (last_byte - first_byte) + 1;
        resp.status                = (rres == RangeParseResult::Satisfiable) ? 206 : 200;
        resp.content_type          = mime;
        resp.use_stream_producer   = true;
        resp.stream_content_length = send_len;
        resp.set_header("Accept-Ranges", "bytes");
        resp.set_header("Content-Disposition", "attachment; filename=\"" + safe_name + "\"");
        if (rres == RangeParseResult::Satisfiable) {
            resp.set_header("Content-Range", "bytes " + std::to_string(first_byte) + "-" +
                                             std::to_string(last_byte) + "/" + std::to_string(total_size));
        }

        const std::string path_copy = target.local_filepath;
        resp.stream_producer = [path_copy, first_byte, send_len](
                                   const RadioHttpResponse::ChunkSinkFn& sink,
                                   const std::atomic<bool>& stop_flag) -> bool {
            FILE* f = fopen_utf8(path_copy, "rb");
            if (!f) return false;
#ifdef _WIN32
            if (_fseeki64(f, static_cast<__int64>(first_byte), SEEK_SET) != 0) {
                std::fclose(f);
                return false;
            }
#else
            if (fseeko(f, static_cast<off_t>(first_byte), SEEK_SET) != 0) {
                std::fclose(f);
                return false;
            }
#endif
            uint8_t buf[65536];
            uint64_t rem = send_len;
            bool ok = true;
            while (rem > 0 && !stop_flag.load(std::memory_order_acquire)) {
                const size_t want = static_cast<size_t>(std::min<uint64_t>(sizeof(buf), rem));
                const size_t got  = std::fread(buf, 1, want, f);
                if (got == 0) {
                    ok = false;
                    break;
                }
                if (!sink(buf, got)) {
                    ok = false;
                    break;
                }
                rem -= got;
            }
            std::fclose(f);
            return ok && rem == 0;
        };

        push_event_log("Download (Local) '" + safe_name + "' by '" + u.username + "'");
        return;
    }

    // Case 2: Proxy seamlessly from currently online paired LAN peer (User Decision A4)
    if (!target.remote_peer_uuid.empty() && target.remote_track_id != 0 && lan_service_) {
        PairedPeerEndpoint ep{};
        if (!lan_service_->resolve_paired_peer_endpoint(target.remote_peer_uuid, ep) ||
            !ep.online || ep.muted) {
            set_json_error(resp, 503, "source_peer_offline",
                           "The LAN peer hosting this track is currently offline or muted.");
            return;
        }

        const std::string peer_target = "/xcmusic/v1/stream/" + std::to_string(target.remote_track_id);
        uint64_t total_size = target.file_size_bytes;
        if (total_size == 0) {
            HttpsClientResult head_res;
            if (lan_service_->request_paired_peer(target.remote_peer_uuid, "HEAD", peer_target, {}, "", head_res) &&
                head_res.transport_ok && head_res.status == 200) {
                const std::string cl = head_res.get_header("Content-Length");
                if (!cl.empty()) total_size = std::strtoull(cl.c_str(), nullptr, 10);
            }
        }
        if (total_size == 0) {
            set_json_error(resp, 503, "peer_stream_unavailable");
            return;
        }

        uint64_t first_byte = 0;
        uint64_t last_byte  = total_size - 1;
        const auto rres = resolve_http_byte_range(range_hdr, total_size, first_byte, last_byte);
        if (rres == RangeParseResult::Unsatisfiable) {
            resp.status = 416;
            resp.set_header("Content-Range", "bytes */" + std::to_string(total_size));
            set_json_error(resp, 416, "range_not_satisfiable");
            return;
        }

        const uint64_t send_len = (last_byte - first_byte) + 1;
        resp.status                = (rres == RangeParseResult::Satisfiable) ? 206 : 200;
        resp.content_type          = mime;
        resp.use_stream_producer   = true;
        resp.stream_content_length = send_len;
        resp.set_header("Accept-Ranges", "bytes");
        resp.set_header("Content-Disposition", "attachment; filename=\"" + safe_name + "\"");
        if (rres == RangeParseResult::Satisfiable) {
            resp.set_header("Content-Range", "bytes " + std::to_string(first_byte) + "-" +
                                             std::to_string(last_byte) + "/" + std::to_string(total_size));
        }

        const std::string peer_uuid = target.remote_peer_uuid;
        const std::string fwd_range = "bytes=" + std::to_string(first_byte) + "-" + std::to_string(last_byte);
        resp.stream_producer = [this, peer_uuid, peer_target, fwd_range](
                                   const RadioHttpResponse::ChunkSinkFn& sink,
                                   const std::atomic<bool>& stop_flag) -> bool {
            HttpsClientResult peer_res;
            std::vector<std::pair<std::string, std::string>> hdrs = {{"Range", fwd_range}};
            return lan_service_->request_paired_peer(
                peer_uuid, "GET", peer_target, hdrs, "", peer_res,
                [&](const uint8_t* data, size_t len) -> bool {
                    if (stop_flag.load(std::memory_order_acquire)) return false;
                    return sink(data, len);
                }) &&
                peer_res.transport_ok && (peer_res.status == 200 || peer_res.status == 206);
        };

        push_event_log("Download (LAN Proxy) '" + safe_name + "' by '" + u.username + "'");
        return;
    }

    set_json_error(resp, 404, "track_source_unavailable");
}

} // namespace xcm::net
