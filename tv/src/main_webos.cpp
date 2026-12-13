// webOS (TV) app: fullscreen SDL window, Xbox stream decoded by the TV's hardware via SS4S/NDL.
// Launched by webOS as bin/xbstreamtv (appinfo "main") with launch-parameter JSON in argv[1].
// Tokens: $HOME/conf/tokens.json ($HOME is the app's directory, as Moonlight uses).
// Log: /tmp/xbstreamtv.log. Screens: sign-in (if needed) -> connecting -> stream; errors offer a retry.
#include <dlfcn.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>
#include <sstream>
#include <string>
#include <thread>

#include <SDL2/SDL.h>

#include "audio_decoder.hpp"
#include "auth.hpp"
#include "screens.hpp"
#include "ui.hpp"
#include "http.hpp"
#include "log.hpp"
#include "ss4s.h"
#include "ss4s/module.h"
#include "stream.hpp"

using namespace xs;

// LG's NDL_DirectAudioCheckBufferSize (bytes still queued for playback), looked up at runtime
// so the app still starts where it doesn't exist. Returns -1 when unavailable.
int ndl_audio_buffered(unsigned int *remain) {
    using Fn = int (*)(unsigned int *);
    static Fn fn = [] {
        void *lib = dlopen("libNDL_directmedia.so.1", RTLD_NOW | RTLD_GLOBAL);
        Fn f = lib ? reinterpret_cast<Fn>(dlsym(lib, "NDL_DirectAudioCheckBufferSize")) : nullptr;
        LOGI("audio", "NDL audio buffer level %s", f ? "available" : "unavailable: no audio trimming");
        return f;
    }();
    return fn ? fn(remain) : -1;
}

namespace {

void app_setup() {
    char exe[512];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        for (int i = 0; i < 2; i++)  // strip /bin/xbstreamtv
            if (char *slash = strrchr(exe, '/')) *slash = '\0';
        if (chdir(exe) != 0) perror("chdir");
    }
    if (getenv("APPID")) {
        if (!freopen("/tmp/xbstreamtv.log", "w", stderr)) perror("freopen");
        setvbuf(stderr, nullptr, _IOLBF, 0);
    }
    if (!getenv("EGL_PLATFORM")) setenv("EGL_PLATFORM", "wayland", 0);
    if (!getenv("XDG_RUNTIME_DIR")) setenv("XDG_RUNTIME_DIR", "/tmp/xdg", 0);
}

// Feeds H.264 access units to the hardware decoder. Opens the decoder on the first keyframe.
class Ss4sSink : public MediaSink {
public:
    explicit Ss4sSink(SS4S_Player *player) : player_(player) { set_audio_target_ms(40); }

    // Target NDL audio buffer; set before a stream starts.
    void set_audio_target_ms(int ms) {
        audio_target_bytes_ = static_cast<unsigned>(ms) * AudioDecoder::kSampleRate / 1000 *
                              AudioDecoder::kChannels * sizeof(int16_t);
        LOGI("audio", "Target NDL audio buffer: %d ms", ms);
    }

    void video_frame(const std::byte *data, size_t size, bool keyframe, uint32_t) override {
        if (!opened_) {
            if (!keyframe) {
                need_keyframe_ = true;
                return;
            }
            SS4S_VideoInfo info = {};
            info.codec = SS4S_VIDEO_H264;
            info.width = 1920;
            info.height = 1080;
            info.frameRateNumerator = 60;
            info.frameRateDenominator = 1;
            int rc = SS4S_PlayerVideoOpen(player_, &info);
            LOGI("video", "Decoder open 1920x1080@60 -> %d", rc);
            if (rc != SS4S_VIDEO_OPEN_OK) {
                failed_ = true;
                return;
            }
            opened_ = true;
        }
        int flags = SS4S_VIDEO_FEED_DATA_FRAME_START | SS4S_VIDEO_FEED_DATA_FRAME_END;
        if (keyframe) flags |= SS4S_VIDEO_FEED_DATA_KEYFRAME;
        auto rc = SS4S_PlayerVideoFeed(player_, reinterpret_cast<const unsigned char *>(data), size,
                                       static_cast<SS4S_VideoFeedFlags>(flags));
        if (rc == SS4S_VIDEO_FEED_OK) {
            fed_++;
        } else {
            errors_++;
            if (rc == SS4S_VIDEO_FEED_REQUEST_KEYFRAME || rc == SS4S_VIDEO_FEED_ERROR) need_keyframe_ = true;
            if (errors_ <= 10) LOGW("video", "Feed result %d (frame %llu)", rc, (unsigned long long) fed_);
        }
    }

    // Opus -> PCM here (NDL on webOS 4 takes PCM/AAC/AC3, not Opus), then to the TV's audio.
    void audio_packet(const std::byte *data, size_t size, uint32_t rtp_ts) override {
        if (audio_failed_) return;
        if (!audio_opened_) {
            SS4S_AudioInfo info = {};
            info.codec = SS4S_AUDIO_PCM_S16LE;
            info.sampleRate = AudioDecoder::kSampleRate;
            info.numOfChannels = AudioDecoder::kChannels;
            info.samplesPerFrame = 960;
            info.appName = "xbStreamTV";
            info.streamName = "Xbox";
            int rc = SS4S_PlayerAudioOpen(player_, &info);
            LOGI("audio", "Audio open PCM 48k stereo -> %d", rc);
            if (rc != SS4S_AUDIO_OPEN_OK) {
                audio_failed_ = true;
                return;
            }
            audio_opened_ = true;
            audio_start_ = std::chrono::steady_clock::now();
        }
        audio_.decode(data, size, rtp_ts, [this](const int16_t *pcm, int samples) {
            size_t bytes = static_cast<size_t>(samples) * AudioDecoder::kChannels * sizeof(int16_t);
            // Keep NDL's buffer short. The console sends a burst of queued audio when the stream
            // connects, and NDL's "no delay" mode doesn't drain it (measured: a steady ~210 ms
            // backlog). Skip blocks while more than the target is buffered.
            unsigned int buffered = 0;
            if (ndl_audio_buffered(&buffered) == 0) {
                std::lock_guard<std::mutex> lock(level_mutex_);
                level_min_ = std::min(level_min_, buffered);
                level_max_ = std::max(level_max_, buffered);
            }
            if (buffered > audio_target_bytes_) {
                audio_dropped_ += samples;
                return;
            }
            auto rc = SS4S_PlayerAudioFeed(player_, reinterpret_cast<const unsigned char *>(pcm), bytes);
            if (rc != SS4S_AUDIO_FEED_OK && audio_feed_errors_++ < 10) LOGW("audio", "Feed result %d", rc);
            audio_fed_ += samples;
        });
    }

