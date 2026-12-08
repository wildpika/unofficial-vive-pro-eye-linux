"""Linux launcher regressions, with a recording stand-in for Proton."""
import contextlib
import fcntl
import io
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import tempfile
import unittest


SCRIPTS = Path(__file__).resolve().parents[1] / "scripts"


class LauncherTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix="vpe test ")
        self.addCleanup(directory.cleanup)
        self.state = root = Path(directory.name)
        self.proton = root / "Proton mock"
        self.proton.write_text('#!/bin/bash\nprintf "%s\\n" "$@" "$PROTON_ENABLE_HIDRAW" '
                               '"$STEAM_COMPAT_DATA_PATH" "$VR_OVERRIDE" > "$VPE_STATE_DIR/record"\n')
        self.proton.chmod(0o700)
        self.vr = root / "another library/SteamVR"
        client = self.vr / "bin/linux64/vrclient.so"
        client.parent.mkdir(parents=True)
        client.touch()
        self.registry = root / "openvrpaths.vrpath"
        self.registry.write_text(json.dumps({"runtime": ["/missing", str(self.vr)]}))
        self.env = dict(os.environ, VPE_STATE_DIR=str(root), VPE_PROTON=str(self.proton),
                        VPE_STEAM_DIR=str(root), VR_PATHREG_OVERRIDE=str(self.registry),
                        PROTON_ENABLE_HIDRAW="0x1111/0x2222")
        for name in ("VR_OVERRIDE", "PROTON_DISABLE_HIDRAW"):
            self.env.pop(name, None)

    def invoke(self, script, *args, success=True):
        result = subprocess.run(["bash", SCRIPTS / script, *args], text=True, timeout=10,
                                capture_output=True, env=self.env)
        self.assertEqual(result.returncode == 0, success, result)
        return result.stdout + result.stderr

    def test_beginner_menu(self):
        root = self.state / "extracted folder"
        (root / "scripts").mkdir(parents=True)
        (root / "build").mkdir()
        (root / "build/usb-bridge").touch(mode=0o700)
        launcher = root / "Start-Eye-Tracking.sh"
        shutil.copyfile(SCRIPTS.parent / launcher.name, launcher)
        (root / "scripts/vpe").write_text(r"""
echo "$*" >> "$VPE_STATE_DIR/actions"
if [[ $1 == run ]]; then
    trap 'touch "$VPE_STATE_DIR/stopped"; exit' TERM
    printf '%s\n%s\n' "$$" "$VPE_PROTON" > "$VPE_STATE_DIR/session"
    while true; do sleep .05; done
fi
""")
        (root / "scripts/calibration").write_text('echo "calibration $*" >> "$VPE_STATE_DIR/actions"\n')
        # No MSI extraction or vendor downloads in this unit test.
        for tool in ("msiextract", "curl"):
            stub = root / tool
            stub.write_text("#!/bin/bash\nexit 1\n")
            stub.chmod(0o700)
        env = dict(self.env, HOME=str(self.state), PATH=f"{root}:{os.environ['PATH']}")
        env.pop("VPE_STEAM_DIR")
        env.pop("VPE_PROTON")
        proton = self.state / ".local/share/Steam/steamapps/common/Proton 11.0/proton"
        proton.parent.mkdir(parents=True)
        proton.touch(mode=0o700)
        result = subprocess.run(["bash", launcher], cwd=self.state, text=True, capture_output=True,
                                env=env, input="4\n1\n2\n5\n3\n", timeout=10)
        self.assertEqual(result.returncode, 0, result)
        self.assertIn("Live gaze detected", result.stdout)
        self.assertEqual((self.state / "actions").read_text().splitlines(), [
            "prepare", "calibration --check", "run", "check-session", "calibration --consent",
            "calibration ", "osc --probe", "status", "hid", "osc --port 9000"])
        self.assertTrue((self.state / "stopped").exists())

        (root/'scripts/vrcft-feed').write_text("open('../actions','a').write('VRCFT feed\\n')")
        result = subprocess.run(["bash", launcher], cwd=self.state, text=True, capture_output=True,
                                env=env, input="6\n", timeout=10)
        self.assertEqual(result.returncode, 0, result)
        self.assertEqual((self.state / "actions").read_text().splitlines()[-1], "VRCFT feed")

        for only, report in (("1","VPE-SERVICE.txt"),("0","VPE-RESULT.txt")):
            script = root / "scripts/vpe"
            script.write_text(script.read_text().replace('if [[ $1 == run ]]', 'if [[ $1 == stream ]]; then echo "VPE enumerate=0 found=0"; echo "private line"; exit 6; fi\nif [[ $1 == run || $1 == service ]]'))
            result = subprocess.run(["bash", launcher], cwd=self.state, text=True, capture_output=True,
                                    env=dict(env,VPE_DISCOVERY="1",VPE_SERVICE_ONLY=only),input="q\n", timeout=10)
            self.assertEqual(result.returncode, 0, result)
            text = (root / report).read_text()
            self.assertIn("VPE exit=6",text)
            self.assertNotIn("private line",text)

    def test_proton_hid_and_conflicts(self):
        self.invoke("vpe", "hid")
        recorded = (self.state / "record").read_text().splitlines()
        self.assertEqual(recorded[0], "run")
        self.assertTrue(recorded[1].endswith("/build/vpe-hid.exe"))
        self.assertEqual(recorded[2:4], ["0x1111/0x2222,0x0bb4/0x0309", str(self.state / "compatdata")])
        self.env["PROTON_DISABLE_HIDRAW"] = "0x0BB4/0x0309"
        self.assertIn("blocks", self.invoke("vpe", "hid", success=False))

    def test_session_ownership(self):
        session = self.state / "session"
        session.write_text(f"{os.getpid()}\n{self.proton}\n")
        self.invoke("vpe", "check-session", success=False)
        with (self.state / "bridge.lock").open("w") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            self.invoke("vpe", "check-session")
            self.env.pop("VPE_PROTON")
            self.assertIn("same VPE_PROTON", self.invoke("vpe", "check-session", success=False))
            self.invoke("vpe", "prepare", success=False)
            self.assertTrue(session.exists())

    def test_valve_registry_and_both_vendor_apps(self):
        for folder, app, args in (("eye_calibration", "EyeCalibration", []),
                                  ("eye_eula", "EyeEULA", ["--consent"])):
            base = self.state / "compatdata/pfx/drive_c/Program Files/VIVE/SRanipal/tools" / folder
            files = [f"{app}.exe", "UnityPlayer.dll", f"{app}_Data/globalgamemanagers",
                     f"{app}_Data/Managed/Assembly-CSharp.dll", f"{app}_Data/Plugins/openvr_api.dll",
                     "MonoBleedingEdge/EmbedRuntime/mono-2.0-bdwgc.dll"]
            if not args:
                files.append(f"{app}_Data/Plugins/SRanipal.dll")
            for name in files:
                path = base / name
                path.parent.mkdir(exist_ok=True, parents=True)
                path.touch()
            self.assertIn(str(self.vr), self.invoke("calibration", "--check", *args))
            self.invoke("calibration", *args, success=False)
            with (self.state / "bridge.lock").open("w") as lock:
                fcntl.flock(lock, fcntl.LOCK_EX)
                (self.state / "session").write_text(f"{os.getpid()}\n{self.proton}\n")
                self.invoke("calibration", *args)
            recorded = (self.state / "record").read_text().splitlines()
            self.assertEqual(recorded[1], str(base / f"{app}.exe"))
            self.assertEqual(recorded[-1], str(self.vr))
        self.registry.write_text("{")
        self.invoke("calibration", "--check", success=False)

    def test_sysfs(self):
        inspect = runpy.run_path(str(SCRIPTS / "device-status"))["inspect"]
        sysfs, dev = self.state / "sys", self.state / "dev"
        for idx, vid, pid in [(1, "0bb4", "0309"), (2, "2104", "020f"), (3, "0bb4", "0350")]:
            device = sysfs / f"bus/usb/devices/1-{idx}"
            device.mkdir(parents=True)
            for key, value in dict(idVendor=vid, idProduct=pid, busnum="1", devnum=str(idx)).items():
                (device / key).write_text(value)
            if idx != 2:
                raw = sysfs / f"class/hidraw/hidraw{idx}"
                raw.parent.mkdir(parents=True, exist_ok=True)
                (device / "interface").mkdir()
                raw.symlink_to(device / "interface")
        (dev / "bus/usb/001").mkdir(parents=True)
        (dev / "bus/usb/001/002").touch()
        (dev / "hidraw1").touch()
        with contextlib.redirect_stdout(io.StringIO()) as out:
            inspect(sysfs, dev)
        self.assertIn("hidraw1 read/write", out.getvalue())
        self.assertNotIn("hidraw3", out.getvalue())
        self.assertIn("/001/002 read/write", out.getvalue())


if __name__ == "__main__":
    unittest.main()
