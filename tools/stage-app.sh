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

# SS4S video/audio output module for webOS 3.5-4.x (selected explicitly by name)
cp "$build/ss4s/modules/lib/ss4s-ndl-webos4.so" "$stage/lib/"
cp "$build/ss4s/modules/lib/ss4s_modules.ini" "$stage/lib/"

# SDL2 with the webOS Wayland driver (TV's system copy is 2.0.4; Moonlight bundles its own too)
cp -L "$here/third_party/sdl2-webos/lib/libSDL2-2.0.so.0" "$stage/lib/"

for f in "$@"; do
    cp "$f" "$stage/media/"
done

chmod +x "$stage/bin/"*

echo "$stage"