    // After the stream has stopped (no more callbacks): close the decoders and reset for a reconnect.
    void close() {
        if (opened_) SS4S_PlayerVideoClose(player_);
        if (audio_opened_) SS4S_PlayerAudioClose(player_);
        opened_ = audio_opened_ = audio_failed_ = false;
        failed_ = need_keyframe_ = false;
        fed_ = errors_ = 0;
        audio_.reset();
        audio_feed_errors_ = audio_fed_ = audio_dropped_ = 0;
        take_buffer_range();
    }
    const AudioDecoder &audio() const { return audio_; }
    uint64_t audio_feed_errors() const { return audio_feed_errors_; }
    uint64_t audio_dropped() const { return audio_dropped_; }
    // Min/max NDL buffer level (bytes) seen before each feed since the last call; resets.
    std::pair<unsigned, unsigned> take_buffer_range() {
        std::lock_guard<std::mutex> lock(level_mutex_);
        auto r = std::make_pair(level_min_, level_max_);
        level_min_ = ~0u;
        level_max_ = 0;
        return r;
    }
    // PCM samples fed per second of wall time since audio opened (48000 = real time).
    double audio_feed_rate() const {
        double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - audio_start_).count();
        return dt > 0 ? audio_fed_ / dt : 0;
    }

    bool take_keyframe_request() { return need_keyframe_.exchange(false); }
    bool failed() const { return failed_; }
    uint64_t fed() const { return fed_; }
    uint64_t errors() const { return errors_; }

private:
    SS4S_Player *player_;
    bool opened_ = false;
    std::atomic<bool> failed_{false}, need_keyframe_{false};
    std::atomic<uint64_t> fed_{0}, errors_{0};
    AudioDecoder audio_;
    bool audio_opened_ = false, audio_failed_ = false;
    std::atomic<uint64_t> audio_feed_errors_{0}, audio_fed_{0}, audio_dropped_{0};
    unsigned audio_target_bytes_ = 0;
    std::mutex level_mutex_;
    unsigned level_min_ = ~0u, level_max_ = 0;
    std::chrono::steady_clock::time_point audio_start_{};
};

}  // namespace

namespace {

// webOS release from /var/run/nyx/os_info.json ("webos_release": "4.10.2"); empty if unknown.
std::string webos_release() {
    FILE *f = fopen("/var/run/nyx/os_info.json", "r");
    if (!f) return "";
    std::string text;
    char buf[2048];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
    fclose(f);
    json j = json::parse(text, nullptr, false);
    std::string rel = j.is_object() ? j.value("webos_release", "") : "";
    LOGI("main", "webOS release %s (%s)", rel.c_str(), j.is_object() ? j.value("webos_name", "").c_str() : "?");
    return rel;
}

std::vector<int> version_parts(const std::string &v) {
    std::vector<int> out;
    size_t i = 0;
    while (i < v.size()) {
        out.push_back(atoi(v.c_str() + i));
        size_t dot = v.find('.', i);
        if (dot == std::string::npos) break;
        i = dot + 1;
    }
    return out;
}

// Does `version` satisfy a constraint list such as ">=3.5.0,<5" or "=4" (ss4s_modules.ini)?
// "=" compares only the parts given ("=4" is any 4.x); the others pad the shorter side with zeros.
bool version_matches(const std::vector<int> &version, const std::string &constraints) {
    size_t start = 0;
    while (start <= constraints.size()) {
        size_t end = constraints.find(',', start);
        std::string c = constraints.substr(start, end == std::string::npos ? std::string::npos : end - start);
        start = end == std::string::npos ? constraints.size() + 1 : end + 1;
        c.erase(std::remove(c.begin(), c.end(), ' '), c.end());
        if (c.empty()) continue;
        std::string op;
        while (!c.empty() && strchr("<>=", c[0])) op += c[0], c.erase(0, 1);
        std::vector<int> want = version_parts(c);
        int cmp = 0;
        size_t len = op == "=" ? want.size() : std::max(want.size(), version.size());
        for (size_t i = 0; i < len && cmp == 0; i++) {
            int a = i < version.size() ? version[i] : 0, b = i < want.size() ? want[i] : 0;
            cmp = (a > b) - (a < b);
        }
        bool ok = op == ">=" ? cmp >= 0 : op == "<=" ? cmp <= 0 : op == ">" ? cmp > 0 : op == "<" ? cmp < 0 : cmp == 0;
        if (!ok) return false;
    }
    return true;
}

struct OutputModule {
    std::string id, group, os_version;
    std::vector<std::string> conflicts;
    bool audio = false, video = false;
    int weight = 0;
};

// The module list we ship next to the modules (lib/ss4s_modules.ini), as generated by SS4S.
std::vector<OutputModule> read_module_list() {
    std::vector<OutputModule> out;
    char exe[4096];
    ssize_t len = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (len <= 0) return out;
    exe[len] = 0;
    std::string dir = exe;
    dir = dir.substr(0, dir.rfind('/'));  // .../bin
    std::ifstream f(dir + "/../lib/ss4s_modules.ini");
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == ';') continue;
        if (line[0] == '[') {
            out.push_back({});
            out.back().id = line.substr(1, line.find(']') - 1);
            continue;
        }
        size_t eq = line.find('=');
        if (out.empty() || eq == std::string::npos) continue;
        auto trim = [](std::string v) {
            v.erase(0, v.find_first_not_of(" \t"));
            v.erase(v.find_last_not_of(" \t\r") + 1);
            return v;
        };
        std::string key = trim(line.substr(0, eq)), val = trim(line.substr(eq + 1));
        OutputModule &m = out.back();
        if (key == "audio") m.audio = val == "true";
        else if (key == "video") m.video = val == "true";
        else if (key == "weight") m.weight = atoi(val.c_str());
        else if (key == "group") m.group = val;
        else if (key == "os_version") m.os_version = val;
        else if (key == "conflicts") {
            std::stringstream ss(val);
            for (std::string c; std::getline(ss, c, ',');) m.conflicts.push_back(trim(c));
        }
    }
    return out;
}

