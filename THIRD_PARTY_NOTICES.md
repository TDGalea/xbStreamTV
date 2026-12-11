# Third-party notices

xbStreamTV's own code is MIT-licensed (see `LICENSE`). The TV package also contains the
components below; their licence texts are in `licenses/` (in the repository and in the
installed app).

| Component | Licence | Used as | Source |
|---|---|---|---|
| libdatachannel (with libjuice) | MPL-2.0 | WebRTC, linked statically | https://github.com/paullouisageneau/libdatachannel |
| usrsctp | BSD-3-Clause | SCTP for libdatachannel | https://github.com/sctplab/usrsctp |
| libSRTP | BSD-3-Clause | SRTP for libdatachannel | https://github.com/cisco/libsrtp |
| plog | MIT | logging in libdatachannel | https://github.com/SergiusTheBest/plog |
| nlohmann/json | MIT | JSON | https://github.com/nlohmann/json |
| SS4S | LGPL-3.0 | A/V output (static core + `ss4s-ndl-webos4.so`) | https://github.com/mariotaku/ss4s |
| SDL2 (webosbrew SDL-webOS) | zlib | window and input, `libSDL2` | https://github.com/webosbrew/SDL-webOS |
| Opus | BSD-3-Clause | audio decoding, linked statically | https://opus-codec.org |
| curl | curl (MIT-style) | HTTPS, `libcurl` | https://curl.se |
| OpenSSL 3 | Apache-2.0 | TLS, `libssl`/`libcrypto` | https://www.openssl.org |
| stb_truetype, stb_image | MIT / public domain | text and image rendering | https://github.com/nothings/stb |
| QR Code generator | MIT | sign-in QR code | https://www.nayuki.io/page/qr-code-generator-library |
| GCC runtime (libstdc++, libgcc, libatomic) | GPL-3.0 with the GCC Runtime Library Exception | C++ runtime | https://gcc.gnu.org |

**LGPL (SS4S):** the complete source of xbStreamTV and the build scripts are in this
repository, so the app can be rebuilt against a modified SS4S (`tools/fetch-deps.sh`, then
the build steps in the README). `licenses/GPL-3.0.txt` accompanies the LGPL-3.0 text, which
builds on it.

**MPL-2.0 (libdatachannel, libjuice):** used unmodified; source at the links above.

**Fonts** are not bundled: the app uses the fonts already installed on the TV.

## Acknowledgements

The Xbox sign-in and streaming protocol implementation follows the open-source work of
[unknownskl](https://github.com/unknownskl) — [Greenlight](https://github.com/unknownskl/greenlight),
[xbox-xcloud-player](https://github.com/unknownskl/xbox-xcloud-player) and
[xal-node](https://github.com/unknownskl/xal-node) (MIT) — whose public client ID is used for
sign-in. Hardware playback on webOS follows [Moonlight for webOS](https://github.com/mariotaku/moonlight-tv).

xbStreamTV is not affiliated with or endorsed by Microsoft. Xbox is a trademark of the
Microsoft group of companies.
