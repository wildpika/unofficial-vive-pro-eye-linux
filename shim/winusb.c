#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <winsock2.h>
#include <windows.h>
#include <winusb.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "../protocol.h"

extern BOOL vpe_duplicate_device_file(HANDLE file, HANDLE *copy);

_Static_assert(sizeof(WINUSB_SETUP_PACKET) == 8, "USB setup packet ABI");
_Static_assert(sizeof(USB_INTERFACE_DESCRIPTOR) == 9, "USB interface ABI");

typedef struct Endpoint {
    struct sockaddr_in addr;
    uint8_t token[VPE_TOKEN_SIZE];
    BOOL trace;
} Endpoint;

typedef struct Transfer Transfer;
typedef struct Device {
    struct Device *next;
    HANDLE file, event;
    Endpoint endpoint;
    DWORD timeout[256];
    BOOL raw[256];
    Transfer *pending;
    BOOL closing;
} Device;

struct Transfer {
    Transfer *next;
    Device *device;
    OVERLAPPED *ov;
    HANDLE event;
    SOCKET sock;
    BOOL cancelled, tracing, submitted;
    VpeRequest request;
    PUCHAR data;
    ULONG count;
};

/* The lock protects the handle registry, pending lists and socket ownership.
 * Free marks the handle closed and drains every worker before releasing it. */
static SRWLOCK lock = SRWLOCK_INIT;
static CONDITION_VARIABLE changed = CONDITION_VARIABLE_INIT;
static Device *devices;

static BOOL fail(DWORD error)
{
    SetLastError(error);
    return FALSE;
}

static Device *lookup(WINUSB_INTERFACE_HANDLE handle)
{
    Device *d;
    for (d = devices; d; d = d->next)
        if (d == handle && !d->closing) return d;
    return NULL;
}

static DWORD usb_error(int32_t status)
{
    switch (status) {
    case VPE_OK: return ERROR_SUCCESS;
    case VPE_INVALID: return ERROR_INVALID_PARAMETER;
    case VPE_ACCESS: return ERROR_ACCESS_DENIED;
    case VPE_NO_DEVICE: return ERROR_DEVICE_NOT_CONNECTED;
    case VPE_NOT_FOUND: return ERROR_NOT_FOUND;
    case VPE_BUSY: return ERROR_BUSY;
    case VPE_TIMEOUT: return ERROR_SEM_TIMEOUT;
    case VPE_OVERFLOW: return ERROR_MORE_DATA;
    case VPE_PIPE: return ERROR_GEN_FAILURE;
    case VPE_INTERRUPTED:
    case VPE_CANCELLED: return ERROR_OPERATION_ABORTED;
    case VPE_NO_MEM: return ERROR_NOT_ENOUGH_MEMORY;
    case VPE_NOT_SUPPORTED: return ERROR_NOT_SUPPORTED;
    default: return ERROR_IO_DEVICE;
    }
}

/* SCM can start the service without inheriting the launcher's environment.
 * Read only the private file beside the executable, never the working directory. */
static BOOL read_config(char *port, char *token, BOOL *tracing)
{
    static const WCHAR name[] = L"vpe-bridge.conf";
    WCHAR path[32768], *base;
    char bytes[64], *end, *start;
    DWORD size, n;
    BOOL ok;
    HANDLE file;
    n = GetModuleFileNameW(NULL, path, ARRAYSIZE(path));
    if (!n || n >= ARRAYSIZE(path)) return FALSE;
    base = wcsrchr(path, L'\\');
    if (!base || ++base - path + ARRAYSIZE(name) > ARRAYSIZE(path)) return FALSE;
    memcpy(base, name, sizeof(name));
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL,
                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    ok = ReadFile(file, bytes, sizeof(bytes), &size, NULL);
    CloseHandle(file);
    if (!ok || !size || size >= sizeof(bytes) || memchr(bytes, 0, size)) return FALSE;
    bytes[size] = 0;
    end = strpbrk(bytes, "\r\n");
    if (!end || end == bytes || end - bytes > 5) return FALSE;
    memcpy(port, bytes, end - bytes);
    port[end - bytes] = 0;
    if (*end == '\r') ++end;
    if (*end++ != '\n') return FALSE;
    start = end;
    end += strcspn(start, "\r\n");
    if (end - start != VPE_TOKEN_SIZE) return FALSE;
    memcpy(token, start, VPE_TOKEN_SIZE);
    token[VPE_TOKEN_SIZE] = 0;
    if (*end == '\r') ++end;
    if (*end == '\n') ++end;
    if (*end) {
        if (*end != '0' && *end != '1') return FALSE;
        *tracing = *end++ == '1';
        if (*end == '\r') ++end;
        if (*end == '\n') ++end;
    }
    return !*end;
}