// SS4S output modules for this TV, as Moonlight picks them: among modules whose os_version fits
// this webOS release, the heaviest video module that loads, then for audio the same module if it
// does audio, else the heaviest audio module that loads and doesn't conflict with it.
// $XS_SS4S_MODULE overrides both.
std::pair<std::string, std::string> pick_output_modules() {
    if (const char *m = getenv("XS_SS4S_MODULE")) return {m, m};
    std::vector<int> version = version_parts(webos_release());
    std::vector<OutputModule> mods = read_module_list();
    std::stable_sort(mods.begin(), mods.end(), [](auto &a, auto &b) { return a.weight > b.weight; });
    auto fits = [&](const OutputModule &m) {
        return m.id != "dummy" && (version.empty() || m.os_version.empty() || version_matches(version, m.os_version));
    };
    auto conflicts = [](const OutputModule &a, const OutputModule &b) {
        auto hits = [](const OutputModule &x, const OutputModule &y) {
            for (const auto &c : x.conflicts)
                if (c == y.id || (!y.group.empty() && c == y.group)) return true;
            return false;
        };
        return hits(a, b) || hits(b, a);
    };
    const OutputModule *video = nullptr;
    for (const auto &m : mods) {
        if (!m.video || !fits(m)) continue;
        bool ok = SS4S_ModuleCheck(m.id.c_str(), SS4S_MODULE_CHECK_VIDEO) & SS4S_MODULE_CHECK_VIDEO;
        LOGI("main", "Video module %s: %s", m.id.c_str(), ok ? "ok" : "unavailable");
        if (ok) {
            video = &m;
            break;
        }
    }
    if (!video) {
        LOGW("main", "No video module passed its check; trying ndl-webos4");
        return {"ndl-webos4", "ndl-webos4"};
    }
    if (video->audio && (SS4S_ModuleCheck(video->id.c_str(), SS4S_MODULE_CHECK_AUDIO) & SS4S_MODULE_CHECK_AUDIO))
        return {video->id, video->id};
    for (const auto &m : mods) {
        if (!m.audio || !fits(m) || &m == video || conflicts(m, *video)) continue;
        bool ok = SS4S_ModuleCheck(m.id.c_str(), SS4S_MODULE_CHECK_AUDIO) & SS4S_MODULE_CHECK_AUDIO;
        LOGI("main", "Audio module %s: %s", m.id.c_str(), ok ? "ok" : "unavailable");
        if (ok) return {video->id, m.id};
    }
    LOGW("main", "No audio module passed its check; using %s for audio too", video->id.c_str());
    return {video->id, video->id};
}

// Local offset from UTC, from the TV's zone (/etc/localtime).
int tz_offset_minutes() {
    time_t now = time(nullptr);
    tm t{};
    localtime_r(&now, &t);
    return static_cast<int>(t.tm_gmtoff / 60);
}

// The TV's UI language as a BCP-47 tag, read from the system settings file; en-US if unknown.
std::string system_locale() {
    for (const char *path : {"/var/luna/preferences/localeInfo", "/var/run/localeInfo"}) {
        std::ifstream f(path);
        if (!f) continue;
        try {
            json j = json::parse(f);
            const json *li = j.contains("localeInfo") ? &j["localeInfo"] : &j;
            std::string ui = li->at("locales").value("UI", "");
            if (!ui.empty()) return ui;
        } catch (...) {}
    }
    if (const char *lang = getenv("LANG")) {
        std::string l = lang;
        l = l.substr(0, l.find('.'));
        std::replace(l.begin(), l.end(), '_', '-');
        if (l.size() >= 2 && l != "C" && l != "POSIX") return l;
    }
    return "en-US";
}

// Short readable form of the console's disconnect message content (JSON fields flattened).
std::string disconnect_detail(const std::string &raw) {
    if (raw.empty() || raw == "\"\"" || raw == "{}") return "";
    json j = json::parse(raw, nullptr, false);
    if (j.is_object() && j.contains("reason") && j["reason"].is_string()) {
        // Reasons seen so far; anything else is shown as the console sent it.
        static const std::pair<const char *, const char *> known[] = {
            {"KickByNewSession", "another device started streaming from this Xbox."},
            {"KickForNoClientConnection", "the Xbox stopped hearing from this TV."},
            {"KickForStopCommand", "the stream was stopped."},
            {"KickForBeingIdle", "no controller input for a while."},
            {"KickForServerShutdown", "the Xbox was turned off."},
        };
        std::string code = j["reason"];
        for (const auto &[k, text] : known)
            if (code == k) return std::string(text) + " (" + code + ")";
    }
    std::string out;
    if (j.is_object()) {
        for (auto it = j.begin(); it != j.end(); ++it) {
            if (!out.empty()) out += ", ";
            out += it.key() + " " + (it->is_string() ? it->get<std::string>() : it->dump());
        }
    } else {
        out = raw;
    }
    if (out.size() > 160) out = out.substr(0, 157) + "...";
    return out;
}

