#!/usr/bin/env bash
set -euo pipefail
umask 077
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
export VPE_HEADSET=1 VPE_DISCOVERY=1 VPE_SERVICE_ONLY=0 VPE_RUSTICL=1
base=${XDG_STATE_HOME:-$HOME/.local/state}
if [[ ${VPE_GUIDED:-0} == 1 ]]; then
    choice=${1:?Start with bash Start-Setup.sh}
    echo 'Guided HTC setup. Keep SteamVR running. No terminal selections are needed.'
else
printf '%s\n' 'Start SteamVR. Close the old tracker, VRCFaceTracking and VRChat.' \
    '1  Wine + AMD Rusticl (diagnostics)' \
    '2  Proton + AMD Rusticl (recommended)' \
    '3  Wine without the Rusticl workaround' \
    '4  Proton without the Rusticl workaround'
read -r -p 'Choose a connection > ' choice
fi
case $choice in
    1|3) unset VPE_PROTON
         export VPE_STATE_DIR="$base/vive-pro-eye-wine-test"
         command -v "${VPE_WINE:-wine}" >/dev/null || { echo 'Wine is missing.'; exit 1; } ;;
    2|4) export VPE_STATE_DIR="$base/vive-pro-eye-proton-test" VPE_USE_PROTON=1 ;;
    *) echo 'Cancelled.'; exit 1 ;;
esac
if [[ $choice == 3 || $choice == 4 ]]; then export VPE_RUSTICL=0; fi
if [[ $choice == 1 || $choice == 3 ]]; then unset VPE_USE_PROTON; fi
exec bash Start-Eye-Tracking.sh