static BOOL configure(Endpoint *ep)
{
    char port[6], token[VPE_TOKEN_SIZE + 1], enabled[2];
    DWORD i, n, m, value = 0;
    n = GetEnvironmentVariableA("VPE_BRIDGE_PORT", port, sizeof(port));
    m = GetEnvironmentVariableA("VPE_BRIDGE_TOKEN", token, sizeof(token));
    if (!n && !m) {
        if (!read_config(port, token, &ep->trace)) return FALSE;
        n = (DWORD)strlen(port);
    } else if (!n || n >= sizeof(port) || m != VPE_TOKEN_SIZE) return FALSE;
    for (i = 0; i < n; ++i) {
        if (port[i] < '0' || port[i] > '9') return FALSE;
        value = value * 10 + (port[i] - '0');
    }
    if (!value || value > 65535 || strspn(token, "0123456789abcdefABCDEF") != VPE_TOKEN_SIZE)
        return FALSE;
    if (GetEnvironmentVariableA("VPE_TRACE", enabled, sizeof(enabled)) == 1)
        ep->trace = enabled[0] == '1';
    memcpy(ep->token, token, VPE_TOKEN_SIZE);
    ep->addr.sin_family = AF_INET;
    ep->addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ep->addr.sin_port = htons((USHORT)value);
    return TRUE;
}

static DWORD move_bytes(SOCKET s, void *buffer, ULONG size, BOOL sending)
{
    char *p = buffer;
    while (size) {
        int n = sending ? send(s, p, (int)size, 0) : recv(s, p, (int)size, 0);
        if (n <= 0) {
            if (n < 0 && WSAGetLastError() == WSAETIMEDOUT) return ERROR_SEM_TIMEOUT;
            return ERROR_DEVICE_NOT_CONNECTED;
        }
        p += n;
        size -= (ULONG)n;
    }
    return ERROR_SUCCESS;
}

static DWORD exchange(Transfer *t)
{
    VpeRequest *r = &t->request;
    VpeReply reply;
    const Endpoint *ep = &t->device->endpoint;
    SOCKET s;
    DWORD error, timeout = 5000;
    BOOL input = r->operation == VPE_READ || r->operation == VPE_READ_RAW || r->operation == VPE_INTERFACE ||
                 (r->operation == VPE_CONTROL && (r->setup[0] & 0x80));
    BOOL one = TRUE;
    t->tracing = ep->trace;
    r->magic = VPE_MAGIC;
    memcpy(r->token, ep->token, VPE_TOKEN_SIZE);
    s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return ERROR_NO_SYSTEM_RESOURCES;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, sizeof(timeout));
    if (r->operation == VPE_READ || r->operation == VPE_READ_RAW ||
        r->operation == VPE_WRITE || r->operation == VPE_CONTROL) {
        /* libusb owns the USB timeout. Allow extra time for the reply. */
        timeout = r->timeout_ms && r->timeout_ms < 0x7fffffffU - 5000 ?
                  r->timeout_ms + 5000 : 0;
    }
    DWORD initial = r->operation == VPE_READ_RAW ? 5000 : timeout;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&initial, sizeof(initial));
    if (connect(s, (const struct sockaddr *)&ep->addr, sizeof(ep->addr)) == SOCKET_ERROR) {
        closesocket(s);
        return ERROR_DEVICE_NOT_CONNECTED;
    }
    AcquireSRWLockExclusive(&lock);
    t->sock = s;
    error = t->cancelled ? ERROR_OPERATION_ABORTED : ERROR_SUCCESS;
    ReleaseSRWLockExclusive(&lock);

    if (!error) error = move_bytes(s, r, sizeof(*r), TRUE);
    if (!error && !input) error = move_bytes(s, t->data, r->length, TRUE);
    if (!error) error = move_bytes(s, &reply, sizeof(reply), FALSE);
    if (!error && r->operation == VPE_READ_RAW) {
        if (reply.magic != VPE_MAGIC || reply.length || reply.status == VPE_OK)
            error = ERROR_INVALID_DATA;
        else if (reply.status != VPE_SUBMITTED)
            error = usb_error(reply.status);
        else {
            AcquireSRWLockExclusive(&lock);
            t->submitted = TRUE;
            WakeAllConditionVariable(&changed);
            ReleaseSRWLockExclusive(&lock);
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
            error = move_bytes(s, &reply, sizeof(reply), FALSE);
        }
    }
    if (!error) {
        if (reply.magic != VPE_MAGIC || reply.length > r->length) error = ERROR_INVALID_DATA;
        else error = usb_error(reply.status);
    }
    if (!error && input) error = move_bytes(s, t->data, reply.length, FALSE);
    if (!error) t->count = reply.length;
    AcquireSRWLockExclusive(&lock);
    t->sock = INVALID_SOCKET;
    ReleaseSRWLockExclusive(&lock);
    closesocket(s);
    return error;
}

