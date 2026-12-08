/* Local diagnostic. Only record stages of the exchange, never raw packets,
 * serial numbers or eye data. Never complete, defer or repeat any I/O. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "../shim/prp.h"
typedef int (*api_create_t)(void**,void*,void*);
typedef int (*enumerate_t)(void*,void (*)(const char*,void*),void*);
typedef int (*dev_create_t)(void*,const char*,void**);
typedef int (*destroy_t)(void*);
static char url[160];
static void receive(const char *s,void *p)
{
    (void)p;
    if (!url[0] && !strncmp(s,"tobii-prp://",12) && valid_id(s+12))
        snprintf(url,sizeof url,"%s",s);
}
static volatile LONG request,pid,response;
static BOOL WINAPI observe_write(HANDLE h,LPCVOID data,DWORD size,LPDWORD n,LPOVERLAPPED ov)
{
    DWORD before=GetLastError(),value=0;
    if (size>=4 && data) memcpy(&value,data,4);
    BOOL hello=size>15 && value==1 && !memcmp((const char *)data+8,"client_",7);
    BOOL id=size==4 && value==GetCurrentProcessId() && request;
    SetLastError(before);
    BOOL ok=WriteFile(h,data,size,n,ov);
    DWORD error=GetLastError();
    if (ok || error==ERROR_IO_PENDING) {
        if (hello) InterlockedExchange(&request,1);
        if (id) InterlockedExchange(&pid,1);
    }
    SetLastError(error);
    return ok;
}
static BOOL WINAPI observe_read(HANDLE h,LPVOID buf,DWORD size,LPDWORD n,LPOVERLAPPED ov)
{
    BOOL ok=ReadFile(h,buf,size,n,ov);
    DWORD error=GetLastError();
    if (pid && ok && n && *n>4) InterlockedExchange(&response,1);
    SetLastError(error);
    return ok;
}
static BOOL WINAPI observe_result(HANDLE h,LPOVERLAPPED ov,LPDWORD n,BOOL wait)
{
    BOOL ok=GetOverlappedResult(h,ov,n,wait);
    DWORD error=GetLastError();
    if (pid && ok && n && *n>4) InterlockedExchange(&response,1);
    SetLastError(error);
    return ok;
}
static int observe(HMODULE mod)
{
    if (!mod) return 0;
    BYTE *base=(BYTE *)mod;
    IMAGE_NT_HEADERS *nt=(void *)(base+((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_IMPORT_DESCRIPTOR *imp=(void *)(base+nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    int count=0;
    for (;imp->Name;imp++) {
        if (!imp->OriginalFirstThunk || _stricmp((char *)base+imp->Name,"kernel32.dll")) continue;
        IMAGE_THUNK_DATA *orig=(void *)(base+imp->OriginalFirstThunk),*iat=(void *)(base+imp->FirstThunk);
        for (;orig->u1.AddressOfData;orig++,iat++) {
            if (IMAGE_SNAP_BY_ORDINAL(orig->u1.Ordinal)) continue;
            IMAGE_IMPORT_BY_NAME *sym=(void *)(base+orig->u1.AddressOfData);
            void *hook=NULL;
            if (!strcmp((char *)sym->Name,"WriteFile")) hook=observe_write;
            if (!strcmp((char *)sym->Name,"ReadFile")) hook=observe_read;
            if (!strcmp((char *)sym->Name,"GetOverlappedResult")) hook=observe_result;
            DWORD old,tmp;
            if (hook && VirtualProtect(iat,sizeof *iat,PAGE_READWRITE,&old)) {
                InterlockedExchangePointer((void *volatile *)&iat->u1.Function,hook);
                VirtualProtect(iat,sizeof *iat,old,&tmp);
                count++;
            }
        }
    }
    return count;
}
int main(int argc,char **argv)
{
    if (argc==2 && !strcmp(argv[1],"--hold")) {
        /* Keep Wine services alive without launching HTC or creating a client. */
        for (int i=0;i<1200 && GetFileAttributesA("C:\\vpe-hold")!=INVALID_FILE_ATTRIBUTES;i++)
            Sleep(250);
        return 0;
    }
    setbuf(stdout,NULL);
    HMODULE h=LoadLibraryW(L"tobii_stream_engine.dll");
    if (!h) {puts("VPE load failed");return 2;}
#define FN(name,type) type name=(type)(void*)GetProcAddress(h,#name); if(!name) return 3
    FN(tobii_api_create,api_create_t);
    FN(tobii_enumerate_local_device_urls,enumerate_t);
    FN(tobii_device_create,dev_create_t);
    typedef int (*info_fn)(void *,void *);
    FN(tobii_get_device_info,info_fn);
    FN(tobii_device_destroy,destroy_t);
    FN(tobii_api_destroy,destroy_t);
    void *a=NULL,*d=NULL;
    int rc=tobii_api_create(&a,NULL,NULL);
    printf("VPE api=%d\n",rc);
    if (rc) return 4;
    WIN32_FIND_DATAA data;
    HANDLE search=FindFirstFileA(PIPE_ROOT "*",&data);
    DWORD error=search==INVALID_HANDLE_VALUE?GetLastError():0;
    if (search!=INVALID_HANDLE_VALUE) FindClose(search);
    char id[96];
    printf("VPE directory_error=%lu tagged=%d bare=%d\n",error,
        !!GetPrivateProfileStringA("pipes","tagged","",id,96,PRP_FILE),
        !!GetPrivateProfileStringA("pipes","bare","",id,96,PRP_FILE));
    rc=tobii_enumerate_local_device_urls(a,receive,NULL);
    printf("VPE enumerate=%d found=%d\n",rc,!!url[0]);
    if (rc || !url[0]) {tobii_api_destroy(a);return 6;}
    printf("VPE observers=%d\n",observe(GetModuleHandleW(L"vpe_stream_real.dll")));
    rc=tobii_device_create(a,url,&d);
    printf("VPE request_submitted=%ld pid_submitted=%ld later_io_over_4=%ld create=%d\n",request,pid,response,rc);
    if (!rc && d) {
        /* Same call as EyeDeviceConfiguration at RVA 0x6bdc.
           In this pinned SDK HTC reads the firmware string at offset 0x300. */
        unsigned char info[4096]={0};
        int irc=tobii_get_device_info(d,info);
        printf("VPE info=%d firmware_present=%d\n",irc,!irc && info[0x300]!=0);
        SecureZeroMemory(info,sizeof info);
        tobii_device_destroy(d);
    }
    tobii_api_destroy(a);
    return rc;
}
