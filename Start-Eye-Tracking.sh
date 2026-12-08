#!/usr/bin/env bash
# One-terminal front end for the existing private HTC session.
set -euo pipefail
umask 077
headset=${VPE_HEADSET:-0}
guided=${VPE_GUIDED:-0}
events_dir=
event_pid=
probe_report=
live_report=
tool_pid=
consent_pid=
calibration_pid=

cd -- "$(dirname -- "${BASH_SOURCE[0]}")"

stop() { printf '\n%s\n' "$*" >&2; exit 1; }
printf '\nVIVE Pro Eye for VRChat  |  Linux 1.0.0-rc.1\n\n'
[[ -r scripts/vpe && -x build/usb-bridge ]] ||
    stop 'Extract the whole archive into your Linux home folder. Keep this file with the scripts and build folders.'
for tool in msiextract curl python3 flock cmp; do
    command -v "$tool" >/dev/null || stop "Missing $tool. Follow the one-time installation in START-HERE.txt."
done

if [[ ${VPE_DISCOVERY:-0} != 1 || ${VPE_USE_PROTON:-0} == 1 ]]; then
if [[ -z ${VPE_STEAM_DIR:-} ]]; then
    for folder in "$HOME/.steam/steam" "$HOME/.local/share/Steam" "$HOME/.steam/root"; do
        if [[ -d $folder/steamapps ]]; then VPE_STEAM_DIR=$folder; break; fi
    done
fi
[[ -d ${VPE_STEAM_DIR:-} ]] || stop 'Could not find Steam. Open the native Linux Steam app and start SteamVR first.'
export VPE_STEAM_DIR
VPE_PROTON=${VPE_PROTON:-"$VPE_STEAM_DIR/steamapps/common/Proton 11.0/proton"}
if [[ ! -x $VPE_PROTON || ! -f $VPE_PROTON ]]; then
    [[ $guided != 1 ]] || stop 'Proton 11.0 was not found. Use bash Start-Headset.sh and choose 2 to enter its path.'
    printf '%s\n' 'I could not find Proton 11.0 in the usual folder.' \
        'In Steam, open Library, show Tools, then right-click Proton 11.0.' \
        'Choose Manage > Browse local files. Copy the folder path from the address bar.' \
        'Paste it here without quotes and press Enter. Press Enter alone to quit.'
    IFS= read -r VPE_PROTON || exit 1
    [[ -n $VPE_PROTON ]] || exit 0
    if [[ -d $VPE_PROTON ]]; then VPE_PROTON="${VPE_PROTON%/}/proton"; fi