static void trace(const Transfer *t, DWORD error)
{
    if (t->tracing)
        fprintf(stderr, "vpe-winusb op=%lu arg=%lu requested=%lu transferred=%lu error=%lu\n",
                (ULONG)t->request.operation, (ULONG)t->request.argument,
                (ULONG)t->request.length, t->count, error);
}

static DWORD handshake(Device *d, uint32_t operation)
{
    Transfer t = {0};
    DWORD error;
    if (!configure(&d->endpoint)) return ERROR_INVALID_PARAMETER;
    t.device = d;
    t.request.operation = operation;
    error = exchange(&t);
    trace(&t, error);
    return error;
}

BOOL vpe_bridge_probe(void)
{
    WSADATA data;
    Device d = {0};
    DWORD error = WSAStartup(MAKEWORD(2, 2), &data);
    if (error) return fail(error);
    error = handshake(&d, VPE_PROBE);
    WSACleanup();
    return error ? fail(error) : TRUE;
}

BOOL WINAPI WinUsb_Initialize(HANDLE file, PWINUSB_INTERFACE_HANDLE result)
{
    WSADATA data;
    Device *d;
    DWORD error;
    if (!result) return fail(ERROR_INVALID_PARAMETER);
    *result = NULL;
    d = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*d));
    if (!d) return fail(ERROR_NOT_ENOUGH_MEMORY);
    d->file = file;
    d->timeout[0] = 5000;
    if (!vpe_duplicate_device_file(file, &d->event)) {
        HeapFree(GetProcessHeap(), 0, d);
        return fail(ERROR_INVALID_HANDLE);
    }
    error = WSAStartup(MAKEWORD(2, 2), &data);
    if (!error) {
        error = handshake(d, VPE_OPEN);
        if (error) WSACleanup();
    }
    if (error) {
        CloseHandle(d->event);
        HeapFree(GetProcessHeap(), 0, d);
        return fail(error);
    }
    AcquireSRWLockExclusive(&lock);
    d->next = devices;
    devices = d;
    *result = d;
    ReleaseSRWLockExclusive(&lock);
    return TRUE;
}

static BOOL cancel(Device *d, OVERLAPPED *ov)
{
    Transfer *t;
    BOOL found = FALSE;
    for (t = d->pending; t; t = t->next) {
        if (ov && t->ov != ov) continue;
        t->cancelled = TRUE;
        if (t->sock != INVALID_SOCKET) shutdown(t->sock, SD_BOTH);
        found = TRUE;
    }
    if (found) WakeAllConditionVariable(&changed);
    return found;
}

static BOOL cancelling(HANDLE file, OVERLAPPED *ov)
{
    for (Device *d = devices; d; d = d->next)
        if (d->file == file)
            for (Transfer *t = d->pending; t; t = t->next)
                if (t->cancelled && (!ov || t->ov == ov)) return TRUE;
    return FALSE;
}

