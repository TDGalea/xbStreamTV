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
    SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, 1920, 1080, 32, SDL_PIXELFORMAT_ARGB8888);
    SDL_Renderer *ren = SDL_CreateSoftwareRenderer(surf);
    ui::Ui ui(ren, {argv[1], "/usr/share/fonts/truetype/dejavu"});

    std::vector<std::pair<std::string, std::function<void()>>> shots = {
        {"signin", [&] { screens::sign_in(ui, {"https://www.microsoft.com/link", "ABCD1234", 872, ""}, 0.3); }},
        {"signin-wait", [&] { screens::sign_in(ui, {"", "", 0, ""}, 0.3); }},
        {"connecting", [&] { screens::busy(ui, "Connecting to your Xbox", "Starting the stream", 0.5); }},
        {"error", [&] {
             screens::error(ui, "Couldn\xE2\x80\x99t connect",
                            "xHome session failed: HTTP 503 {\"code\":\"ServiceUnavailable\",\"message\":\"The console "
                            "did not respond in time. Make sure it is on and connected to the internet.\"}",
                            "OK  Try again      BACK  Exit");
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
