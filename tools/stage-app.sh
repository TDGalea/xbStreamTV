#!/bin/bash
# Stage the webOS app directory from a TV build, ready for make-ipk.sh.
# Usage: tools/stage-app.sh <version> <program> [extra files to put in media/...]
#   <program> is the binary in build/tv-webos that appinfo.json's "main" launches directly
#   (webOS ties Luna bus permissions to that executable, so no wrapper script).
# Output: build/stage/ (wiped first). Every copy is its own command so `set -e` stops on any failure.
set -euo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
version=$1; shift
program=$1; shift

build=$here/build/tv-webos
stage=$here/build/stage

rm -rf "$stage"
mkdir -p "$stage/bin" "$stage/lib" "$stage/media"

cp "$here"/webos/app/* "$stage/"
# Licences of the app and everything bundled with it.
mkdir -p "$stage/licenses"
cp "$here"/licenses/* "$stage/licenses/"
cp "$here/LICENSE" "$stage/licenses/xbStreamTV-LICENSE.txt"
cp "$here/THIRD_PARTY_NOTICES.md" "$stage/"
python3 - "$stage/appinfo.json" "$version" "$program" <<'PY'
import json, sys
path, version = sys.argv[1], sys.argv[2]
info = json.load(open(path))
info["version"] = version
info["main"] = "bin/" + sys.argv[3]
json.dump(info, open(path, "w"), indent=4)
PY

# Programs
cp "$build/$program" "$stage/bin/"
"$HOME/toolchains/arm-webos-linux-gnueabi_sdk-buildroot/bin/arm-webos-linux-gnueabi-strip" "$stage/bin/$program"

# SS4S video/audio output module for webOS 3.5-4.x (selected explicitly by name)
cp "$build/ss4s/modules/lib/ss4s-ndl-webos4.so" "$stage/lib/"
cp "$build/ss4s/modules/lib/ss4s_modules.ini" "$stage/lib/"

# SDL2 with the webOS Wayland driver (TV's system copy is 2.0.4; Moonlight bundles its own too)
cp -L "$here/third_party/sdl2-webos/lib/libSDL2-2.0.so.0" "$stage/lib/"

# libcurl 8 + OpenSSL 3 for HTTPS (the TV only has LG's libcurl.so.5 and OpenSSL 1.0);
# libdatachannel links the same shared OpenSSL so there is a single copy in the process.
sysroot=$HOME/toolchains/arm-webos-linux-gnueabi_sdk-buildroot/arm-webos-linux-gnueabi/sysroot
for lib in libcurl.so.4 libssl.so.3 libcrypto.so.3; do
    cp -L "$sysroot/usr/lib/$lib" "$stage/lib/"
done
cp -L "$sysroot/lib/libatomic.so.1" "$stage/lib/" 2>/dev/null || cp -L "$sysroot/usr/lib/libatomic.so.1" "$stage/lib/"

for f in "$@"; do
    cp "$f" "$stage/media/"
done

chmod +x "$stage/bin/"*

echo "$stage"
