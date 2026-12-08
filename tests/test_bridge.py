import os
import math
import runpy
import secrets
import selectors
import socket
import socketserver
import struct
import subprocess
import tempfile
import threading
from contextlib import contextmanager
from pathlib import Path


BUILD = Path(__file__).resolve().parents[1] / "build"
DECODE_OSC = runpy.run_path(str(BUILD.parent / "scripts" / "osc-listen"))["decode"]
MAGIC = 0x31504556
REQUEST = struct.Struct("<IIIII8s32s")
REPLY = struct.Struct("<IiI")
DEVICE_DESCRIPTOR = bytes.fromhex("120100020000004004210f02000101020001")
INTERFACE_DESCRIPTOR = bytes.fromhex("0904000002ff000000")


def read_exact(connection, size):
    message = bytearray()
    while len(message) < size:
        part = connection.recv(size - len(message))
        if not part:
            raise EOFError(f"short read ({len(message)} of {size})")
        message.extend(part)
    return bytes(message)


def request(port, token, operation, length=0, argument=0):
    with socket.create_connection(("127.0.0.1", port), timeout=3) as connection:
        connection.sendall(REQUEST.pack(MAGIC, operation, length, 0, argument, bytes(8), token))
        return REPLY.unpack(read_exact(connection, REPLY.size))


@contextmanager
def native_bridge(token):
    env = dict(os.environ, VPE_BRIDGE_TOKEN=token.decode())
    with subprocess.Popen([BUILD / "usb-bridge", "0"], env=env, stdout=subprocess.PIPE) as helper:
        try:
            with selectors.DefaultSelector() as selector:
                selector.register(helper.stdout, selectors.EVENT_READ)
                if not selector.select(5):
                    raise TimeoutError("USB helper did not announce readiness")
            ready, port = helper.stdout.readline().decode().split()
            assert ready == "READY"
            yield int(port)
        finally:
            helper.terminate()
            helper.wait(timeout=5)
    assert helper.returncode == 0


class EyechipFixture(socketserver.ThreadingTCPServer):
    daemon_threads = True

    def __init__(self, token):
        super().__init__(("127.0.0.1", 0), MockEyechip)
        self.token = token
        self.reads = 0
        self.raw_reads = 0
        self.stream_ready = threading.Event()
        self.release_stream = threading.Event()
        self.operations = set()
        self.lock = threading.Lock()
        self.errors = []


class MockEyechip(socketserver.BaseRequestHandler):
    def reply(self, status, length=0, payload=b""):
        self.request.sendall(REPLY.pack(MAGIC, status, length) + payload)

    def handle(self):
        try:
            self.request.settimeout(4)
            data = self.request.recv(1, socket.MSG_PEEK)
            if not data:
                return
            self.handle_operation()
        except (BrokenPipeError, ConnectionResetError, EOFError):
            return  # CancelIoEx may close the connection before the request arrives.
        except Exception as error:
            self.server.errors.append(repr(error))

    def handle_operation(self):
        magic, op, length, timeout, arg, setup, token = REQUEST.unpack(
            read_exact(self.request, REQUEST.size)
        )
        assert magic == MAGIC and token == self.server.token
        with self.server.lock:
            self.server.operations.add(op)
        if op in (1, 2):
            assert length == 0
            self.reply(0)
        elif op == 3:
            assert arg == 0
            self.reply(0, len(INTERFACE_DESCRIPTOR), INTERFACE_DESCRIPTOR)
        elif op == 4:
            assert arg == 0x83 and length == 8
            with self.server.lock:
                self.server.reads += 1
                read_number = self.server.reads
            if read_number == 1:
                self.reply(0, 4, b"gaze")
            else:
                assert self.request.recv(1) == b"", "cancelled worker kept bridge socket open"
        elif op == 5:
            assert arg == 5 and timeout == 5000
            if length == 2:
                assert read_exact(self.request, length) == b"go"
                self.server.release_stream.set()
            else:
                assert length == 5 and read_exact(self.request, length) == b"hello"
            self.reply(0, length)
        elif op == 6:
            assert length == int.from_bytes(setup[6:8], "little")
            if setup == bytes.fromhex("8006030300008000"):
                self.reply(-9)  # Device stalls the request with LANGID zero.
            else:
                payload = {
                    "8006000100001200": DEVICE_DESCRIPTOR,
                    "800600030000ff00": bytes.fromhex("04031504"),
                    "8006030315048000": bytes.fromhex("060358005900"),
                }[setup.hex()]
                self.reply(0, len(payload), payload)
        elif op == 7:
            assert arg == 0x83 and length == 16384 and timeout == 0
            with self.server.lock:
                index = self.server.raw_reads
                self.server.raw_reads += 1
            assert index < 4, "queued cancellation reached USB"
            self.reply(1)  # libusb_submit_transfer accepted this URB.
            if index == 3:
                self.server.stream_ready.set()
            assert self.server.stream_ready.wait(4), "RAW_IO reads were serialized"
            if index == 0:
                assert self.server.release_stream.wait(4)
            self.reply(0, 1, bytes([index]))
        else:
            raise AssertionError(f"unexpected bridge operation {op}")


