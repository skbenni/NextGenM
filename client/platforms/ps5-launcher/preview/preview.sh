#!/usr/bin/env bash
# Renders the launcher UI into BMPs on a Linux PC: preview.sh <out-dir>
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
out="${1:-.}"
mkdir -p "$out"
g++ -std=c++20 -O2 -Wall -Wextra -Werror -I"$here/../src" \
  "$here/../src/yap_gfx.cpp" "$here/../src/ngm_ui.cpp" "$here/../src/ngm_link.cpp" "$here/preview_main.cpp" \
  -o "$out/ngm-launcher-preview"
python3 "$here/fake_payload.py" &
fake=$!
trap 'kill $fake 2>/dev/null || true' EXIT
sleep 1
"$out/ngm-launcher-preview" "$out"