BOOL WINAPI vpe_cancel_io_ex(HANDLE file, LPOVERLAPPED ov)
{
    BOOL found = FALSE;
    Device *d;
    AcquireSRWLockExclusive(&lock);
    for (d = devices; d; d = d->next)
        if (d->file == file && cancel(d, ov)) found = TRUE;
    /* VRU02 1.16.36 (RVA 0xa044) closes the event and frees the containing
     * OVERLAPPED immediately on return. Drain the targeted workers here so
     * no later recv, status write or SetEvent can touch released storage. */
    while (found && cancelling(file, ov))
        SleepConditionVariableSRW(&changed, &lock, INFINITE, 0);
    ReleaseSRWLockExclusive(&lock);
    return found ? TRUE : fail(ERROR_NOT_FOUND);
}

BOOL WINAPI WinUsb_Free(WINUSB_INTERFACE_HANDLE handle)
{
    Device *d, **link;
    AcquireSRWLockExclusive(&lock);
    d = lookup(handle);
    if (!d) {
        ReleaseSRWLockExclusive(&lock);
        return fail(ERROR_INVALID_HANDLE);
    }
    d->closing = TRUE;
    cancel(d, NULL);
    while (d->pending) SleepConditionVariableSRW(&changed, &lock, INFINITE, 0);
    for (link = &devices; *link != d; link = &(*link)->next) {}
    *link = d->next;
    ReleaseSRWLockExclusive(&lock);
    CloseHandle(d->event);
    HeapFree(GetProcessHeap(), 0, d);
    WSACleanup();
    return TRUE;
}

/* VRU02 queues four 16 KiB reads on endpoint 0x83. Allow this pipeline while
 * retaining USB submission order and publishing completions in that order,
 * even if separate loopback sockets deliver replies in a different order. */
static BOOL must_wait(Transfer *t, BOOL completing)
{
    unsigned ahead = 0;
    uint32_t op = t->request.operation == VPE_READ_RAW ? VPE_READ : t->request.operation;
    for (Transfer *p = t->next; p; p = p->next) {
        if (p->request.argument != t->request.argument) continue;
        uint32_t other = p->request.operation == VPE_READ_RAW ? VPE_READ : p->request.operation;
        if (other != op) continue;
        if (completing || t->request.operation != VPE_READ_RAW || !p->submitted || ++ahead >= 4)
            return TRUE;
    }
    return FALSE;
}

#define VPE_PENDING ((ULONG_PTR)0x103)
#define VPE_ABORTED ((ULONG_PTR)0xc0000120)
#define VPE_NTWIN32 ((ULONG_PTR)0xc0070000)

static DWORD run_transfer(Transfer *t)
{
    Transfer **link;
    DWORD error;
    AcquireSRWLockExclusive(&lock);
    while (!t->cancelled && must_wait(t, FALSE))
        SleepConditionVariableSRW(&changed, &lock, INFINITE, 0);
    error = t->cancelled ? ERROR_OPERATION_ABORTED : ERROR_SUCCESS;
    ReleaseSRWLockExclusive(&lock);
    if (!error) error = exchange(t);
    AcquireSRWLockExclusive(&lock);
    while (!t->cancelled && must_wait(t, TRUE))
        SleepConditionVariableSRW(&changed, &lock, INFINITE, 0);
    if (t->cancelled) {
        error = ERROR_OPERATION_ABORTED;
        t->count = 0;
    }
    for (link = &t->device->pending; *link != t; link = &(*link)->next) {}
    *link = t->next;
    if (t->ov) {
        t->ov->InternalHigh = t->count;
        t->ov->Internal = !error ? 0 : error == ERROR_OPERATION_ABORTED ?
                          VPE_ABORTED : (VPE_NTWIN32 | error);
        SetEvent(t->event);
    }
    WakeAllConditionVariable(&changed);
    ReleaseSRWLockExclusive(&lock);
    trace(t, error);
    return error;
}

static DWORD WINAPI worker(void *arg)
{
    run_transfer(arg);
    HeapFree(GetProcessHeap(), 0, arg);
    return 0;
}

