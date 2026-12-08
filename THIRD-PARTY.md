# Software and permissions

This project is intended to be free of charge. A license for copying, modifying and redistributing project code has yet to be selected.

The bridge builds on community testing and contributed work, including the early VRCFaceTracking module and OpenCL platform workaround. Confirm permission and preferred attribution for contributions before public distribution.

HTC SRanipal and Tobii runtime files are proprietary and subject to their own terms. The launcher fetches the [HTC installer](https://dl.vive.com/SRSDK/runtime/VIVE_SRanipalInstaller.msi) separately. It checks the installer and extracted components against known hashes. Review the vendor terms before use. Do not include an extracted runtime, installer, private prefix or logs in a release.

The Windows DLLs built here are compatibility components. In particular, the file named `build/tobii_stream_engine.dll` is a forwarding shim built from `shim/stream.c` and `shim/stream.def`. The original implementation is provided separately by the user's runtime.

Steam, SteamVR, Proton, Wine, Mesa, libusb, VRCFaceTracking, .NET and VRChat are separate dependencies with their own terms. VRCFaceTracking assemblies are local build references. The module ZIP contains only the bridge module and its manifest. Product names identify compatible software and hardware.