def wine_probe(token):
    with EyechipFixture(token) as fixture, tempfile.TemporaryDirectory(prefix="vpe-test-") as temporary:
        thread = threading.Thread(target=fixture.serve_forever, daemon=True)
        thread.start()
        env = dict(
            os.environ,
            WINEPREFIX=temporary,
            WINEARCH="win64",
            WINEDEBUG="-all",
            WINEDLLOVERRIDES="winusb=n,b;mscoree,mshtml,winemenubuilder.exe=d",
            VPE_BRIDGE_PORT=str(fixture.server_address[1]),
            VPE_BRIDGE_TOKEN=token.decode(),
            VPE_TRACE="1",
        )
        try:
            subprocess.run(["wine", BUILD / "vpe-probe.exe", "--mock"], env=env, check=True, timeout=90)
            subprocess.run(["wine", BUILD / "vpe-osc.exe", "--self-test"], env=env, check=True, timeout=30)
            capture_osc(env)
        finally:
            subprocess.run(["wineserver", "-k"], env=env, timeout=10, check=False)
            subprocess.run(["wineserver", "-w"], env=env, timeout=10, check=False)
            fixture.shutdown()
            thread.join(timeout=5)
        assert not fixture.errors, fixture.errors
        assert fixture.operations == set(range(1, 8)), fixture.operations
        assert fixture.reads == 2, fixture.reads
        assert fixture.raw_reads == 4, fixture.raw_reads


def capture_osc(env):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as receiver:
        receiver.bind(("127.0.0.1", 0))
        receiver.settimeout(4)
        port = str(receiver.getsockname()[1])
        subprocess.run(["wine", BUILD / "vpe-osc.exe", "--test-send", port], env=env, check=True, timeout=30)
        messages = dict(DECODE_OSC(receiver.recv(1024)) for _ in range(2))
    gaze = messages["/tracking/eye/LeftRightVec"]
    assert all(math.isclose(a, b, abs_tol=1e-6) for a, b in zip(gaze, (0.6, 0, 0.8, -0.8, 0, 0.6)))
    assert messages["/tracking/eye/EyesClosedAmount"] == (0.5,)
    print("Received and decoded two synthetic-source OSC datagrams over localhost UDP.")


if __name__ == "__main__":
    token = secrets.token_hex(16).encode()
    with native_bridge(token) as port:
        assert request(port, token, 1) in ((MAGIC, -4, 0), (MAGIC, 0, 0))
        assert request(port, b"0" * 32, 1) == (MAGIC, -3, 0)
        assert request(port, token, 99) == (MAGIC, -2, 0)
        assert request(port, token, 3) == (MAGIC, -2, 0)
        assert request(port, token, 7, 16384, 0x03) == (MAGIC, -2, 0)
        assert request(port, token, 7, 16384, 0x83) == (MAGIC, -4, 0)
        assert request(port, token, 7, 1048577, 0x83) == (MAGIC, -2, 0)
    print("Native helper discovery, authentication and validation passed.", flush=True)
    wine_probe(token)
