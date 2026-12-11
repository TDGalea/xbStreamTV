/*
 * decode_test: open a fullscreen SDL window (so webOS treats us as the foreground app),
 * then play an Annex B H.264 file through SS4S's ndl-webos4 module (hardware decode).
 *
 * Usage: decode_test <file.h264> [width height fps] [loops]
 * This is the video path the streaming client will use: SDL window + SS4S video feed.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <SDL2/SDL.h>

#include "ss4s.h"

#define LOG(...) do { fprintf(stderr, "[decode_test] " __VA_ARGS__); fputc('\n', stderr); } while (0)

typedef struct {
    const char *path;
    int width, height, fps, loops;
    SS4S_Player *player;
    volatile int quit;
    int frames, errors;
} ctx_t;

/* Return the offset of the next 00 00 01 start code at or after `from`, or `len`. */
static size_t next_start(const unsigned char *b, size_t len, size_t from) {
    for (size_t i = from; i + 3 <= len; i++) {
        if (b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 1) return i;
    }
    return len;
}

/* Feed one access unit per call: SPS/PPS/SEI are prepended to the following slice. */
static int feed_file(ctx_t *ctx, const unsigned char *buf, size_t len) {
    size_t pos = next_start(buf, len, 0), au_start = pos;
    Uint32 frame_ms = 1000 / (ctx->fps > 0 ? ctx->fps : 30);
    Uint32 next_tick = SDL_GetTicks();
    while (pos < len && !ctx->quit) {
        size_t nal = pos + 3;
        size_t end = next_start(buf, len, nal);
        /* Include a 4-byte start code's leading zero with the previous unit. */
        size_t unit_end = (end < len && end > 0 && buf[end - 1] == 0) ? end - 1 : end;
        int type = buf[nal] & 0x1f;
        if (type == 1 || type == 5) { /* coded slice: end of access unit */
            SS4S_VideoFeedFlags flags = SS4S_VIDEO_FEED_DATA_FRAME_START | SS4S_VIDEO_FEED_DATA_FRAME_END;
            if (type == 5) flags |= SS4S_VIDEO_FEED_DATA_KEYFRAME;
            SS4S_VideoFeedResult r = SS4S_PlayerVideoFeed(ctx->player, buf + au_start, unit_end - au_start, flags);
            if (r == SS4S_VIDEO_FEED_OK) ctx->frames++;
            else if (ctx->errors++ < 5) LOG("feed result %d at frame %d", r, ctx->frames);
            au_start = unit_end;
            next_tick += frame_ms;
            Sint32 wait = (Sint32) (next_tick - SDL_GetTicks());
            if (wait > 0) SDL_Delay(wait);
        }
        pos = end;
    }
    return 0;
}

static int video_thread(void *arg) {
    ctx_t *ctx = arg;
    FILE *f = fopen(ctx->path, "rb");
    if (!f) { LOG("open %s: %s", ctx->path, strerror(errno)); goto out; }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *buf = malloc(len);
    if (!buf || fread(buf, 1, len, f) != (size_t) len) { LOG("read failed"); fclose(f); free(buf); goto out; }
    fclose(f);

    SS4S_VideoInfo info = {.codec = SS4S_VIDEO_H264, .width = ctx->width, .height = ctx->height,
                           .frameRateNumerator = ctx->fps, .frameRateDenominator = 1};
    SS4S_VideoOpenResult o = SS4S_PlayerVideoOpen(ctx->player, &info);
    LOG("video open %dx%d@%d -> %d", ctx->width, ctx->height, ctx->fps, o);
    if (o == SS4S_VIDEO_OPEN_OK) {
        Uint32 t0 = SDL_GetTicks();
        for (int i = 0; i < ctx->loops && !ctx->quit; i++) feed_file(ctx, buf, len);
        Uint32 dt = SDL_GetTicks() - t0;
        LOG("fed %d frames in %u ms (%.1f fps), %d errors", ctx->frames, dt,
            ctx->frames * 1000.0 / (dt ? dt : 1), ctx->errors);
        SS4S_PlayerVideoClose(ctx->player);
    }
    free(buf);
out:
    ctx->quit = 1;
    SDL_Event q = {.type = SDL_QUIT};
    SDL_PushEvent(&q);
    return 0;
}

