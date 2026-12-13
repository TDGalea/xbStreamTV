// Desktop tool: renders each screen with SDL's software renderer and saves BMPs, so layouts can
// be checked without the TV.  Usage: ui_preview <font dir> <output dir>
#include <SDL2/SDL.h>

#include <cstdio>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "screens.hpp"

using namespace xs;

int main(int argc, char *argv[]) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s <font dir> <output dir>\n", argv[0]);
        return 2;
    }
    // XS_PREVIEW_720=1 draws as on webOS 4 TVs: a 1280x720 surface behind a 1920x1080 logical size.
    bool small = getenv("XS_PREVIEW_720") != nullptr;
    SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, small ? 1280 : 1920, small ? 720 : 1080, 32,
                                                       SDL_PIXELFORMAT_ARGB8888);
    SDL_Renderer *ren = SDL_CreateSoftwareRenderer(surf);
    SDL_RenderSetLogicalSize(ren, 1920, 1080);
    ui::Ui ui(ren, {argv[1], "/usr/share/fonts/truetype/dejavu"});

    // Placeholder gamerpic: a generated gradient JPEG-free PNG isn't needed; use a file if given.
    SDL_Texture *avatar = nullptr;
    if (argc > 3) {
        FILE *f = fopen(argv[3], "rb");
        std::string bytes;
        char buf[65536];
        size_t n;
        while (f && (n = fread(buf, 1, sizeof buf, f)) > 0) bytes.append(buf, n);
        if (f) fclose(f);
        avatar = ui.load_image(bytes, true);
    }
    screens::Home home{"Player#1234", "Alex Example", "alex@example.com", avatar,
                       {{"Living Room", "XboxSeriesX", "On"}, {"Bedroom", "XboxOneS", "ConnectedStandby"}, {"Example", "XboxSeriesX", "Off"}}};
    if (argc > 4) {
        FILE *f = fopen(argv[4], "rb");
        std::string bytes;
        char buf[65536];
        size_t n;
        while (f && (n = fread(buf, 1, sizeof buf, f)) > 0) bytes.append(buf, n);
        if (f) fclose(f);
        screens::set_logo(ui.load_image(bytes, false));
    }
    std::vector<std::pair<std::string, std::function<void()>>> shots = {
        {"home", [&] { screens::home(ui, home); }},
        {"home-signout", [&] { auto h = home; h.focus = 0; screens::home(ui, h); }},
        {"home-confirm", [&] { auto h = home; h.focus = 0; h.confirm_sign_out = true; screens::home(ui, h); }},
        {"home-empty", [&] { auto h = home; h.consoles.clear(); h.avatar = nullptr; screens::home(ui, h); }},
        {"settings", [&] {
             screens::settings(ui, {{"Maximum bitrate", "Auto", "Lower it if the picture stutters or breaks up on WiFi. Auto is about 13 Mbit/s."},
                                    {"Audio buffer", "40 ms", "Raise it if you hear crackles; lower means less audio delay."}}, 0);
         }},
        {"signin", [&] { screens::sign_in(ui, {"https://www.microsoft.com/link", "ABCD1234", 872, ""}, 0.3); }},
        {"signin-wait", [&] { screens::sign_in(ui, {"", "", 0, ""}, 0.3); }},
        {"connecting", [&] { screens::busy(ui, "Connecting to your Xbox", "Starting the stream", 0.5); }},
        {"error", [&] {
             screens::error(ui, "Couldn\xE2\x80\x99t connect",
                            "xHome session failed: HTTP 503 {\"code\":\"ServiceUnavailable\",\"message\":\"The console "
                            "did not respond in time. Make sure it is on and connected to the internet.\"}",
                            "OK  Try again      BACK  Exit");
         }},
        {"idle", [&] { screens::idle_warning(ui, 117); }},
        {"ended", [&] {
             screens::error(ui, "The stream ended",
                            "Your Xbox ended the stream.\n\nReason given: another device started streaming from "
                            "this Xbox. (KickByNewSession)",
                            "OK  Reconnect          BACK  Back");
         }},
    };
    for (auto &[name, draw] : shots) {
        draw();
        SDL_RenderPresent(ren);
        std::string path = std::string(argv[2]) + "/" + name + ".bmp";
        SDL_SaveBMP(surf, path.c_str());
        printf("%s\n", path.c_str());
    }
    return 0;
}