fi
[[ $VPE_PROTON == /* && -x $VPE_PROTON && -f $VPE_PROTON ]] ||
    stop 'That folder does not contain the Proton launcher. See START-HERE.txt.'
export VPE_PROTON
fi
export VPE_STATE_DIR="${VPE_STATE_DIR:-${XDG_STATE_HOME:-$HOME/.local/state}/vive-pro-eye-compat}"
printf 'Getting the HTC software ready. The first download may take a few minutes.\n'
bash scripts/vpe prepare </dev/null
if [[ ${VPE_DISCOVERY:-0} != 1 || ${VPE_USE_PROTON:-0} == 1 ]]; then bash scripts/calibration --check </dev/null; fi

# Proton steam.exe skips setup_vr_registry() without SteamGameId.
# Use the non-game value for terminal launches. Preserve an existing ID.
# Supply the same runtime to the FIRST Proton process and later HTC tools.
if [[ $headset == 1 && -n ${VPE_PROTON:-} ]]; then
    export SteamGameId="${SteamGameId:-0}"
    vr_root=$(bash scripts/calibration --runtime-path </dev/null)
    if [[ -n $vr_root ]]; then
        export VR_OVERRIDE="$vr_root" PROTON_VR_RUNTIME="$vr_root"
        export LD_LIBRARY_PATH="${LD_LIBRARY_PATH:+$LD_LIBRARY_PATH:}$vr_root/bin/linux64"
    fi
fi
unset VPE_CL_VERIFIED
preflight=
if [[ $headset == 1 && -f build/vpe-environment.exe ]]; then
    pre_runner=wine
    if [[ -n ${VPE_PROTON:-} ]]; then pre_runner=proton; fi
    echo 'Checking the GPU and the SteamVR overlay before starting HTC...'
    native=$(timeout -k 2 12 python3 scripts/host-opencl "${VPE_RUSTICL:-0}" 2>/dev/null |
        grep -E '^LinuxOpenCL (loader=0|rc=-?[0-9]+ platforms=[0-9]+ gpu=[0-9]+)$' | tail -1) || native='LinuxOpenCL check incomplete'
    pre_rc=0
    timeout -k 5s 45s bash scripts/calibration --environment </dev/null || pre_rc=$?
    preflight=$(python3 scripts/environment-report "$VPE_STATE_DIR" "$pre_runner" "$pre_rc")
    if [[ $pre_rc == 0 && $preflight == *'OpenCL host_pair=1'* ]] &&
            grep -Eq '^OpenCL rc=0 platforms=[1-9][0-9]* gpu=[1-9][0-9]* named_gpu=[1-9]' <<<"$preflight"; then
        export VPE_CL_VERIFIED=1
    fi
    preflight="$native"$'\n'"$preflight"
    printf '%s\n' "$preflight" | tee "$PWD/VPE-${pre_runner^^}.txt"
fi
runtime_pid=
# Called by the EXIT trap, including when the user presses Ctrl+C.
# shellcheck disable=SC2317
cleanup() {
    trap '' INT TERM HUP
    if [[ -n $tool_pid && -n $runtime_pid ]]; then
        actions+=("Setup interrupted while waiting for HTC")
        snapshot >/dev/null || true
    fi
    for pending in "$tool_pid" "$consent_pid" "$calibration_pid"; do
        if [[ -n $pending ]]; then kill -TERM "$pending" 2>/dev/null || true; fi
    done
    if [[ -n $runtime_pid ]]; then
        printf '\nStopping the tracker. Please wait...\n'
        kill -TERM "$runtime_pid" 2>/dev/null || true
        wait "$runtime_pid" 2>/dev/null || true
    fi
    if [[ -n $event_pid ]]; then
        kill "$event_pid" 2>/dev/null || true
        wait "$event_pid" 2>/dev/null || true
    fi
    if [[ -n $events_dir ]]; then
        rm -f -- "$events_dir/probe-output" "$events_dir/live" "$events_dir/live.tmp" "$events_dir/events" "$events_dir/events.tmp"
        rmdir -- "$events_dir" 2>/dev/null || true
    fi
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP

printf '\nStarting the tracker. Keep SteamVR open and watch for messages in the headset.\n'
mode=run
if [[ ${VPE_DISCOVERY:-0} == 1 && ${VPE_SERVICE_ONLY:-0} == 1 ]]; then mode=service; fi
if [[ $headset == 1 ]]; then
    [[ -r scripts/session-events ]] || stop 'Extract the whole package before running setup.'
    if [[ ${VPE_RUSTICL:-0} == 1 && $PWD == *[[:space:]:]* ]]; then
        stop 'Move this folder to a path without spaces or colons for Rusticl.'
    fi
    events_dir=$(mktemp -d -- "$VPE_STATE_DIR/monitor.XXXXXXXX")
    # Keep the runtime PID as the session owner. A pipeline would give us
    # the filter PID and break check-session and teardown.
    exec 8> >(python3 scripts/session-events "$events_dir/events" 2>/dev/null)
    event_pid=$!
    VPE_TRACE=1 bash scripts/vpe "$mode" </dev/null >&8 2>&1 8>&- &
    runtime_pid=$!
    exec 8>&-
else
    VPE_TRACE=1 bash scripts/vpe "$mode" </dev/null &
    runtime_pid=$!
fi
session="$VPE_STATE_DIR/session"
deadline=$((SECONDS + 180))
while true; do
    if ! kill -0 "$runtime_pid" 2>/dev/null; then
        runtime_pid=
        if [[ -n $events_dir && -s $events_dir/events ]]; then cat "$events_dir/events"; fi
        stop 'HTC stopped during startup. Check the message above. Close any other tracker window before retrying.'
    fi
    # A previous instance may still be publishing or clearing its own session.
    if [[ -f $session ]] && IFS= read -r owner < "$session" && [[ $owner == "$runtime_pid" ]] &&
       bash scripts/vpe check-session >/dev/null 2>&1; then break; fi
    (( SECONDS < deadline )) || stop 'Startup took more than three minutes. Check SteamVR and any open HTC dialogs, then try again.'
    sleep .25
done

wine_test=${VPE_DISCOVERY:-0}
runner=wine
if [[ -n ${VPE_PROTON:-} ]]; then runner=proton; fi
summary="$PWD/VPE-${runner^^}.txt"
actions=()
snapshot() {
    [[ $headset == 1 ]] || return 0
    {
        printf 'VPE Linux 1.0.0-rc.1 | %s rusticl=%s guided=%s\n' "$runner" "${VPE_RUSTICL:-0}" "$guided"
        if [[ -n $preflight ]]; then printf '%s\n' "$preflight"; fi
        if [[ -n $probe_report && -f $probe_report ]]; then
            grep -E '^VPE (api|directory_error|enumerate|observers|request_submitted|info|exit)=[0-9 -]+([a-z0-9_]+=[0-9 -]+)*$' "$probe_report" || true
        fi
        python3 scripts/htc-report current "$VPE_STATE_DIR" "$runner"
        if [[ -s $events_dir/events ]]; then cat "$events_dir/events"; fi
        if [[ -n $live_report && -f $live_report ]]; then cat "$live_report"; fi
        if (( ${#actions[@]} )); then printf '%s\n' "${actions[@]}"; fi
    } > "$summary.tmp"
    mv -f -- "$summary.tmp" "$summary"
    cat "$summary"
    printf 'Report saved. Share %s from this folder.\n' "${summary##*/}"
}
tool_run() {
    local rc=0 name=$1
    shift
    echo "Opening HTC $name. Check the headset and desktop."
    if [[ $headset == 1 ]]; then
        actions+=("$name requested")
        snapshot
    fi
    if [[ $guided == 1 && $headset == 1 ]]; then
        # A dashboard request or lingering Proton process can outlive
        # the user's click. The persisted HTC flags are authoritative.
        local flag=AcceptEULA saved=0 ticks=0
        if [[ $name == Calibration ]]; then flag=EverCalibrated; fi
        bash scripts/calibration "$@" </dev/null &
        tool_pid=$!
        while kill -0 "$tool_pid" 2>/dev/null; do
            sleep 1
            ((++ticks))
            snapshot >/dev/null
            if ! kill -0 "$runtime_pid" 2>/dev/null; then
                actions+=("Runtime ended during $name")
                snapshot
                return 1
            fi
            if grep -Eq "^HTC settings .*$flag=1( |$)" "$summary"; then
                ((++saved))
                if (( saved >= 3 )) && kill -0 "$tool_pid" 2>/dev/null; then
                    actions+=("$name saved while launcher active")
                    if [[ $name == Consent ]]; then consent_pid=$tool_pid; else calibration_pid=$tool_pid; fi
                    tool_pid=
                    snapshot
                    return 0
                fi
            else
                saved=0
            fi
            if (( ticks == 25 )); then
                echo "Waiting for HTC $name. If stuck, close the HTC window. The report is being updated."
            fi
        done
        wait "$tool_pid" || rc=$?
        tool_pid=
    else
        bash scripts/calibration "$@" </dev/null || rc=$?
    fi
    if [[ $headset == 1 ]]; then
        actions+=("$name exit=$rc")
        snapshot
        echo 'Check the headset and the HTC settings above. An exit code alone cannot confirm completion.'
    fi
    return "$rc"
}
live() {
    if [[ $headset != 1 ]]; then bash scripts/vpe osc --probe; return; fi
    local rc=0 output detail
    # Avoid waiting on a pipe inherited by another Wine process.
    local out_file="$events_dir/probe-output"
    timeout -k 3s 55s bash scripts/vpe osc --probe </dev/null >"$out_file" 2>&1 || rc=$?
    output=$(tail -c 8192 -- "$out_file")
    rm -f -- "$out_file"
    printf '%s\n' "$output"
    detail=$(printf '%s\n' "$output" | tr -d '\r' | sed -nE \
      -e 's/^SRanipal Initial\(2\) failed \((-?[0-9]+)\).*/initial=\1/p' \
      -e 's/^GetEyeData_v2 returned (-?[0-9]+)\..*/read=\1/p' \
      -e 's/^Probe timed out after 15s. Fresh frames: ([0-9]+), flag set: ([0-9]+), valid gaze: ([0-9]+), eyelids: ([0-9]+), last API result: (-?[0-9]+).*/frames=\1 flagged=\2 gaze=\3 lids=\4 last=\5/p' \
      -e 's/^40s probe timeout.*/timeout=1/p' | tail -3)
    actions+=("SRanipal probe exit=$rc $detail")
    snapshot
    return "$rc"
}
diagnose() {
    local report="$PWD/VPE-RESULT.txt" rc=0
    if [[ $mode == service ]]; then report="$PWD/VPE-SERVICE.txt"; fi
    printf 'Testing the Tobii connection. Keep the headset on.\n'
    {
        printf 'VPE diagnostic | mode=%s rusticl=%s\n' "$mode" "${VPE_RUSTICL:-0}"
        timeout 25s bash scripts/vpe stream </dev/null | tr -d '\r' | grep -E '^VPE [a-z0-9_= -]+$' || rc=${PIPESTATUS[0]}
        printf 'VPE exit=%s\n' "$rc"
    } > "$report.tmp"
    mv -f -- "$report.tmp" "$report"
    probe_report=$report
    cat -- "$report"
    if grep -q 'create=0$' "$report"; then echo 'Tobii connected.'
    elif grep -q 'found=0$' "$report"; then echo 'No tracker endpoint found.'
    else echo 'Tobii connection was not confirmed.'; fi
    if [[ $headset == 1 ]]; then snapshot; return; fi
    printf 'Share %s from this folder. A successful connection still needs a live gaze test.\n' "${report##*/}"
}
setting() {
    python3 scripts/htc-report current "$VPE_STATE_DIR" "$runner" |
        grep -Eq "^HTC settings .*$1=1( |$)"
}
wait_setting() {
    local i
    for i in {1..12}; do
        if setting "$1"; then return 0; fi
        sleep .25
    done
    return 1
}
guided_setup() {
    # Do not open a second Stream Engine connection alongside HTC.
    actions+=("Separate diagnostic client skipped")
    snapshot
    if ! setting AcceptEULA; then
        echo 'Read the HTC terms and make your own choice. If you agree, enable eye tracking.'
        echo 'Close the SteamVR dashboard after your choice. Setup opens calibration directly.'
        tool_run Consent --consent || true
        if ! wait_setting AcceptEULA; then
            actions+=("Consent not confirmed")
            snapshot
            echo 'HTC has not recorded consent. Setup stopped before calibration.'
            if [[ $runner == wine ]]; then echo 'If the prompt never appeared, try bash Start-Setup.sh proton'; fi
            return 1
        fi
    fi
    if [[ -n $tool_pid ]] || ! kill -0 "$runtime_pid" 2>/dev/null; then return 1; fi
    if ! setting EnableEyeTracking; then
        echo 'If HTC offers Enable eye tracking in its tray menu, switch it on.'
    fi
    if ! setting EverCalibrated; then
        echo 'Close the SteamVR dashboard now. Keep the headset on. HTC calibration starts in 5 seconds.'
        actions+=("Consent confirmed, direct calibration pending")
        snapshot >/dev/null
        sleep 5
        echo 'Follow the targets in the headset. Close the HTC window if it stays blank.'
        tool_run Calibration || true
        if ! wait_setting EverCalibrated; then
            actions+=("Calibration not confirmed")
            snapshot
            echo 'HTC has not recorded calibration. Setup stopped before live gaze.'
            if grep -q '^EyeCalibration .*dashboard_abort' "$summary"; then
                echo 'HTC cancelled calibration because the SteamVR dashboard was open. Close it and run setup again.'
            fi
            if [[ $runner == wine ]]; then echo 'If the targets never appeared, try bash Start-Setup.sh proton'; fi
            return 1
        fi
    else
        echo 'HTC already has a calibration record for this profile.'
    fi
    if [[ -n $tool_pid ]] || ! kill -0 "$runtime_pid" 2>/dev/null; then return 1; fi
    if [[ ${VPE_DIRECT:-0} == 1 ]]; then
        echo 'Direct VRChat OSC via localhost port 9000. Keep this terminal open. Ctrl+C stops tracking.'
        bash scripts/vpe osc --port 9000 </dev/null
        return $?
    fi
    if [[ ${VPE_VRCFT_MODE:-0} == 1 ]]; then
        echo 'Leave this terminal open while playing. Ctrl+C stops the VRCFT feed.'
        python3 scripts/vrcft-feed
        return $?
    fi
    if [[ ${VPE_LIVE_TEST:-0} == 1 ]]; then
        local rc=0
        live_report="$events_dir/live"
        actions+=("Live OSC check requested")
        snapshot >/dev/null
        echo 'Wear the headset. Look left and right, then up and down. Blink a few times.'
        echo 'Testing OSC on this computer only. Keep the headset on until the test finishes.'
        python3 scripts/live-check "$VPE_STATE_DIR" "$live_report" "$summary" </dev/null || rc=$?
        actions+=("Live OSC check exit=$rc")
        snapshot
        if (( rc == 0 )); then
            echo 'Fresh gaze reached the local OSC receiver. Check the eyelid count separately.'
        else
            echo 'Live OSC verification did not finish successfully. Share the report.'
        fi
        return "$rc"
    fi
    actions+=("SRanipal probe requested")
    snapshot >/dev/null
    echo 'Wear the headset and look around for up to 40 seconds. No OSC will be sent.'
    if live; then
        echo 'Fresh binocular gaze received. Use Start-VRChat.sh or Start-VRCFT.sh for Proton playback.'
    else
        echo 'No confirmed live gaze. Share the report above.'
        return 1
    fi
}
if [[ $guided == 1 && $headset == 1 ]]; then
    setup_rc=0
    guided_setup || setup_rc=$?
    actions+=("Setup finished exit=$setup_rc")
    snapshot
    if [[ ${VPE_LIVE_TEST:-0} == 1 ]]; then
        # Keep each completed run in addition to the familiar latest report.
        archive_dir="$PWD/VPE-runs"
        if mkdir -p -- "$archive_dir" &&
           copy=$(mktemp "$archive_dir/VPE-${runner^^}-$(date +%Y%m%d-%H%M%S)-XXXXXX.txt") &&
           cp -- "$summary" "$copy"; then
            echo "Saved a separate copy in VPE-runs/${copy##*/}"
        else
            echo 'Could not archive this run. Keep VPE-PROTON.txt before repeating.'
        fi
    fi
    exit "$setup_rc"
