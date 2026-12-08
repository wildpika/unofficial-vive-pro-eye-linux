"""Check the optional OpenCL name override with a local dummy ICD."""
import os, subprocess, tempfile
from pathlib import Path
root=Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as td:
    subprocess.run(["cc","-shared","-fPIC","-x","c","-","-o",td+"/libOpenCL.so.1"], check=True, text=True, input=r"""
#include <string.h>
int clGetPlatformInfo(void *p,unsigned key,size_t size,void *out,size_t *n) {
 const char *s=key==0x902?(p?"rusticl":"NVIDIA"):"unchanged";
 if(n)*n=strlen(s)+1;
 if(out && size<strlen(s)+1) return -30;
 if(out)strcpy(out,s);
 return 0;
}
""")
    subprocess.run(["python3","-c",r'''
from ctypes import *
f=CDLL("build/libclplatformname.so").clGetPlatformInfo
n=c_size_t()
assert f(1,0x902,0,None,byref(n))==0 and n.value==12
b=create_string_buffer(n.value)
assert f(1,0x902,11,b,byref(n))==-30
assert f(1,0x902,12,b,byref(n))==0 and b.value==b"AMD rusticl" and n.value==12
assert f(0,0x902,12,b,byref(n))==0 and b.value==b"NVIDIA" and n.value==7
assert f(1,0x901,12,b,None)==0 and b.value==b"unchanged"
print("OpenCL alias and buffer tests passed.")
'''],cwd=root,env=dict(os.environ,LD_LIBRARY_PATH=td),check=True)
