#!/bin/bash
# Write the webosbrew repository manifest for a built .ipk (published next to it on each release).
# Usage: tools/make-manifest.sh <ipk> <outdir>
set -euo pipefail

ipk=$1
out=$2
here=$(cd "$(dirname "$0")/.." && pwd)

python3 - "$ipk" "$out" "$here/webos/app/appinfo.json" <<'PY'
import hashlib, io, json, os, subprocess, sys, tarfile

ipk, out, appinfo_path = sys.argv[1:4]
info = json.load(open(appinfo_path))
name = os.path.basename(ipk)
app_id, version = name.split("_")[0], name.split("_")[1]

data = open(ipk, "rb").read()
# Installed size: sum of file sizes in the package's data.tar.gz.
members = subprocess.run(["ar", "p", ipk, "data.tar.gz"], check=True, capture_output=True).stdout
with tarfile.open(fileobj=io.BytesIO(members)) as t:
    installed = sum(m.size for m in t.getmembers() if m.isfile())

manifest = {
    "id": app_id,
    "version": version,
    "type": "native",
    "title": info["title"],
    "appDescription": info.get("appDescription", ""),
    "iconUri": "https://raw.githubusercontent.com/TDGalea/xbStreamTV/main/webos/app/icon_large.png",
    "sourceUrl": "https://github.com/TDGalea/xbStreamTV",
    "ipkUrl": name,
    "ipkHash": {"sha256": hashlib.sha256(data).hexdigest()},
    "ipkSize": len(data),
    "installedSize": installed,
}
path = os.path.join(out, f"{app_id}.manifest.json")
with open(path, "w") as f:
    json.dump(manifest, f, indent=2)
    f.write("\n")
print(path)
PY
