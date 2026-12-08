"""Both launches must keep the HTC tools, test and report in the same profile."""
import os, shutil, tempfile, subprocess, unittest, getpass
from pathlib import Path
src=Path(__file__).resolve().parents[1]

class Headset(unittest.TestCase):
    def test_profiles(self):
        for runner, choice in (("wine","1"),("proton","2")):
            with self.subTest(runner=runner), tempfile.TemporaryDirectory() as t:
                root=Path(t)
                for name in ('scripts','build','steam/steamapps'): (root/name).mkdir(parents=True)
                for name in ('Start-Headset.sh','Start-Eye-Tracking.sh','scripts/htc-report','scripts/session-events'):
                    shutil.copy(src/name,root/name)
                for name in ("build/usb-bridge","proton","wine","msiextract","curl"): (root/name).touch(mode=0o700)
                state=root/("vive-pro-eye-"+runner+"-test")
                state.mkdir()
                (root/"scripts/vpe").write_text(r'''
echo "$1 $VPE_STATE_DIR ${VPE_PROTON:-wine}" >> actions
case $1 in
run)
  if [[ -n ${VPE_PROTON:-} ]]; then
    [[ $SteamGameId == 0 && $PROTON_VR_RUNTIME == /steam/SteamVR && $VR_OVERRIDE == /steam/SteamVR ]] || exit 5
  fi
  trap 'exit 0' TERM
  echo "$$" > "$VPE_STATE_DIR/session"
  while true; do sleep .05; done ;;
stream) echo "VPE request_submitted=1 pid_submitted=1 later_io_over_4=1 create=0"; echo "VPE info=0 firmware_present=1"; echo 'PRIVATE' ;;
osc) echo "SRanipal Initial(2) failed (-5). Check the runtime, headset and consent." >&2; exit 1 ;;
esac
''')
                (root/"scripts/calibration").write_text('echo "tool $* $VPE_STATE_DIR" >> actions\nexit 1\n' .replace('exit 1', 'if [[ $1 == --runtime-path ]]; then echo "/steam/SteamVR"; elif [[ $1 != --check ]]; then exit 1; fi'))
                env=dict(os.environ,HOME=t,XDG_STATE_HOME=t,VPE_STEAM_DIR=t+'/steam',VPE_PROTON=t+'/proton',PATH=t+':'+os.environ['PATH'])
                env.pop('SteamGameId',None)
                result=subprocess.run(['bash','Start-Headset.sh'],env=env,cwd=t,input=choice+'\n4\n1\n2\nq\n',text=True,capture_output=True,timeout=12)
                self.assertEqual(result.returncode,0,result)
                lines=(root/'actions').read_text().splitlines()
                self.assertTrue(all(str(state) in x for x in lines),lines)
                self.assertIn('tool --consent '+str(state),lines)
                self.assertIn('tool  '+str(state),lines)
                report=(root/('VPE-'+runner.upper()+'.txt')).read_text()
                for s in ('create=0','firmware_present=1','Consent exit=1','Calibration exit=1','initial=-5'):
                    self.assertIn(s,report)
                self.assertNotIn('PRIVATE',report)
    def test_report(self):
        with tempfile.TemporaryDirectory() as t:
            drive=Path(t)/'compatdata/pfx/drive_c'
            htc=drive/'users'/getpass.getuser()/'AppData/LocalLow/HTC Corporation'
            logs=htc/'SR_logs'
            logs.mkdir(parents=True)
            file=logs/'EyeDeviceConfiguration.log'
            file.write_text('Eye device create failed.\n')
            def report(cmd):
                return subprocess.check_output(['python3',src/'scripts/htc-report',cmd,t,'wine'],text=True)
            report('begin')
            with file.open('a') as f: f.write('Eye device create success. PRIVATE\n')
            (drive/'vpe-htc.ini').write_text('[htc]\nurls=1\ncreate=0\n')
            (drive/'vpe-logs').mkdir()
            (drive/'vpe-logs/EyeEULA.log').write_text('Failed to initialize OpenVR VRApplication_Overlay : Init_PathRegistryNotFound PRIVATE\\n')
            output=report('current')
            self.assertIn('device_ok',output)
            self.assertIn('openvr_error',output)
            self.assertIn('vr_registry_missing',output)
            self.assertIn('urls=1 create=0',output)
            self.assertNotIn('device_failed',output)
            self.assertNotIn('PRIVATE',output)
if __name__=='__main__': unittest.main()
