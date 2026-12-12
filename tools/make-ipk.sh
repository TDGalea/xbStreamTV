#!/bin/bash
# Build a webOS .ipk from a staged app directory (one containing appinfo.json).
# Usage: tools/make-ipk.sh <staged-app-dir> <output-dir>
# An .ipk is an ar archive of: debian-binary, control.tar.gz, data.tar.gz
# (the same layout ares-package produces).
set -euo pipefail

src=$(realpath "$1")
out=$(realpath "${2:-.}")
[[ -f "$src/appinfo.json" ]] || { echo "No appinfo.json in $src" >&2; exit 1; }

field() { python3 -c "import json,sys; print(json.load(open('$src/appinfo.json'))['$1'])"; }
id=$(field id); version=$(field version); vendor=$(field vendor); title=$(field title)

work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
mkdir -p "$work/data/usr/palm/applications/$id" "$work/data/usr/palm/packages/$id" "$work/control"
cp -a "$src/." "$work/data/usr/palm/applications/$id/"
cat > "$work/data/usr/palm/packages/$id/packageinfo.json" <<EOF
{
    "app": "$id",
    "id": "$id",
    "loc_name": "$title",
    "package_format_version": 2,
    "vendor": "$vendor",
    "version": "$version"
}
EOF

size_kb=$(du -sk "$work/data" | cut -f1)
cat > "$work/control/control" <<EOF
Package: $id
Version: $version
Section: misc
Priority: optional
Architecture: arm
Installed-Size: $size_kb
Maintainer: $vendor
Description: $title
webOS-Package-Format-Version: 2
webOS-Packager-Version: x.y.x
EOF

tarflags=(--owner=0 --group=0 --numeric-owner --sort=name)
tar czf "$work/control.tar.gz" "${tarflags[@]}" -C "$work/control" control
# conf/ holds the app's own files (sign-in tokens). Apps run as their own uid in group 5000,
# so ship it root:5000 1770: the app can create files there, other apps can't delete them.
conf="usr/palm/applications/$id/conf"
mkdir -p "$work/data/$conf"
chmod 1770 "$work/data/$conf"
# Member names without a leading "./" (as Moonlight's packages have): webosbrew's checks look
# entries up by plain name.
tar cf "$work/data.tar" "${tarflags[@]}" --exclude="$conf" -C "$work/data" usr
tar rf "$work/data.tar" --owner=0 --group=5000 --numeric-owner --no-recursion -C "$work/data" "$conf"
gzip -n "$work/data.tar"
echo "2.0" > "$work/debian-binary"

ipk="$out/${id}_${version}_arm.ipk"
rm -f "$ipk"
# Write the ar archive ourselves: GNU ar appends "/" to member names, which the TV's
# BusyBox ar (used by appinstalld) rejects as "unrecognized file type".
python3 - "$ipk" "$work/debian-binary" "$work/control.tar.gz" "$work/data.tar.gz" <<'PY'
import os, sys, time
out, members = sys.argv[1], sys.argv[2:]
now = int(time.time())
with open(out, "wb") as f:
    f.write(b"!<arch>\n")
    for path in members:
        data = open(path, "rb").read()
        name = os.path.basename(path)
        hdr = f"{name:<16}{now:<12}{0:<6}{0:<6}{'100644':<8}{len(data):<10}`\n".encode()
        assert len(hdr) == 60
        f.write(hdr + data + (b"\n" if len(data) % 2 else b""))
PY
echo "$ipk"
