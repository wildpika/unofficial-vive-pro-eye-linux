"""No hardware or Steam installation required. No changes to the real runner."""
import os, tempfile, subprocess, sys, unittest, runpy
from pathlib import Path
src=Path(__file__).resolve().parents[1]
wrapper=src/'scripts/proton-opencl'
class EnvironmentTests(unittest.TestCase):
    def test_scoped_launcher(self):
        with tempfile.TemporaryDirectory() as td:
            script=Path(td)/'proton'
            code=b'''#!/usr/bin/env python3
import sys
class Session:
    def __init__(self):
        self.dlloverrides={}
        self.dlloverrides["opencl"] = "n,d"
print(Session().dlloverrides["opencl"],sys.argv[0],sys.argv[1],sys.argv[2])
'''
            script.write_bytes(code)
            cmd=[sys.executable,str(wrapper),str(script),'run']
            for name in ['sr_runtime.exe','vpe-environment.exe','other.exe']:
                result=subprocess.run(cmd+[name],text=True,capture_output=True,env=dict(os.environ,VPE_HEADSET="1"))
                if name=='other.exe':
                    self.assertNotEqual(result.returncode,0)
                else:
                    self.assertEqual(result.returncode,0,result)
                    self.assertEqual(result.stdout.strip(),f'b {script} run {name}')
                self.assertEqual(script.read_bytes(),code)
            select=runpy.run_path(str(wrapper))['select']
            self.assertIsNone(select(code+code))
            self.assertIsNone(select(code.replace(b'n,d',b'n,b')))
    def image(self):
        import struct
        img=bytearray(1024)
        img[:2]=b'MZ'
        struct.pack_into('<I',img,0x3c,64)
        struct.pack_into('<4sHH',img,64,b'PE\0\0',0x8664,1)
        struct.pack_into('<H',img,84,240)
        struct.pack_into('<H',img,88,0x20b)
        struct.pack_into('<I',img,200,4096)
        struct.pack_into('<III',img,340,4096,512,512)
        struct.pack_into('<I',img,524,4160)
        img[576:587]=b'OPENCL.dll\0'
        img[640:651]=b'opencl.dll\0'
        return img
    def test_local_opencl_pair(self):
        helper=runpy.run_path(str(src/'scripts/host_wine_cl.py'))
        with tempfile.TemporaryDirectory() as td:
            state=Path(td)
            dll=state/'x86_64-windows/opencl.dll'
            so=state/'x86_64-unix/opencl.so'
            for path in (dll,so):
                path.parent.mkdir()
                path.touch()
            self.assertIsNone(helper['pair']([state]))
            so.write_bytes(b'libOpenCL.so.1')
            libs=helper['pair']([state])
            self.assertEqual(libs,(dll,so))
            with self.assertRaises(ValueError): helper['private_image'](dll)
            dll.write_bytes(self.image())
            exe=state/'sr_runtime.exe'
            proxy=state/'proxy.dll'
            proxy.touch()
            with helper['stage'](state,exe,proxy,libs) as (app,env):
                self.assertEqual(app,exe)
                copy=(state/'vpecl.dll').read_bytes()
                self.assertEqual(copy[576:587],b'vpecl.dll\0\0')
                self.assertEqual(copy[640:651],b'opencl.dll\0')
                self.assertEqual(dll.read_bytes(),self.image())
                self.assertEqual((state/'opencl.dll').resolve(),proxy)
                self.assertIn('vpecl=b',env['WINEDLLOVERRIDES'])
            self.assertFalse((state/'opencl.dll').is_symlink())
            self.assertFalse((state/'vpecl.dll').is_symlink())
            (state/'VpeCL.dll').write_bytes(b'existing')
            with self.assertRaises(FileExistsError):
                with helper['stage'](state,exe,proxy,libs): pass
            self.assertEqual((state/'VpeCL.dll').read_bytes(),b'existing')
            self.assertFalse((state/'opencl.dll').is_symlink())
    def test_filter(self):
        with tempfile.TemporaryDirectory() as td:
            d=Path(td)/'compatdata/pfx/drive_c/vpe-logs'
            d.mkdir(parents=True)
            (d/'environment.txt').write_text('OpenVR overlay_error=110\nOpenCL rc=0 platforms=1 gpu=1 named_gpu=1 rusticl_gpu=1\nOpenVR PRIVATE=1\nOpenVR overlay_error=0 PRIVATE\n')
            result=subprocess.check_output([sys.executable,src/'scripts/environment-report',td,'proton','0'],text=True)
            self.assertIn('overlay_error=110',result)
            self.assertIn('named_gpu=1',result)
            self.assertNotIn('PRIVATE',result)
    def test_native_gpu(self):
        with tempfile.TemporaryDirectory() as td:
            subprocess.run(['cc','-shared','-fPIC','-o',td+'/libOpenCL.so.1','-x','c','-'],input=r'''
#include <stdlib.h>
#include <string.h>
int clGetPlatformIDs(unsigned n,void **p,unsigned *out) {
 if(!getenv("RUSTICL_ENABLE") || strcmp(getenv("RUSTICL_ENABLE"),"radeonsi")) return -1001;
 *out=1; p[0]=(void*)1;return 0;
}
int clGetDeviceIDs(void *p,unsigned long t,unsigned n,void **d,unsigned *out) {
 if (!p || t!=4 || n || d) return -30;
 *out=1; return 0;
}
''',text=True,check=True)
            env=dict(os.environ,LD_LIBRARY_PATH=td)
            env.pop('RUSTICL_ENABLE',None)
            for flag,expected in [('1','gpu=1'),('0','gpu=0')]:
                self.assertIn(expected,subprocess.check_output([sys.executable,src/'scripts/host-opencl',flag],env=env,text=True))
            env['RUSTICL_ENABLE']='custom'
            self.assertIn('gpu=0',subprocess.check_output([sys.executable,src/'scripts/host-opencl','1'],env=env,text=True))
if __name__=='__main__': unittest.main()
