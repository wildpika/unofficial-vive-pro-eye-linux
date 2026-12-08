"""Use the installed Wine OpenCL DLL and its matching Unix library together.
Only used by the private Proton profile. No global DLL replacement.
"""
from contextlib import contextmanager, ExitStack
from pathlib import Path
import os, shutil, signal, struct, subprocess, sys, tempfile

ROOTS = ('/usr/lib/wine','/usr/lib64/wine','/usr/lib/x86_64-linux-gnu/wine',
         '/opt/wine-staging/lib64/wine','/opt/wine-staging/lib/wine')

def pair(roots=ROOTS):
    for base in map(Path, roots):
        dll=base/'x86_64-windows/opencl.dll'
        so=base/'x86_64-unix/opencl.so'
        try:
            if dll.is_file() and so.is_file() and b'libOpenCL.so' in so.read_bytes():
                return dll,so
        except OSError:
            continue

def private_image(source):
    """Proton 11 finds Wine builtins by IMAGE_EXPORT_DIRECTORY.Name.
    Keep the installed file intact. Give just the private copy a unique
    export name, matching the WINEDLLPATH pair and the PE forwarder.
    """
    data=bytearray(source.read_bytes())
    def u32(i):
        return struct.unpack_from('<I',data,i)[0]
    def u16(i):
        return struct.unpack_from('<H',data,i)[0]
    try:
        pe=u32(0x3c)
        opt=pe+24
        if data[:2]!=b'MZ' or data[pe:pe+4]!=b'PE\0\0' or u16(pe+4)!=0x8664 or u16(opt)!=0x20b:
            raise ValueError('Not an x64 PE image')
        table=opt+u16(pe+20)
        def offset(rva,size):
            for i in range(u16(pe+6)):
                sec=table+40*i
                delta=rva-u32(sec+12)
                if 0<=delta and delta+size<=u32(sec+16):
                    pos=u32(sec+20)+delta
                    if pos+size<=len(data): return pos
            raise ValueError('Invalid export directory')
        directory=offset(u32(opt+112),40)
        pos=offset(u32(directory+12),11)
        if data[pos:pos+11].lower()!=b'opencl.dll\0':
            raise ValueError('Unexpected Wine OpenCL export name')
        data[pos:pos+11]=b'vpecl.dll\0\0'
        return data
    except struct.error as ex:
        raise ValueError('Truncated image') from ex

def unlink_owned(path,target):
    if path.is_symlink() and os.readlink(path)==str(target):
        path.unlink()

@contextmanager
def stage(state,exe,forwarder,libs):
    dll,so=libs
    with tempfile.TemporaryDirectory(prefix='opencl.',dir=state) as work, ExitStack() as stack:
        root=Path(work)
        if ':' in work: raise ValueError('invalid DLL path')
        if exe.name=='vpe-environment.exe':
            exe=Path(shutil.copyfile(exe,root/exe.name))
        (root/'x86_64-unix').mkdir()
        (root/'x86_64-unix/vpecl.so').symlink_to(so)
        (root/'x86_64-windows').mkdir()
        private=root/'x86_64-windows/vpecl.dll'
        private.write_bytes(private_image(dll))
        for name,src in [('opencl.dll',forwarder),('vpecl.dll',private)]:
            link=exe.parent/name
            # A crash can leave these exact links in the private HTC directory.
            if name=='vpecl.dll' and link.is_symlink():
                dest=Path(os.readlink(link))
                if (dest.parent.name=='x86_64-windows'
                        and dest.name=='vpecl.dll' and dest.parent.parent.parent==state
                        and dest.parent.parent.name.startswith('opencl.') and not dest.exists()):
                    link.unlink()
                unlink_owned(link,dll)
            unlink_owned(link,src)
            if any(p.name.lower()==name for p in exe.parent.iterdir()):
                raise FileExistsError(name)
            link.symlink_to(src)
            stack.callback(unlink_owned,link,src)
        env=os.environ.copy()
        env['WINEDLLPATH']=str(root)+(':'+env['WINEDLLPATH'] if env.get('WINEDLLPATH') else '')
        env['WINEDLLOVERRIDES']=env.get('WINEDLLOVERRIDES','')+';opencl=n;vpecl=b'
        yield exe,env

def attempt(target,exe):
    if os.getenv('VPE_RUSTICL')!='1' or not os.getenv('VPE_STATE_DIR'): return
    state=Path(os.environ['VPE_STATE_DIR'])
    if not state.is_absolute() or state.name!='vive-pro-eye-proton-test': return
    project=Path(__file__).resolve().parents[1]
    expected=state/'compatdata/pfx/drive_c/Program Files/VIVE/SRanipal/sr_runtime.exe'
    if exe==expected:
        if os.getenv('VPE_CL_VERIFIED')!='1': return
    elif exe!=project/'build/vpe-environment.exe': return
    libs=pair()
    forwarder=project/'build/vpe-opencl.dll'
    if not libs or not forwarder.is_file(): return
    with ExitStack() as stack:
        try:
            app,env=stack.enter_context(stage(state,exe,forwarder,libs))
        except (OSError,ValueError):
            return
        print('VPE system Wine OpenCL selected',file=sys.stderr,flush=True)
        proc=subprocess.Popen([str(target),'run',str(app)],env=env)
        def stop(sig,frame):
            if proc.poll() is None: proc.terminate()
        old=signal.signal(signal.SIGTERM,stop)
        try:
            return proc.wait()
        finally:
            signal.signal(signal.SIGTERM,old)
