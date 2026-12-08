/* No firmware emulation. A real SDK client should send its own process ID
 * after the first server reply. Deliberately close before the next stage. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "../shim/prp.h"
int main(int argc,char **argv)
{
    if (argc!=2 || !LoadLibraryA("winusb.dll")) return 2;
    const char *tag=!strcmp(argv[1],"tagged")?TAG:"";
    char path[256],msg[512];
    snprintf(path,sizeof path,PIPE_ROOT "%sVRU02-TEST-001",tag);
    HANDLE pipe=CreateNamedPipeA(path,PIPE_ACCESS_INBOUND|FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_MESSAGE|PIPE_READMODE_MESSAGE,1,0,65536,5000,NULL);
    if (pipe==INVALID_HANDLE_VALUE) return 3;
    OVERLAPPED ov={0};
    ov.hEvent=CreateEventA(NULL,TRUE,FALSE,NULL);
    DWORD n,pid,ack=1,claimed=0;
    BOOL ready=ConnectNamedPipe(pipe,&ov);
    DWORD e=GetLastError();
    puts("listening"); fflush(stdout);
    if (!ready && e!=ERROR_PIPE_CONNECTED &&
        (e!=ERROR_IO_PENDING || !GetOverlappedResult(pipe,&ov,&n,TRUE))) return 4;
    if (!GetNamedPipeClientProcessId(pipe,&pid)) return 5;
    if (!ReadFile(pipe,msg,sizeof msg,&n,&ov) &&
        (GetLastError()!=ERROR_IO_PENDING || !GetOverlappedResult(pipe,&ov,&n,TRUE))) return 6;
    if (n<16 || msg[n-1] || memcmp(msg+8,"client_",7) || n>200) return 7;
    snprintf(path,sizeof path,PIPE_ROOT "%s",msg+8);
    HANDLE out=CreateFileA(path,GENERIC_WRITE,0,NULL,OPEN_EXISTING,0,NULL);
    if (out==INVALID_HANDLE_VALUE || !WriteFile(out,&ack,4,&n,NULL) || n!=4) return 8;
    if (!ReadFile(pipe,&claimed,4,&n,&ov) &&
        (GetLastError()!=ERROR_IO_PENDING || !GetOverlappedResult(pipe,&ov,&n,TRUE))) return 9;
    if (n!=4 || claimed!=pid) return 10;
    puts("PID matched");
    return 0;
}
