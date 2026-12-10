// Desktop (VM) front end for protocol testing: writes the H.264 stream to a file.
//   xboxstream login                      device-code sign-in
//   xboxstream consoles                   list consoles
//   xboxstream stream [-s secs] [-o out.h264] [-c serverId] [-v]
// Tokens: $XS_TOKENS or ~/.config/tv-xbox/tokens.json (same format as poc/xbox_auth.py).
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <thread>

#include "auth.hpp"
#include "http.hpp"
#include "log.hpp"
#include "stream.hpp"

using namespace xs;

namespace {

volatile std::sig_atomic_t g_quit = 0;

class FileSink : public MediaSink {
public:
    explicit FileSink(const std::string &path) : out_(path, std::ios::binary) {}
    void video_frame(const std::byte *data, size_t size, bool keyframe, uint32_t) override {
        if (!started_ && !keyframe) return;  // start the file on a keyframe so it decodes cleanly
        started_ = true;
        out_.write(reinterpret_cast<const char *>(data), static_cast<std::streamsize>(size));
    }
    void audio_packet(const std::byte *, size_t, uint32_t) override {}

private:
    std::ofstream out_;
    bool started_ = false;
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
            auth.login([](const std::string &uri, const std::string &code) {
                LOGI("auth", ">>> Go to %s and enter code: %s", uri.c_str(), code.c_str());
            });
            if (cmd == "login") return 0;
        }

        std::unique_ptr<FileSink> file;  // only created for `stream`, so other commands leave no file
        struct NullSink : MediaSink {
            void video_frame(const std::byte *, size_t, bool, uint32_t) override {}
            void audio_packet(const std::byte *, size_t, uint32_t) override {}
        } null_sink;
        if (cmd == "stream") file = std::make_unique<FileSink>(out);
        MediaSink &sink = file ? static_cast<MediaSink &>(*file) : null_sink;
        Stream stream(auth, sink);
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
