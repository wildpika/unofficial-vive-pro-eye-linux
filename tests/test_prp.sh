#!/usr/bin/env bash
# Usage: bash tests/test_prp.sh /path/to/original/tobii_stream_engine.dll
set -euo pipefail
cd -- "$(dirname -- "$0")/.."
[[ $(sha256sum "$1" | cut -d' ' -f1) == 480be64f6c8837efbe3f302db336de64d51f8084c280af96d7e509dd2911bfc9 ]]
tmp=$(mktemp -d)
export WINEPREFIX="$tmp/pfx" WINEDEBUG=-all WINEDLLOVERRIDES='winusb=n;mscoree,mshtml,winemenubuilder.exe=d'
trap 'wineserver -k || true; wineserver -w || true; rm -rf -- "$tmp"' EXIT
cp "$1" "$tmp/vpe_stream_real.dll"
cp build/winusb-discovery.dll "$tmp/winusb.dll"
cp build/{tobii_stream_engine.dll,vpe-stream.exe} "$tmp/"
i686-w64-mingw32-gcc -Wall -Wextra -Werror -O2 tests/pipe_fixture.c -o "$tmp/vpe-probe.exe"
cd "$tmp"
wineboot -u
for mode in tagged bare; do
    rm -f "$WINEPREFIX/drive_c/vpe-prp.ini"
    timeout 30 wine vpe-probe.exe "$mode" > fixture.log &
    server=$!
    for i in {1..150}; do grep -q listening fixture.log && break; sleep .1; done
    rc=0
    timeout 15 wine vpe-stream.exe > result.log || rc=$?
    cat result.log
    [[ $rc == 5 ]]
    wait "$server"
    grep -q 'PID matched' fixture.log
    grep -q 'request_submitted=1 pid_submitted=1' result.log
    echo "$mode discovery and PID passed. Expected create=5 after fixture disconnect."
done
rc=0
timeout 15 wine vpe-stream.exe > result.log || rc=$?
[[ $rc == 6 ]]
grep -q 'found=0' result.log
echo 'Stale endpoint rejected.'
# Test only the HTC-specific branch using the diagnostic executable under
# the expected process name in a temporary prefix. No vendor runtime here.
cp vpe-stream.exe sr_runtime.exe
rm -f "$WINEPREFIX/drive_c/vpe-prp.ini"
timeout 16 wine sr_runtime.exe > delayed.log &
client=$!
for i in {1..100}; do grep -q directory_error delayed.log && break; sleep .05; done
sleep .35
timeout 15 wine vpe-probe.exe tagged > delayed-server.log &
server=$!
rc=0
wait "$client" || rc=$?
cat delayed.log
[[ $rc == 5 ]]
wait "$server"
grep -q 'PID matched' delayed-server.log
grep -q 'grace=1' "$WINEPREFIX/drive_c/vpe-htc.ini"
grep -q 'urls=1' "$WINEPREFIX/drive_c/vpe-htc.ini"
grep -q 'create=5' "$WINEPREFIX/drive_c/vpe-htc.ini"
echo 'Delayed arrival and distinct HTC process recording passed.'