void log_stats(Stream &stream, Ss4sSink &sink) {
    const auto &s = stream.stats();
    LOGD("stats", "received %llu frames (%llu key), decoded-fed %llu, feed errors %llu, audio %llu",
         (unsigned long long) s.video_frames, (unsigned long long) s.keyframes, (unsigned long long) sink.fed(),
         (unsigned long long) sink.errors(), (unsigned long long) s.audio_packets);
    LOGD("stats", "audio: %llu samples decoded, %llu concealed, %llu decode errors, %llu feed errors",
         (unsigned long long) sink.audio().decoded(), (unsigned long long) sink.audio().concealed(),
         (unsigned long long) sink.audio().errors(), (unsigned long long) sink.audio_feed_errors());
    unsigned int ndl_remain = 0;
    int ndl_rc = ndl_audio_buffered(&ndl_remain);
    auto range = sink.take_buffer_range();
    LOGD("stats", "audio buffer now %.0f ms (rc=%d), range %.0f-%.0f ms over last 5 s; "
                  "feed rate %.1f samples/s; dropped %.0f ms in total",
         ndl_remain / 192.0, ndl_rc, range.first == ~0u ? 0 : range.first / 192.0, range.second / 192.0,
         sink.audio_feed_rate(), sink.audio_dropped() / 48.0);
    if (auto r = stream.recovery_stats())
        LOGD("stats", "rtp: %llu packets, %llu missing, %llu recovered (%llu rtx), %llu lost, %llu nacks, "
                      "%llu keyframe requests",
             (unsigned long long) r->packets, (unsigned long long) r->missing, (unsigned long long) r->recovered,
             (unsigned long long) r->rtx, (unsigned long long) r->lost, (unsigned long long) r->nacks,
             (unsigned long long) r->plis);
}

enum class Key { None, Ok, Back, Exit, Up, Down, Left, Right, Other };

Key classify(const SDL_KeyboardEvent &k) {
    switch (k.keysym.scancode) {
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER:
        case SDL_SCANCODE_SELECT:
            return Key::Ok;
        case SDL_SCANCODE_WEBOS_BACK:  // the remote's Back (SDL-webOS custom scancode)
        case SDL_SCANCODE_AC_BACK:
        case SDL_SCANCODE_ESCAPE:
            return Key::Back;
        case SDL_SCANCODE_WEBOS_EXIT:
            return Key::Exit;
        case SDL_SCANCODE_UP:
            return Key::Up;
        case SDL_SCANCODE_DOWN:
            return Key::Down;
        case SDL_SCANCODE_LEFT:
            return Key::Left;
        case SDL_SCANCODE_RIGHT:
            return Key::Right;
        default:
            return Key::Other;
    }
}

// Remote button -> gamepad button while streaming (0 = not a gamepad button).
uint16_t pad_button(SDL_Scancode sc) {
    switch (static_cast<int>(sc)) {
        case SDL_SCANCODE_UP: return pad::kUp;
        case SDL_SCANCODE_DOWN: return pad::kDown;
        case SDL_SCANCODE_LEFT: return pad::kLeft;
        case SDL_SCANCODE_RIGHT: return pad::kRight;
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER:
        case SDL_SCANCODE_WEBOS_GREEN: return pad::kA;
        case SDL_SCANCODE_WEBOS_BACK:
        case SDL_SCANCODE_ESCAPE:
        case SDL_SCANCODE_WEBOS_RED: return pad::kB;
        case SDL_SCANCODE_WEBOS_BLUE: return pad::kX;
        case SDL_SCANCODE_WEBOS_YELLOW: return pad::kY;
        case SDL_SCANCODE_0:  // the Guide button never reaches apps on webOS 4
        case SDL_SCANCODE_WEBOS_GUIDE: return pad::kNexus;
        case SDL_SCANCODE_WEBOS_CH_UP: return pad::kMenu;
        case SDL_SCANCODE_WEBOS_CH_DOWN: return pad::kView;
        default: return 0;
    }
}

// User settings, saved as conf/settings.json.
struct Settings {
    static constexpr unsigned kBitrates[] = {0, 20000, 15000, 10000, 8000, 5000};  // kbit/s; 0 = Auto
    static constexpr int kAudio[] = {20, 40, 60, 80, 100};                         // ms
    int bitrate = 0;  // index into kBitrates
    int audio = 1;    // index into kAudio

    void load(const std::string &path) {
        FILE *f = fopen(path.c_str(), "r");
        if (!f) return;
        std::string text;
        char buf[1024];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
        fclose(f);
        json j = json::parse(text, nullptr, false);
        if (!j.is_object()) return;
        unsigned kbps = j.value("max_kbps", 0u);
        int ms = j.value("audio_buffer_ms", 40);
        for (int i = 0; i < 6; i++)
            if (kBitrates[i] == kbps) bitrate = i;
        for (int i = 0; i < 5; i++)
            if (kAudio[i] == ms) audio = i;
    }
    void save(const std::string &path) const {
        std::string text = json{{"max_kbps", kBitrates[bitrate]}, {"audio_buffer_ms", kAudio[audio]}}.dump(2);
        if (FILE *f = fopen(path.c_str(), "w")) {
            fwrite(text.data(), 1, text.size(), f);
            fclose(f);
        }
    }
    std::vector<screens::SettingRow> rows() const {
        std::string b = kBitrates[bitrate] ? std::to_string(kBitrates[bitrate] / 1000) + " Mbit/s" : "Auto";
        return {{"Maximum bitrate", b,
                 "Lower it if the picture stutters or breaks up on WiFi. Auto is about 13 Mbit/s."},
                {"Audio buffer", std::to_string(kAudio[audio]) + " ms",
                 "Raise it if you hear crackles; lower means less audio delay."}};
    }
};

const char *kRetryHint = "OK  Try again          BACK  Back";

// Screens, and a worker thread for the slow parts (sign-in, profile, starting a session).
// The main thread owns SDL: it draws the current screen and handles the remote.
class App {
public:
    App(Auth &auth, Ss4sSink &sink, ui::Ui &ui, std::string settings_path)
        : auth_(auth), sink_(sink), ui_(ui), settings_path_(std::move(settings_path)) {
        settings_.load(settings_path_);
    }
    ~App() {
        shutdown();
        if (avatar_) SDL_DestroyTexture(avatar_);
    }

    enum class Screen { SignIn, Busy, Home, Settings, Streaming, Error };

