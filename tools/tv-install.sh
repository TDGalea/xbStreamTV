#!/bin/bash
# Copy an .ipk to the TV over SSH and install it with webOS's developer installer.
# Usage: tools/tv-install.sh <file.ipk>
# Notes: scp doesn't work with this TV (no SFTP), so the file goes over a plain ssh pipe;
# luna-send only works with a TTY, hence ssh -tt.
set -euo pipefail
ipk=$1
id=$(basename "$ipk" | cut -d_ -f1)
remote=/tmp/$(basename "$ipk")

ssh tv "cat > '$remote'" < "$ipk"
# Subscribe to progress and stop at the final state ("installed" or "install failed");
# BusyBox timeout needs -t. appinstalld can't unpack GNU-ar packages: see make-ipk.sh.
ssh -tt tv "timeout -t 120 luna-send -i -f luna://com.webos.appInstallService/dev/install \
  '{\"id\":\"$id\",\"ipkUrl\":\"$remote\",\"subscribe\":true}' 2>&1 \
  | grep -E '\"(state|errorText|reason)\"' | uniq | sed '/\"installed\"\\|failed/q'; rm -f '$remote'" </dev/null
