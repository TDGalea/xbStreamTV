// webOS (TV) app: fullscreen SDL window, Xbox stream decoded by the TV's hardware via SS4S/NDL.
// Launched by webOS as bin/xboxstream (appinfo "main") with launch-parameter JSON in argv[1].
// Tokens: $HOME/conf/tokens.json ($HOME is the app's directory, as Moonlight uses).
// Log: /tmp/xboxstream.log. Screens: sign-in (if needed) -> connecting -> stream; errors offer a retry.
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <utility>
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

void log_stats(Stream &stream, Ss4sSink &sink) {
    const auto &s = stream.stats();
    LOGI("stats", "received %llu frames (%llu key), decoded-fed %llu, feed errors %llu, audio %llu",
         (unsigned long long) s.video_frames, (unsigned long long) s.keyframes, (unsigned long long) sink.fed(),
         (unsigned long long) sink.errors(), (unsigned long long) s.audio_packets);
    LOGI("stats", "audio: %llu samples decoded, %llu concealed, %llu decode errors, %llu feed errors",
         (unsigned long long) sink.audio().decoded(), (unsigned long long) sink.audio().concealed(),
         (unsigned long long) sink.audio().errors(), (unsigned long long) sink.audio_feed_errors());
    unsigned int ndl_remain = 0;
    int ndl_rc = NDL_DirectAudioCheckBufferSize(&ndl_remain);
    auto range = sink.take_buffer_range();
    LOGI("stats", "audio buffer now %.0f ms (rc=%d), range %.0f-%.0f ms over last 5 s; "
                  "feed rate %.1f samples/s; dropped %.0f ms in total",
         ndl_remain / 192.0, ndl_rc, range.first == ~0u ? 0 : range.first / 192.0, range.second / 192.0,
         sink.audio_feed_rate(), sink.audio_dropped() / 48.0);
    if (auto r = stream.recovery_stats())
        LOGI("stats", "rtp: %llu packets, %llu missing, %llu recovered (%llu rtx), %llu lost, %llu nacks, "
                      "%llu keyframe requests",
             (unsigned long long) r->packets, (unsigned long long) r->missing, (unsigned long long) r->recovered,
             (unsigned long long) r->rtx, (unsigned long long) r->lost, (unsigned long long) r->nacks,
             (unsigned long long) r->plis);
}

enum class Key { None, Ok, Back, Exit, Other };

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
        default:
            break;
    }
    if (k.keysym.sym == SDLK_ESCAPE) return Key::Back;
    return Key::Other;
}

// Screens and the worker thread that does the slow parts (sign-in, finding the console, starting
// the session). The main thread owns SDL: it draws the current screen and handles the remote.
class App {
public:
    App(Auth &auth, Ss4sSink &sink, ui::Ui &ui) : auth_(auth), sink_(sink), ui_(ui) {}
    ~App() { finish_worker(); }

    enum class Screen { SignIn, Connecting, Streaming, Error };

    void start() {
        finish_worker();
        stop_stream();  // a failed attempt may have left a session open
        {
            std::lock_guard<std::mutex> lock(m_);
            cancel_ = false;
            screen_ = auth_.has_refresh_token() ? Screen::Connecting : Screen::SignIn;
            signin_ = {};
            busy_title_ = "Connecting to your Xbox";
            busy_detail_ = "";
        }
        worker_ = std::thread([this] { flow(); });
    }

