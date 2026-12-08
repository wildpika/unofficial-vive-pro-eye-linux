# VIVE Pro Eye on Linux

Use HTC VIVE Pro Eye in VRChat with direct OSC or the native Linux VRCFaceTracking app. This free community project runs HTC's original calibration and tracking software under Proton. It is independent of HTC, Tobii, Valve, VRChat and VRCFaceTracking.

## Start here

Download **vive-pro-eye-linux-1.0.0-rc.1-x86_64.tar.gz** from Releases. GitHub's automatic source archives require a build. Extract the player archive and follow [the beginner guide](START-HERE.txt).

| What you want to do | Run in the extracted folder |
| --- | --- |
| Set up consent and calibration | `bash Start-Setup.sh` |
| Check gaze and blinking with VRChat closed | `bash Start-Live-Test.sh` |
| Play using VRChat's built-in OSC eye tracking | `bash Start-VRChat.sh` |
| Play using [the VRCFaceTracking add-on](VRCFT-GUIDE.txt) | `bash Start-VRCFT.sh` |

Choose one sender per session. The included **VPE-VRCFT.zip** is an optional module. Install [VRCFaceTracking](https://store.steampowered.com/app/3329480/) separately for this route.

## Compatibility

The working headset configuration used native Linux Steam, SteamVR, Proton 11.0 and AMD Mesa Rusticl on x86-64 Linux. The guide targets Arch Linux and EndeavourOS. Both routes worked in headset testing before release packaging. This release candidate adds a direct launcher and still needs a clean-machine test. Other GPU drivers, headsets and sandboxed Steam installations are unverified.

## How tracking reaches the avatar

1. A Linux libusb helper handles the EyeChip. A local WinUSB compatibility DLL connects the Tobii service to that helper.
2. The HTC runtime and Tobii software handle tracking and calibration. Setup downloads the pinned installer from HTC and checks its SHA-256. Vendor runtimes stay on your machine.
3. The sender checks each eye's data for validity. Direct mode sends gaze and eyelid OSC to localhost UDP 9000. The optional module receives per-eye data over localhost UDP 9100, then VRCFaceTracking handles avatar output.

## Privacy and support

The local tracking feeds are unencrypted. Keep them on localhost. No camera images are sent to the avatar. For issues include your distro, GPU, Proton version, chosen launcher and relevant lines of the summary report after reviewing them. Never upload your Wine prefix, installer, raw logs or calibration folder.

[Build and test](docs/BUILD.md) · [Third-party software and permissions](THIRD-PARTY.md)
