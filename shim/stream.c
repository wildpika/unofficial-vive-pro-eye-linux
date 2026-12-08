/* For HTC 1.3.2.0 x64 only. Forward to the unmodified vendor DLL.
 * The SDK also enumerates internally during device_create, so a hard-coded
 * URL alone can direct a client to the wrong pipe. No I/O is emulated. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "prp.h"
typedef void (*callback)(const char *,void *);
typedef int (*enumerator)(void *,callback,void *);
static enumerator enumerate;
typedef int (*create_fn)(void *,const char *,void **);
static create_fn create_device;
typedef int (*info_fn)(void *,void *);
static info_fn get_info;
static BOOL htc;
static LONG waited;
static void record(const char *key,int value)
{
    if (!htc) return;
    char text[24];
    snprintf(text,sizeof text,"%d",value);
    WritePrivateProfileStringA("htc",key,text,"C:\\vpe-htc.ini");
}
static INIT_ONCE once=INIT_ONCE_STATIC_INIT;
static char sentinel;
#define ONE_RESULT ((HANDLE)&sentinel)
static int endpoint(int tagged,char *id)
{
    char path[160];
    if (!GetPrivateProfileStringA("pipes",tagged?"tagged":"bare","",id,96,PRP_FILE) ||
        !valid_id(id)) return 0;
    snprintf(path,sizeof path,PIPE_ROOT "%s%s",tagged?TAG:"",id);
    return WaitNamedPipeA(path,1);
}
static HANDLE WINAPI first(LPCSTR pattern,WIN32_FIND_DATAA *data)
{
    HANDLE h=FindFirstFileA(pattern,data);
    DWORD error=GetLastError();
    char id[96];
    if (h==INVALID_HANDLE_VALUE && pattern && data && !_stricmp(pattern,PIPE_ROOT "*") &&
        endpoint(1,id)) {
        memset(data,0,sizeof *data);
        data->dwFileAttributes=FILE_ATTRIBUTE_NORMAL;
        snprintf(data->cFileName,sizeof data->cFileName,TAG "%s",id);
        return ONE_RESULT;
    }
    SetLastError(error);
    return h;
}
static BOOL WINAPI next(HANDLE h,WIN32_FIND_DATAA *data)
{
    if (h!=ONE_RESULT) return FindNextFileA(h,data);
    SetLastError(ERROR_NO_MORE_FILES);
    return FALSE;
}
static BOOL WINAPI finish(HANDLE h) { return h==ONE_RESULT || FindClose(h); }

static BOOL CALLBACK setup(PINIT_ONCE init,void *param,void **ctx)
{
    (void)init; (void)param; (void)ctx;
    /* The real SDK stays loaded and can call these IAT entries even if HTC
       unloads EyeDeviceConfiguration between device detection attempts. */
    HMODULE self;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            (LPCWSTR)&sentinel,&self)) return FALSE;
    char path[MAX_PATH];
    DWORD length=GetModuleFileNameA(NULL,path,sizeof path);
    if (length && length<sizeof path) {
        char *base=strrchr(path,'\\');
        htc=base && !_stricmp(base+1,"sr_runtime.exe");
    }
    HMODULE mod=LoadLibraryW(L"vpe_stream_real.dll");
    if (!mod) return FALSE;
    enumerate=(enumerator)(void *)GetProcAddress(mod,"tobii_enumerate_local_device_urls");
    create_device=(create_fn)(void *)GetProcAddress(mod,"tobii_device_create");
    get_info=(info_fn)(void *)GetProcAddress(mod,"tobii_get_device_info");
    if (!enumerate || !create_device || !get_info) return FALSE;
    BYTE *base=(BYTE *)mod;
    IMAGE_NT_HEADERS *nt=(void *)(base+((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_IMPORT_DESCRIPTOR *imp=(void *)(base+nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    /* Install the producer last so partial installation cannot expose a
       synthetic search handle to the native FindNextFile or FindClose. */
    const char *names[]={"FindClose","FindNextFileA","FindFirstFileA"};
    ULONG_PTR targets[]={(ULONG_PTR)finish,(ULONG_PTR)next,(ULONG_PTR)first};
    ULONG_PTR *slots[3]={0};
    for (;imp->Name;imp++) {
        if (!imp->OriginalFirstThunk || _stricmp((char *)base+imp->Name,"kernel32.dll")) continue;
        IMAGE_THUNK_DATA *orig=(void *)(base+imp->OriginalFirstThunk),*iat=(void *)(base+imp->FirstThunk);
        for (;orig->u1.AddressOfData;orig++,iat++) {
            if (IMAGE_SNAP_BY_ORDINAL(orig->u1.Ordinal)) continue;
            IMAGE_IMPORT_BY_NAME *sym=(void *)(base+orig->u1.AddressOfData);
            for (unsigned i=0;i<3;i++) if (!strcmp(names[i],(char *)sym->Name)) slots[i]=&iat->u1.Function;
        }
    }
    for (unsigned i=0;i<3;i++) {
        DWORD old,tmp;
        if (!slots[i] || !VirtualProtect(slots[i],sizeof *slots[i],PAGE_READWRITE,&old)) return FALSE;
        InterlockedExchangePointer((void *volatile *)slots[i],(void *)targets[i]);
        VirtualProtect(slots[i],sizeof *slots[i],old,&tmp);
    }
    return TRUE;
}
struct relay { callback cb; void *arg; int count; };
static void forward(const char *url,void *arg)
{
    struct relay *r=arg;
    r->count++;
    r->cb(url,r->arg);
}
int tobii_enumerate_local_device_urls(void *api,callback cb,void *arg)
{
    if (!InitOnceExecuteOnce(&once,setup,NULL,NULL)) return 5;
    if (!api || !cb) return enumerate(api,cb,arg);
    struct relay r={cb,arg,0};
    int rc=enumerate(api,forward,&r);
    /* HTC can query while the EyeChip is still starting. Give only the
       first empty search a grace period. Do not retry device creation. */
    if (htc && !rc && !r.count && !InterlockedExchange(&waited,1)) {
        char pending[96];
        for (int i=0;i<30 && !r.count && !rc;i++) {
            if (endpoint(0,pending)) break;
            Sleep(100);
            if (endpoint(1,pending)) rc=enumerate(api,forward,&r);
        }
        record("grace",1);
    }
    char id[96],url[128];
    if (!rc && !r.count && endpoint(0,id)) {
        snprintf(url,sizeof url,"tobii-prp://%s",id);
        forward(url,&r);
    }
    record("enumerate",rc);
    record("urls",r.count);
    return rc;
}
int tobii_device_create(void *api,const char *url,void **device)
{
    if (!InitOnceExecuteOnce(&once,setup,NULL,NULL)) return 5;
    int rc=create_device(api,url,device);
    record("create",rc);
    return rc;
}
int tobii_get_device_info(void *device,void *info)
{
    if (!InitOnceExecuteOnce(&once,setup,NULL,NULL)) return 5;
    int rc=get_info(device,info);
    record("info",rc);
    return rc;
}
