// Desktop (VM) front end for protocol testing: writes the H.264 stream to a file.
//   xbstreamtv login                      device-code sign-in
//   xbstreamtv consoles                   list consoles
//   xbstreamtv stream [-s secs] [-o out.h264] [-c serverId] [-v]
// Tokens: $XS_TOKENS or ~/.config/tv-xbox/tokens.json (same format as poc/xbox_auth.py).
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <thread>

#include "audio_decoder.hpp"
#include "auth.hpp"
#include "http.hpp"
#include "log.hpp"
#include "stream.hpp"

using namespace xs;

namespace {

volatile std::sig_atomic_t g_quit = 0;

class FileSink : public MediaSink {
public:
    // Video as raw Annex B H.264; audio decoded to 48 kHz stereo 16-bit WAV.
    FileSink(const std::string &video_path, const std::string &wav_path)
        : out_(video_path, std::ios::binary), wav_(wav_path, std::ios::binary) {
        write_wav_header(0);
    }
    ~FileSink() override { write_wav_header(pcm_bytes_); }

    void video_frame(const std::byte *data, size_t size, bool keyframe, uint32_t) override {
        if (!started_ && !keyframe) return;  // start the file on a keyframe so it decodes cleanly
        started_ = true;
        out_.write(reinterpret_cast<const char *>(data), static_cast<std::streamsize>(size));
    }
    void audio_packet(const std::byte *data, size_t size, uint32_t rtp_ts) override {
        audio_.decode(data, size, rtp_ts, [this](const int16_t *pcm, int samples) {
            size_t bytes = static_cast<size_t>(samples) * AudioDecoder::kChannels * 2;
            wav_.write(reinterpret_cast<const char *>(pcm), static_cast<std::streamsize>(bytes));
            pcm_bytes_ += bytes;
        });
    }
    const AudioDecoder &audio() const { return audio_; }

private:
    void write_wav_header(uint32_t data_bytes) {
        auto put32 = [this](uint32_t v) { wav_.write(reinterpret_cast<const char *>(&v), 4); };
        auto put16 = [this](uint16_t v) { wav_.write(reinterpret_cast<const char *>(&v), 2); };
        wav_.seekp(0);
        wav_.write("RIFF", 4); put32(36 + data_bytes); wav_.write("WAVEfmt ", 8);
        put32(16); put16(1); put16(AudioDecoder::kChannels); put32(AudioDecoder::kSampleRate);
        put32(AudioDecoder::kSampleRate * AudioDecoder::kChannels * 2); put16(AudioDecoder::kChannels * 2); put16(16);
        wav_.write("data", 4); put32(data_bytes);
        wav_.seekp(0, std::ios::end);
    }

    std::ofstream out_, wav_;
    bool started_ = false;
    AudioDecoder audio_;
    uint32_t pcm_bytes_ = 0;
};

std::string token_path() {
    if (const char *p = getenv("XS_TOKENS")) return p;
    return std::string(getenv("HOME") ? getenv("HOME") : ".") + "/.config/tv-xbox/tokens.json";
}

}  // namespace

