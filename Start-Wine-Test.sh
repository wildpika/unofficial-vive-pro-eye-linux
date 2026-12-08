#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
unset VPE_PROTON
export VPE_DISCOVERY=1 VPE_RUSTICL=0 VPE_SERVICE_ONLY=0
export VPE_STATE_DIR="${XDG_STATE_HOME:-$HOME/.local/state}/vive-pro-eye-wine-test"
command -v "${VPE_WINE:-wine}" >/dev/null || { echo 'Install Wine first. See START-HERE.txt.'; exit 1; }
printf '%s\n' 'Close other eye trackers. Keep SteamVR running and wear the headset.' \
    '1  Use normal system Wine' '2  Use the AMD Mesa Rusticl workaround' \
    '3  Test Tobii alone if HTC fails to start or the connection fails'
read -r -p 'Choose 1, 2 or 3, then press Enter > ' choice
case $choice in 1) ;; 2) export VPE_RUSTICL=1 ;; 3) export VPE_SERVICE_ONLY=1 ;; *) echo 'Cancelled.'; exit 1 ;; esac
exec bash Start-Eye-Tracking.sh
