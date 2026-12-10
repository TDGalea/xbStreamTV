# webos-xbox-stream

An Xbox local (home) streaming client for LG webOS TVs, in the spirit of
[Greenlight](https://github.com/unknownskl/greenlight) and
[Moonlight for webOS](https://github.com/mariotaku/moonlight-tv).

Target: rooted webOS TVs (developed against webOS 4.10 "Lite", ARMv7). The client is
video/audio only plus TV-remote-as-gamepad; controllers paired directly to the Xbox keep
working during a stream.

## Status

- [x] **Proof of concept (Python, desktop Linux)** — `poc/`
  - `xbox_auth.py`: Microsoft device-code sign-in (microsoft.com/link) → Xbox Live → xHome
    streaming token → list consoles. Standard library only.
  - `xbox_stream.py`: starts a home session, connects over WebRTC (aiortc), completes the
    console handshake and receives 1080p60 H.264 + Opus audio, saving sample frames.
- [x] **TV video path** — `tv/src/decode_test.c` runs as an installed webOS app, opens a
  fullscreen SDL window and plays 1080p60 H.264 through the hardware decoder (SS4S `ndl-webos4`).
- [ ] Native client for the TV (C++, libdatachannel + SS4S hardware decoding)
- [ ] webOS app packaging (sign-in screen, console picker, remote → gamepad mapping)

## Running the proof of concept

```sh
cd poc
python3 -m venv .venv && .venv/bin/pip install aiortc pillow
python3 xbox_auth.py login              # enter the code at microsoft.com/link
.venv/bin/python xbox_stream.py --seconds 30
```

Tokens are stored in `~/.config/tv-xbox/tokens.json` (mode 0600). Captured frames and logs
show the Xbox UI, including the signed-in account, and are git-ignored.

## Building for the TV

```sh
tools/fetch-deps.sh                     # libdatachannel, SS4S, webOS SDL2 into third_party/
TC=~/toolchains/arm-webos-linux-gnueabi_sdk-buildroot
cmake -S tv -B build/tv-webos -G Ninja -DCMAKE_TOOLCHAIN_FILE=$TC/share/buildroot/toolchainfile.cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build/tv-webos --target decode_test
tools/stage-app.sh 0.0.6 decode_test build/media/test1080p60.h264   # -> build/stage
tools/make-ipk.sh build/stage build                                 # -> build/*.ipk
tools/tv-install.sh build/com.tdgalea.xboxstream_0.0.6_arm.ipk      # needs `ssh tv`
```

webOS notes learned the hard way:
- The app's `main` must be the binary itself: Luna bus permissions are tied to that executable,
  and NDL video won't open without them (a wrapper script leaves the real binary with none).
- The app needs a window (SDL, Wayland) to count as the foreground app for NDL.
- `appinfod` unpacks .ipk files with BusyBox `ar`, which rejects GNU `ar` output; `make-ipk.sh`
  writes the archive itself.

## Credits

The streaming protocol details come from unknownskl's open-source
[Greenlight](https://github.com/unknownskl/greenlight),
[xbox-xcloud-player](https://github.com/unknownskl/xbox-xcloud-player) and
[xal-node](https://github.com/unknownskl/xal-node). The proof of concept currently uses
xal-node's public OAuth client ID.

This project is not affiliated with or endorsed by Microsoft or LG.
