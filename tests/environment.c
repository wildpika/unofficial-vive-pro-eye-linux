/* Run inside the selected prefix. Never access camera frames or serials. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
typedef int (WINAPI *platforms_fn)(unsigned,void **,unsigned *);
typedef int (WINAPI *info_fn)(void *,unsigned,size_t,void *,size_t *);
typedef int (WINAPI *devices_fn)(void *,uint64_t,unsigned,void **,unsigned *);
typedef unsigned (__cdecl *init_fn)(int *,int);
typedef void (__cdecl *shutdown_fn)(void);
#define FN(m,t,n) ((t)(void *)GetProcAddress(m,n))
static int private_export(HMODULE m)
{
    if (!m) return 0;
    const unsigned char *base=(const unsigned char *)m;
    const IMAGE_DOS_HEADER *dos=(const IMAGE_DOS_HEADER *)base;
    const IMAGE_NT_HEADERS *nt=(const IMAGE_NT_HEADERS *)(base+dos->e_lfanew);
    DWORD size=nt->OptionalHeader.SizeOfImage;
    DWORD rva=nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress;
    if (!rva || size<sizeof(IMAGE_EXPORT_DIRECTORY) || rva>size-sizeof(IMAGE_EXPORT_DIRECTORY)) return 0;
    const IMAGE_EXPORT_DIRECTORY *dir=(const IMAGE_EXPORT_DIRECTORY *)(base+rva);
    return dir->Name<=size-10 && !memcmp(base+dir->Name,"vpecl.dll",10);
}
static void opencl(FILE *out)
{
    HMODULE m=LoadLibraryW(L"OpenCL.dll");
    if (!m) { fprintf(out,"OpenCL load_error=%lu\n",GetLastError()); return; }
    platforms_fn platforms=FN(m,platforms_fn,"clGetPlatformIDs");
    info_fn info=FN(m,info_fn,"clGetPlatformInfo");
    devices_fn devices=FN(m,devices_fn,"clGetDeviceIDs");
    if (!platforms || !info || !devices) {fputs("OpenCL exports=0\n",out);return;}
    void *ids[32]={0};
    unsigned n=0,gpu=0,recognised=0,rusticl=0;
    int rc=platforms(32,ids,&n);
    if (!rc) for (unsigned i=0;i<n && i<32;i++) {
        char name[256]={0};
        unsigned count=0;
        if (devices(ids[i],4,0,NULL,&count) || !count) continue;
        gpu+=count;
        if (!info(ids[i],0x0902,sizeof(name)-1,name,NULL)) {
            if (strstr(name,"rusticl")) rusticl+=count;
            if (strstr(name,"AMD") || strstr(name,"NVIDIA")) recognised+=count;
        }
    }
    HMODULE host=GetModuleHandleW(L"vpecl.dll");
    fprintf(out,"OpenCL host_pair=%d private_export=%d\n",!!host,private_export(host));
    fprintf(out,"OpenCL rc=%d platforms=%u gpu=%u named_gpu=%u rusticl_gpu=%u\n",
            rc,n,gpu,recognised,rusticl);
}
static void vr_state(FILE *out)
{
    DWORD state=0,hmd=0,size=sizeof(state);
    const WCHAR *key=L"Software\\Wine\\VR";
    LONG rc=RegGetValueW(HKEY_CURRENT_USER,key,L"state",RRF_RT_REG_DWORD,NULL,&state,&size);
    int extensions=RegGetValueW(HKEY_CURRENT_USER,key,L"openvr_vulkan_instance_extensions",
                                RRF_RT_ANY,NULL,NULL,&size)==ERROR_SUCCESS;
    size=sizeof(hmd);
    LONG seen=RegGetValueW(HKEY_CURRENT_USER,key,L"is_hmd_present",RRF_RT_REG_DWORD,NULL,&hmd,&size);
    WCHAR id[64];
    fprintf(out,"OpenVR game_id=%d vr_state=%d extensions=%d hmd=%d\n",
            !!GetEnvironmentVariableW(L"SteamGameId",id,64),rc ? -2 : (int)state,
            extensions,seen ? -1 : !!hmd);
    fflush(out);
}
static void vr(FILE *out)
{
    const WCHAR *dll=L"C:\\Program Files\\VIVE\\SRanipal\\tools\\eye_eula\\EyeEULA_Data\\Plugins\\openvr_api.dll";
    HMODULE m=LoadLibraryExW(dll,NULL,LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m) {fprintf(out,"OpenVR load_error=%lu\n",GetLastError());return;}
    init_fn init=FN(m,init_fn,"VR_InitInternal");
    shutdown_fn shutdown=FN(m,shutdown_fn,"VR_ShutdownInternal");
    if (!init || !shutdown) {fputs("OpenVR exports=0\n",out);return;}
    WCHAR tmp[4096];
    int path=!!GetEnvironmentVariableW(L"PROTON_VR_RUNTIME",tmp,4096);
    int dll_present=GetFileAttributesW(L"C:\\vrclient\\bin\\vrclient_x64.dll")!=INVALID_FILE_ATTRIBUTES;
    fprintf(out,"OpenVR proton_path=%d bridge_dll=%d\n",path,dll_present);
    fflush(out);
    int err=-1;
    init(&err,2); /* VRApplication_Overlay, same application type as HTC */
    fprintf(out,"OpenVR overlay_error=%d\n",err);
    fflush(out);
    vr_state(out);
    if (!err) shutdown();
}
int main(void)
{
    FILE *out=fopen("C:\\vpe-logs\\environment.txt","w");
    if (!out) return 2;
    vr_state(out);
    opencl(out);
    fflush(out);
    vr(out);
    fclose(out);
    return 0;
}
