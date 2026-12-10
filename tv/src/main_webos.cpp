// webOS (TV) app: fullscreen SDL window, Xbox stream decoded by the TV's hardware via SS4S/NDL.
// Launched by webOS as bin/xboxstream (appinfo "main") with launch-parameter JSON in argv[1].
// Tokens: $HOME/conf/tokens.json ($HOME is the app's directory, as Moonlight uses).
// Log: /tmp/xboxstream.log. Back/Exit on the remote ends the stream.
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <utility>
#include <string>
#include <thread>

#include <SDL2/SDL.h>

#include "audio_decoder.hpp"
#include "auth.hpp"
#include "http.hpp"
#include "log.hpp"
#include "ss4s.h"
#include "stream.hpp"

using namespace xs;

// From LG's libNDL_directmedia (webOS 4): bytes remaining in the direct-audio buffer.
extern "C" int NDL_DirectAudioCheckBufferSize(unsigned int *remain);

namespace {

void app_setup() {
    char exe[512];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        for (int i = 0; i < 2; i++)  // strip /bin/xboxstream
            if (char *slash = strrchr(exe, '/')) *slash = '\0';
        if (chdir(exe) != 0) perror("chdir");
    }
    if (getenv("APPID")) {
        if (!freopen("/tmp/xboxstream.log", "w", stderr)) perror("freopen");
        setvbuf(stderr, nullptr, _IOLBF, 0);
    }
    if (!getenv("EGL_PLATFORM")) setenv("EGL_PLATFORM", "wayland", 0);
    if (!getenv("XDG_RUNTIME_DIR")) setenv("XDG_RUNTIME_DIR", "/tmp/xdg", 0);
}

