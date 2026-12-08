#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")"
export VPE_DIRECT=1 VPE_VRCFT_MODE=0 VPE_LIVE_TEST=0
exec bash Start-Setup.sh proton
