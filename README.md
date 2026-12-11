# xbStreamTV

An Xbox local (home) streaming client for LG webOS TVs, in the spirit of
[Greenlight](https://github.com/unknownskl/greenlight) and
[Moonlight for webOS](https://github.com/mariotaku/moonlight-tv).

Target: rooted / devmode webOS TVs (developed against webOS 4.10 "Lite", ARMv7). The client is
video/audio only plus TV-remote-as-gamepad; controllers paired directly to the Xbox keep
working during a stream.

## Installing

**Requirements**

- An LG webOS TV that is rooted or in Developer Mode. Only webOS 4.10 has been tested so far;
  other versions should work (webOS 5+ uses a different video output module) but are unconfirmed.
- An Xbox One or Series X|S on the same network, with **Remote features** enabled
  (Settings → Devices & connections → Remote features).
- A Microsoft account signed in on that Xbox.

**Steps**

1. Download the `.ipk` from the [latest release](https://github.com/TDGalea/xbStreamTV/releases/latest).
2. Install it with [webOS Dev Manager](https://github.com/webosbrew/dev-manager-desktop), or with
   `ares-install com.tdgalea.xbstreamtv_<version>_arm.ipk` from the webOS CLI.
3. Open xbStreamTV and sign in by scanning the QR code (or entering the code at microsoft.com/link).

If something goes wrong, the app's log is at `/tmp/xbstreamtv.log` on the TV. Creating an empty
file `conf/debug` in the app's folder turns on verbose logging. Please attach the log to bug reports.

## Using the TV app

Sign in once with the code or QR code shown (microsoft.com/link). The start screen shows the
account and consoles (refreshed every 10 s); pick a console with OK to stream.

While streaming the remote is a second controller:

| Remote | Controller |
|---|---|
| D-pad | D-pad |
| OK / Green | A |
| Back / Red | B |
| Blue / Yellow | X / Y |
| 0 | Xbox button (the remote's Guide key never reaches apps) |
| CH+ / CH− | Menu / View |
| Exit | In-app menu: Resume, Disconnect, Quit app |

Settings (start screen → Settings): maximum bitrate (Auto ≈ 13 Mbit/s, or 20–5 Mbit/s, sent to the
console as REMB) and the audio buffer (20–100 ms). The console fixes resolution (1080p) and frame
rate (60): reporting a phone or a 720p display made no difference in testing.

## Status

- [x] Sign-in on the TV (QR code / microsoft.com/link), console list with power state
- [x] 1080p60 H.264 to the hardware decoder, Opus audio, NACK/RTX loss recovery
- [x] TV remote as a gamepad; controllers paired to the Xbox keep working
- [x] Settings: bitrate cap, audio buffer
- [ ] Controllers connected to the TV (USB / Bluetooth)
- [ ] xCloud (cloud gaming)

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
tools/fetch-deps.sh                     # libdatachannel, SS4S, Opus, webOS SDL2 into third_party/
tools/build-deps.sh                     # libdatachannel (host + TV), static libopus (TV)
TC=~/toolchains/arm-webos-linux-gnueabi_sdk-buildroot
cmake -S tv -B build/tv-webos -G Ninja -DCMAKE_TOOLCHAIN_FILE=$TC/share/buildroot/toolchainfile.cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build/tv-webos --target xbstreamtv
tools/stage-app.sh 0.2.0 xbstreamtv                                 # -> build/stage
tools/make-ipk.sh build/stage build                                 # -> build/*.ipk
tools/tv-install.sh build/com.tdgalea.xbstreamtv_0.2.0_arm.ipk      # needs `ssh tv`
```

webOS notes learned the hard way:
- The app's `main` must be the binary itself: Luna bus permissions are tied to that executable,
  and NDL video won't open without them (a wrapper script leaves the real binary with none).
- The app needs a window (SDL, Wayland) to count as the foreground app for NDL.
- Each app runs as its own sandbox user (`prisoner`, uid from `/var/palm/jail/<id>/etc/passwd`);
  `$HOME` is the app directory, and files it reads (e.g. `conf/`) must belong to that uid.
- `appinstalld` unpacks .ipk files with BusyBox `ar`, which rejects GNU `ar` output; `make-ipk.sh`
  writes the archive itself.

## Credits

The streaming protocol details come from unknownskl's open-source
[Greenlight](https://github.com/unknownskl/greenlight),
[xbox-xcloud-player](https://github.com/unknownskl/xbox-xcloud-player) and
[xal-node](https://github.com/unknownskl/xal-node). The proof of concept currently uses
xal-node's public OAuth client ID.

This project is not affiliated with or endorsed by Microsoft or LG.

## Licence

MIT — see [LICENSE](LICENSE). Bundled third-party components and their licences are listed in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md); the texts are in `licenses/` and are installed
with the app.
