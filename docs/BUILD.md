# Build and test on x86-64 Linux

Use a checkout in a path without spaces or colons. Install Bash, Python 3, GNU Make, GCC, pkg-config, libusb development files and both i686 and x86_64 MinGW-w64 GCC toolchains. Tests need Wine with 32-bit and 64-bit support, a display or Xvfb with xauth, and the command-line tools in [the setup guide](../START-HERE.txt).

    make -j4
    xvfb-run -a make test

The suite covers mock USB transfers and cancellation, launcher behavior, OpenCL handling, OSC validation and local packet delivery. No physical headset is required. Use the .NET 10 SDK with the ASP.NET Core runtime for the standalone module test.

    dotnet run --project vrcft/tests/Standalone -c Release

## Build the player archive

Install native Linux VRCFaceTracking 6. Set VRCFT_DIR to the directory containing VRCFaceTracking.Core.dll, VRCFaceTracking.SDK.dll and Microsoft.Extensions.Logging.Abstractions.dll. For example, from a clean checkout run

    export VRCFT_DIR="$HOME/.local/share/Steam/steamapps/common/VRCFaceTracking"
    make module
    dotnet run --project vrcft/tests/VpeBridgeTest -c Release
    make package
    (cd dist && sha256sum -c SHA256SUMS)

The integration test restores a NuGet dependency. Only the module and manifest belong in VPE-VRCFT.zip. The player tarball includes that ZIP. Keep generated files under dist out of Git. Build from a clean checkout before publishing and inspect the archive listing.

## Release checks

Verify the HTC download and consent flow on a fresh user profile. Calibrate, repeat the local check after a restart, then try each sender separately in VRChat. Check gaze in both directions, blinking and individual winks where supported. Verify that upgrading preserves calibration. Automated tests cannot establish physical tracking quality.

Optional vendor integration tests require a separately obtained matching installer or original client DLL. See tests/test_original.py and tests/test_prp.sh. Keep those inputs outside the repository.