    // Sign in if needed, then load the profile and consoles and show the start screen.
    void load_home() {
        run([this] { job_home(); }, auth_.has_refresh_token() ? "Loading your profile" : "");
        on_error_ok_ = [this] { load_home(); };
        on_error_back_ = [this] { quit_ = true; };
    }

    // One pass of the main loop: input, stream housekeeping, drawing. False when the app should exit.
    bool tick(double t) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) return false;
            if (e.type != SDL_KEYDOWN && e.type != SDL_KEYUP) continue;
            if (current() == Screen::Streaming && !menu_open_) {
                stream_key(e.key, e.type == SDL_KEYDOWN);
                continue;
            }
            if (e.type != SDL_KEYDOWN) continue;
            LOGI("input", "Key scancode %d", e.key.keysym.scancode);
            on_key(classify(e.key));
        }
        if (quit_) return false;
        if (current() == Screen::Streaming) {
            flush_releases();
            watch_stream();
        }
        if (current() == Screen::Home) maybe_refresh();
        draw(current(), t);
        return true;
    }

    void shutdown() {
        {
            std::lock_guard<std::mutex> lock(m_);
            cancel_ = true;
            if (stream_) stream_->cancel();
        }
        finish_worker();
        stop_stream();
    }

private:
    Screen current() {
        std::lock_guard<std::mutex> lock(m_);
        return screen_;
    }

    void set_screen(Screen s) {
        std::lock_guard<std::mutex> lock(m_);
        screen_ = s;
    }

    // Starts `job` on the worker thread (after the previous one), showing a busy screen titled
    // `busy_title` unless it is empty.
    void run(std::function<void()> job, const std::string &busy_title) {
        finish_worker();
        stop_stream();  // a failed attempt may have left a session open
        {
            std::lock_guard<std::mutex> lock(m_);
            cancel_ = false;
            if (!busy_title.empty()) {
                busy_title_ = busy_title;
                busy_detail_.clear();
                screen_ = Screen::Busy;
            }
        }
        job_finished_ = false;
        worker_ = std::thread([this, job = std::move(job)] {
            try {
                job();
            } catch (const Auth::Cancelled &) {
                LOGI("main", "Sign-in cancelled");
            } catch (const Stream::Cancelled &) {
                LOGI("main", "Connection cancelled");
            } catch (const Auth::SignInRejected &e) {
                LOGW("main", "%s", e.what());
                rejected_ = true;  // main thread restarts at sign-in
            } catch (const std::exception &e) {
                LOGE("main", "%s", e.what());
                std::string title;
                {
                    std::lock_guard<std::mutex> lock(m_);
                    title = failure_title_;
                }
                show_error(title, e.what());
            }
            job_finished_ = true;
        });
    }

    void on_key(Key k) {
        switch (current()) {
            case Screen::SignIn:
                if (k == Key::Back || k == Key::Exit) quit_ = true;
                break;
            case Screen::Busy:
                if (k == Key::Back || k == Key::Exit) {
                    std::lock_guard<std::mutex> lock(m_);
                    cancel_ = true;
                    if (stream_) stream_->cancel();
                    busy_title_ = "Cancelling\xE2\x80\xA6";
                    busy_detail_.clear();
                    after_cancel_ = true;
                }
                break;
            case Screen::Home:
                home_key(k);
                break;
            case Screen::Settings:
                if (k == Key::Up) settings_focus_ = 0;
                else if (k == Key::Down) settings_focus_ = 1;
                else if (k == Key::Left || k == Key::Right) {
                    int d = k == Key::Right ? 1 : -1;
                    int &v = settings_focus_ == 0 ? settings_.bitrate : settings_.audio;
                    int n = settings_focus_ == 0 ? 6 : 5;
                    v = std::clamp(v + d, 0, n - 1);
                } else if (k == Key::Back || k == Key::Exit || k == Key::Ok) {
                    settings_.save(settings_path_);
                    LOGI("main", "Settings saved: max %u kbit/s, audio %d ms", Settings::kBitrates[settings_.bitrate],
                         Settings::kAudio[settings_.audio]);
                    set_screen(Screen::Home);
                }
                break;
            case Screen::Streaming:  // only reached with the in-stream menu open
                if (k == Key::Up) menu_focus_ = std::max(0, menu_focus_ - 1);
                else if (k == Key::Down) menu_focus_ = std::min(2, menu_focus_ + 1);
                else if (k == Key::Back || k == Key::Exit) menu_open_ = false;
                else if (k == Key::Ok) {
                    menu_open_ = false;
                    if (menu_focus_ == 1) {
                        stop_stream();
                        set_screen(Screen::Home);
                        last_refresh_ = {};  // refresh the console list now
                    } else if (menu_focus_ == 2) {
                        quit_ = true;
                    }
                }
                break;
            case Screen::Error:
                if (k == Key::Ok && on_error_ok_) on_error_ok_();
                else if ((k == Key::Back || k == Key::Exit) && on_error_back_) on_error_back_();
                break;
        }
    }

    // While streaming: Exit opens the menu, other remote buttons drive the virtual gamepad.
    void stream_key(const SDL_KeyboardEvent &k, bool down) {
        if (down && k.keysym.scancode == SDL_SCANCODE_WEBOS_EXIT) {
            LOGI("input", "Exit: stream menu");
            release_pad();
            menu_open_ = true;
            menu_focus_ = 0;
            return;
        }
        uint16_t bit = pad_button(k.keysym.scancode);
        if (!bit) {
            if (down && !k.repeat) LOGI("input", "Unmapped key scancode %d", k.keysym.scancode);
            return;
        }
        if (down && k.repeat) return;  // still held
        auto now = std::chrono::steady_clock::now();
        if (down) {
            pending_release_ &= ~bit;
            pressed_at_[__builtin_ctz(bit)] = now;
            set_pad(pad_buttons_ | bit);
        } else if (now - pressed_at_[__builtin_ctz(bit)] < kMinHold) {
            pending_release_ |= bit;  // released too quickly for the console to notice: hold a bit longer
        } else {
            set_pad(pad_buttons_ & ~bit);
        }
    }

    // Releases buttons whose minimum hold time has passed (called every tick while streaming).
    void flush_releases() {
        if (!pending_release_) return;
        auto now = std::chrono::steady_clock::now();
        uint16_t buttons = pad_buttons_;
        for (int b = 0; b < 16; b++)
            if ((pending_release_ & (1u << b)) && now - pressed_at_[b] >= kMinHold) {
                buttons &= ~(1u << b);
                pending_release_ &= ~(1u << b);
            }
        set_pad(buttons);
    }

    void set_pad(uint16_t buttons) {
        if (buttons == pad_buttons_) return;
        pad_buttons_ = buttons;
        LOGD("input", "gamepad buttons 0x%04x", buttons);
        if (stream_) stream_->send_gamepad(buttons);
    }

    void release_pad() {
        pending_release_ = 0;
        set_pad(0);
    }

    // Start screen: reload the console list quietly every 10 s.
    void maybe_refresh() {
        auto now = std::chrono::steady_clock::now();
        if (!job_finished_ || now - last_refresh_ < std::chrono::seconds(10)) return;
        last_refresh_ = now;
        finish_worker();
        job_finished_ = false;
        worker_ = std::thread([this] {
            try {
                Stream lister(auth_, sink_);
                auto consoles = lister.list_consoles();
                std::lock_guard<std::mutex> lock(m_);
                if (screen_ == Screen::Home) set_consoles(consoles);
            } catch (const std::exception &e) {
                LOGW("main", "Console refresh failed: %s", e.what());
            }
            job_finished_ = true;
        });
    }

    // With m_ held. Keeps the focused console focused if it is still there.
    void set_consoles(const std::vector<Console> &consoles) {
        std::string focused_id = home_.focus >= 1 && home_.focus <= static_cast<int>(consoles_.size())
                                     ? consoles_[home_.focus - 1].server_id
                                     : "";
        consoles_ = consoles;
        home_.consoles.clear();
        for (const auto &c : consoles) home_.consoles.push_back({c.name, c.type, c.power_state});
        int n = static_cast<int>(consoles.size());
        if (home_.focus > n) home_.focus = n;
        for (int i = 0; i < n; i++)
            if (consoles[i].server_id == focused_id) home_.focus = i + 1;
    }

    void home_key(Key k) {
        std::unique_lock<std::mutex> lock(m_);
        auto &h = home_;
        if (h.confirm_sign_out) {
            if (k == Key::Left || k == Key::Right) h.dialog_focus ^= 1;
            else if (k == Key::Back) h.confirm_sign_out = false;
            else if (k == Key::Ok) {
                h.confirm_sign_out = false;
                if (h.dialog_focus == 0) {
                    lock.unlock();
                    sign_out();
                }
            }
            return;
        }
        int n = static_cast<int>(h.consoles.size());
        switch (k) {
            case Key::Left:
                if (h.focus >= 1 && (h.focus - 1) % screens::kConsoleColumns > 0) h.focus--;
                else if (h.focus >= 1) h.focus = -1;  // leftmost tile -> Settings
                break;
            case Key::Right:
                if (h.focus <= 0) h.focus = n > 0 ? 1 : h.focus;
                else if ((h.focus - 1) % screens::kConsoleColumns < screens::kConsoleColumns - 1 && h.focus < n)
                    h.focus++;
                break;
            case Key::Up:
                if (h.focus == 0) h.focus = -1;
                else if (h.focus > screens::kConsoleColumns) h.focus -= screens::kConsoleColumns;
                break;
            case Key::Down:
                if (h.focus == -1) h.focus = 0;
                else if (h.focus >= 1 && h.focus + screens::kConsoleColumns <= n) h.focus += screens::kConsoleColumns;
                break;
            case Key::Ok:
                if (h.focus == -1) {
                    screen_ = Screen::Settings;
                    settings_focus_ = 0;
                } else if (h.focus == 0) {
                    h.confirm_sign_out = true;
                    h.dialog_focus = 1;
                } else if (h.focus <= n) {
                    Console c = consoles_[h.focus - 1];
                    lock.unlock();
                    connect(c);
                }
                break;
            case Key::Back:
            case Key::Exit:
                quit_ = true;
                break;
            default:
                break;
        }
    }

    void connect(const Console &c) {
        set_failure_title("Couldn\xE2\x80\x99t connect");
        run([this, c] { job_connect(c); }, "Connecting to " + c.name);
        on_error_ok_ = [this, c] { connect(c); };
        on_error_back_ = [this] { set_screen(Screen::Home); };
    }

    void sign_out() {
        LOGI("main", "Signing out");
        finish_worker();
        auth_.sign_out();
        {
            std::lock_guard<std::mutex> lock(m_);
            home_ = {};
            consoles_.clear();
            avatar_bytes_.clear();
            avatar_dirty_ = true;
        }
        load_home();
    }

    // Worker: sign in (if needed), then profile + consoles -> Home.
    void job_home() {
        set_failure_title("Couldn\xE2\x80\x99t sign in");
        if (!auth_.has_refresh_token()) {
            {
                std::lock_guard<std::mutex> lock(m_);
                signin_ = {};
                screen_ = Screen::SignIn;
            }
            while (!auth_.has_refresh_token()) {
                try {
                    auth_.login(
                        [this](const std::string &uri, const std::string &code, int expires_in) {
                            LOGI("auth", "Sign-in code shown (expires in %d s)", expires_in);
                            std::lock_guard<std::mutex> lock(m_);
                            signin_.uri = uri;
                            signin_.code = code;
                            code_deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(expires_in);
                        },
                        [this] { return cancel_.load(); });
                } catch (const Auth::Expired &) {
                    LOGI("auth", "Code expired; getting a new one");
                    std::lock_guard<std::mutex> lock(m_);
                    signin_.code.clear();
                }
            }
            set_busy("Loading your profile", "");
        }
        set_failure_title("Couldn\xE2\x80\x99t load your profile");
        Profile p = auth_.profile();
        std::string pic;
        if (!p.picture_url.empty()) {
            auto r = http::get(p.picture_url + (p.picture_url.find('?') == std::string::npos ? "?" : "&") +
                               "w=208&h=208&format=png");
            if (r.ok()) pic = r.body;
            else LOGW("main", "Gamerpic download failed (%ld)", r.status);
        }
        set_busy("Loading your profile", "Finding your consoles");
        Stream lister(auth_, sink_);
        auto consoles = lister.list_consoles();
        for (const auto &c : consoles)
            LOGI("main", "Console: %s (%s) %s", c.name.c_str(), c.type.c_str(), c.power_state.c_str());

        std::lock_guard<std::mutex> lock(m_);
        if (cancel_) throw Stream::Cancelled();
        home_.gamertag = p.gamertag;
        home_.real_name = p.real_name;
        home_.email = p.email;
        home_.focus = 1;
        set_consoles(consoles);
        home_.confirm_sign_out = false;
        last_refresh_ = std::chrono::steady_clock::now();
        avatar_bytes_ = pic;
        avatar_dirty_ = true;
        screen_ = Screen::Home;
    }

    // Worker: start a session on console `c` -> Streaming.
    void job_connect(const Console &c) {
        StreamOptions opts;
        opts.max_kbps = Settings::kBitrates[settings_.bitrate];
        opts.locale = system_locale();
        opts.tz_offset_minutes = tz_offset_minutes();
        LOGI("main", "Session locale %s, UTC offset %d min", opts.locale.c_str(), opts.tz_offset_minutes);
        sink_.set_audio_target_ms(Settings::kAudio[settings_.audio]);
        auto stream = std::make_unique<Stream>(auth_, sink_, opts);
        Stream *sp = stream.get();
        {
            std::lock_guard<std::mutex> lock(m_);
            if (cancel_) throw Stream::Cancelled();
            stream_ = std::move(stream);
            busy_detail_ = "Starting the stream";
        }
        sp->start(c.server_id);
        last_stats_ = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(m_);
        if (cancel_) throw Stream::Cancelled();
        screen_ = Screen::Streaming;
    }

    void watch_stream() {
        if (!stream_->running()) {
            auto why = stream_->end_reason();
            std::string detail = disconnect_detail(stream_->end_detail());  // before stop_stream() frees it
            LOGI("main", "Stream ended (%d)", static_cast<int>(why));
            stop_stream();
            std::string text = why == Stream::EndReason::ConsoleDisconnected
                                   ? "Your Xbox ended the stream."
                                   : "The connection to your Xbox was lost.";
            if (!detail.empty()) text += "\n\nReason given: " + detail;
            show_error("The stream ended", text);
            set_error_hint("OK  Reconnect          BACK  Back");
            return;
        }
        if (sink_.take_keyframe_request()) stream_->request_keyframe();
        if (sink_.failed()) {
            stop_stream();
            show_error("Couldn\xE2\x80\x99t start the video", "The TV\xE2\x80\x99s video decoder failed to open.");
            return;
        }
        if (std::chrono::steady_clock::now() - last_stats_ > std::chrono::seconds(5)) {
            log_stats(*stream_, sink_);
            last_stats_ = std::chrono::steady_clock::now();
        }
    }

    void draw(Screen screen, double t) {
        // Worker finished a cancelled job, or the saved sign-in was rejected: decide where to go.
        if (rejected_.exchange(false)) {
            load_home();  // no token any more -> sign-in screen
            return;
        }
        if (after_cancel_ && job_finished_) {
            after_cancel_ = false;
            finish_worker();
            stop_stream();
            std::lock_guard<std::mutex> lock(m_);
            if (home_.gamertag.empty()) {
                quit_ = true;  // cancelled before the start screen ever loaded
                return;
            }
            screen_ = screen = Screen::Home;
        }

        if (screen == Screen::Streaming && menu_open_) {
            screens::stream_menu(ui_, menu_focus_);
            SDL_RenderPresent(ui_.renderer());
            drew_transparent_ = false;
            drew_idle_ = 0;
            return;
        }
        if (screen == Screen::Streaming) {
            // Transparent: the hardware video plane is underneath. Only needs drawing once.
            int idle = stream_ ? stream_->idle_kick_seconds() : 0;
            if (idle) {
                if (idle != drew_idle_) {
                    screens::idle_warning(ui_, idle);
                    SDL_RenderPresent(ui_.renderer());
                    drew_idle_ = idle;
                    drew_transparent_ = false;
                }
                return;
            }
            drew_idle_ = 0;
            if (!drew_transparent_) {
                ui_.clear({0, 0, 0, 0});
                SDL_RenderPresent(ui_.renderer());
                drew_transparent_ = true;
            }
            return;
        }
        drew_transparent_ = false;
        std::unique_lock<std::mutex> lock(m_);
        if (avatar_dirty_) {
            if (avatar_) SDL_DestroyTexture(avatar_);
            avatar_ = avatar_bytes_.empty() ? nullptr : ui_.load_image(avatar_bytes_, true);
            avatar_dirty_ = false;
        }
        switch (screen) {
            case Screen::SignIn: {
                screens::SignIn s = signin_;
                s.seconds_left = std::max(
                    0.0, std::chrono::duration<double>(code_deadline_ - std::chrono::steady_clock::now()).count());
                lock.unlock();
                screens::sign_in(ui_, s, t);
                break;
            }
            case Screen::Busy: {
                std::string title = busy_title_, detail = busy_detail_;
                lock.unlock();
                screens::busy(ui_, title, detail, t);
                break;
            }
            case Screen::Home: {
                screens::Home h = home_;
                h.avatar = avatar_;
                lock.unlock();
                screens::home(ui_, h);
                break;
            }
            case Screen::Settings:
                lock.unlock();
                screens::settings(ui_, settings_.rows(), settings_focus_);
                break;
            case Screen::Error: {
                std::string title = err_title_, msg = err_msg_, hint = err_hint_;
                lock.unlock();
                screens::error(ui_, title, msg, hint);
                break;
            }
            case Screen::Streaming:
                break;
        }
        SDL_RenderPresent(ui_.renderer());
    }

    void show_error(const std::string &title, const std::string &msg) {
        std::lock_guard<std::mutex> lock(m_);
        err_title_ = title;
        err_msg_ = msg;
        err_hint_ = kRetryHint;
        screen_ = Screen::Error;
    }

    void set_error_hint(const std::string &hint) {
        std::lock_guard<std::mutex> lock(m_);
        err_hint_ = hint;
    }

    void set_failure_title(const std::string &title) {
        std::lock_guard<std::mutex> lock(m_);
        failure_title_ = title;
    }

    void set_busy(const std::string &title, const std::string &detail) {
        std::lock_guard<std::mutex> lock(m_);
        busy_title_ = title;
        busy_detail_ = detail;
        screen_ = Screen::Busy;
    }

    void finish_worker() {
        if (worker_.joinable()) worker_.join();
    }

    // Main thread only, with the worker finished or not touching the stream.
    void stop_stream() {
        std::unique_ptr<Stream> s;
        {
            std::lock_guard<std::mutex> lock(m_);
            s = std::move(stream_);
        }
        if (!s) return;
        pad_buttons_ = pending_release_ = 0;
        menu_open_ = false;
        s->stop();
        sink_.close();
    }

    Auth &auth_;
    Ss4sSink &sink_;
    ui::Ui &ui_;
    std::thread worker_;
    std::atomic<bool> job_finished_{true};
    std::mutex m_;
    Screen screen_ = Screen::Busy;
    screens::SignIn signin_;
    screens::Home home_;
    std::vector<Console> consoles_;
    std::string avatar_bytes_;
    bool avatar_dirty_ = false;
    SDL_Texture *avatar_ = nullptr;
    std::chrono::steady_clock::time_point code_deadline_{};
    std::string busy_title_, busy_detail_, err_title_, err_msg_, err_hint_;
    std::string failure_title_ = "Something went wrong";
    std::function<void()> on_error_ok_, on_error_back_;
    std::unique_ptr<Stream> stream_;
    std::atomic<bool> cancel_{false}, quit_{false}, after_cancel_{false}, rejected_{false};
    bool drew_transparent_ = false;
    int drew_idle_ = 0;  // seconds shown on the idle banner, 0 = none
    std::chrono::steady_clock::time_point last_stats_{}, last_refresh_{};
    std::string settings_path_;
    Settings settings_;
    int settings_focus_ = 0;
    static constexpr auto kMinHold = std::chrono::milliseconds(150);
    uint16_t pad_buttons_ = 0, pending_release_ = 0;
    std::chrono::steady_clock::time_point pressed_at_[16]{};
    bool menu_open_ = false;
    int menu_focus_ = 0;
};

}  // namespace

