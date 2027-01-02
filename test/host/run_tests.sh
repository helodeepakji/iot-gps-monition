#!/usr/bin/env bash
# PC tests (no hardware needed). Run from the project root after one `pio run`
# (so LovyanGFX is downloaded):   bash test/host/run_tests.sh
# Needs: node, g++, and for the web app test `npm i jsdom` somewhere on NODE_PATH.
set -euo pipefail
cd "$(dirname "$0")/../.."

echo "== route encoder (phone side)"
node test/host/encode_test.js

echo "== Google Maps link / coordinates parser"
node test/host/locparse_test.js

echo "== phone app end-to-end (jsdom)"
if node -e "require('jsdom')" 2>/dev/null; then node test/host/webapp_test.js; else echo "skipped (npm i jsdom)"; fi

echo "== route parser + navigation engine (device side)"
g++ -std=c++17 -O1 -Wall -Isrc test/host/test_nav.cpp src/nav.cpp -o /tmp/bikegps_test_nav
if [ -f /tmp/web_upload.txt ]; then /tmp/bikegps_test_nav /tmp/web_upload.txt; else /tmp/bikegps_test_nav; fi

echo "== GPS module diagnosis + phone backup"
TGPS=$(ls -d .pio/libdeps/*/TinyGPSPlus/src 2>/dev/null | head -1 || true); TGPS=${TINYGPS_SRC:-$TGPS}
if [ -n "$TGPS" ]; then
  g++ -std=c++17 -O1 -DARDUINO=100 -Itest/host/gps_stubs -I"$TGPS" -Isrc test/host/test_gps.cpp src/gps.cpp "$TGPS"/TinyGPS++.cpp -o /tmp/bikegps_test_gps
  /tmp/bikegps_test_gps
else echo "skipped (run 'pio run' once to download TinyGPSPlus)"; fi

echo "== background phone GPS (Overland app)"
g++ -std=c++17 -O1 -Wall -Wextra -fsanitize=address,undefined -Itest/host/overland_stubs -Isrc test/host/test_overland.cpp src/overland.cpp -o /tmp/bikegps_test_overland
/tmp/bikegps_test_overland

echo "== https page + live phone GPS in Chrome"
if python3 -c "import playwright" 2>/dev/null && command -v google-chrome >/dev/null && [ -f /usr/include/mbedtls/ssl.h ]; then python3 test/host/https_test.py
else echo "skipped (needs playwright, google-chrome, libmbedtls-dev)"; fi

echo "== round display preview (writes /tmp/preview_*.ppm)"
LGFX=$(ls -d .pio/libdeps/*/LovyanGFX/src 2>/dev/null | head -1 || true)
if [ -z "$LGFX" ]; then echo "skipped (run 'pio run' once to download LovyanGFX)"; exit 0; fi
OBJ=/tmp/bikegps_lgfx; mkdir -p $OBJ
for s in $LGFX/lgfx/v1/*.cpp; do [ -f $OBJ/$(basename $s).o ] || g++ -std=c++17 -O2 -DLGFX_LINUX_FB -I$LGFX -c $s -o $OBJ/$(basename $s).o; done
for s in $LGFX/lgfx/utility/*.c $LGFX/lgfx/Fonts/efont/*.c $LGFX/lgfx/Fonts/IPA/*.c; do [ -f $OBJ/$(basename $s).o ] || gcc -O1 -I$LGFX -c $s -o $OBJ/$(basename $s).o; done
g++ -std=c++17 -O1 -DHOST_PREVIEW -DLGFX_LINUX_FB -Isrc -Itest/host/stubs -I$LGFX \
    test/host/preview.cpp src/ui.cpp src/nav.cpp $OBJ/*.o -o /tmp/bikegps_preview -lpthread
/tmp/bikegps_preview
