CC ?= cc
MINGW ?= i686-w64-mingw32-gcc
MINGW64 ?= x86_64-w64-mingw32-gcc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -ffile-prefix-map=$(CURDIR)=.
WARNINGS = -Wall -Wextra -Werror

.PHONY: all clean test package module
BINARIES = build/usb-bridge build/winusb.dll build/vpe-probe.exe build/vpe-osc.exe build/vpe-hid.exe build/vpe-stream.exe build/libclplatformname.so build/winusb-discovery.dll build/tobii_stream_engine.dll build/vpe-environment.exe build/vpe-opencl.dll
all: $(BINARIES)

build:
	mkdir -p $@

build/usb-bridge: bridge/usb_bridge.c protocol.h | build
build/usb-mock: tests/usb_mock.c bridge/usb_bridge.c protocol.h | build
build/usb-bridge build/usb-mock:
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARNINGS) -std=c17 -pthread $(shell $(PKG_CONFIG) --cflags libusb-1.0) -o $@ $< $(LDFLAGS) $(shell $(PKG_CONFIG) --libs libusb-1.0)

build/winusb.dll: shim/winusb.c shim/discover.c shim/winusb.def protocol.h | build
	$(MINGW) $(CPPFLAGS) $(CFLAGS) $(WARNINGS) -std=gnu17 -D_WIN32_WINNT=0x0601 -shared -o $@ shim/winusb.c shim/discover.c shim/winusb.def -Wl,--kill-at -lws2_32

build/vpe-probe.exe: tests/probe.c protocol.h | build
	$(MINGW) $(CPPFLAGS) $(CFLAGS) $(WARNINGS) -std=gnu17 -D_WIN32_WINNT=0x0601 -o $@ $< -lsetupapi -lwinusb

build/vpe-osc.exe: bridge/vpe_osc.c | build
	$(MINGW64) $(CPPFLAGS) $(CFLAGS) $(WARNINGS) -std=gnu17 -D_WIN32_WINNT=0x0601 -o $@ $< -lws2_32 -lversion -lm

build/vpe-hid.exe: tests/hid.c | build
	$(MINGW64) $(CPPFLAGS) $(CFLAGS) $(WARNINGS) -std=gnu17 -D_WIN32_WINNT=0x0601 -o $@ $< -lsetupapi -lhid

test: all build/usb-mock
	timeout 15s ./build/usb-mock
	python3 tests/test_rusticl.py
	python3 tests/test_launcher.py
	python3 tests/test_headset.py
	python3 tests/test_guided.py
	python3 tests/test_vrcft_start.py
	python3 tests/test_environment.py
	python3 tests/test_osc.py
	python3 tests/test_bridge.py

module:
	bash scripts/build-vrcft-module

vrcft/build/VpeBridgeModule.dll: vrcft/VpeBridgeModule/VpeBridgeModule.cs vrcft/VpeBridgeModule/VpeBridgeModule.csproj
	bash scripts/build-vrcft-module

VPE-VRCFT.zip: vrcft/build/VpeBridgeModule.dll vrcft/module.json
	python3 -m zipfile -c $@ $^

package: all VPE-VRCFT.zip
	python3 scripts/package.py $(BINARIES)

clean:
	rm -f $(BINARIES) build/usb-mock VPE-VRCFT.zip vrcft/build/VpeBridgeModule.dll

build/winusb-discovery.dll: shim/winusb.c shim/discover.c shim/observe.h shim/prp.h shim/winusb.def protocol.h | build
	$(MINGW) $(CPPFLAGS) $(CFLAGS) $(WARNINGS) -std=gnu17 -DVPE_DISCOVERY -D_WIN32_WINNT=0x0601 -shared -o $@ shim/winusb.c shim/discover.c shim/winusb.def -Wl,--kill-at -lws2_32

build/tobii_stream_engine.dll: shim/stream.c shim/stream.def shim/prp.h | build
	$(MINGW64) $(CFLAGS) $(WARNINGS) -shared -o $@ shim/stream.c shim/stream.def

build/vpe-stream.exe: tests/stream.c shim/prp.h | build
	$(MINGW64) $(CFLAGS) $(WARNINGS) -o $@ $<

build/libclplatformname.so: bridge/cl_platform_spoof.c | build
	$(CC) $(CFLAGS) $(WARNINGS) -shared -fPIC -o $@ $< -ldl -pthread

build/vpe-environment.exe: tests/environment.c | build
	$(MINGW64) $(CFLAGS) $(WARNINGS) -o $@ $<

build/vpe-opencl.dll: shim/vpe-opencl.def | build
	$(MINGW64) $(CFLAGS) -shared -o $@ $<