fi
if [[ $wine_test == 1 ]]; then
    if [[ $headset == 1 ]]; then
        echo "Using $runner for HTC, device discovery and setup. Choose 4 for consent if needed, then 1 for calibration and 2 for live gaze."
    else
        echo 'Wine diagnostics use a separate profile. The normal Proton launcher has the calibration and consent tools.'
    fi
    diagnose
    if [[ $mode == service ]]; then exit 0; fi
else
    printf '\nFirst time? Put on the headset. Finish any HTC prompts already open.\n'
    printf 'If you still need the consent screen, choose 4. Then calibrate with 1.\n'
fi
while kill -0 "$runtime_pid" 2>/dev/null; do
    if [[ $wine_test == 1 ]]; then printf '\n  7  Repeat the Tobii connection test\n'; fi
    if [[ $wine_test == 0 || $headset == 1 ]]; then printf '\n  1  Calibrate my eyes\n  4  Open the HTC consent screen\n'; fi
    printf '%s\n' '  2  Test live eye movement' '  3  Send directly to VRChat (9000)' \
        '  5  Check headset connections' '  6  Send to the custom VRCFaceTracking module (default 9100)' '  Q  Quit'
    if ! read -r -p 'Choose a number and press Enter > ' choice; then
        echo 'No keyboard input available. Run bash Start-Setup.sh for setup without menus.'
        snapshot
        exit 1
    fi
    case $choice in
        1) [[ $wine_test == 0 || $headset == 1 ]] || continue; tool_run Calibration || printf 'Calibration could not start. Choose 5 to check the headset.\n' ;;
        2)
            printf 'Wear the headset and look around. This check can take up to 40 seconds.\n'
            if live; then
                printf 'Live gaze detected. Choose 3 for direct VRChat OSC or 6 for the custom VRCFaceTracking module.\n'
            else
                printf 'Live gaze was not confirmed. Choose 5 and check the headset, consent and calibration.\n'
            fi ;;
        3)
            printf 'Start VRChat through Steam and enable OSC in the Action Menu.\n'
            printf 'Keep this window open while playing. Press Ctrl+C here to stop.\n'
            if bash scripts/vpe osc --port 9000; then exit 0; fi
            printf 'The sender stopped. Try 2 to test live gaze or 5 to check the headset.\n' ;;
        4) [[ $wine_test == 0 || $headset == 1 ]] || continue; tool_run Consent --consent || printf 'HTC consent screen could not open. Check SteamVR.\n' ;;
        5) bash scripts/vpe status </dev/null || true; bash scripts/vpe hid </dev/null || true ;;
        6)
            echo 'Start VRCFaceTracking with the Linux VPE module. Ctrl+C stops tracking.'
            if python3 scripts/vrcft-feed; then exit 0; fi ;;
        7) [[ $wine_test == 1 ]] && diagnose ;;
        q|Q) snapshot; exit 0 ;;
        *) printf 'Choose a listed option or Q.\n' ;;
    esac
done
runtime_pid=
stop 'HTC stopped. Check the messages above and restart the launcher.'
