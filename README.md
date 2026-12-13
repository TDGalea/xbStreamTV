# xbStreamTV

Stream your Xbox One / Series S/X to your TV over the network.  

<img width="1280" height="720" alt="02-main" src="https://github.com/user-attachments/assets/f63863fb-ebc7-444c-bfec-645aaea69244" />


Based upon [Greenlight](https://github.com/unknownskl/greenlight) for Linux and [Moonlight for webOS](https://github.com/mariotaku/moonlight-tv).  
And when I say based on, I mean...

<img width="480" height="480" alt="GreenMoonLight" src="https://github.com/user-attachments/assets/49b226a0-645e-4660-bee1-09567c7d3621" />

Literally.

And yes, this is fully vibe coded.
I approached Claude with the concept: "If my TV can run Moonlight, surely it can run Greenlight if we port it over."
And the result was the above in every literal sense.

Maybe if I'd spent a year on this I could've figured it out myself. But I have a full time job and two kids under 5. That just isn't realistic as a side-project any more, so this was my first dive into vibe coding and... I'm sorry, but Claude did a fantastic job.


Anyway:
At the moment this is just for LG WebOS TVs. Maybe in the future I'll try to get this running on Fire TVs (there's a first gen Fire Stick screaming in fear as I look at it funny).
My TV is WebOS 4.10 "Lite" on an ARMv7 core - that's the only place I've been able to test this thus far.

The app streams full 1080p60 video and audio. The TV remote can send controller input - DPad and face buttons - for console navigation.
My TV doesn't support actual gamepads though, so right now this app doesn't work with TV-connected controllers.
Having a controller connected to the Xbox still works; just be sure to start the game with that controller otherwise it'll latch onto this app and you won't be able to play.

## Installing

**Requirements**

- An LG WebOS TV that is rooted or has Developer Mode enabled. Only webOS 4.10 has been tested so far; other versions should work but are unconfirmed (WebOS 5+ uses a different video output module, which Claude has accounted for, but I cannot test this myself).
- An Xbox One or Series S/X on the same network, with **Remote features** enabled.
- A Microsoft account signed in on that Xbox.

**Steps**

1. Download the `.ipk` from the [latest release](https://github.com/TDGalea/xbStreamTV/releases/latest).
2. Install it with [webOS Dev Manager](https://github.com/webosbrew/dev-manager-desktop), or with
   `ares-install uk.co.tdgalea.xbstreamtv_<version>_arm.ipk` from the webOS CLI.
3. Open xbStreamTV and sign in by scanning the QR code (or entering the code at https://microsoft.com/link).

If something goes wrong, the app's log is at `/tmp/xbstreamtv.log` on the TV.
Creating an empty file `conf/debug` in the app's folder turns on verbose logging.
Please attach the log to bug reports to aid faster help.

## Using the TV app

Sign in once with the QR code shown, or enter the code at https://microsoft.com/link.
The start screen shows the Xbox account and consoles (refreshed every 10s); press OK on a console to start the stream.

While streaming, the remote acts as a controller to allow for menu navigation. The key bindings are as follows:
```
╔════════════╤═════════════╗
║   Remote   │ Controller  ║
╟────────────┼─────────────╢
║   D-Pad    │    D-Pad    ║
║ OK / Green │      A      ║
║ Back / Red │      B      ║
║    Blue    │      X      ║
║   Yellow   │      Y      ║
║     0      │ Xbox Guide  ║
║    CH+     │    Menu     ║
║    CH−     │    View     ║
║    Exit    │ In-App Menu ║
╚════════════╧═════════════╝
```
The in-app menu allows for clean disconnect or quitting the app.
I did try binding the TV guide button to the Xbox Guide, but this doesn't work on my TV. The binding is still there though - let me know if it works for you!

In-app settings allow changing the maximum bitrate and the audio buffer.
Auto bitrate averages around 13 Mbit/s according to Claude, or you can pick between 5–20 Mbit/s.
Audio buffer can be between 20–100 ms. 40 ms is default. Lower bitrate = closer to video sync, higher bitrate = less crackling if you get any.
20 ms audio buffer works perfectly fine for me with the TV on WiFi.
The console fixes resolution and frame rate to 1080p60 - nothing Claude tried would change that.

## Status

- [x] Sign-in on the TV (QR code / https://microsoft.com/link)
- [x] Console list with power state
- [x] 1080p60 H.264 to the hardware decoder, Opus audio, NACK/RTX loss recovery
- [x] TV remote as a gamepad for navigation
- [x] Settings: bitrate cap, audio buffer
- [ ] Controllers connected to the TV (USB / Bluetooth)
- [ ] xCloud (cloud gaming without a console)

I would like to add TV controller support, and that would then allow the potential to allow cloud streaming without your own console. As mentioned earlier though, I would need other testers with TVs that support controllers if this were to ever happen (that, or I get a newer TV in the future).


From this point, the rest of this readme is unchanged from how Claude wrote it. Keeping it just in case there's any future need.


## Running the proof of concept

```sh
cd poc
python3 -m venv .venv && .venv/bin/pip install aiortc pillow
python3 xbox_auth.py login              # enter the code at microsoft.com/link
.venv/bin/python xbox_stream.py --seconds 30
```

Tokens are stored in `~/.config/tv-xbox/tokens.json` (mode 0600). Captured frames and logs show the Xbox UI, including the signed-in account, and are git-ignored.

## Building for the TV

```sh
tools/fetch-deps.sh                     # libdatachannel, SS4S, Opus, webOS SDL2 into third_party/
tools/build-deps.sh                     # libdatachannel (host + TV), static libopus (TV)
TC=~/toolchains/arm-webos-linux-gnueabi_sdk-buildroot
cmake -S tv -B build/tv-webos -G Ninja -DCMAKE_TOOLCHAIN_FILE=$TC/share/buildroot/toolchainfile.cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build/tv-webos --target xbstreamtv
tools/stage-app.sh 0.2.0 xbstreamtv                                 # -> build/stage
tools/make-ipk.sh build/stage build                                 # -> build/*.ipk
tools/tv-install.sh build/uk.co.tdgalea.xbstreamtv_0.2.0_arm.ipk      # needs `ssh tv`
```

webOS notes learned the hard way:
- The app's `main` must be the binary itself: Luna bus permissions are tied to that executable, and NDL video won't open without them (a wrapper script leaves the real binary with none).
- The app needs a window (SDL, Wayland) to count as the foreground app for NDL.
- Each app runs as its own sandbox user (`prisoner`, uid from `/var/palm/jail/<id>/etc/passwd`); `$HOME` is the app directory, and files it reads (e.g. `conf/`) must belong to that uid.
- `appinstalld` unpacks .ipk files with BusyBox `ar`, which rejects GNU `ar` output; `make-ipk.sh` writes the archive itself.

## Credits

The streaming protocol details come from unknownskl's open-source [Greenlight](https://github.com/unknownskl/greenlight), [xbox-xcloud-player](https://github.com/unknownskl/xbox-xcloud-player) and [xal-node](https://github.com/unknownskl/xal-node).
The proof of concept currently uses xal-node's public OAuth client ID.

This project is not affiliated with or endorsed by Microsoft or LG.

## Licence

MIT — see [LICENSE](LICENSE). Bundled third-party components and their licences are listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md); the texts are in `licenses/` and are installed with the app.
