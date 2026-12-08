#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")"
python3 scripts/vrcft-feed --connect
export VPE_DIRECT=0 VPE_VRCFT_MODE=1 VPE_LIVE_TEST=0
exec bash Start-Setup.sh proton
