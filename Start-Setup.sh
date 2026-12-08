#!/usr/bin/env bash
# Open only the vendor UI. No input from the terminal is needed.
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
case ${1:-proton} in
    wine) choice=1 ;;
    proton) choice=2 ;;
    *) echo 'Usage: bash Start-Setup.sh [wine|proton]'; exit 2 ;;
esac
export VPE_GUIDED=1
exec bash Start-Headset.sh "$choice" </dev/null
