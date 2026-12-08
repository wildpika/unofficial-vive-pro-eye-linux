import os, runpy, tempfile, unittest, sys
from pathlib import Path
from unittest.mock import patch
feed=runpy.run_path(str(Path(__file__).resolve().parents[1]/'scripts/vrcft-feed'))
class TestStartup(unittest.TestCase):
    def test_existing(self):
        with patch.dict(feed['main'].__globals__,query=lambda port:(0,0,0),start_app=lambda:self.fail('duplicate start')), patch.object(sys,'argv',['vrcft-feed','--connect']):
            self.assertEqual(feed['main'](),0)
    def test_steam(self):
        with tempfile.TemporaryDirectory() as td, patch.dict(os.environ, HOME=td,VPE_STEAM_DIR=td), patch('shutil.which',return_value='/usr/bin/steam'),patch('subprocess.Popen') as popen:
            root=Path(td)/'steamapps'
            root.mkdir()
            lib=Path(td)/'Steam Library'
            (lib/'steamapps').mkdir(parents=True)
            (root/'libraryfolders.vdf').write_text(f'"path"  "{lib}"')
            feed['start_app']()
            popen.assert_not_called()
            (lib/'steamapps/appmanifest_3329480.acf').touch()
            responses=iter([None,None,(0,0,0)])
            with patch.dict(feed['main'].__globals__,query=lambda port:next(responses)), patch.object(sys,'argv',['vrcft-feed','--connect']):
                self.assertEqual(feed['main'](),0)
            self.assertEqual(popen.call_count,1)
            self.assertEqual(popen.call_args.args[0],['/usr/bin/steam','-applaunch','3329480'])
if __name__=='__main__': unittest.main()