static BOOL submit(WINUSB_INTERFACE_HANDLE handle, ULONG op, UCHAR argument,
                   const void *setup, PUCHAR buffer, ULONG length, PULONG transferred,
                   OVERLAPPED *ov)
{
    Transfer *t, *p;
    Device *d;
    DWORD error = ERROR_SUCCESS;
    if (transferred) *transferred = 0;
    if (length > VPE_MAX_TRANSFER || (length && !buffer)) return fail(ERROR_INVALID_PARAMETER);
    t = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*t));
    if (!t) return fail(ERROR_NOT_ENOUGH_MEMORY);
    t->sock = INVALID_SOCKET;
    t->ov = ov;
    t->request.operation = op;
    t->request.argument = argument;
    t->request.length = length;
    if (setup) memcpy(t->request.setup, setup, 8);
    t->data = buffer;
    AcquireSRWLockExclusive(&lock);
    d = lookup(handle);
    if (!d) {
        error = ERROR_INVALID_HANDLE;
        goto done;
    }
    t->device = d;
    if (op == VPE_READ && d->raw[argument]) t->request.operation = VPE_READ_RAW;
    if (op == VPE_CONTROL) t->request.timeout_ms = d->timeout[0];
    else if (op == VPE_READ || op == VPE_WRITE) t->request.timeout_ms = d->timeout[argument];
    if (ov) {
        for (p = d->pending; p; p = p->next) {
            if (p->ov == ov) {
                error = ERROR_INVALID_PARAMETER;
                goto done;
            }
        }
        t->event = ov->hEvent ? (HANDLE)((ULONG_PTR)ov->hEvent & ~(ULONG_PTR)1) : d->event;
        if (!ResetEvent(t->event)) {
            error = GetLastError();
            goto done;
        }
        ov->InternalHigh = 0;
        ov->Internal = VPE_PENDING;
    }
    t->next = d->pending;
    d->pending = t;
    if (ov) {
        if (QueueUserWorkItem(worker, t, WT_EXECUTELONGFUNCTION)) {
            ReleaseSRWLockExclusive(&lock);
            return fail(ERROR_IO_PENDING);
        }
        error = GetLastError();
        d->pending = t->next;
        ov->Internal = VPE_NTWIN32 | error;
        SetEvent(t->event);
    }
done:
    ReleaseSRWLockExclusive(&lock);
    if (!error) {
        error = run_transfer(t);
        if (transferred) *transferred = t->count;
    }
    HeapFree(GetProcessHeap(), 0, t);
    return error ? fail(error) : TRUE;
}

BOOL WINAPI WinUsb_GetOverlappedResult(WINUSB_INTERFACE_HANDLE handle, LPOVERLAPPED ov,
                                       LPDWORD count, BOOL wait)
{
    ULONG_PTR status;
    DWORD error = ERROR_SUCCESS;
    if (!ov || !count) return fail(ERROR_INVALID_PARAMETER);
    AcquireSRWLockExclusive(&lock);
    if (!lookup(handle)) error = ERROR_INVALID_HANDLE;
    if (!error && ov->Internal == VPE_PENDING) {
        Transfer *p;
        Device *d = lookup(handle);
        for (p = d ? d->pending : NULL; p && p->ov != ov; p = p->next) {}
        if (!p) error = ERROR_INVALID_PARAMETER;
        else if (!wait) error = ERROR_IO_INCOMPLETE;
        else while (ov->Internal == VPE_PENDING) SleepConditionVariableSRW(&changed, &lock, INFINITE, 0);
    }
    if (!error) {
        status = ov->Internal;
        *count = (DWORD)ov->InternalHigh;
        if (status == VPE_ABORTED) error = ERROR_OPERATION_ABORTED;
        else if ((status & 0xffff0000U) == VPE_NTWIN32) error = (DWORD)(status & 0xffff);
        else if (status) error = ERROR_IO_DEVICE;
    }
    ReleaseSRWLockExclusive(&lock);
    return error ? fail(error) : TRUE;
}

BOOL WINAPI WinUsb_ReadPipe(WINUSB_INTERFACE_HANDLE handle, UCHAR pipe, PUCHAR buffer,
                            ULONG length, PULONG count, LPOVERLAPPED ov)
{
    if (!(pipe & 0x80)) return fail(ERROR_INVALID_PARAMETER);
    return submit(handle, VPE_READ, pipe, NULL, buffer, length, count, ov);
}