// Feeds H.264 access units to the hardware decoder. Opens the decoder on the first keyframe.
class Ss4sSink : public MediaSink {
public:
    explicit Ss4sSink(SS4S_Player *player) : player_(player) {
        // Target NDL buffer: conf/audio_target_ms (tunable on the TV without a rebuild),
        // else $XS_AUDIO_TARGET_MS, else the default.
        int target_ms = 40;
        if (const char *e = getenv("XS_AUDIO_TARGET_MS")) target_ms = atoi(e);
        if (FILE *f = fopen("conf/audio_target_ms", "r")) {
            if (fscanf(f, "%d", &target_ms) != 1) target_ms = 40;
            fclose(f);
        }
        audio_target_bytes_ = static_cast<unsigned>(target_ms) * AudioDecoder::kSampleRate / 1000 *
                              AudioDecoder::kChannels * sizeof(int16_t);
        LOGI("audio", "Target NDL audio buffer: %d ms", target_ms);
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
            info.appName = "Xbox Stream";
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
            if (NDL_DirectAudioCheckBufferSize(&buffered) == 0) {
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

    void close() {
        if (opened_) SS4S_PlayerVideoClose(player_);
        if (audio_opened_) SS4S_PlayerAudioClose(player_);
        opened_ = audio_opened_ = false;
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

int main(int argc, char *argv[]) {
    app_setup();
    LOGI("main", "Xbox Stream starting; APPID=%s HOME=%s", getenv("APPID") ? getenv("APPID") : "-",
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
    config.audioDriver = "ndl-webos4";
    config.videoDriver = "ndl-webos4";
    if (SS4S_Init(argc, argv, &config) != 0) {
        LOGE("main", "SS4S_Init failed");
        return 1;
    }
    SDL_Window *win = SDL_CreateWindow("Xbox Stream", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, 1920,
                                       1080, SDL_WINDOW_FULLSCREEN);
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    SS4S_PostInit(argc, argv);
    // Transparent window: the hardware video plane sits underneath the UI layer.
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 0);
    SDL_RenderClear(ren);
    SDL_RenderPresent(ren);

    SS4S_Player *player = SS4S_PlayerOpen();
    Ss4sSink sink(player);
    int ret = 0;
    {
        std::string home = getenv("HOME") ? getenv("HOME") : ".";
        Auth auth(home + "/conf/tokens.json");
        std::unique_ptr<Stream> stream;
        std::atomic<bool> connected{false};
        std::string error;

        // Connect on a worker thread so the window keeps handling events.
        std::thread connector([&] {
            try {
                if (!auth.has_refresh_token()) throw std::runtime_error("Not signed in (no conf/tokens.json yet)");
                stream = std::make_unique<Stream>(auth, sink);
                auto consoles = stream->list_consoles();
                if (consoles.empty()) throw std::runtime_error("No consoles found");
                LOGI("main", "Console: %s (%s) %s", consoles[0].name.c_str(), consoles[0].type.c_str(),
                     consoles[0].power_state.c_str());
                stream->start(consoles[0].server_id);
                connected = true;
            } catch (const std::exception &e) {
                error = e.what();
                LOGE("main", "%s", e.what());
                SDL_Event q = {};
                q.type = SDL_QUIT;
                SDL_PushEvent(&q);
            }
        });

        bool quit = false;
        auto last_stats = std::chrono::steady_clock::now();
        while (!quit) {
            SDL_Event e;
            while (SDL_PollEvent(&e)) {
                if (e.type == SDL_QUIT) quit = true;
                else if (e.type == SDL_KEYDOWN) {
                    LOGI("input", "Key %s (scancode %d)", SDL_GetKeyName(e.key.keysym.sym), e.key.keysym.scancode);
                    if (e.key.keysym.scancode == SDL_SCANCODE_AC_BACK || e.key.keysym.sym == SDLK_ESCAPE) quit = true;
                }
            }
            if (connected) {
                if (!stream->running()) {
                    LOGI("main", "Stream ended");
                    quit = true;
                }
                if (sink.take_keyframe_request()) stream->request_keyframe();
                if (sink.failed()) {
                    LOGE("main", "Decoder failed to open");
                    quit = true;
                }
                if (std::chrono::steady_clock::now() - last_stats > std::chrono::seconds(5)) {
                    const auto &s = stream->stats();
                    LOGI("stats", "received %llu frames (%llu key), decoded-fed %llu, feed errors %llu, audio %llu",
                         (unsigned long long) s.video_frames, (unsigned long long) s.keyframes,
                         (unsigned long long) sink.fed(), (unsigned long long) sink.errors(),
                         (unsigned long long) s.audio_packets);
                    LOGI("stats", "audio: %llu samples decoded, %llu concealed, %llu decode errors, %llu feed errors",
                         (unsigned long long) sink.audio().decoded(), (unsigned long long) sink.audio().concealed(),
                         (unsigned long long) sink.audio().errors(), (unsigned long long) sink.audio_feed_errors());
                    unsigned int ndl_remain = 0;
                    int ndl_rc = NDL_DirectAudioCheckBufferSize(&ndl_remain);
                    auto range = sink.take_buffer_range();
                    LOGI("stats", "audio buffer now %.0f ms (rc=%d), range %.0f-%.0f ms over last 5 s; "
                                  "feed rate %.1f samples/s; dropped %.0f ms in total",
                         ndl_remain / 192.0, ndl_rc, range.first == ~0u ? 0 : range.first / 192.0,
                         range.second / 192.0, sink.audio_feed_rate(), sink.audio_dropped() / 48.0);
                    if (auto r = stream->recovery_stats())
                        LOGI("stats", "rtp: %llu packets, %llu missing, %llu recovered (%llu rtx), %llu lost, "
                                      "%llu nacks, %llu keyframe requests",
                             (unsigned long long) r->packets, (unsigned long long) r->missing,
                             (unsigned long long) r->recovered, (unsigned long long) r->rtx,
                             (unsigned long long) r->lost, (unsigned long long) r->nacks,
                             (unsigned long long) r->plis);
                    last_stats = std::chrono::steady_clock::now();
                }
            }
            SDL_Delay(16);
        }
        if (connector.joinable()) connector.join();
        if (stream) stream->stop();
        sink.close();
        ret = error.empty() ? 0 : 1;
    }
    SS4S_PlayerClose(player);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SS4S_Quit();
    SDL_Quit();
    LOGI("main", "Exit %d", ret);
    return ret;
}
