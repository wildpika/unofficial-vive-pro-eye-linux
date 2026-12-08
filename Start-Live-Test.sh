#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")"
export VPE_LIVE_TEST=1 VPE_DIRECT=0 VPE_VRCFT_MODE=0
exec bash Start-Setup.sh proton
