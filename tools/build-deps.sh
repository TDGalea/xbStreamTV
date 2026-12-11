#!/bin/bash
# Build third-party libraries (after tools/fetch-deps.sh):
#   third_party/install-host   libdatachannel for the desktop test client
#   third_party/install-webos  libdatachannel + libopus (static) for the TV
# Desktop also needs: libssl-dev libcurl4-openssl-dev libopus-dev (apt).
# Usage: tools/build-deps.sh [webos]   (with "webos", skip the desktop build, as CI does)
set -euo pipefail
cd "$(dirname "$0")/../third_party"
tp=$(pwd)
toolchain=${WEBOS_TOOLCHAIN:-$HOME/toolchains/arm-webos-linux-gnueabi_sdk-buildroot}/share/buildroot/toolchainfile.cmake

ldc_flags=(-DBUILD_SHARED_LIBS=OFF -DNO_WEBSOCKET=ON -DNO_EXAMPLES=ON -DNO_TESTS=ON)

only=${1:-all}

if [[ $only != webos ]]; then
echo "== libdatachannel (host)"
cmake -S libdatachannel -B libdatachannel/build-host -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    "${ldc_flags[@]}" -DCMAKE_INSTALL_PREFIX="$tp/install-host" >/dev/null
cmake --build libdatachannel/build-host >/dev/null
cmake --install libdatachannel/build-host >/dev/null
fi

echo "== libdatachannel (webOS; shared OpenSSL so curl and WebRTC share one copy)"
cmake -S libdatachannel -B libdatachannel/build-webos -G Ninja -DCMAKE_TOOLCHAIN_FILE="$toolchain" \
    -DCMAKE_BUILD_TYPE=Release "${ldc_flags[@]}" -DCMAKE_INSTALL_PREFIX="$tp/install-webos" >/dev/null
cmake --build libdatachannel/build-webos >/dev/null
cmake --install libdatachannel/build-webos >/dev/null

echo "== libopus (webOS, static)"
cmake -S opus -B opus/build-webos -G Ninja -DCMAKE_TOOLCHAIN_FILE="$toolchain" -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_SHARED_LIBS=OFF -DOPUS_BUILD_TESTING=OFF -DOPUS_BUILD_PROGRAMS=OFF \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DCMAKE_INSTALL_PREFIX="$tp/install-webos" >/dev/null
cmake --build opus/build-webos >/dev/null
cmake --install opus/build-webos >/dev/null

echo "Done."