int main(int argc, char *argv[]) {
    app_setup();
    // Verbose logging: XS_DEBUG=1, or create conf/debug in the app folder.
    if (getenv("XS_DEBUG") || access("conf/debug", F_OK) == 0) log_debug_enabled() = true;
    LOGI("main", "xbStreamTV starting; APPID=%s HOME=%s", getenv("APPID") ? getenv("APPID") : "-",
         getenv("HOME") ? getenv("HOME") : "-");
    if (argc > 1) LOGI("main", "Launch params: %s", argv[1]);

    http::global_init();
    if (access("/etc/ssl/certs/ca-certificates.crt", R_OK) == 0) http::set_ca_bundle("/etc/ssl/certs/ca-certificates.crt");

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        LOGE("main", "SDL_Init: %s", SDL_GetError());
        return 1;
    }
    SDL_SetHint(SDL_HINT_WEBOS_ACCESS_POLICY_KEYS_BACK, "true");
    SDL_SetHint(SDL_HINT_WEBOS_ACCESS_POLICY_KEYS_EXIT, "true");

    SS4S_Config config = {};
    auto [video_module, audio_module] = pick_output_modules();
    config.videoDriver = video_module.c_str();
    config.audioDriver = audio_module.c_str();
    if (SS4S_Init(argc, argv, &config) != 0) {
        LOGE("main", "SS4S_Init failed");
        return 1;
    }
    SDL_Window *win = SDL_CreateWindow("xbStreamTV", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, 1920,
                                       1080, SDL_WINDOW_FULLSCREEN);
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    SDL_RenderSetLogicalSize(ren, 1920, 1080);
    {
        SDL_RendererInfo ri{};
        SDL_GetRendererInfo(ren, &ri);
        int ow = 0, oh = 0, ww = 0, wh = 0;
        SDL_GetRendererOutputSize(ren, &ow, &oh);
        SDL_GetWindowSize(win, &ww, &wh);
        LOGI("main", "Renderer %s, output %dx%d, window %dx%d", ri.name, ow, oh, ww, wh);
    }
    SS4S_PostInit(argc, argv);
    LOGI("main", "webOS output modules: video %s, audio %s", SS4S_GetVideoModuleName() ? SS4S_GetVideoModuleName() : "none",
         SS4S_GetAudioModuleName() ? SS4S_GetAudioModuleName() : "none");

    SS4S_Player *player = SS4S_PlayerOpen();
    int ret = 0;
    {
        Ss4sSink sink(player);
        std::string home = getenv("HOME") ? getenv("HOME") : ".";
        Auth auth(home + "/conf/tokens.json");
        ui::Ui ui(ren, {"/usr/share/fonts", home + "/fonts"});
        SDL_Texture *logo = nullptr;
        if (FILE *f = fopen("logo.png", "rb")) {
            std::string bytes;
            char buf[16384];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, f)) > 0) bytes.append(buf, n);
            fclose(f);
            logo = ui.load_image(bytes, false);
        }
        screens::set_logo(logo);
        App app(auth, sink, ui, home + "/conf/settings.json");
        app.load_home();
        auto t0 = std::chrono::steady_clock::now();
        while (app.tick(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count()))
            SDL_Delay(16);
        app.shutdown();
    }
    SS4S_PlayerClose(player);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SS4S_Quit();
    SDL_Quit();
    LOGI("main", "Exit %d", ret);
    return ret;
}