    // One pass of the main loop: input, stream housekeeping, drawing. False when the app should exit.
    bool tick(double t) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) return false;
            if (e.type != SDL_KEYDOWN || e.key.repeat) continue;
            LOGI("input", "Key scancode %d", e.key.keysym.scancode);
            if (!on_key(classify(e.key))) return false;
        }
        if (quit_) return false;

        Screen screen = current();
        if (screen == Screen::Streaming) {
            if (!stream_->running()) {
                auto why = stream_->end_reason();
                LOGI("main", "Stream ended (%d)", static_cast<int>(why));
                stop_stream();
                show_error("The stream ended",
                           why == Stream::EndReason::ConsoleDisconnected
                               ? "Your Xbox ended the stream. This happens after a while with no controller input."
                               : "The connection to your Xbox was lost.",
                           "OK  Reconnect          BACK  Exit");
            } else {
                if (sink_.take_keyframe_request()) stream_->request_keyframe();
                if (sink_.failed()) {
                    stop_stream();
                    show_error("Couldn\xE2\x80\x99t start the video", "The TV\xE2\x80\x99s video decoder failed to open.",
                               "OK  Try again          BACK  Exit");
                }
                if (std::chrono::steady_clock::now() - last_stats_ > std::chrono::seconds(5)) {
                    log_stats(*stream_, sink_);
                    last_stats_ = std::chrono::steady_clock::now();
                }
            }
        }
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

    // False to exit the app.
    bool on_key(Key k) {
        switch (current()) {
            case Screen::SignIn:
                return k != Key::Back && k != Key::Exit;
            case Screen::Connecting:
                if (k == Key::Back || k == Key::Exit) {
                    // Cancel the connection attempt; the worker unwinds and the app exits.
                    std::lock_guard<std::mutex> lock(m_);
                    cancel_ = true;
                    if (stream_) stream_->cancel();
                    busy_title_ = "Cancelling\xE2\x80\xA6";
                    busy_detail_ = "";
                    quit_after_worker_ = true;
                }
                return true;
            case Screen::Streaming:
                // Remote-as-gamepad and the in-stream menu come later: Back/Exit still end the stream.
                return k != Key::Back && k != Key::Exit;
            case Screen::Error:
                if (k == Key::Ok) start();
                return k != Key::Back && k != Key::Exit;
        }
        return true;
    }

    void draw(Screen screen, double t) {
        if (screen == Screen::Streaming) {
            // Transparent: the hardware video plane is underneath. Only needs drawing once.
            if (!drew_transparent_) {
                ui_.clear({0, 0, 0, 0});
                SDL_RenderPresent(ui_.renderer());
                drew_transparent_ = true;
            }
            return;
        }
        drew_transparent_ = false;
        std::unique_lock<std::mutex> lock(m_);
        switch (screen) {
            case Screen::SignIn: {
                screens::SignIn s = signin_;
                s.seconds_left = std::max(0.0, std::chrono::duration<double>(code_deadline_ -
                                                                              std::chrono::steady_clock::now())
                                                   .count());
                lock.unlock();
                screens::sign_in(ui_, s, t);
                break;
            }
            case Screen::Connecting: {
                std::string title = busy_title_, detail = busy_detail_;
                lock.unlock();
                screens::busy(ui_, title, detail, t);
                break;
            }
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

    void show_error(const std::string &title, const std::string &msg, const std::string &hint) {
        std::lock_guard<std::mutex> lock(m_);
        err_title_ = title;
        err_msg_ = msg;
        err_hint_ = hint;
        screen_ = Screen::Error;
    }

    void set_busy(const std::string &title, const std::string &detail) {
        std::lock_guard<std::mutex> lock(m_);
        busy_title_ = title;
        busy_detail_ = detail;
        screen_ = Screen::Connecting;
    }

    // Worker thread: sign in if needed, then find the console and start the stream.
    void flow() {
        try {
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
            set_busy("Connecting to your Xbox", "Finding your console");
            auto stream = std::make_unique<Stream>(auth_, sink_);
            Stream *sp = stream.get();
            {
                std::lock_guard<std::mutex> lock(m_);
                if (cancel_) throw Stream::Cancelled();
                stream_ = std::move(stream);
            }
            auto consoles = sp->list_consoles();
            if (consoles.empty()) throw std::runtime_error("No consoles found on this account.");
            const auto &c = consoles[0];
            LOGI("main", "Console: %s (%s) %s", c.name.c_str(), c.type.c_str(), c.power_state.c_str());
            set_busy("Connecting to " + c.name, "Starting the stream");
            sp->start(c.server_id);
            last_stats_ = std::chrono::steady_clock::now();
            std::lock_guard<std::mutex> lock(m_);
            if (cancel_) throw Stream::Cancelled();
            screen_ = Screen::Streaming;
        } catch (const Auth::Cancelled &) {
            LOGI("main", "Sign-in cancelled");
        } catch (const Stream::Cancelled &) {
            LOGI("main", "Connection cancelled");
        } catch (const std::exception &e) {
            LOGE("main", "%s", e.what());
            bool signed_in = auth_.has_refresh_token();
            show_error(signed_in ? "Couldn\xE2\x80\x99t connect" : "Couldn\xE2\x80\x99t sign in", e.what(),
                       "OK  Try again          BACK  Exit");
        }
        if (quit_after_worker_) quit_ = true;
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
        s->stop();
        sink_.close();
    }

    Auth &auth_;
    Ss4sSink &sink_;
    ui::Ui &ui_;
    std::thread worker_;
    std::mutex m_;
    Screen screen_ = Screen::Connecting;
    screens::SignIn signin_;
    std::chrono::steady_clock::time_point code_deadline_{};
    std::string busy_title_, busy_detail_, err_title_, err_msg_, err_hint_;
    std::unique_ptr<Stream> stream_;
    std::atomic<bool> cancel_{false}, quit_{false}, quit_after_worker_{false};
    bool drew_transparent_ = false;
    std::chrono::steady_clock::time_point last_stats_{};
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
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    SDL_RenderSetLogicalSize(ren, 1920, 1080);
    SS4S_PostInit(argc, argv);

    SS4S_Player *player = SS4S_PlayerOpen();
    int ret = 0;
    {
        Ss4sSink sink(player);
        std::string home = getenv("HOME") ? getenv("HOME") : ".";
        Auth auth(home + "/conf/tokens.json");
        ui::Ui ui(ren, {"/usr/share/fonts", home + "/fonts"});
        App app(auth, sink, ui);
        app.start();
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