BOOL WINAPI WinUsb_WritePipe(WINUSB_INTERFACE_HANDLE handle, UCHAR pipe, PUCHAR buffer,
                             ULONG length, PULONG count, LPOVERLAPPED ov)
{
    if (pipe & 0x80) return fail(ERROR_INVALID_PARAMETER);
    return submit(handle, VPE_WRITE, pipe, NULL, buffer, length, count, ov);
}

BOOL WINAPI WinUsb_ControlTransfer(WINUSB_INTERFACE_HANDLE handle, WINUSB_SETUP_PACKET setup,
                                   PUCHAR buffer, ULONG length, PULONG count, LPOVERLAPPED ov)
{
    if (setup.Length > length) return fail(ERROR_INVALID_PARAMETER);
    return submit(handle, VPE_CONTROL, 0, &setup, buffer, setup.Length, count, ov);
}

BOOL WINAPI WinUsb_GetDescriptor(WINUSB_INTERFACE_HANDLE handle, UCHAR type, UCHAR index,
                                 USHORT language, PUCHAR buffer, ULONG length, PULONG count)
{
    WINUSB_SETUP_PACKET setup = {0x80, 6, (USHORT)((type << 8) | index), language,
                                 (USHORT)(length > 65535 ? 65535 : length)};
    if (WinUsb_ControlTransfer(handle, setup, buffer, length, count, NULL)) return TRUE;
    /* VRU02 asks for the serial string with LANGID zero. Some devices stall
     * this request. Retry only that case with the first advertised LANGID. */
    DWORD error = GetLastError();
    if (error != ERROR_GEN_FAILURE || type != USB_STRING_DESCRIPTOR_TYPE || !index || language)
        return fail(error);
    UCHAR langs[255];
    ULONG n = 0;
    WINUSB_SETUP_PACKET query = {0x80, 6, USB_STRING_DESCRIPTOR_TYPE << 8, 0, sizeof(langs)};
    if (!WinUsb_ControlTransfer(handle, query, langs, sizeof(langs), &n, NULL) ||
        n < 4 || langs[0] != n || n % 2 || langs[1] != USB_STRING_DESCRIPTOR_TYPE)
        return fail(error);
    setup.Index = (USHORT)(langs[2] | (langs[3] << 8));
    if (!setup.Index) return fail(error);
    return WinUsb_ControlTransfer(handle, setup, buffer, length, count, NULL);
}

BOOL WINAPI WinUsb_QueryInterfaceSettings(WINUSB_INTERFACE_HANDLE handle, UCHAR alt,
                                          PUSB_INTERFACE_DESCRIPTOR descriptor)
{
    ULONG count;
    if (!submit(handle, VPE_INTERFACE, alt, NULL, (PUCHAR)descriptor, sizeof(*descriptor),
                &count, NULL)) return FALSE;
    return count == sizeof(*descriptor) ? TRUE : fail(ERROR_INVALID_DATA);
}

BOOL WINAPI WinUsb_SetPipePolicy(WINUSB_INTERFACE_HANDLE handle, UCHAR pipe, ULONG policy,
                                 ULONG length, PVOID value)
{
    Device *d;
    DWORD error = ERROR_SUCCESS;
    AcquireSRWLockExclusive(&lock);
    d = lookup(handle);
    if (!d) error = ERROR_INVALID_HANDLE;
    else if (!value) error = ERROR_INVALID_PARAMETER;
    else if (policy == PIPE_TRANSFER_TIMEOUT && length == sizeof(ULONG))
        memcpy(&d->timeout[pipe], value, length);
    else if (policy == RAW_IO && (length == sizeof(UCHAR) || length == sizeof(BOOL)) && (pipe & 0x80)) {
        ULONG raw = 0;
        memcpy(&raw, value, length);
        d->raw[pipe] = raw != 0;
    } else error = ERROR_NOT_SUPPORTED;
    ReleaseSRWLockExclusive(&lock);
    return error ? fail(error) : TRUE;
}
