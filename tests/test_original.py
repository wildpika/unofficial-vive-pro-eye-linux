"""Run the original Tobii service against a late-arriving synthetic EyeChip."""

import os
import secrets
import socketserver
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

from test_bridge import DEVICE_DESCRIPTOR, INTERFACE_DESCRIPTOR, MAGIC, REPLY, REQUEST, read_exact


SERVICE = "Tobii VRU02 Runtime"
SERVICE_FILENAME = "platform_runtime_VR4U2P2_service.exe"
SERVICE_DIRECTORY = "drive_c/Program Files (x86)/Tobii/Tobii VRU02 Runtime"
WINDOWS_SERVICE_PATH = rf"C:\Program Files (x86)\Tobii\Tobii VRU02 Runtime\{SERVICE_FILENAME}"
APP_OVERRIDES = rf"HKCU\Software\Wine\AppDefaults\{SERVICE_FILENAME}\DllOverrides"
# The service filters for VRU02* and reads iSerialNumber before opening a stream.
DEVICE = DEVICE_DESCRIPTOR[:16] + b"\x03\x01"
SERIAL = "VRU02-TEST-001".encode("utf-16le")
STRING = bytes((len(SERIAL) + 2, 3)) + SERIAL


class OriginalFixture(socketserver.ThreadingTCPServer):
    daemon_threads = True

    def __init__(self, token):
        super().__init__(("127.0.0.1", 0), OriginalRequest)
        self.token = token
        self.operations = set()
        self.probes = 0
        self.pending_reads = 0
        self.serial_requested = False
        self.vendor_request = False
        self.complete = threading.Event()
        self.lock = threading.Lock()
        self.errors = []


class OriginalRequest(socketserver.BaseRequestHandler):
    def handle(self):
        self.request.settimeout(4)
        try:
            magic, op, length, _, arg, setup, token = REQUEST.unpack(read_exact(self.request, REQUEST.size))
            assert magic == MAGIC and token == self.server.token
            data = b""
            status = 0
            if op == 1:
                with self.server.lock:
                    self.server.probes += 1
                    # Both initial scans (Tobii and USB) miss the tracker.
                    if self.server.probes <= 2:
                        status = -4
            elif op == 2:
                assert self.server.probes > 2
            elif op == 3:
                assert arg == 0 and length == len(INTERFACE_DESCRIPTOR)
                data = INTERFACE_DESCRIPTOR
            elif op == 6 and setup == bytes.fromhex("8006000100001200"):
                data = DEVICE
            elif op == 6 and setup == bytes.fromhex("8006030300008000"):
                data = STRING
                self.server.serial_requested = True
            elif op == 6 and (setup[0] & 0x60) == 0x40:
                assert length == int.from_bytes(setup[6:], "little")
                if not setup[0] & 0x80:
                    read_exact(self.request, length)
                self.server.vendor_request = True
                status = -9  # No emulation of proprietary firmware commands.
            elif op == 7:
                assert arg == 0x83 and length == 16384, (arg, length)
                status = 1  # Submitted. Keep the read pending until cancelled.
            else:
                raise AssertionError((op, length, setup.hex()))
            self.request.sendall(REPLY.pack(MAGIC, status, len(data)) + data)
            with self.server.lock:
                self.server.operations.add(op)
                if op == 7:
                    self.server.pending_reads += 1
                if (self.server.operations >= {1, 2, 3, 6, 7} and self.server.serial_requested
                        and self.server.vendor_request and self.server.pending_reads >= 4):
                    self.server.complete.set()
            if op == 7:
                try:
                    self.request.settimeout(30)
                    assert self.request.recv(1) == b""
                finally:
                    with self.server.lock:
                        self.server.pending_reads -= 1
        except (BrokenPipeError, ConnectionResetError, EOFError):
            return
        except Exception as error:
            self.server.errors.append(repr(error))
            self.server.complete.set()


def main(installer):
    project = Path(__file__).resolve().parents[1]
    runner = project / "scripts" / "vpe"
    token = secrets.token_hex(16).encode()
    with OriginalFixture(token) as fixture, tempfile.TemporaryDirectory(prefix="vpe-original-") as temporary:
        state = Path(temporary)
        prefix = state / "compatdata" / "pfx"
        env = dict(os.environ, VPE_STATE_DIR=str(state), WINEPREFIX=str(prefix), WINEARCH="win64",
                   WINEDEBUG="-all", WINEDLLOVERRIDES="mscoree,mshtml,winemenubuilder.exe=d")
        for key in ("VPE_PROTON", "VPE_BRIDGE_TOKEN", "VPE_BRIDGE_PORT"):
            env.pop(key, None)

        def wine(*args):
            return subprocess.run(["wine", *args], env=env, check=True, timeout=90)

        thread = threading.Thread(target=fixture.serve_forever, daemon=True)
        thread.start()
        sentinel = None
        try:
            subprocess.run(["bash", runner, "prepare", Path(installer).resolve()], env=env, check=True, timeout=90)
            assert not (prefix / "drive_c/Program Files/VIVE/SRanipal/DriverInstaller.msi").exists()
            config = prefix / SERVICE_DIRECTORY / "vpe-bridge.conf"
            config.write_text(f"{fixture.server_address[1]}\n{token.decode()}\n1\n", encoding="ascii")
            wine("reg.exe", "add", APP_OVERRIDES, "/v", "winusb", "/t", "REG_SZ", "/d", "native,builtin", "/f")
            wine("sc.exe", "create", SERVICE, "binPath=", f'"{WINDOWS_SERVICE_PATH}"', "start=", "demand")
            # Wine may shut down all services after the final desktop client
            # exits. Keep one alive, as sr_runtime.exe would be in a real run.
            sentinel = subprocess.Popen(["wine", "cmd.exe", "/Q", "/D"], env=env,
                                        stdin=subprocess.PIPE, stdout=subprocess.DEVNULL)
            wine("sc.exe", "start", SERVICE)
            assert fixture.complete.wait(20), (fixture.operations, fixture.probes, fixture.pending_reads, fixture.errors)
            assert not fixture.errors, fixture.errors
            print("Original Tobii service detected late arrival, read the serial and interface, "
                  "and submitted vendor control requests and four 16 KiB RAW_IO reads.", flush=True)
        finally:
            subprocess.run(["wine", "sc.exe", "stop", SERVICE], env=env, timeout=15, check=False)
            subprocess.run(["wineserver", "-k"], env=env, timeout=10, check=False)
            subprocess.run(["wineserver", "-w"], env=env, timeout=10, check=False)
            if sentinel is not None:
                sentinel.communicate(timeout=10)
            fixture.shutdown()
            thread.join(timeout=5)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("Usage: python3 tests/test_original.py HTC-VIVE_SRanipalInstaller.msi")
    main(sys.argv[1])
