"""Simulate vendor tools only. No flags in a user profile are modified."""
import getpass
import os
from pathlib import Path
import pty
import select
import shutil
import subprocess
import tempfile
import time
import unittest

SRC=Path(__file__).resolve().parents[1]

class Guided(unittest.TestCase):
    def setUp(self):
        td=tempfile.TemporaryDirectory()
        self.addCleanup(td.cleanup)
        self.root=root=Path(td.name)
        for folder in ('scripts','build','steam/steamapps'): (root/folder).mkdir(parents=True)
        for f in ('Start-Setup.sh','Start-Headset.sh','Start-Eye-Tracking.sh','scripts/htc-report','scripts/session-events'):
            shutil.copyfile(SRC/f,root/f)
        # Shorten just the five-second dashboard closing interval in the fixture.
        launcher=root/'Start-Eye-Tracking.sh'
        launcher.write_text(launcher.read_text().replace('        sleep 5\n','        sleep .05\n'))
        for f in ('build/usb-bridge' ,'wine','proton','msiextract','curl'): (root/f).touch(mode=0o700)
        self.env=dict(os.environ,PATH=str(root)+':'+os.environ['PATH'],XDG_STATE_HOME=td.name,
                      VPE_STEAM_DIR=td.name+'/steam',VPE_PROTON=td.name+'/proton',HOME=td.name)
        (root/'scripts/vpe').write_text(r'''
echo "$*" >> actions
case $1 in
prepare) mkdir -p "$VPE_STATE_DIR";;
run)
    python3 scripts/htc-report begin "$VPE_STATE_DIR" "${VPE_PROTON:+proton}"
    if [[ -n $TEST_GPU ]]; then
        echo "profile $SteamGameId $PROTON_VR_RUNTIME ${VPE_CL_VERIFIED:-0}" >> actions
    fi
    trap 'exit 0' TERM
    echo "$$" > "$VPE_STATE_DIR/session"
    while true; do
        echo '[2] Connected to platform module with build version PRIVATE'
        echo '[0] ERROR [prp-client] prp_client_timesync::context_t PRIVATE' >&2
        echo 'device.cpp(1038): error "DEVICE_ERROR_OPERATION_FAILED" (00000007) in function "device_timesync"' >&2
        echo 'USB bridge: authenticated EyeChip discovery: LIBUSB_ERROR_NO_DEVICE' >&2
        sleep .05
    done ;;
stream) echo 'VPE enumerate=0 found=1';;
osc) echo 'Two fresh binocular gaze samples received.';;
esac
''')
        (root/'scripts/calibration').write_text(r'''
echo "tool $*" >> actions
if [[ $1 == --check ]]; then exit 0; fi
if [[ $1 == --runtime-path ]]; then echo "/Steam Library/SteamVR"; exit 0; fi
if [[ $1 == --environment ]]; then
    mkdir -p "$VPE_STATE_DIR/compatdata/pfx/drive_c/vpe-logs"
    printf 'OpenVR game_id=1 vr_state=1 extensions=1 hmd=1\nOpenCL host_pair=1\nOpenCL rc=0 platforms=1 gpu=1 named_gpu=%d rusticl_gpu=1\nOpenVR overlay_error=0\n' "$TEST_GPU" > "$VPE_STATE_DIR/compatdata/pfx/drive_c/vpe-logs/environment.txt"
    exit 0
fi
if [[ $TEST_STUCK == 1 && $1 == --consent ]]; then
    log="$VPE_STATE_DIR/compatdata/pfx/drive_c/vpe-logs"
    mkdir -p "$log"
    echo 'Write config value: [Section=UserConfig, Key=AcceptEULA, Value=1] -> Result: False ; Error code: 5 PRIVATE' > "$log/EyeEULA.log"
    exec sleep 45
fi
if [[ $TEST_DECLINE == 1 ]]; then exit 1; fi
if [[ $TEST_ABORT == 1 && $1 != --consent ]]; then
    log="$VPE_STATE_DIR/compatdata/pfx/drive_c/vpe-logs"
    mkdir -p "$log"
    echo 'EyeCalibration is aborted because dashboard is activated. PRIVATE' > "$log/EyeCalibration.log"
    echo '[SRanipal] Initial Eye : -5' >> "$log/EyeCalibration.log"
    exit 1
fi
if [[ $1 == --consent ]]; then flag=0; else flag=1; fi
cfg="$VPE_STATE_DIR/compatdata/pfx/drive_c/users/$TEST_USER/AppData/LocalLow/HTC Corporation/SR_Config"
mkdir -p "$cfg"
printf '[UserConfig]\nAcceptEULA=1\nEnableEyeTracking=1\n[CalibrationLog]\nEverCalibrated=%d\n' "$flag" > "$cfg/SRanipalConfig.ini"
if [[ $TEST_LINGER == 1 && $1 == --consent ]]; then exec sleep 45; fi
''')
        self.env['TEST_USER']=getpass.getuser()

    def guided(self,runner='wine'):
        if runner=='proton': self.env['TEST_USER']='steamuser'
        result=subprocess.run(['bash','Start-Setup.sh',runner],cwd=self.root,env=self.env,
            stdin=subprocess.DEVNULL,capture_output=True,timeout=18,text=True)
        self.assertNotIn('Choose a number',result.stdout)
        self.assertNotIn('PRIVATE',result.stdout+result.stderr)
        actions=(self.root/'actions').read_text().splitlines()
        self.assertNotIn('stream',actions)
        report=(self.root/('VPE-'+runner.upper()+'.txt')).read_text()
        self.assertNotIn('PRIVATE',report)
        for token in ('client_connected=', 'device_sync_error=', 'bridge_missing=', 'prp_sync_error='):
            self.assertIn(token,report)
        return result,actions,report

    def test_private_live_receiver(self):
        for f in ('Start-Live-Test.sh','scripts/osc-listen','scripts/live-check'):
            shutil.copyfile(SRC/f,self.root/f)
        self.env['TEST_USER']='steamuser'
        cfg=self.root/'vive-pro-eye-proton-test/compatdata/pfx/drive_c/users/steamuser/AppData/LocalLow/HTC Corporation/SR_Config'
        cfg.mkdir(parents=True)
        (cfg/'SRanipalConfig.ini').write_text('[UserConfig]\nAcceptEULA=1\nEnableEyeTracking=1\n[CalibrationLog]\nEverCalibrated=1\n')
        script=self.root/'scripts/vpe'
        script.write_text(script.read_text().replace('osc) echo', 'osc) exec python3 fake.py "$2" "$3"; echo'))
        (self.root/'fake.py').write_text(r"""
import sys,os,struct,socket
from pathlib import Path
port=int(sys.argv[2])
assert sys.argv[1]=='--verify' and port not in (9000,9100)
f=Path(os.environ['VPE_STATE_DIR'])/'compatdata/pfx/drive_c/vpe-logs/live.txt'
sock=socket.socket(socket.AF_INET,socket.SOCK_DGRAM)
for x,closed in [(0,0),(.6,1),(0,0)]:
    sock.sendto(b'/tracking/eye/LeftRightVec\0\0,ffffff\0'+struct.pack('>6f',x,0,.8 if x else 1,x,0,.8 if x else 1),('127.0.0.1',port))
    sock.sendto(b'/tracking/eye/EyesClosedAmount\0\0,f\0\0'+struct.pack('>f',closed),('127.0.0.1',port))
f.write_text('PRIVATE\nClient stage=initial rc=0\nFrames fresh=3 flagged=3 gaze=3 lids=3 read=0\nValid left_gaze=3 right_gaze=3 left_lids=3 right_lids=3 flagged_gaze=3 flagged_lids=3\nClient stage=release rc=0\nClient stage=done rc=0\n')
""")
        result=subprocess.run(['bash','Start-Live-Test.sh'],cwd=self.root,env=self.env,
            stdin=subprocess.DEVNULL,capture_output=True,timeout=12,text=True)
        self.assertEqual(result.returncode,0,result)
        report=(self.root/'VPE-PROTON.txt').read_text()
        self.assertIn('Local OSC gaze=3 lids=3 invalid=0 horizontal_change=1 vertical_change=0 blink_cycles=1',report)
        self.assertNotIn('PRIVATE',report)
        self.assertIn('Live OSC check exit=0',report)
        self.assertIn('flagged_gaze=3 flagged_lids=3',report)
        archived=list((self.root/'VPE-runs').glob('*.txt'))
        self.assertEqual(len(archived),1)
        self.assertEqual(archived[0].read_text(),report)
        again=subprocess.run(['bash','Start-Live-Test.sh'],cwd=self.root,env=self.env,
            stdin=subprocess.DEVNULL,capture_output=True,timeout=12,text=True)
        self.assertEqual(again.returncode,0,again)
        self.assertEqual(len(list((self.root/'VPE-runs').glob('*.txt'))),2)
        self.assertEqual(archived[0].read_text(),report)
        self.assertNotIn('Calibration requested',report)
        self.assertNotIn('Consent requested',report)

    def test_start_vrcft(self):
        shutil.copyfile(SRC/'Start-VRCFT.sh',self.root/'Start-VRCFT.sh')
        (self.root/'scripts/vrcft-feed').write_text("import sys\nopen('actions','a').write('VRCFT '+str(sys.argv[1:])+'\\n')\n")
        self.env['TEST_USER']='steamuser'
        result=subprocess.run(['bash','Start-VRCFT.sh'],cwd=self.root,env=self.env,
            stdin=subprocess.DEVNULL,capture_output=True,timeout=12,text=True)
        self.assertEqual(result.returncode,0,result)
        actions=(self.root/'actions').read_text().splitlines()
        self.assertEqual(actions[0],"VRCFT ['--connect']")
        self.assertIn('VRCFT []',actions)
        self.assertFalse(any(a.startswith('osc ') or a=='stream' for a in actions))

    def test_direct_shortcut(self):
        shutil.copyfile(SRC/'Start-VRChat.sh',self.root/'Start-VRChat.sh')
        self.env['TEST_USER']='steamuser'
        result=subprocess.run(['bash','Start-VRChat.sh'],cwd=self.root,env=self.env,
            stdin=subprocess.DEVNULL,capture_output=True,timeout=12,text=True)
        self.assertEqual(result.returncode,0,result)
        actions=(self.root/'actions').read_text().splitlines()
        self.assertEqual([x for x in actions if x.startswith('osc ')],['osc --port 9000'])
        self.assertNotIn('stream',actions)

    def test_setup_wine(self):
        result,actions,report=self.guided()
        self.assertEqual(result.returncode,0,result)
        self.assertEqual([x for x in actions if x.startswith(('tool','osc'))],['tool --consent','tool ','osc --probe'])
        self.assertIn('SRanipal probe exit=0',report)

    def test_setup_proton(self):
        result,actions,report=self.guided('proton')
        self.assertEqual(result.returncode,0,result)
        self.assertIn('Calibration exit=0',report)

    def test_proton_preflight(self):
        for f in ('scripts/environment-report','scripts/host-opencl'):
            shutil.copyfile(SRC/f,self.root/f)
        (self.root/'build/vpe-environment.exe').touch()
        self.env.update(SteamGameId='12345',TEST_GPU='1')
        result,actions,report=self.guided('proton')
        self.assertIn('profile 12345 /Steam Library/SteamVR 1',actions)
        self.assertIn('vr_state=1 extensions=1 hmd=1',report)
        self.env.update(TEST_GPU='0')
        result,actions,report=self.guided('proton')
        self.assertIn('profile 12345 /Steam Library/SteamVR 0',actions)

    def test_lingering_consent_launcher(self):
        self.env['TEST_LINGER']='1'
        result,actions,report=self.guided('proton')
        self.assertEqual(result.returncode,0,result)
        self.assertIn('Consent saved while launcher active',report)
        self.assertEqual(actions.count('tool '),1)
        self.assertIn('Setup finished exit=0',report)

    def test_dashboard_abort(self):
        self.env['TEST_ABORT']='1'
        result,actions,report=self.guided('proton')
        self.assertNotEqual(result.returncode,0)
        self.assertIn('dashboard_abort',report)
        self.assertIn('initial=-5',report)
        self.assertNotIn('osc --probe',actions)
        self.assertIn('Setup finished exit=1',report)

    def test_previously_accepted(self):
        cfg=self.root/'vive-pro-eye-proton-test/compatdata/pfx/drive_c/users/steamuser/AppData/LocalLow/HTC Corporation/SR_Config'
        cfg.mkdir(parents=True)
        (cfg/'SRanipalConfig.ini').write_text('[UserConfig]\nAcceptEULA=1\nEnableEyeTracking=1\n')
        result,actions,report=self.guided('proton')
        self.assertEqual(result.returncode,0,result)
        self.assertNotIn('tool --consent',actions)
        self.assertEqual(actions.count('tool '),1)
        self.assertIn('Calibration exit=0',report)

    def test_report_during_unfinished_prompt(self):
        env=dict(self.env,TEST_STUCK='1',TEST_USER='steamuser')
        proc=subprocess.Popen(['bash','Start-Setup.sh','proton'],cwd=self.root,env=env,
                              stdin=subprocess.DEVNULL,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        try:
            path=self.root/'VPE-PROTON.txt'
            until=time.monotonic()+9
            while not path.exists() or 'config_write_error' not in path.read_text():
                self.assertLess(time.monotonic(),until)
                time.sleep(.1)
            self.assertIsNone(proc.poll())
            self.assertNotIn('PRIVATE',path.read_text())
            self.assertNotIn('Calibration requested',path.read_text())
        finally:
            proc.terminate()
            proc.wait(timeout=6)
        self.assertIn('Setup interrupted',path.read_text())

    def test_declined(self):
        self.env['TEST_DECLINE']='1'
        result,actions,report=self.guided()
        self.assertNotEqual(result.returncode,0)
        self.assertIn('Consent not confirmed',report)
        self.assertNotIn('tool ',actions)
        self.assertNotIn('osc --probe',actions)

    def test_keyboard_during_output(self):
        master,slave=pty.openpty()
        proc=subprocess.Popen(['bash','Start-Headset.sh'],cwd=self.root,env=self.env,
                              stdin=slave,stdout=slave,stderr=slave)
        os.close(slave)
        output=bytearray()
        def until(token):
            deadline=time.monotonic()+8
            start=len(output)
            while token not in output[start:]:
                self.assertLess(time.monotonic(),deadline,output)
                if select.select([master],[],[],.2)[0]: output.extend(os.read(master,4096))
        try:
            until(b'connection > ')
            os.write(master,b'1\n')
            until(b'press Enter > ')
            time.sleep(.45)
            self.assertIsNone(proc.poll())
            os.write(master,b'4\n')
            until(b'Consent exit=0')
            os.write(master,b'q\n')
            self.assertEqual(proc.wait(timeout=5),0)
            self.assertNotIn(b'PRIVATE',output)
            self.assertNotIn(b'Connected to platform module',output)
            self.assertEqual((self.root/'actions').read_text().splitlines().count('tool --consent'),1)
        finally:
            if proc.poll() is None: proc.terminate(); proc.wait(timeout=5)
            os.close(master)
if __name__=='__main__': unittest.main()