/* webOS runs the appinfo.json "main" binary directly (Luna bus permissions are tied to that
 * executable, so no wrapper script), passing launch parameters as JSON in argv[1]. So: work from
 * the app directory, log to a file, and fall back to defaults when argv[1] isn't a file path. */
static void app_setup(const char *argv0) {
    char exe[512];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        char *slash = strrchr(exe, '/');                  /* .../bin/decode_test */
        if (slash) { *slash = '\0'; slash = strrchr(exe, '/'); }
        if (slash) { *slash = '\0'; if (chdir(exe) != 0) perror("chdir"); }
    }
    if (getenv("APPID")) {                                /* launched as an app: log to a file */
        freopen("/tmp/xbstreamtv.log", "w", stderr);
        setvbuf(stderr, NULL, _IOLBF, 0);
        LOG("APPID=%s exe=%s", getenv("APPID"), argv0);
    }
}

int main(int argc, char *argv[]) {
    app_setup(argv[0]);
    ctx_t ctx = {.path = "media/test1080p60.h264", .width = 1920, .height = 1080, .fps = 60, .loops = 2};
    if (argc >= 2 && argv[1][0] != '{') ctx.path = argv[1];
    else if (argc >= 2) LOG("launch params: %s", argv[1]);
    if (argc >= 5) { ctx.width = atoi(argv[2]); ctx.height = atoi(argv[3]); ctx.fps = atoi(argv[4]); }
    if (argc >= 6) ctx.loops = atoi(argv[5]);

    if (!getenv("EGL_PLATFORM")) setenv("EGL_PLATFORM", "wayland", 0);
    if (!getenv("XDG_RUNTIME_DIR")) setenv("XDG_RUNTIME_DIR", "/tmp/xdg", 0);

    if (SDL_Init(SDL_INIT_VIDEO) != 0) { LOG("SDL_Init: %s", SDL_GetError()); return 1; }
    SS4S_Config config = {.audioDriver = "ndl-webos4", .videoDriver = "ndl-webos4"};
    if (SS4S_Init(argc, argv, &config) != 0) { LOG("SS4S_Init failed"); return 1; }
    LOG("modules: video=%s audio=%s", SS4S_GetVideoModuleName() ? SS4S_GetVideoModuleName() : "(none)",
        SS4S_GetAudioModuleName() ? SS4S_GetAudioModuleName() : "(none)");

    SDL_Window *win = SDL_CreateWindow("Xbox Stream", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                                       1920, 1080, SDL_WINDOW_FULLSCREEN);
    if (!win) { LOG("SDL_CreateWindow: %s", SDL_GetError()); return 1; }
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    SS4S_PostInit(argc, argv);

    /* Transparent window: the hardware video plane sits underneath the UI layer. */
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 0);
    SDL_RenderClear(ren);
    SDL_RenderPresent(ren);

    ctx.player = SS4S_PlayerOpen();
    if (!ctx.player) { LOG("SS4S_PlayerOpen failed"); return 1; }
    SDL_Thread *vt = SDL_CreateThread(video_thread, "video", &ctx);

    while (!ctx.quit) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) ctx.quit = 1;
            else if (e.type == SDL_KEYDOWN) LOG("key %s", SDL_GetKeyName(e.key.keysym.sym));
        }
        SDL_Delay(16);
    }
    SDL_WaitThread(vt, NULL);
    SS4S_PlayerClose(ctx.player);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SS4S_Quit();
    SDL_Quit();
    LOG("done");
    return 0;
}