int main(int argc, char *argv[]) {
    std::string cmd = argc > 1 ? argv[1] : "consoles";
    int seconds = 20;
    std::string out = "stream.h264", console;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-s") && i + 1 < argc) seconds = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(argv[i], "-c") && i + 1 < argc) console = argv[++i];
        else if (!strcmp(argv[i], "-v")) log_debug_enabled() = true;
    }
    signal(SIGINT, [](int) { g_quit = 1; });
    http::global_init();
    if (log_debug_enabled()) rtc::InitLogger(rtc::LogLevel::Info);

    try {
        Auth auth(token_path());
        if (cmd == "login" || !auth.has_refresh_token()) {
            auth.login([](const std::string &uri, const std::string &code, int) {
                LOGI("auth", ">>> Go to %s and enter code: %s", uri.c_str(), code.c_str());
            });
            if (cmd == "login") return 0;
        }

        if (cmd == "transfer") {  // checks the console transfer token can be obtained (prints no token)
            std::string t = auth.transfer_token();
            printf("transfer token: %s (%zu chars)\n", t.empty() ? "EMPTY" : "ok", t.size());
            return t.empty() ? 1 : 0;
        }
        if (cmd == "profile") {
            // Masked: shows which fields came back without printing personal details.
            auto mask = [](const std::string &v) {
                return v.empty() ? std::string("(empty)") : v.substr(0, 2) + "*** (" + std::to_string(v.size()) + " chars)";
            };
            Profile p = auth.profile();
            printf("gamertag:     %s\ndisplay name: %s\nreal name:    %s\nemail:        %s\npicture:      %s\n",
                   mask(p.gamertag).c_str(), mask(p.display_name).c_str(), mask(p.real_name).c_str(),
                   mask(p.email).c_str(), p.picture_url.substr(0, p.picture_url.find('?')).c_str());
            auto img = http::get(p.picture_url + "&w=208&h=208&format=png");
            printf("picture fetch: HTTP %ld, %zu bytes, starts %02x %02x %02x %02x\n", img.status, img.body.size(),
                   img.body.size() > 3 ? (unsigned char) img.body[0] : 0, img.body.size() > 3 ? (unsigned char) img.body[1] : 0,
                   img.body.size() > 3 ? (unsigned char) img.body[2] : 0, img.body.size() > 3 ? (unsigned char) img.body[3] : 0);
            return 0;
        }

        std::unique_ptr<FileSink> file;  // only created for `stream`, so other commands leave no file
        struct NullSink : MediaSink {
            void video_frame(const std::byte *, size_t, bool, uint32_t) override {}
            void audio_packet(const std::byte *, size_t, uint32_t) override {}
        } null_sink;
        if (cmd == "stream") file = std::make_unique<FileSink>(out, out.substr(0, out.rfind('.')) + ".wav");
        MediaSink &sink = file ? static_cast<MediaSink &>(*file) : null_sink;
        StreamOptions opts;  // test switches: XS_OSNAME, XS_MAX_KBPS
        if (const char *v = getenv("XS_OSNAME")) opts.os_name = v;
        if (const char *v = getenv("XS_RES")) sscanf(v, "%dx%d", &opts.width, &opts.height);
        if (const char *v = getenv("XS_MAX_KBPS")) opts.max_kbps = static_cast<unsigned>(atoi(v));
        Stream stream(auth, sink, opts);
        auto consoles = stream.list_consoles();
        for (const auto &c : consoles)
            LOGI("main", "Console: %s (%s) %s %s", c.name.c_str(), c.type.c_str(), c.server_id.c_str(),
                 c.power_state.c_str());
        if (cmd == "consoles") return 0;
        if (cmd != "stream") {
            fprintf(stderr, "Unknown command: %s\n", cmd.c_str());
            return 2;
        }
        if (console.empty()) {
            if (consoles.empty()) throw std::runtime_error("No consoles found");
            console = consoles[0].server_id;
        }

        stream.start(console);
        auto t0 = std::chrono::steady_clock::now();
        while (!g_quit && stream.running() &&
               std::chrono::steady_clock::now() - t0 < std::chrono::seconds(seconds)) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
        double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        const auto &s = stream.stats();
        LOGI("main", "RESULT: %llu video frames (%llu keyframes, %.1f MB) in %.1fs = %.1f fps, %.1f Mbit/s; "
                     "%llu audio packets",
             (unsigned long long) s.video_frames, (unsigned long long) s.keyframes, s.video_bytes / 1e6, dt,
             s.video_frames / dt, s.video_bytes * 8 / dt / 1e6, (unsigned long long) s.audio_packets);
        LOGI("main", "audio: %llu samples decoded, %llu concealed, %llu errors",
             (unsigned long long) file->audio().decoded(), (unsigned long long) file->audio().concealed(),
             (unsigned long long) file->audio().errors());
        if (auto r = stream.recovery_stats())
            LOGI("main", "rtp: %llu packets, %llu missing, %llu recovered (%llu rtx), %llu lost, %llu nacks, %llu plis",
                 (unsigned long long) r->packets, (unsigned long long) r->missing, (unsigned long long) r->recovered,
                 (unsigned long long) r->rtx, (unsigned long long) r->lost, (unsigned long long) r->nacks,
                 (unsigned long long) r->plis);
        stream.stop();
    } catch (const std::exception &e) {
        LOGE("main", "%s", e.what());
        return 1;
    }
    return 0;
}
