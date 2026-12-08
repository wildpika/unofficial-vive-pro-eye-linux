#include "prp.h"
ORIGINAL(CreateNamedPipeA);
static HANDLE WINAPI hook_CreateNamedPipeA(LPCSTR name,DWORD access,DWORD mode,DWORD instances,
    DWORD out,DWORD in,DWORD timeout,LPSECURITY_ATTRIBUTES sa)
{
    HANDLE h=original_CreateNamedPipeA(name,access,mode,instances,out,in,timeout,sa);
    DWORD err=GetLastError();
    if (h!=INVALID_HANDLE_VALUE && !_strnicmp(name,PIPE_ROOT,sizeof(PIPE_ROOT)-1)) {
        const char *id=name+sizeof(PIPE_ROOT)-1;
        int tagged=!strncmp(id,TAG,sizeof(TAG)-1);
        if (tagged) id+=sizeof(TAG)-1;
        if (valid_id(id)) {
            static LONG saved[2];
            if (!InterlockedCompareExchange(&saved[tagged],1,0) &&
                !WritePrivateProfileStringA("pipes",tagged?"tagged":"bare",id,PRP_FILE))
                InterlockedExchange(&saved[tagged],0);
        }
    }
    SetLastError(err);
    return h;
}
