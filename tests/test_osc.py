"""Exercise VRChat OSC validation and the timed headset diagnostic on loopback."""

import contextlib
import io
import runpy
import socket
import struct
import unittest
from pathlib import Path
from types import SimpleNamespace


LISTENER = runpy.run_path(str(Path(__file__).resolve().parents[1] / "scripts" / "osc-listen"))
GAZE = b"/tracking/eye/LeftRightVec\0\0,ffffff\0"
LIDS = b"/tracking/eye/EyesClosedAmount\0\0,f\0\0"
FORWARD = GAZE + struct.pack(">6f", 0, 0, 1, 0, 0, 1)
RIGHT = GAZE + struct.pack(">6f", 0.6, 0, 0.8, 0.6, 0, 0.8)
OPEN = LIDS + struct.pack(">f", 0)
BLINK = LIDS + struct.pack(">f", 1)


def receive(*packets, summary=0.05):
    args = SimpleNamespace(timeout=0.05, count=2, summary_seconds=summary)
    out, err = io.StringIO(), io.StringIO()
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as receiver, \
            socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sender, \
            contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        receiver.bind(("127.0.0.1", 0))
        for packet in packets:
            sender.sendto(packet, receiver.getsockname())
        result = LISTENER["listen"](receiver, args)
    return result, out.getvalue(), err.getvalue()


class OscTest(unittest.TestCase):
    def test_summary(self):
        code, out, err = receive(FORWARD, OPEN, RIGHT, BLINK)
        self.assertEqual(code, 0, err)
        self.assertIn("gaze 2, eyelids 2", out)
        self.assertIn("right X: 0.000 to 0.600", out)
        self.assertIn("closed: 0.000 to 1.000", out)

    def test_missing_channel_and_timeout(self):
        for packets in [(RIGHT,), (OPEN,), ()]:
            self.assertEqual(receive(*packets)[0], 1)

    def test_count_mode(self):
        code, out, err = receive(OPEN, FORWARD, summary=None)
        self.assertEqual(code, 0, err)
        self.assertEqual(len(out.splitlines()), 2)

    def test_live_requires_both_evidence_sources(self):
        live=runpy.run_path(str(Path(__file__).resolve().parents[1]/'scripts/live-check'))
        rx=live['Receiver']()
        events=['Client stage=initial rc=0','Client stage=release rc=0','Client stage=done rc=0']
        frames='Frames fresh=3 flagged=0 gaze=2 lids=1 read=0'
        outcome=live['outcome']
        self.assertFalse(outcome(events,frames,rx))
        rx.accept(FORWARD)
        rx.accept(RIGHT)
        self.assertFalse(outcome(events[:-1],frames,rx))
        self.assertFalse(outcome(events,None,rx))
        self.assertTrue(outcome(events,frames,rx))
        self.assertIn('blink_cycles=0',rx.summary())
        rx.accept(BLINK)
        rx.accept(OPEN)
        self.assertIn('blink_cycles=0',rx.summary())
        rx.accept(BLINK)
        rx.accept(OPEN)
        self.assertIn('blink_cycles=1',rx.summary())
        rx.accept(b'bad')
        self.assertFalse(outcome(events,frames,rx))

    def test_invalid_values(self):
        for packet in (LIDS + struct.pack(">f", 1.1), LIDS + struct.pack(">f", float("nan")),
                       GAZE + struct.pack(">6f", 0, 0, 1, 0, 0, -1),
                       GAZE + struct.pack(">6f", 0, 0, 0.5, 0, 0, 1),
                       OPEN[:-1], OPEN + b"\0", OPEN.replace(b",f", b",i")):
            with self.subTest(packet=packet):
                with self.assertRaises((ValueError, struct.error)):
                    LISTENER["decode"](packet)


if __name__ == "__main__":
    unittest.main()
